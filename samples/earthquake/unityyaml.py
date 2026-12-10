"""Unity のテキスト形式（.unity / .prefab / .mat / .meta）を読む最小の読み手。

Unity の YAML は YAML 1.1 の小さな部分集合（インデントの入れ子・`- ` の並び・
`{a: 1, b: 2}` の 1 行の対応）しか使わないので、依存なしで自前で読む。
値は文字列のまま返す（数値にするのは使う側）。

    docs = load_objects(path)        # fileID -> UObject（.unity / .prefab / .mat）
    meta = load_meta(path)           # .meta の中身（dict）
"""

from __future__ import annotations

import re
from dataclasses import dataclass, field

_HEADER = re.compile(r"^--- !u!(\d+) &(-?\d+)( stripped)?")


@dataclass
class UObject:
    class_id: int
    file_id: int
    stripped: bool
    type_name: str = ""
    data: dict = field(default_factory=dict)


def _split_flow(text: str) -> list[str]:
    """`a: 1, b: {c: 2}` をトップレベルのカンマで分ける。"""
    out, depth, start, quote = [], 0, 0, ""
    for i, ch in enumerate(text):
        if quote:
            if ch == quote:
                quote = ""
        elif ch in "'\"":
            quote = ch
        elif ch in "{[":
            depth += 1
        elif ch in "}]":
            depth -= 1
        elif ch == "," and depth == 0:
            out.append(text[start:i])
            start = i + 1
    tail = text[start:].strip()
    if tail:
        out.append(tail)
    return out


def _scalar(text: str):
    text = text.strip()
    if text.startswith("{") and text.endswith("}"):
        out = {}
        for item in _split_flow(text[1:-1]):
            key, _, value = item.partition(":")
            out[key.strip()] = _scalar(value)
        return out
    if text.startswith("[") and text.endswith("]"):
        return [_scalar(item) for item in _split_flow(text[1:-1])]
    if len(text) >= 2 and text[0] == text[-1] and text[0] in "'\"":
        return text[1:-1]
    return text


def _indent(line: str) -> int:
    return len(line) - len(line.lstrip(" "))


def _parse_block(lines: list[str], pos: int, indent: int):
    """lines[pos] から、インデント indent のブロック（対応か並び）を読む。"""
    if pos >= len(lines):
        return {}, pos
    first = lines[pos]
    if _indent(first) < indent:
        return {}, pos
    is_list = first.lstrip(" ").startswith("- ") or first.strip() == "-"
    if is_list:
        items = []
        while pos < len(lines):
            line = lines[pos]
            ind = _indent(line)
            body = line.lstrip(" ")
            if ind != indent or not (body.startswith("- ") or body == "-"):
                if ind > indent:      # 前の要素の続き（読み飛ばさない）
                    pos += 1
                    continue
                break
            rest = body[2:] if body.startswith("- ") else ""
            # `- key: value` は対応の始まり。続きの行は indent + 2。
            m = re.match(r"^([A-Za-z_][\w .\[\]]*):(\s|$)(.*)$", rest)
            if m and not rest.startswith("{"):
                # 1 行目を「indent + 2 の対応の最初の行」として読み直す。
                lines[pos] = " " * (indent + 2) + rest
                value, pos = _parse_block(lines, pos, indent + 2)
                items.append(value)
            else:
                items.append(_scalar(rest))
                pos += 1
        return items, pos

    out = {}
    while pos < len(lines):
        line = lines[pos]
        ind = _indent(line)
        if ind < indent:
            break
        if ind > indent:
            pos += 1
            continue
        body = line.strip()
        key, sep, value = body.partition(":")
        if not sep:
            pos += 1
            continue
        key = key.strip()
        value = value.strip()
        pos += 1
        if value == "":
            # 入れ子（対応か並び）。並びは同じインデントで始まることがある。
            if pos < len(lines):
                nxt = lines[pos]
                nind = _indent(nxt)
                nbody = nxt.lstrip(" ")
                if nind > indent:
                    out[key], pos = _parse_block(lines, pos, nind)
                    continue
                if nind == indent and (nbody.startswith("- ") or nbody == "-"):
                    out[key], pos = _parse_block(lines, pos, nind)
                    continue
            out[key] = ""
        else:
            out[key] = _scalar(value)
    return out, pos


def _join_wrapped(lines: list[str]) -> list[str]:
    """Unity は長い `{...}` を 80 桁あたりで折り返す。閉じるまでを 1 行に戻す。"""
    out: list[str] = []
    pending = ""
    for line in lines:
        if pending:
            pending += " " + line.strip()
        else:
            pending = line
        if pending.count("{") > pending.count("}") or pending.count("[") > pending.count("]"):
            continue
        out.append(pending)
        pending = ""
    if pending:
        out.append(pending)
    return out


def load_objects(path: str) -> dict[int, UObject]:
    with open(path, "r", encoding="utf-8", errors="replace") as fh:
        text = fh.read()
    objects: dict[int, UObject] = {}
    current: UObject | None = None
    block: list[str] = []

    def flush():
        if current is None:
            return
        lines = _join_wrapped([ln for ln in block if ln.strip()])
        if lines:
            current.type_name = lines[0].rstrip(":").strip()
            current.data, _ = _parse_block(lines, 1, _indent(lines[1])) if len(lines) > 1 else ({}, 0)
        objects[current.file_id] = current

    for line in text.split("\n"):
        line = line.rstrip("\r")
        m = _HEADER.match(line)
        if m:
            flush()
            current = UObject(int(m.group(1)), int(m.group(2)), bool(m.group(3)))
            block = []
        elif current is not None:
            block.append(line)
    flush()
    return objects


def load_meta(path: str) -> dict:
    with open(path, "r", encoding="utf-8", errors="replace") as fh:
        lines = _join_wrapped([ln.rstrip("\r\n") for ln in fh if ln.strip()])
    data, _ = _parse_block(lines, 0, 0)
    return data


def fnum(value, default=0.0) -> float:
    try:
        return float(value)
    except (TypeError, ValueError):
        return default


def vec(d, keys="xyz", default=0.0):
    if not isinstance(d, dict):
        return [default] * len(keys)
    return [fnum(d.get(k), default) for k in keys]
