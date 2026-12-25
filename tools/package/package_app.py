#!/usr/bin/env python3
"""シーンを、お客様の PC でそのまま動く exe のフォルダ（と zip）にまとめる（Windows）。

    python tools/package/package_app.py hexapod --zip      # samples/hexapod/package.toml の設定で
    python tools/package/package_app.py mechanisms         # 設定が無いシーンは名前だけで
    python tools/package/package_app.py path/to/package.toml

できる物（dist/<name>/）と設定の書き方は docs/dev/packaging.md。作った後、開発環境の設定を外した状態で
一度起動して確かめる（--no-check で省く）。
"""
import argparse
import importlib.util
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
import tomllib
import urllib.request
from pathlib import Path

import package_lib as lib
from package_lib import ASSETS, EXE_DIR, GST_ROOT, ROOT, copy, copy_scrubbed

HERE = Path(__file__).resolve().parent
ICON = ROOT / "src" / "app" / "charon.ico"

# 窓に出すのに要る GStreamer のプラグイン。映像のエンコーダーは要らないので入れない（x264 などの GPL の部品も無い）
PLUGINS = ["gstcoreelements", "gstapp", "gstvideoconvertscale", "gstd3d12", "gstd3d11", "gstautodetect"]
AUDIO_PLUGINS = ["gstaudioconvert", "gstaudioresample", "gstvolume", "gstwasapi", "gstwasapi2", "gstdirectsound",
                 "gsttypefindfunctions", "gstplayback", "gstwavparse", "gstogg", "gstvorbis", "gstmpg123", "gstaudioparsers"]

CONFIG = {
    "server": {"mode": "window", "httpPort": 8080, "httpLocalOnly": True},
    "window": {"fullscreen": False, "allCameras": False, "width": 1280, "height": 720, "jointLines": False},
    "audio": {"enabled": True},
    "log": {"level": "info"},
    "sharedMemory": {"enabled": False},
}

# 名前 -> 条文のファイル（third_parties/ からの相対。GStreamer と Python は別に入れる）
LICENSES = {
    "Chrono": "chrono-src-9.0.0/LICENSE", "Filament": "filament-v*-windows/LICENSE", "Eigen": "eigen/COPYING.MPL2",
    "Eigen-BSD": "eigen/COPYING.BSD", "Blaze": "blaze/LICENSE", "Thrust": "thrust/LICENSE", "LuaJIT": "luajit/COPYRIGHT",
    "nlohmann-json": "json/LICENSE.MIT", "cpp-httplib": "cpp-httplib/LICENSE", "cgltf": "cgltf/LICENSE",
    "OpenXR-SDK": "openxr/LICENSE",
}

README = """{title} {version}

■ 起動
  1. zip をすべて展開し、フォルダごと「ドキュメント」など書き込める場所に置きます
     （zip の中から直接は動きません。Program Files には置かないでください）。
  2. {name}.exe をダブルクリックします（初回は十数秒かかることがあります）。
     「Windows によって PC が保護されました」と出たときは、「詳細情報」→「実行」を押してください。
  窓を閉じると終わります。

■ 操作
  左ドラッグ         物をつかむ      Ctrl + 左ドラッグ  視点を回す   Ctrl + 右ドラッグ  視点をずらす
  ホイール           寄る / 引く     ← → ↑ ↓            視点を回す   P  一時停止 / 再開
  R  最初から        - / +  時間の速さ                               M  音を消す     F11  全画面
  始めの窓の大きさは、simulator\\config.json の "window" の "width" と "height" で変えられます
  （-1 = 画面サイズ）。

■ 必要なもの
  Windows 10 / 11（64 bit）、Vulkan に対応したグラフィックスと最新のドライバー。
  ほかのソフトのインストールは要りません。

■ 困ったとき
  窓が出ない・すぐ終わるときは、グラフィックスのドライバーを更新してください。
  simulator\\log.txt に記録が残ります（お問い合わせのときに一緒にお送りください）。

■ ライセンス
  licenses フォルダをご覧ください。
"""

NOTICE = """このフォルダには、同梱しているソフトウェアのライセンスが入っています。

GStreamer と GLib などの部品（simulator\\gstreamer）は LGPL-2.1 以降ほかのライセンスです。変更せずに、
別のファイル（DLL）として同梱しており、同じ版の DLL に差し替えられます。
ソースコード: GStreamer {gst}  https://gstreamer.freedesktop.org/src/
              （Windows 版のビルドの一式 https://gitlab.freedesktop.org/gstreamer/cerbero）
"""

KEYS = {"name", "title", "description", "scene", "mode", "version", "icon", "launcher", "readme", "samples", "assets", "config"}


