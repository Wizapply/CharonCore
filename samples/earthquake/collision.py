"""メッシュ → 当たり判定の箱（軸に平行な箱の集まり）。

エンジンのプレハブの collide 部品は箱と球だけなので、家具や壁の形を「箱いくつか」で
近似する。作り方:
  1. 表面に点をまく（三角形ごと、間隔 = 格子の半分）
  2. 点を格子に入れて「埋まっているセル」を作る。fill = True なら外から届かない
     セル（閉じた箱の中）も埋める = たんすは 1 個の箱、開いた棚は板ごとの箱になる
  3. 埋まったセルを欲張り法で箱にまとめる（種のセルから 3 軸へ伸ばす。伸ばす順は
     体積が最大になるもの）
  4. 箱の面を、中に入っている表面の点のぎりぎりまで詰める（格子のぶんの膨らみを消す）
     薄い面（壁や床の 1 枚の面）は、法線の反対側へ厚みを付ける
  5. 箱は体積の大きい順に max_boxes 個まで。ただし**足（底に接する箱）は別枠で残す**:
     ベッドや机の脚は体積が小さいので、大きい順だけで切ると 4 本のうち 1 本しか残らず、
     残りの脚は支えが無い = 動いたとたんに枠の底まで床へ沈む（見た目の脚が床に埋まる）。
     選んだ箱の接地面の凸包から外へはみ出す足を、遠い順に足していく（_pick_feet）。

座標は呼び手のもの（家具ならその家具のローカル、部屋なら部屋のローカル）。
"""

from __future__ import annotations

import itertools

import numpy as np


def sample_surface(tri_pos: np.ndarray, tri_nrm: np.ndarray | None, spacing: float):
    """三角形（(T,3,3)）の表面に点をまく。戻り値: (点 (N,3), 面の法線 (N,3))。"""
    a, b, c = tri_pos[:, 0], tri_pos[:, 1], tri_pos[:, 2]
    face = np.cross(b - a, c - a)
    area2 = np.linalg.norm(face, axis=1)
    normal = face / np.where(area2 < 1e-12, 1.0, area2)[:, None]
    longest = np.maximum.reduce([np.linalg.norm(b - a, axis=1), np.linalg.norm(c - b, axis=1),
                                 np.linalg.norm(a - c, axis=1)])
    steps = np.clip(np.ceil(longest / spacing).astype(int), 1, 400)
    points, normals = [], []
    for n in np.unique(steps):
        sel = np.nonzero(steps == n)[0]
        # 重心座標の格子（辺の上も含む）。
        ij = np.array([(i, j) for i in range(n + 1) for j in range(n + 1 - i)], dtype=np.float64) / n
        u, v = ij[:, 0], ij[:, 1]
        w = 1.0 - u - v
        p = (a[sel][:, None, :] * w[None, :, None] + b[sel][:, None, :] * u[None, :, None]
             + c[sel][:, None, :] * v[None, :, None])
        points.append(p.reshape(-1, 3))
        normals.append(np.repeat(normal[sel], len(ij), axis=0))
    return np.concatenate(points), np.concatenate(normals)


def _fill_inside(occ: np.ndarray) -> np.ndarray:
    """外から（6 近傍で）届かないセルを埋める。"""
    padded = np.zeros(tuple(s + 2 for s in occ.shape), dtype=bool)
    padded[1:-1, 1:-1, 1:-1] = occ
    outside = np.zeros_like(padded)
    outside[0, :, :] = outside[-1, :, :] = True
    outside[:, 0, :] = outside[:, -1, :] = True
    outside[:, :, 0] = outside[:, :, -1] = True
    free = ~padded
    while True:
        grown = outside.copy()
        grown[1:, :, :] |= outside[:-1, :, :]
        grown[:-1, :, :] |= outside[1:, :, :]
        grown[:, 1:, :] |= outside[:, :-1, :]
        grown[:, :-1, :] |= outside[:, 1:, :]
        grown[:, :, 1:] |= outside[:, :, :-1]
        grown[:, :, :-1] |= outside[:, :, 1:]
        grown &= free
        if (grown == outside).all():
            break
        outside = grown
    return ~outside[1:-1, 1:-1, 1:-1]


