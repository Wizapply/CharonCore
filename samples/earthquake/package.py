"""地震体験シーンを顧客へ渡す配布フォルダを作る。

    python samples/earthquake/package.py [--out dist/earthquake] [--zip]
                                         [--no-gstreamer] [--shm] [--fullscreen] [--simvr]

作るもの（既定 dist/earthquake/）:
    CharonCore.exe と隣の DLL（Chrono・OpenSSL）
    assets/       シーンが参照するファイルだけ（scenes/earthquake.xml から辿る）と、
                  エンジンが必ず読むもの（*.filamat・web/・fonts/・地面の既定の絵）
    gstreamer/    GStreamer のランタイム（XR / Window モードで使うプラグインと、それらと
                  exe が実際に読む DLL だけ。PE のインポート表を辿って集める = x264 などの
                  GPL の部品は入らない）。--no-gstreamer で入れない（客先で公式の
                  インストーラを入れてもらう）
    config.json   配布用の最小の設定（AI のキーなどは一切書かない）
    start.bat     XR モードで earthquake を起動する（HMD が無ければ窓で動く）
    start_window.bat  窓（モニター）で起動する
    vc_redist.x64.exe  見つかれば同梱（客先の PC に VC++ ランタイムが無いとき用）
    licenses/     LICENSE・THIRD_PARTY_NOTICES.md・GStreamer の各ライセンス
    README.txt    客先向けの起動手順
    simvr/        --simvr のとき: SIMVR（WIZMO）で揺れを再現する Python（quake_wizmo.py・
                  charon_shm.py・wizmo パッケージ = wizmo_python/wizmo の Windows 用）と
                  simvr.bat。start.bat がエンジンより先に別の窓で起動する（共有メモリも有効に
                  なる）。客先の PC に Python 3 が要る

**中身には購入したアセットパックのモデルが入る**（assets/confidential/）。配布の可否は
アセットストアの EULA で確かめること。出力先 dist/ は .gitignore 済み（コミットしない）。
"""

from __future__ import annotations

import argparse
import json
import shutil
import struct
import sys
import xml.etree.ElementTree as ET
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
BUILD = ROOT / "build"
EXE_DIR = BUILD / "Release"
ASSETS = BUILD / "assets"
SCENE = "earthquake"
GST_ROOT = Path(r"C:\Program Files\gstreamer\1.0\msvc_x86_64")

# XR / Window モードの GStreamer の要素を持つプラグイン（VideoStreamer の窓・AudioPlayer の
# 音の出口）。webrtc / nice は exe が直接リンクしているので DLL の依存として入る。
GST_PLUGINS = [
    "gstcoreelements",       # queue
    "gstapp",                # appsrc
    "gstvideoconvertscale",  # videoconvert
    "gstd3d12", "gstd3d11",  # 窓のシンク
    "gstautodetect",         # autoaudiosink / autovideosink
    "gstaudioconvert", "gstaudioresample", "gstvolume",
    "gstwasapi", "gstwasapi2", "gstdirectsound",  # 音の出口
]

# エンジンが文書と関係なく読むもの（assets/ からの相対）。formulas/lib = 計算式の標準ライブラリと
# 関数ファイル（シーンの式が increased / timer などを呼ぶ。無いと式を起こせず地震が揺れない）。
ALWAYS_DIRS = ["web", "fonts", "formulas/lib"]
ALWAYS_FILES = ["textures/ground.png"]

# 名前に GPL の部品が付く DLL は、依存として出てきても入れない（念のため）。
GPL_DLLS = {"x264-164.dll", "x265.dll", "dvdnav-4.dll", "dvdread-8.dll"}


# ---------------------------------------------------------------- PE のインポート