def merge(base, extra):
    out = dict(base)
    for k, v in extra.items():
        out[k] = merge(out[k], v) if isinstance(v, dict) and isinstance(out.get(k), dict) else v
    return out


def load_profile(target):
    """(設定, 設定のあるフォルダ)。target = package.toml のパスかシーン名。"""
    path = Path(target) if target.endswith(".toml") else ROOT / "samples" / target / "package.toml"
    p = {}
    if path.is_file():
        p = tomllib.loads(path.read_text(encoding="utf-8"))
    elif target.endswith(".toml"):
        raise SystemExit(f"設定がありません: {path}")
    if set(p) - KEYS:
        raise SystemExit(f"{path}: 知らないキー {sorted(set(p) - KEYS)}")
    scene = p.setdefault("scene", path.resolve().parent.name if p else target)
    p.setdefault("name", "".join(w.capitalize() for w in re.split(r"[_\W]+", scene)))
    p.setdefault("title", p["name"])
    p.setdefault("description", p["title"])
    p.setdefault("mode", "window")
    if not re.fullmatch(r"[A-Za-z0-9_.-]+", p["name"]):
        raise SystemExit("name は英数字と _ . - だけにしてください（exe とフォルダの名前になる）")
    if p["mode"] not in ("window", "xr"):
        raise SystemExit("mode は window か xr です（web はエンコーダーの同梱と権利の確認が要るので、この道具では作らない）")
    if "version" not in p:
        text = (ROOT / "src" / "core" / "Versions.h").read_text(encoding="utf-8")
        p["version"] = ".".join(re.search(rf"kVersion{k} = (\d+)", text)[1] for k in ("Major", "Minor", "Patch"))
    if not re.fullmatch(r"\d+(\.\d+){0,3}", p["version"]):
        raise SystemExit("version は 1.2.3 のように書いてください")
    p["config"] = merge(CONFIG, p.get("config", {}))
    p["config"]["server"]["mode"] = p["mode"]
    return p, path.resolve().parent


def build_launcher(p, home, out):
    """入口の exe。中身（Python）は launcher/ へ。"""
    nums = ", ".join((p["version"].split(".") + ["0"] * 4)[:4])
    text = json.dumps  # 引用符と日本語を Python の文字列として書く
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        shutil.copy2(home / p["icon"] if "icon" in p else ICON, tmp / "app.ico")
        (tmp / "app.json").write_text(json.dumps({k: p[k] for k in ("name", "title", "scene", "mode")}, ensure_ascii=False), encoding="utf-8")
        (tmp / "version.txt").write_text(f"""VSVersionInfo(
  ffi=FixedFileInfo(filevers=({nums}), prodvers=({nums})),
  kids=[StringFileInfo([StringTable('041104B0', [
    StringStruct('FileDescription', {text(p["description"])}), StringStruct('FileVersion', {text(p["version"])}),
    StringStruct('ProductName', {text(p["description"])}), StringStruct('ProductVersion', {text(p["version"])}),
    StringStruct('OriginalFilename', {text(p["name"] + ".exe")})])]), VarFileInfo([VarStruct('Translation', [1041, 1200])])])
""", encoding="utf-8")
        script = home / p["launcher"] if "launcher" in p else HERE / "engine_launcher.py"
        cmd = [sys.executable, "-m", "PyInstaller", "--noconfirm", "--clean", "--log-level", "ERROR", "--windowed", "--noupx",
               "--name", p["name"], "--contents-directory", "launcher", "--paths", str(HERE), "--icon", str(tmp / "app.ico"),
               "--add-data", f"{tmp / 'app.ico'};.", "--add-data", f"{tmp / 'app.json'};.", "--version-file", str(tmp / "version.txt"),
               "--distpath", str(tmp / "dist"), "--workpath", str(tmp / "work"), "--specpath", str(tmp)]
        for m in ("numpy", "PIL", "ssl", "_ssl", "unittest", "pydoc", "lzma", "bz2") + (() if "launcher" in p else ("tkinter",)):
            cmd += ["--exclude-module", m]
        run = subprocess.run(cmd + [str(script)], capture_output=True, text=True, errors="replace")
        if run.returncode:
            raise SystemExit("PyInstaller が失敗しました（pip install pyinstaller）\n" + run.stderr[-3000:])
        shutil.copytree(tmp / "dist" / p["name"], out)


def vc_runtime():
    """VC++ ランタイムの再頒布フォルダ（いちばん新しい版の CRT と OpenMP）。"""
    found = [d for d in Path(r"C:\Program Files\Microsoft Visual Studio").glob("*/*/VC/Redist/MSVC/*/x64")
             if re.fullmatch(r"[\d.]+", d.parent.name)]
    if found:
        newest = max(found, key=lambda d: tuple(map(int, d.parent.name.split("."))))
        dirs = [d for d in newest.iterdir() if d.name.endswith((".CRT", ".OpenMP"))]
        if len(dirs) == 2:
            return dirs
    raise SystemExit("VC++ の再頒布フォルダ（VC/Redist/MSVC）が見つかりません")