def _grow(occ: np.ndarray, seed, order):
    lo = list(seed)
    hi = [seed[0] + 1, seed[1] + 1, seed[2] + 1]
    for axis in order:
        # 正の向きへ
        while hi[axis] < occ.shape[axis]:
            sl = [slice(lo[0], hi[0]), slice(lo[1], hi[1]), slice(lo[2], hi[2])]
            sl[axis] = slice(hi[axis], hi[axis] + 1)
            if not occ[tuple(sl)].all():
                break
            hi[axis] += 1
        while lo[axis] > 0:
            sl = [slice(lo[0], hi[0]), slice(lo[1], hi[1]), slice(lo[2], hi[2])]
            sl[axis] = slice(lo[axis] - 1, lo[axis])
            if not occ[tuple(sl)].all():
                break
            lo[axis] -= 1
    return lo, hi


def _greedy_boxes(occ: np.ndarray):
    occ = occ.copy()
    boxes = []
    orders = list(itertools.permutations(range(3)))
    flat = occ.reshape(-1)
    cursor = 0
    while True:
        rest = np.flatnonzero(flat[cursor:])
        if len(rest) == 0:
            break
        cursor += int(rest[0])
        seed = np.unravel_index(cursor, occ.shape)
        best, best_vol = None, -1
        for order in orders:
            lo, hi = _grow(occ, seed, order)
            vol = (hi[0] - lo[0]) * (hi[1] - lo[1]) * (hi[2] - lo[2])
            if vol > best_vol:
                best, best_vol = (lo, hi), vol
        lo, hi = best
        occ[lo[0]:hi[0], lo[1]:hi[1], lo[2]:hi[2]] = False
        boxes.append((lo, hi))
    return boxes


def _hull(points: np.ndarray) -> np.ndarray:
    """2D の点の凸包（反時計回り）。"""
    pts = sorted(set((float(x), float(y)) for x, y in points))
    if len(pts) <= 2:
        return np.array(pts, dtype=np.float64).reshape(-1, 2)

    def cross(o, a, b):
        return (a[0] - o[0]) * (b[1] - o[1]) - (a[1] - o[1]) * (b[0] - o[0])

    lower, upper = [], []
    for q in pts:
        while len(lower) >= 2 and cross(lower[-2], lower[-1], q) <= 0:
            lower.pop()
        lower.append(q)
    for q in reversed(pts):
        while len(upper) >= 2 and cross(upper[-2], upper[-1], q) <= 0:
            upper.pop()
        upper.append(q)
    return np.array(lower[:-1] + upper[:-1], dtype=np.float64)


def _outside(hull: np.ndarray, q) -> float:
    """点 q が凸包の外へ出ている距離（中なら 0）。"""
    q = np.asarray(q, dtype=np.float64)
    if len(hull) == 0:
        return np.inf
    if len(hull) == 1:
        return float(np.linalg.norm(q - hull[0]))
    inside = len(hull) >= 3
    best = np.inf
    for i in range(len(hull)):
        a, b = hull[i], hull[(i + 1) % len(hull)]
        ab = b - a
        t = float(np.clip((q - a) @ ab / max(float(ab @ ab), 1e-18), 0.0, 1.0))
        best = min(best, float(np.linalg.norm(q - (a + t * ab))))
        if inside and ab[0] * (q[1] - a[1]) - ab[1] * (q[0] - a[0]) < 0:
            inside = False
    return 0.0 if inside else best