def pe_imports(path: Path) -> list[str]:
    """DLL / exe のインポート表（通常 + 遅延）にある DLL の名前（小文字）。"""
    data = path.read_bytes()
    if data[:2] != b"MZ":
        return []
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    if data[pe:pe + 4] != b"PE\0\0":
        return []
    nsec = struct.unpack_from("<H", data, pe + 6)[0]
    opt_size = struct.unpack_from("<H", data, pe + 20)[0]
    opt = pe + 24
    magic = struct.unpack_from("<H", data, opt)[0]
    dd = opt + (112 if magic == 0x20B else 96)
    sections = []
    sec = opt + opt_size
    for i in range(nsec):
        s = sec + 40 * i
        vsize, va, rsize, raw = struct.unpack_from("<IIII", data, s + 8)
        sections.append((va, max(vsize, rsize), raw))

    def off(rva: int) -> int | None:
        for va, size, raw in sections:
            if va <= rva < va + size:
                return raw + rva - va
        return None

    def cstr(rva: int) -> str:
        o = off(rva)
        if o is None:
            return ""
        end = data.find(b"\0", o)
        return data[o:end].decode("ascii", "replace").lower()

    names: list[str] = []
    # 1 = インポート表（20 バイトの記述子、名前は +12）、13 = 遅延（32 バイト、名前は +4）
    for index, size, name_at in ((1, 20, 12), (13, 32, 4)):
        rva = struct.unpack_from("<I", data, dd + 8 * index)[0]
        o = off(rva) if rva else None
        while o is not None and o + size <= len(data):
            name_rva = struct.unpack_from("<I", data, o + name_at)[0]
            if name_rva == 0:
                break
            names.append(cstr(name_rva))
            o += size
    return [n for n in names if n]


def dll_closure(roots: list[Path], search: list[Path]) -> dict[str, Path]:
    """roots が読む DLL を search の中で辿った閉包（見つからない = システムの DLL）。"""
    # 小文字の名前 -> 実際のファイル（インポート表の綴りとファイル名の大小が違うことがある）
    index: list[dict[str, Path]] = [
        {f.name.lower(): f for f in d.iterdir() if f.suffix.lower() == ".dll"} for d in search]
    found: dict[str, Path] = {}
    todo = list(roots)
    while todo:
        for name in pe_imports(todo.pop()):
            if name in found or name in GPL_DLLS:
                continue
            for files in index:
                p = files.get(name)
                if p is not None:
                    found[name] = p
                    todo.append(p)
                    break
    return found


# ---------------------------------------------------------------- シーンの参照

def scene_files(scene: Path) -> set[str]:
    """文書（と、そこから参照する events / prefabs / ui の XML）が指す assets/ のファイル。"""
    files: set[str] = set()
    todo = [scene]
    seen: set[Path] = set()
    while todo:
        doc = todo.pop()
        if doc in seen:
            continue
        seen.add(doc)
        for el in ET.parse(doc).iter():
            for value in el.attrib.values():
                v = value.strip().replace("\\", "/")
                if not v or " " in v or ".." in v or v.startswith("/"):
                    continue
                p = ASSETS / v
                if p.is_file():
                    files.add(v)
                    if p.suffix.lower() == ".xml":
                        todo.append(p)
    return files


# ---------------------------------------------------------------- 書き出す物

CONFIG = {
    "server": {"mode": "xr"},
    "window": {"fullscreen": False, "hideCursor": True, "allCameras": False},
    "audio": {"enabled": True, "volume": 1.0, "muted": False, "sink": "autoaudiosink"},
    "log": {"level": "warn"},
    "sharedMemory": {"enabled": False, "name": "CharonCore"},
    "scene": {"startupScene": SCENE, "startMode": "simulate"},
}

BAT = r"""@echo off
rem Charon Core - 地震体験（{mode}）
cd /d "%~dp0"
if exist "%~dp0gstreamer\bin" (
  set "PATH=%~dp0gstreamer\bin;%PATH%"
  set "GST_PLUGIN_SYSTEM_PATH_1_0=%~dp0gstreamer\lib\gstreamer-1.0"
  set "GST_PLUGIN_PATH_1_0="
  set "GST_REGISTRY_1_0=%~dp0gstreamer\registry.bin"
)
{simvr}"%~dp0CharonCore.exe" {mode} {scene}
if errorlevel 1 pause
"""

# start.bat がエンジンより先に SIMVR の Python を別の窓で起こす（共有メモリを待って揺れに付いていく。
# エンジンが終わったら台を中立へ戻して自分も終わる = --exit-with-engine）。
BAT_SIMVR = r"""if exist "%~dp0simvr\simvr.bat" start "SIMVR" "%~dp0simvr\simvr.bat"
"""

SIMVR_BAT = r"""@echo off
rem SIMVR（WIZMO）で地震の揺れを再現する（Charon Core の共有メモリを読む）
cd /d "%~dp0"
set "PY="
where py >nul 2>&1 && set "PY=py -3"
if not defined PY where python >nul 2>&1 && set "PY=python"
if not defined PY (
  echo Python 3 が見つかりません。SIMVR を使うときは Python 3 を入れてください。
  echo 地震の映像と音は SIMVR 無しでも動きます。
  pause
  exit /b 1
)
%PY% "%~dp0quake_wizmo.py" --exit-with-engine %*
if errorlevel 1 pause
"""