def copy_engine(p, sim):
    exe, scene = EXE_DIR / "CharonCore.exe", ASSETS / "scenes" / f"{p['scene']}.xml"
    names = PLUGINS + (AUDIO_PLUGINS if p["config"]["audio"]["enabled"] else [])
    plugins = [GST_ROOT / "lib" / "gstreamer-1.0" / f"{n}.dll" for n in names]
    for need in (exe, scene, *plugins):
        if not need.is_file():
            raise SystemExit(f"足りません: {need}（Release でビルドしてから）")
    # DLL: ビルドの隣の物と VC++ ランタイムは exe の隣へ、GStreamer は gstreamer/bin へ
    crt = vc_runtime()
    copy_scrubbed(exe, sim / exe.name)
    for f in lib.dll_closure([exe, *plugins], [EXE_DIR, *crt, GST_ROOT / "bin"]).values():
        if f.parent == EXE_DIR:
            copy_scrubbed(f, sim / f.name)
        else:
            copy(f, sim / f.name if f.parent in crt else sim / "gstreamer" / "bin" / f.name)
    for f in plugins:
        copy(f, sim / "gstreamer" / "lib" / "gstreamer-1.0" / f.name)

    # assets: シーンから辿れる物 + エンジンがいつも読む物 + 設定の assets（名前だけで参照する物など）
    files = {"textures/ground.png"} | {f.name for f in ASSETS.glob("*.filamat")}
    for s in lib.with_linked_scenes(scene):
        files |= lib.scene_files(s) | {f"scenes/{s.name}"}
    for pattern in ["web/**/*", "fonts/**/*", *p.get("assets", [])]:
        hits = {f.relative_to(ASSETS).as_posix() for f in ASSETS.glob(pattern) if f.is_file()}
        if not hits:
            raise SystemExit(f"assets の {pattern} に当たるファイルがありません")
        files |= hits
        for f in hits:
            if f.endswith(".xml"):
                files |= lib.scene_files(ASSETS / f)
    files |= lib.formula_files([ASSETS / f for f in files if f.endswith(".xml")])
    stale = []
    for f in sorted(files):
        if "confidential" in f.lower():
            raise SystemExit(f"配布の可否を確かめる必要があるファイル（assets/confidential/）を参照しています: {f}")
        src = ROOT / "assets" / f
        if f.endswith((".xml", ".fml")) and src.is_file() and \
                src.read_bytes().replace(b"\r", b"") != (ASSETS / f).read_bytes().replace(b"\r", b""):
            stale.append(f)
        copy(ASSETS / f, sim / "assets" / f)
    if stale:
        raise SystemExit("build/assets が assets/ と違います（ビルドし直してください）: " + ", ".join(stale))
    (sim / "config.json").write_text(json.dumps(p["config"], indent=2, ensure_ascii=False) + "\n", encoding="utf-8")


def copy_licenses(out):
    copy(ROOT / "LICENSE", out / "LICENSE.txt")
    copy(ROOT / "THIRD_PARTY_NOTICES.md", out / "THIRD_PARTY_NOTICES.md")
    for name, pattern in LICENSES.items():
        hits = sorted((ROOT / "third_parties").glob(pattern))
        if not hits:
            raise SystemExit(f"ライセンスの条文がありません: third_parties/{pattern}")
        copy(hits[-1], out / f"{name}.txt")
    copy(ROOT / "assets" / "fonts" / "OFL.txt", out / "NotoSansJP-OFL.txt")
    python = Path(sys.base_prefix)
    copy(python / "LICENSE.txt", out / "Python.txt")
    for f in (python / "tcl").glob("tk8*/license.terms"):
        copy(f, out / "Tcl-Tk.txt")
    shutil.copytree(GST_ROOT / "share" / "licenses", out / "gstreamer")
    ver = subprocess.run([str(GST_ROOT / "bin" / "gst-inspect-1.0.exe"), "--version"], capture_output=True, text=True).stdout
    write_text(out / "README.txt", NOTICE.format(gst=re.search(r"version ([\d.]+)", ver)[1]))


def write_text(path, text):
    path.write_bytes(text.replace("\n", "\r\n").encode("utf-8-sig"))      # メモ帳で読める形