def _pick_feet(raw, chosen, dims, down, tolerance: float, limit: int, min_cells: int):
    """足（底の層に接する箱）のうち、選んだ箱の接地面の凸包から tolerance（セル）より外へ
    出るものを、遠い順に limit 個まで選ぶ。戻り値: raw の番号のリスト。"""
    axis, sign = down
    lateral = [k for k in range(3) if k != axis]

    def grounded(i):
        blo, bhi = raw[i]
        return blo[axis] == 0 if sign > 0 else bhi[axis] == dims[axis]

    def corners(i):
        blo, bhi = raw[i]
        u0, u1 = blo[lateral[0]], bhi[lateral[0]]
        v0, v1 = blo[lateral[1]], bhi[lateral[1]]
        return [(u0, v0), (u1, v0), (u1, v1), (u0, v1)]

    def cells(i):
        blo, bhi = raw[i]
        return (bhi[0] - blo[0]) * (bhi[1] - blo[1]) * (bhi[2] - blo[2])

    support = [c for i in chosen if grounded(i) for c in corners(i)]
    rest = [i for i in range(len(raw)) if i not in chosen and grounded(i) and cells(i) >= min_cells]
    picked = []
    while rest and len(picked) < limit:
        hull = _hull(np.array(support, dtype=np.float64).reshape(-1, 2))
        reach = [max(_outside(hull, c) for c in corners(i)) for i in rest]
        k = int(np.argmax(reach))
        if reach[k] <= tolerance:
            break
        i = rest.pop(k)
        picked.append(i)
        support.extend(corners(i))
    return picked


def boxes_from_points(points, normals, pitch: float, fill: bool, max_boxes: int,
                      min_thickness: float = 0.0, min_cells: int = 1, down=None,
                      max_feet: int = 6):
    """戻り値: [(中心 (3,), 大きさ (3,))]（体積の大きい順、max_boxes 個まで）と、
    埋まったセルのうち箱で覆えた割合。

    down = (軸, 符号): 物の「上」の向き（符号 > 0 ならその軸の + が上 = 底は小さい側）。
    渡すと、底に接する箱（足）のうち支えを広げるものを max_boxes とは別に max_feet 個まで
    残す。箱の並びは「体積の大きい順の本体、その後に足」。"""
    lo = points.min(axis=0) - 1e-6
    hi = points.max(axis=0) + 1e-6
    dims = np.maximum(1, np.ceil((hi - lo) / pitch).astype(int))
    cell = np.clip(((points - lo) / pitch).astype(int), 0, dims - 1)
    occ = np.zeros(tuple(dims), dtype=bool)
    occ[cell[:, 0], cell[:, 1], cell[:, 2]] = True
    solid = _fill_inside(occ) if fill else occ
    total = int(solid.sum())
    raw = _greedy_boxes(solid)
    raw.sort(key=lambda b: -((b[1][0] - b[0][0]) * (b[1][1] - b[0][1]) * (b[1][2] - b[0][2])))

    chosen = []
    for i, (blo, bhi) in enumerate(raw):
        cells = (bhi[0] - blo[0]) * (bhi[1] - blo[1]) * (bhi[2] - blo[2])
        if len(chosen) < max_boxes and cells >= min_cells:
            chosen.append(i)
    if down is not None and max_feet > 0:
        chosen += _pick_feet(raw, chosen, dims, down, 1.5, max_feet, min(min_cells, 2))

    out = []
    covered = 0
    for i in chosen:
        blo, bhi = raw[i]
        cells = (bhi[0] - blo[0]) * (bhi[1] - blo[1]) * (bhi[2] - blo[2])
        covered += cells
        blo = np.asarray(blo)
        bhi = np.asarray(bhi)
        box_lo = lo + blo * pitch
        box_hi = lo + bhi * pitch
        inside = np.all((cell >= blo) & (cell < bhi), axis=1)
        if inside.any():
            p = points[inside]
            n = normals[inside]
            # 箱の面を、その面と同じ向きの表面（法線が軸に沿う点）まで詰める。向きを
            # 見ないと、棚板を突き抜けている仕切り板の点に引っぱられて格子の境目の
            # まま残り、板が最大 1 格子ぶん厚くなる（棚の中の物にめり込む）。
            # 近くにそういう表面が無い面は、他の箱と切り分けただけの面なので動かさない。
            for axis in range(3):
                facing = np.abs(n[:, axis]) > 0.7
                if not facing.any():
                    continue
                q = p[facing, axis]
                near_lo = q[q - box_lo[axis] < 1.01 * pitch]
                near_hi = q[box_hi[axis] - q < 1.01 * pitch]
                if len(near_lo):
                    box_lo[axis] = near_lo.min()
                if len(near_hi):
                    box_hi[axis] = max(near_hi.max(), box_lo[axis])
            if min_thickness > 0.0:
                mean = n.mean(axis=0)
                for axis in range(3):
                    thick = box_hi[axis] - box_lo[axis]
                    if thick < min_thickness:
                        grow = min_thickness - thick
                        if mean[axis] > 0.3:        # 面が + を向く → 裏（−）へ厚みを足す
                            box_lo[axis] -= grow
                        elif mean[axis] < -0.3:
                            box_hi[axis] += grow
                        else:
                            box_lo[axis] -= 0.5 * grow
                            box_hi[axis] += 0.5 * grow
        size = np.maximum(box_hi - box_lo, 1e-3)
        out.append((0.5 * (box_lo + box_hi), size))
    return out, (covered / total if total else 1.0)