# 配布する wizmo パッケージの中身（Windows 用だけ）。
WIZMO_FILES = ("__init__.py", "wizmo.py", "wizmo.dll", "wizmo32.dll")

README = """Charon Core - 地震体験（earthquake）

■ 起動
  start.bat         HMD（OpenXR）で起動します。HMD が見つからないときは窓で動きます。
  start_window.bat  モニターの窓で起動します（HMD を使わない確認用）。
{simvr_readme}
■ 操作（窓の下のボタン。HMD には映りません）
  波形CSVロード / スタート / 終了
  揺れている間はボタンが消えます。S キーで待機に戻ると、また出ます。

■ 操作（キーボード。窓にフォーカスがあるとき）
  Space  地震を始める（待機中のみ）
  S      最初の状態へ戻して待機する（地震を最後まで流したときも自動で戻ります）
  O      地震波形の CSV を選んで読み込む（待機中に替えて、Space で始めます）
         気象庁の強震波形の CSV（NS, EW, UD、単位 gal）がそのまま使えます。
         起動し直すと元の波形に戻ります。
  Alt+F / F11  全画面の切り替え（窓）   M  音のミュート
  全画面のときは、マウスを 5 秒動かさないとカーソルが消えます。動かすと出ます。
  最後の窓を閉じると終了します。

■ 必要なもの
  - Windows 10 / 11（64 bit）、Vulkan に対応した GPU とドライバ
  - Microsoft Visual C++ 再頒布可能パッケージ（x64）
      起動しない（DLL が無いと出る）ときは同梱の vc_redist.x64.exe を実行してください。
  - HMD で使うとき: OpenXR ランタイム
      Meta Quest（Link / Air Link）: Meta Horizon Link アプリの「設定 → 一般 →
      OpenXR ランタイム」で Meta Horizon Link をアクティブにしてください。
      SteamVR を使うときは、SteamVR を起動し、SteamVR を OpenXR ランタイムに設定してください。

■ 設定
  config.json（音量・ログなど）。書いていない項目は既定値で動きます。
  カーソルを消したくないときは、"hideCursor" を false にしてください。

■ ライセンス
  licenses/ を参照してください。
"""


