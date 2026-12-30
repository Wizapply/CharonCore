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
from scipy.sparse import coo_matrix  # noqa: E402
from scipy.sparse.csgraph import connected_components  # noqa: E402
from scipy.spatial import cKDTree  # noqa: E402

SMALL = 1500            # 閉じていなければ両面にする三角形の数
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


def sew(faces):
    """面を縫い合わせた殻の一覧。どの面も落とさない（向きは orient が決める）。"""
    c = Part.makeCompound(faces)
    c.sewShape(TOL)
    if len(c.Faces) != sum(len(s.Faces) for s in c.Shells):
        return list(c.Faces)                             # つながらない面がある（殻に入らない）
    return list(c.Shells)


def orient(v, f):
    """面の向きを外向きにそろえる。閉じた塊が縁だけで接していることがあるので、塊（2 枚で共有する縁でつながる三角形）
    ごとに、隣どうしの向きをそろえてから体積の符号で決める。平たくて決まらないものは両面にする。"""
    n = len(v)
    pairs = cKDTree(v).query_pairs(TOL / 2, output_type="ndarray")
    lab = connected_components(coo_matrix((np.ones(len(pairs)), (pairs[:, 0], pairs[:, 1])), (n, n)))[1]
    m = len(f)
    g = lab[f]
    d = np.vstack([g[:, [0, 1]], g[:, [1, 2]], g[:, [2, 0]]])
    tri = np.tile(np.arange(m), 3)
    live = d[:, 0] != d[:, 1]                            # つぶれた縁は数えない
    d, tri = d[live], tri[live]
    sign = d[:, 0] < d[:, 1]
    ids, cnt = np.unique(np.sort(d, 1), axis=0, return_inverse=True, return_counts=True)[1:]
    ids = ids.ravel()
    order, start = np.argsort(ids, kind="stable"), np.r_[0, np.cumsum(cnt)]
    two = start[:-1][cnt == 2]
    i, j = order[two], order[two + 1]
    a, b, same = tri[i], tri[j], sign[i] == sign[j]      # 同じ向きに通る = どちらかが裏
    # 先に、向きの合っている三角形をまとめる（元の向きを信じる）。食い違う縁は、まとまりどうしの間だけで使う
    nb, block = connected_components(coo_matrix((np.ones((~same).sum()), (a[~same], b[~same])), (m, m)))
    link = {}
    for x, y in zip(block[a[same]], block[b[same]]):
        if x != y:
            link.setdefault(x, []).append(y)
            link.setdefault(y, []).append(x)
    flip, piece, k = np.zeros(nb, bool), np.full(nb, -1), 0
    for s in np.argsort(-np.bincount(block)):            # 大きいまとまりから
        if piece[s] >= 0:
            continue
        piece[s], stack = k, [s]
        while stack:
            x = stack.pop()
            for y in link.get(x, ()):
                if piece[y] < 0:
                    piece[y], flip[y] = k, not flip[x]
                    stack.append(y)
        k += 1
    flip, piece = flip[block], piece[block]
    e = d[cnt[ids] == 1]                                 # 開いた縁の長さ（すき間の丸めの分は数えない）
    pos = np.zeros((lab.max() + 1, 3))
    pos[lab] = v
    is_open = np.linalg.norm(pos[e[:, 0]] - pos[e[:, 1]], axis=1).sum() > 3.0
    f = np.where(flip[:, None], f[:, ::-1], f)
    t = v[f]
    nrm = np.cross(t[:, 1] - t[:, 0], t[:, 2] - t[:, 0]) / 2
    area = np.linalg.norm(nrm, axis=1)
    A = np.bincount(piece, area, k)
    mid = np.stack([np.bincount(piece, area * t.mean(1)[:, c], k) for c in range(3)], 1) / np.maximum(A, 1e-12)[:, None]
    vol = np.bincount(piece, np.einsum("ij,ij->i", t.mean(1) - mid[piece], nrm), k) / 3
    f = np.where((vol < 0)[piece][:, None], f[:, ::-1], f)
    edge = np.zeros(m, bool)                             # 塊の端（2 枚で共有していない縁）を持つ三角形
    edge[tri[cnt[ids] != 2]] = True
    # 端があり、平たくて表裏の決まらない塊（重なった座金の間の輪など。閉じた薄い板は体積の符号で決まる）。
    # 10.6 = 6 * sqrt(pi)（球なら 1 になる比）
    both = ((np.bincount(piece, edge, k) > 0) & (np.abs(vol) < 0.03 * A ** 1.5 / 10.6))[piece]
    if is_open and m < SMALL:                                # 小さくて開いた部品（ナットの側面など）は迷わず両面
        both[:] = True
    return np.vstack([f, f[both][:, ::-1]]).astype(np.int32), int(both.sum())


def tessellate(pieces, size):
    """部品の三角形（頂点, 面）。"""
    V, F, n, both = [], [], 0, 0
    for s in pieces:
        # 小さなネジは粗く。平らな面の多い部品は許容差では増えない
        m = MeshPart.meshFromShape(Shape=s, LinearDeflection=0.35 if size > 60 else 0.25,
                                   AngularDeflection=0.45 if size > 60 else 0.8, Relative=False)
        v, f = m.Topology
        if f:
            v = np.array([tuple(p) for p in v])
            f, d = orient(v, np.array(f, np.int32))      # 殻ごと（重なった座金のように、別の殻と面が接することがある）
            V.append(v)
            F.append(f + n)
            n += len(v)
            both += d
    return np.vstack(V).astype(np.float32), np.vstack(F), both


def main():
    src, out = sys.argv[1], sys.argv[2]
    t = time.time()
    shape = Part.Shape()
    shape.read(src)
    seq, lay = list(leaves(shape)), layers(src)
    if [(186 if s.ShapeType == "Solid" else 143) for s in seq] != [k for k, _ in lay]:
        sys.exit("IGES の要素の並びと読み込んだ形が合わない")
    print(f"read {time.time() - t:.0f} s", flush=True)
    parts = [([s], lev, len(s.Faces)) for s, (k, lev) in zip(seq, lay) if k == 186]
    faces = [s for s in seq if s.ShapeType == "Face"]
    level = [lev for k, lev in lay if k == 143]
    for ids in group(faces, level):
        pieces = sew([faces[i] for i in ids])
        n = sum(len(s.Faces) for s in pieces)
        if n != len(ids):
            print(f"注意: {len(ids)} 枚の面が縫い合わせで {n} 枚になった（レイヤ {level[ids[0]]}）")
        parts.append((pieces, level[ids[0]], len(ids)))
    print(f"parts {len(parts)}, {time.time() - t:.0f} s", flush=True)
    data, tris, double = {}, 0, 0
    for i, (pieces, _, _) in enumerate(parts):
        size = Part.makeCompound(pieces).BoundBox.DiagonalLength
        data[f"v{i}"], data[f"f{i}"], both = tessellate(pieces, size)
        double += both
        tris += len(data[f"f{i}"])
    np.savez_compressed(out, level=[p[1] for p in parts], faces=[p[2] for p in parts], **data)
    print(f"{len(parts)} parts, "
          f"面 {sum(p[2] for p in parts)}, {tris} triangles（両面にした {double}）, {time.time() - t:.0f} s")


if __name__ == "__main__":
    main()