def bounding_box(points):
    lo, hi = points.min(axis=0), points.max(axis=0)
    return 0.5 * (lo + hi), np.maximum(hi - lo, 1e-3)


def slab_boxes(points, max_boxes: int, axis: int = 1, layer: float = 0.02):
    """軸（既定は上下）に沿って輪切りにし、形の近い隣どうしをまとめた外接箱の積み重ね。
    丸い物・傾いた物（スタンドの台 + 支柱 + 笠）に向く。戻り値: [(中心, 大きさ)]。"""
    lo, hi = points.min(axis=0), points.max(axis=0)
    count = max(1, int(np.ceil((hi[axis] - lo[axis]) / layer)))
    index = np.clip(((points[:, axis] - lo[axis]) / layer).astype(int), 0, count - 1)
    segments = []
    for i in range(count):
        p = points[index == i]
        if len(p) == 0:
            continue
        a, b = p.min(axis=0), p.max(axis=0)
        a[axis] = lo[axis] + i * layer
        b[axis] = min(hi[axis], lo[axis] + (i + 1) * layer)
        segments.append([a, b])
    # 層の間のすき間（点の無い層）は下の箱を伸ばして埋める。
    for i in range(len(segments) - 1):
        segments[i][1][axis] = segments[i + 1][0][axis]

    def volume(a, b):
        return float(np.prod(np.maximum(b - a, 1e-4)))

    while len(segments) > 1:
        best, best_cost = None, None
        for i in range(len(segments) - 1):
            a = np.minimum(segments[i][0], segments[i + 1][0])
            b = np.maximum(segments[i][1], segments[i + 1][1])
            cost = volume(a, b) - volume(*segments[i]) - volume(*segments[i + 1])
            if best_cost is None or cost < best_cost:
                best, best_cost = i, cost
        total = sum(volume(*s) for s in segments)
        if len(segments) <= max_boxes and best_cost > 0.02 * total:
            break
        i = best
        segments[i] = [np.minimum(segments[i][0], segments[i + 1][0]),
                       np.maximum(segments[i][1], segments[i + 1][1])]
        del segments[i + 1]
    return [(0.5 * (a + b), np.maximum(b - a, 1e-3)) for a, b in segments]