def copy(src: Path, dst: Path) -> None:
    dst.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(src, dst)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--out", default=str(ROOT / "dist" / SCENE), help="出力先（作り直す）")
    ap.add_argument("--zip", action="store_true", help="出力先の隣に .zip も作る")
    ap.add_argument("--no-gstreamer", action="store_true",
                    help="GStreamer を同梱しない（客先で公式のインストーラを入れる）")
    ap.add_argument("--shm", action="store_true",
                    help="共有メモリを有効にする（WIZMO などの外のプログラムと組むとき）")
    ap.add_argument("--simvr", action="store_true",
                    help="SIMVR（WIZMO）の Python を同梱し、start.bat から先に起動する（--shm も入る）")
    ap.add_argument("--fullscreen", action="store_true",
                    help="窓を全画面で始める（F11 / Alt+Enter で戻せる）")
    args = ap.parse_args()

    if args.simvr:
        args.shm = True
    wizmo_dir = ROOT / "wizmo_python" / "wizmo"
    if args.simvr and not all((wizmo_dir / f).is_file() for f in WIZMO_FILES):
        print(f"wizmo package not found: {wizmo_dir}（WIZMO の Python SDK を wizmo_python/ に置く）")
        return 1
    exe = EXE_DIR / "CharonCore.exe"
    scene = ASSETS / "scenes" / f"{SCENE}.xml"
    for need in (exe, scene, ASSETS / "shaded.filamat", ASSETS / "web" / "index.html"):
        if not need.is_file():
            print(f"missing: {need}（Release でビルドし、build_scene.py でシーンを作ってから）")
            return 1
    gst = not args.no_gstreamer
    if gst and not (GST_ROOT / "bin").is_dir():
        print(f"GStreamer not found: {GST_ROOT}（--no-gstreamer で同梱せずに作れる）")
        return 1

    out = Path(args.out).resolve()
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True)

    # --- exe と隣の DLL（Chrono・OpenSSL）。依存を辿って本当に読むものだけ。
    gst_bin = GST_ROOT / "bin"
    gst_plugin_dir = GST_ROOT / "lib" / "gstreamer-1.0"
    plugins = [gst_plugin_dir / f"{p}.dll" for p in GST_PLUGINS]
    plugins = [p for p in plugins if p.is_file()] if gst else []
    deps = dll_closure([exe] + plugins, [EXE_DIR] + ([gst_bin] if gst else []))
    copy(exe, out / exe.name)
    n_gst = 0
    for name, p in sorted(deps.items()):
        if p.parent == EXE_DIR:
            copy(p, out / p.name)
        else:
            copy(p, out / "gstreamer" / "bin" / p.name)
            n_gst += 1
    for p in plugins:
        copy(p, out / "gstreamer" / "lib" / "gstreamer-1.0" / p.name)

    # --- assets
    rel: set[str] = set(scene_files(scene))
    rel.add(f"scenes/{SCENE}.xml")
    rel.update(p.name for p in ASSETS.glob("*.filamat"))
    rel.update(ALWAYS_FILES)
    for d in ALWAYS_DIRS:
        rel.update(p.relative_to(ASSETS).as_posix() for p in (ASSETS / d).rglob("*") if p.is_file())
    missing = [r for r in rel if not (ASSETS / r).is_file()]
    for r in sorted(rel):
        if (ASSETS / r).is_file():
            copy(ASSETS / r, out / "assets" / r)

    # --- 設定・起動・説明
    cfg = json.loads(json.dumps(CONFIG))
    cfg["sharedMemory"]["enabled"] = args.shm
    cfg["window"]["fullscreen"] = args.fullscreen
    (out / "config.json").write_text(json.dumps(cfg, indent=2, ensure_ascii=False) + "\n",
                                     encoding="utf-8")
    # cmd.exe はバッチを ANSI（日本語 Windows は CP932）で読むので cp932 + CRLF で書く。
    for fname, mode in (("start.bat", "xr"), ("start_window.bat", "window")):
        simvr = BAT_SIMVR if (args.simvr and mode == "xr") else ""
        (out / fname).write_bytes(BAT.format(mode=mode, scene=SCENE, simvr=simvr)
                                  .replace("\n", "\r\n").encode("cp932"))
    simvr_readme = ("  simvr\\simvr.bat  SIMVR（WIZMO）で揺れを再現します。start.bat が先に別の窓で起動します\n"
                    "                    （Python 3 が必要。地震の映像と音は無くても動きます）。\n"
                    if args.simvr else "")
    (out / "README.txt").write_bytes(README.format(simvr_readme=simvr_readme)
                                     .replace("\n", "\r\n").encode("utf-8-sig"))
    if args.simvr:
        sv = out / "simvr"
        copy(ROOT / "samples" / "earthquake" / "quake_wizmo.py", sv / "quake_wizmo.py")
        copy(ROOT / "samples" / "shm" / "charon_shm.py", sv / "charon_shm.py")
        for f in WIZMO_FILES:
            copy(wizmo_dir / f, sv / "wizmo" / f)
        (sv / "simvr.bat").write_bytes(SIMVR_BAT.replace("\n", "\r\n").encode("cp932"))

    # --- ライセンス
    lic = out / "licenses"
    for name in ("LICENSE", "THIRD_PARTY_NOTICES.md"):
        if (ROOT / name).is_file():
            copy(ROOT / name, lic / name)
    if gst and (GST_ROOT / "share" / "licenses").is_dir():
        shutil.copytree(GST_ROOT / "share" / "licenses", lic / "gstreamer")

    # --- VC++ 再頒布可能パッケージ（見つかれば）
    redist = sorted(Path(r"C:\Program Files\Microsoft Visual Studio")
                    .glob("*/*/VC/Redist/MSVC/*/vc_redist.x64.exe"))
    if redist:
        copy(redist[-1], out / "vc_redist.x64.exe")

    size = sum(p.stat().st_size for p in out.rglob("*") if p.is_file())
    print(f"out: {out}")
    print(f"  assets {len(rel) - len(missing)} files, gstreamer dlls {n_gst}, "
          f"plugins {len(plugins)}, total {size / 1e6:.0f} MB")
    if missing:
        print("  WARNING missing assets:", ", ".join(sorted(missing)))
    if not redist:
        print("  note: vc_redist.x64.exe not found (not bundled)")

    if args.zip:
        z = shutil.make_archive(str(out), "zip", root_dir=out.parent, base_dir=out.name)
        print(f"zip: {z}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
