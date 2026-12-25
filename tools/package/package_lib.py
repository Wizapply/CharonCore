"""配布フォルダを作る道具の共通部分（package_app.py と samples/earthquake/package.py が使う）。"""

from __future__ import annotations

import re
import shutil
import struct
import xml.etree.ElementTree as ET
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
BUILD = ROOT / "build"
EXE_DIR = BUILD / "Release"
ASSETS = BUILD / "assets"
GST_ROOT = Path(r"C:\Program Files\gstreamer\1.0\msvc_x86_64")

# 名前に GPL の部品が付く DLL は、依存として出てきても入れない（念のため）。
GPL_DLLS = {"x264-164.dll", "x265.dll", "dvdnav-4.dll", "dvdread-8.dll"}


def copy(src: Path, dst: Path) -> None:
    dst.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(src, dst)


def copy_scrubbed(src: Path, dst: Path) -> None:
    """写しながら、ビルドした人のフォルダ名（assert の __FILE__ などに残る）を同じ長さの別の字に変える。"""
    data, home = src.read_bytes(), str(Path.home())
    for enc in ("ascii", "utf-16-le"):
        for text in (home, home.replace("\\", "/")):
            data = re.sub(re.escape(text.encode(enc)), ("C:" + "_" * (len(text) - 2)).encode(enc), data, flags=re.I)
    dst.parent.mkdir(parents=True, exist_ok=True)
    dst.write_bytes(data)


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


def with_linked_scenes(scene: Path) -> list[Path]:
    """scene と、そこから名前で切り替える先のシーン（scene="名前"。イベントの XML に書いた物も）。"""
    found, todo = [], [scene]
    while todo:
        doc = todo.pop()
        if doc in found or not doc.is_file():
            continue
        found.append(doc)
        for f in [doc, *(ASSETS / f for f in scene_files(doc) if f.endswith(".xml"))]:
            for el in ET.parse(f).iter():
                name = el.attrib.get("scene", "").strip()
                if re.fullmatch(r"[\w-]+", name):
                    todo.append(ASSETS / "scenes" / f"{name}.xml")
    return found


def formula_files(docs: list[Path]) -> set[str]:
    """文書の式が use で読む関数ファイル（標準ライブラリ std はいつも）。"""
    todo, found = ["std"], set()
    for doc in docs:
        todo += re.findall(r'use (?:"|&quot;)lib/(\w+)', doc.read_text(encoding="utf-8"))
    while todo:
        name = todo.pop()
        path = ASSETS / "formulas" / "lib" / f"{name}.fml"
        if name not in found and path.is_file():
            found.add(name)
            todo += re.findall(r'^\s*use "lib/(\w+)', path.read_text(encoding="utf-8"), re.M)
    return {f"formulas/lib/{n}.fml" for n in found}