def obb_penetration(c1, h1, r1, c2, h2, r2) -> float:
    """向き付きの箱どうしのめり込みの深さ（分離軸の重なりの最小値。離れていれば負）。
    c = 中心、h = 半分の大きさ、r = 3×3 の回転（列 = 箱の軸）。"""
    axes = [r1[:, i] for i in range(3)] + [r2[:, i] for i in range(3)]
    for i in range(3):
        for j in range(3):
            a = np.cross(r1[:, i], r2[:, j])
            length = np.linalg.norm(a)
            if length > 1e-6:
                axes.append(a / length)
    d = c2 - c1
    best = np.inf
    for a in axes:
        ra = float(np.sum(h1 * np.abs(a @ r1)))
        rb = float(np.sum(h2 * np.abs(a @ r2)))
        overlap = ra + rb - abs(float(d @ a))
        if overlap < best:
            best = overlap
            if best <= 0.0:
                return best
    return best


def shell_slabs(tri_pos: np.ndarray, pitch: float, thickness: float, min_cells: int = 2):
    """部屋の殻（床・壁・天井。軸に平行な面でできている）→ 面ごとの板。

    面を向き（±X / ±Y / ±Z）で分け、向きごとに格子から箱を作って、箱の表は面の位置
    ぴったり、裏へ thickness だけ厚みを付ける（裏に反対向きの面 = 壁の向こう側の面が
    あれば、そこまで）。向きを分けないと、床と壁の角の格子が両方へ膨らんで、壁ぎわの
    家具にめり込む。
    戻り値: ([(中心, 大きさ)], 軸に平行でない三角形の数)。"""
    a, b, c = tri_pos[:, 0], tri_pos[:, 1], tri_pos[:, 2]
    face = np.cross(b - a, c - a)
    area2 = np.linalg.norm(face, axis=1)
    keep = area2 > 1e-10
    tri_pos, face, area2 = tri_pos[keep], face[keep], area2[keep]
    normal = face / area2[:, None]
    classes = {}
    used = np.zeros(len(tri_pos), dtype=bool)
    for axis in range(3):
        for sign in (1.0, -1.0):
            sel = normal[:, axis] * sign > 0.95
            used |= sel
            if sel.any():
                pts, _ = sample_surface(tri_pos[sel], None, pitch * 0.5)
                classes[(axis, sign)] = pts
    out = []
    for (axis, sign), pts in classes.items():
        lo = pts.min(axis=0) - 1e-6
        hi = pts.max(axis=0) + 1e-6
        dims = np.maximum(1, np.ceil((hi - lo) / pitch).astype(int))
        cell = np.clip(((pts - lo) / pitch).astype(int), 0, dims - 1)
        occ = np.zeros(tuple(dims), dtype=bool)
        occ[cell[:, 0], cell[:, 1], cell[:, 2]] = True
        back = classes.get((axis, -sign))
        lateral = [k for k in range(3) if k != axis]
        for blo, bhi in _greedy_boxes(occ):
            blo, bhi = np.asarray(blo), np.asarray(bhi)
            if int(np.prod(bhi - blo)) < min_cells:
                continue
            inside = np.all((cell >= blo) & (cell < bhi), axis=1)
            p = pts[inside]
            box_lo, box_hi = p.min(axis=0), p.max(axis=0)
            surface = box_hi[axis] if sign > 0 else box_lo[axis]
            depth = thickness
            if back is not None:
                # 裏にある反対向きの面（同じ範囲の中）までで止める。
                m = np.ones(len(back), dtype=bool)
                for k in lateral:
                    m &= (back[:, k] >= box_lo[k]) & (back[:, k] <= box_hi[k])
                behind = (surface - back[m, axis]) * sign
                behind = behind[(behind > 0.02) & (behind < thickness)]
                if len(behind):
                    depth = float(behind.min())
            if sign > 0:
                box_lo[axis], box_hi[axis] = surface - depth, surface
            else:
                box_lo[axis], box_hi[axis] = surface, surface + depth
            out.append((0.5 * (box_lo + box_hi), np.maximum(box_hi - box_lo, 1e-3)))
    return out, int((~used).sum())