def readme_text(p, home):
    values = {k: p[k] for k in ("name", "title", "version")}
    if "readme" not in p:
        return README.format(**values)
    path = home / p["readme"]
    if path.suffix != ".py":
        return path.read_text(encoding="utf-8").format(**values)
    sys.path.insert(0, str(home))
    spec = importlib.util.spec_from_file_location("package_readme", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module.text(**values)


def check(p, out):
    """写しを別の場所（空白と日本語を含むフォルダ）で、開発環境の設定を外して起動してみる。問題の一覧を返す。"""
    import engine_launcher as launcher
    keep = {"systemroot", "systemdrive", "windir", "temp", "tmp", "userprofile", "appdata", "localappdata", "programdata",
            "programfiles", "programfiles(x86)", "comspec", "os", "homedrive", "homepath", "username", "public"}
    problems, saved = [], dict(os.environ)
    with tempfile.TemporaryDirectory(prefix="配布 確認 ", ignore_cleanup_errors=True) as tmp:
        sim = Path(tmp) / "simulator"
        shutil.copytree(out / "simulator", sim)
        launcher.ENGINE, launcher.LOG = str(sim), str(sim / "log.txt")
        port = launcher.free_port(20000 + os.getpid() % 20000)      # 同時に走らせてもぶつからないように
        try:
            for k in list(os.environ):
                if k.lower() not in keep:
                    del os.environ[k]
            os.environ["PATH"] = r"C:\Windows\System32;C:\Windows"
            engine = launcher.start(p, port)
        finally:
            os.environ.clear()
            os.environ.update(saved)
        try:
            scene, end = None, time.monotonic() + 60
            while scene is None and engine.poll() is None and time.monotonic() < end:
                time.sleep(0.5)
                try:
                    with urllib.request.urlopen(f"http://127.0.0.1:{port}/cam0/scene", timeout=3) as r:
                        scene = json.loads(r.read())["sceneFile"]
                except OSError:
                    pass
            time.sleep(5)
            if engine.poll() is not None:
                problems.append(f"起動してすぐ終わりました（{engine.returncode & 0xFFFFFFFF:#x}）")
            elif scene != p["scene"]:
                problems.append(f"シーンが開きません（開いた物: {scene}）")
            else:
                ps = f"(Get-Process -Id {engine.pid}).Modules.FileName"
                mods = subprocess.run(["powershell", "-NoProfile", "-Command", "[Console]::OutputEncoding=[Text.Encoding]::UTF8;" + ps],
                                      capture_output=True, text=True, encoding="utf-8").stdout.splitlines()
                inside = (str(Path(tmp).resolve()).lower(), r"c:\windows" + "\\")
                problems += [f"配布物の外の DLL を読んでいます: {m}" for m in mods if m and not m.lower().startswith(inside)]
        finally:
            if engine.poll() is None:
                engine.terminate()
            engine.wait(10)
        log = (sim / "log.txt").read_text(encoding="utf-8", errors="replace").splitlines()
        problems += [line.strip() for line in log if re.search(r" (WARN|ERROR) ", line)]
    return problems


def main():
    sys.stdout.reconfigure(encoding="utf-8")
    ap = argparse.ArgumentParser(description="シーンを、お客様の PC でそのまま動く exe のフォルダにまとめる")
    ap.add_argument("target", help="シーン名（samples/<名前>/package.toml があれば使う）か package.toml のパス")
    ap.add_argument("--out", help="出力先（既定 dist/<name>。この道具が作ったフォルダなら作り直す）")
    ap.add_argument("--zip", action="store_true", help="隣に <name>_<版>.zip も作る")
    ap.add_argument("--no-check", action="store_true", help="まっさらな環境での起動の確認を省く")
    a = ap.parse_args()
    p, home = load_profile(a.target)
    out = Path(a.out or ROOT / "dist" / p["name"]).resolve()
    if out.exists():
        if any(out.iterdir()) and not ((out / f"{p['name']}.exe").is_file() and (out / "simulator").is_dir()):
            raise SystemExit(f"別の物が入っているので消しません: {out}")
        shutil.rmtree(out)
    build_launcher(p, home, out)
    copy_engine(p, out / "simulator")
    for f in p.get("samples", []):
        copy(ROOT / "assets" / "data" / f, out / "samples" / f)
    copy_licenses(out / "licenses")
    write_text(out / "README.txt", readme_text(p, home))
    files = [f for f in out.rglob("*") if f.is_file()]
    print(f"{out}  {len(files)} files, {sum(f.stat().st_size for f in files) / 1e6:.0f} MB")

    problems = [] if a.no_check else check(p, out)
    for line in problems:
        print("  注意:", line)
    if not a.no_check:
        print("起動の確認: " + ("上の点を見てください" if problems else "問題なし"))
    if a.zip:
        z = shutil.make_archive(str(out.parent / f"{p['name']}_{p['version']}"), "zip", root_dir=out.parent, base_dir=out.name)
        print(f"{z}  {Path(z).stat().st_size / 1e6:.0f} MB")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
