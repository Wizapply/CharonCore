"""CAD（WPMV2001BK.igs）の全部の部品を三角形にして .npz に書く。FreeCAD 付属の Python で動かす。

  "C:/Program Files/FreeCAD 1.1/bin/python.exe" cad_tess.py WPMV2001BK.igs cad.npz

IGES にはソリッド（要素 186）のほかに、面だけに分解された部品（要素 143）が入っている。ソリッドだけを拾うと
部品が抜けるので、面は辺の一致で部品ごとにまとめ、縫い合わせて立体にする。どの面も必ずどれかの部品に入る。
部品の番号は IGES の並び（ソリッド → 面だけの部品）。レイヤ（部品の種類）は IGES のレイヤ番号のまま。
"""
import os
import re
import sys
import time

import numpy as np

sys.path.append(os.path.dirname(sys.executable))
import FreeCAD  # noqa: E402,F401
import MeshPart  # noqa: E402
import Part  # noqa: E402

TOL = 0.05              # 同じ辺とみなす距離 (mm)


def layers(path):
    """要素 186 / 143 の (種類, レイヤ番号) を並びのまま。"""
    out, first = [], None
    with open(path, encoding="utf-8", errors="replace") as fh:
        for line in fh:
            if len(line) < 73 or line[72] != "D" or not re.fullmatch(r"\s*\d+", line[73:80]):
                continue
            if first is None:
                first = line
                continue
            if int(first[:8]) in (186, 143):
                out.append((int(first[:8]), int(first[32:40] or 0)))
            first = None
    return out


def leaves(s):
    if s.ShapeType == "Compound":
        for c in s.SubShapes:
            yield from leaves(c)
    elif s.ShapeType in ("Solid", "Face"):
        yield s


def group(faces, level):
    """面 → 部品。同じレイヤで、重心と長さが同じ辺を持つ面をつなぐ。"""
    keys, owner = [], []
    for i, f in enumerate(faces):
        for e in f.Edges:
            try:
                c = e.CenterOfMass
            except Exception:                            # 長さの無い辺（球の極）
                continue
            keys.append((c.x, c.y, c.z, e.Length))
            owner.append(i)
    root = list(range(len(faces)))

    def find(a):
        while root[a] != a:
            root[a] = root[root[a]]
            a = root[a]
        return a

    keys = np.array(keys)
    order = np.argsort(keys[:, 0])
    ks = keys[order]
    end = np.searchsorted(ks[:, 0], ks[:, 0] + TOL, side="right")
    for a in range(len(ks)):
        near = np.nonzero((np.abs(ks[a + 1:end[a]] - ks[a]) < TOL).all(1))[0]
        for b in near:
            i, j = owner[order[a]], owner[order[a + 1 + b]]
            if level[i] == level[j]:
                ri, rj = find(i), find(j)
                root[max(ri, rj)] = min(ri, rj)
    parts = {}
    for i in range(len(faces)):
        parts.setdefault(find(i), []).append(i)
    return list(parts.values())


def solidify(faces):
    """面を縫い合わせる。[(形, 閉じたか)]。閉じた殻は外向きの立体にする。どの面も落とさない。"""
    c = Part.makeCompound(faces)
    c.sewShape(TOL)
    out = []
    for s in c.Shells:
        if s.isClosed():
            v = Part.makeSolid(s)
            out.append((v if v.Volume > 0 else v.reversed(), True))
        else:
            out.append((s, False))
    if len(c.Faces) != sum(len(s.Faces) for s in c.Shells):
        out = [(f, False) for f in c.Faces]              # つながらない面がある（殻に入らない）
    return out


def tessellate(pieces, size):
    """三角形（頂点, 面）。閉じていない殻は体積の符号で外向きにし、決まらない（薄い）ものは両面にする。"""
    V, F, n = [], [], 0
    for s, closed in pieces:
        # 小さなネジは粗く。平らな面の多い部品は許容差では増えない
        m = MeshPart.meshFromShape(Shape=s, LinearDeflection=0.35 if size > 60 else 0.25,
                                   AngularDeflection=0.45 if size > 60 else 0.8, Relative=False)
        v, f = m.Topology
        if not f:
            continue
        v, f = np.array([tuple(p) for p in v]), np.array(f, np.int32)
        t = (v - v.mean(0))[f]
        nrm = np.cross(t[:, 1] - t[:, 0], t[:, 2] - t[:, 0]) / 2
        vol = float(np.einsum("ij,ij->", t.mean(1), nrm)) / 3
        area = float(np.linalg.norm(nrm, axis=1).sum())
        if not closed and abs(vol) < 0.02 * area ** 1.5 / 6:
            f = np.vstack([f, f[:, ::-1]])
        elif vol < 0:
            f = f[:, ::-1]
        V.append(v)
        F.append(f + n)
        n += len(v)
    return np.vstack(V).astype(np.float32), np.vstack(F).astype(np.int32)


def main():
    src, out = sys.argv[1], sys.argv[2]
    t = time.time()
    shape = Part.Shape()
    shape.read(src)
    seq, lay = list(leaves(shape)), layers(src)
    if [(186 if s.ShapeType == "Solid" else 143) for s in seq] != [k for k, _ in lay]:
        sys.exit("IGES の要素の並びと読み込んだ形が合わない")
    print(f"read {time.time() - t:.0f} s", flush=True)
    parts = [([(s, True)], lev, len(s.Faces)) for s, (k, lev) in zip(seq, lay) if k == 186]
    faces = [s for s in seq if s.ShapeType == "Face"]
    level = [lev for k, lev in lay if k == 143]
    for ids in group(faces, level):
        pieces = solidify([faces[i] for i in ids])
        n = sum(len(s.Faces) for s, _ in pieces)
        if n != len(ids):
            print(f"注意: {len(ids)} 枚の面が縫い合わせで {n} 枚になった（レイヤ {level[ids[0]]}）")
        parts.append((pieces, level[ids[0]], len(ids)))
    print(f"parts {len(parts)}, {time.time() - t:.0f} s", flush=True)
    data, tris = {}, 0
    for i, (pieces, _, _) in enumerate(parts):
        size = Part.makeCompound([s for s, _ in pieces]).BoundBox.DiagonalLength
        data[f"v{i}"], data[f"f{i}"] = tessellate(pieces, size)
        tris += len(data[f"f{i}"])
    np.savez_compressed(out, level=[p[1] for p in parts], faces=[p[2] for p in parts], **data)
    print(f"{len(parts)} parts（すき間のある部品 {sum(not all(c for _, c in p[0]) for p in parts)}）, "
          f"面 {sum(p[2] for p in parts)}, {tris} triangles, {time.time() - t:.0f} s")


if __name__ == "__main__":
    main()
