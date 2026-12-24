#!/usr/bin/env python3
"""ヘキサポッドの部品メッシュ（assets/models/hexapod/*.glb）を作る。

  pip install manifold3d trimesh numpy scipy networkx
  python meshes.py            # 書き出し
  python meshes.py --check    # ホーム / 中立 / 最大伸びと 1 軸ずつの限界で部品どうしの食い込みを調べる

寸法は hexgeom.py が唯一の定義。.glb はそのボディの座標系（gen.py が置く原点と向き）で作る:
  base      … 原点 = 設計の原点（ワールドの向き）
  platform  … 原点 = 輪の厚みの真ん中（重心）。P 点の面から hexgeom.PLATFORM_COG 上
  table     … 原点 = 盤の中心（厚みの真ん中）。橙の矢印 = 角度 0 で前
  cyl_a / cyl_b … シリンダ本体（奇数の脚 / 偶数の脚 = モーターの出る側が鏡映し）
  rod       … ロッド。どちらも脚の座標系（hexgeom.leg_frame: X = 軸の上向き）で原点 = 重心
"""
import argparse
import math
import os
import sys

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, "..", "v6_engine"))

import hexgeom as g  # noqa: E402
import meshlib as ml  # noqa: E402

OUT = os.path.join(HERE, "..", "..", "assets", "models", "hexapod")

ml.MATS.update({
    "hx_base":  ((0.035, 0.038, 0.045), 0.0, 0.45),  # ベース（黒に近い灰）
    "hx_ring":  ((0.60, 0.62, 0.65), 0.9, 0.38),     # プラットフォームの輪（アルミ）
    "hx_ear":   ((0.80, 0.30, 0.03), 0.0, 0.40),     # ブラケット（橙）
    "hx_body":  ((0.55, 0.57, 0.60), 0.6, 0.45),     # シリンダのハウジング
    "hx_motor": ((0.02, 0.022, 0.025), 0.2, 0.45),   # モーター（黒）
    "hx_table": ((0.10, 0.16, 0.26), 0.3, 0.42),     # 回転盤（紺）
    "hx_mark":  ((0.95, 0.45, 0.02), 0.0, 0.45),     # 回転盤の向きの印
    "hx_rod":   ((0.85, 0.86, 0.88), 1.0, 0.10),     # ロッド（クロム）
    "hx_eye":   ((0.45, 0.46, 0.48), 1.0, 0.32),     # ロッドエンド
    "hx_pin":   ((0.85, 0.62, 0.20), 1.0, 0.28),     # ピン（真鍮色）
})

IN = g.INCH
M = ml.Manifold


def to_frame(m, R, o):
    T = np.zeros((3, 4))
    T[:, :3] = R
    T[:, 3] = o
    return m.transform(T)


def ears(at, h, e, up, gap, thick, root, mirror):
    """クレビス（耳 2 枚）。at = ピンの中心、h = 耳の面内の水平方向、e = ピンの軸。
    up = +1: 下の板から立つ（ベース）、-1: 上の輪から下がる。root = ピンから付け根まで。"""
    r = 0.030
    half = 0.055 if up > 0 else 0.066
    prof = [(-half, -root), (half, -root)]
    prof += [(r * math.cos(a), r * math.sin(a)) for a in np.linspace(0.15, math.pi - 0.15, 20)]
    out = []
    ydir = np.array([0, float(up), 0])
    for s in (-1, 1):
        ear = ml.extrude_z(ml.poly(prof), -thick / 2, thick / 2)
        R = np.column_stack([h, ydir, np.cross(h, ydir)])
        out.append(to_frame(ear, R, at + e * (s * gap / 2)))
    return out


def pin(at, e, length, r=0.0127):
    return ml.cyl_between(at - e * length / 2, at + e * length / 2, r)


def leg_axes(i):
    F = g.leg_frame(i)
    h = g.unit(F[:, 0] * [1, 0, 1])
    return h, F[:, 2]


EAR_GAP, EAR_T = 0.144, 0.034


def build_base():
    parts = []
    o = g.UP * g.ORIGIN_Y
    b = g.B - o
    bottom = -g.ORIGIN_Y
    corners = []
    for pair in ((0, 1), (2, 3), (4, 5)):
        pts = []
        for i in pair:
            h, e = leg_axes(i)
            root = g.BASE_BOTTOM_TO_B - g.PLATE_T
            for m in ears(b[i], h, e, 1, EAR_GAP, EAR_T, root, False):
                parts.append((m, "hx_ear"))
            parts.append((pin(b[i], e, EAR_GAP + EAR_T + 0.012), "hx_pin"))
            for sh in (-1, 1):
                for se in (-1, 1):
                    p = b[i] + h * sh * 0.080 + e * se * (EAR_GAP / 2 + EAR_T / 2 + 0.022)
                    pts.append((p[0], p[2]))
        hull = ml.CrossSection.hull_points(pts) if hasattr(ml.CrossSection, "hull_points") else None
        plate = hull.extrude(g.PLATE_T)
        # 押し出しは +Z。Z → 下向き（-Y）にして (x, z) の並びを保つ
        T = np.array([[1, 0, 0, 0], [0, 0, -1, bottom + g.PLATE_T], [0, 1, 0, 0]], float)
        parts.append((plate.transform(T), "hx_base"))
        corners.append(np.mean([b[i] for i in pair], axis=0))
    for k in range(3):
        a, c = corners[k].copy(), corners[(k + 1) % 3].copy()
        a[1] = c[1] = bottom + 0.0135
        d = g.unit(c - a)
        L = np.linalg.norm(c - a) - 0.16
        beam = ml.box(L, 0.025, 0.095)
        parts.append((to_frame(beam, np.column_stack([d, g.UP, np.cross(d, g.UP)]), (a + c) / 2),
                      "hx_base"))
    return parts


PLATFORM_COG = g.P_TO_TOP - g.RING_T / 2


def build_platform():
    parts = []
    ring = ml.cyl(g.RING_RO, g.RING_T, 128, True) - ml.cyl(g.RING_RI, g.RING_T * 2, 128, True)
    ring = ring.rotate([90, 0, 0])
    for i in range(6):   # 輪の上から見えるブラケットのボルト穴
        h, e = leg_axes(i)
        for sh in (-1, 1):
            for se in (-1, 1):
                q = g.P0[i] + h * sh * 0.045 + e * se * EAR_GAP / 2
                q = q + g.UP * (g.RING_T / 2)
                ring = ring - ml.cyl_between(q - g.UP * 0.012, q + g.UP * 0.01, 0.011, 16)
    parts.append((ring, "hx_ring"))
    # 旋回ベアリングの固定側（外輪）
    y = g.RING_T / 2
    outer = tube_y(0.650, 0.585, y, y + g.BEARING_H - 0.004)
    parts.append((outer, "hx_eye"))
    for i in range(6):
        h, e = leg_axes(i)
        at = g.P0[i] - g.UP * PLATFORM_COG
        for m in ears(at, h, e, -1, EAR_GAP, EAR_T, g.P_TO_TOP - g.RING_T, True):
            parts.append((m, "hx_ear"))
        parts.append((pin(at, e, EAR_GAP + EAR_T + 0.012), "hx_pin"))
    return parts


def tube_y(ro, ri, y0, y1):
    """Y 軸の輪（y0..y1）。"""
    m = ml.cyl(ro, y1 - y0, 128) - ml.cyl(ri, 1.0, 128, True)
    return m.rotate([-90, 0, 0]).translate([0, y0, 0])


def build_table():
    t = g.TABLE_T / 2
    plate = tube_y(g.TABLE_R, g.TABLE_HOLE, -t, t)
    for k in range(24):                       # 取り付け穴（2 列）
        a = 2 * math.pi * k / 24
        r = 0.62 if k % 2 else 0.40
        plate = plate - ml.cyl(0.0075, 0.02, 16, True).rotate([-90, 0, 0]).translate(
            [r * math.sin(a), t, r * math.cos(a)])
    parts = [(plate, "hx_table"),
             (tube_y(0.578, 0.520, -t - g.BEARING_H + 0.004, -t), "hx_eye")]   # ベアリングの内輪
    # 向きの印: 前（角度 0）を指す矢印と、縁の 90 度ごとの目盛
    f = g.FRONT
    shaft = [(-0.022, 0.16 * f), (0.022, 0.16 * f), (0.022, 0.47 * f), (-0.022, 0.47 * f)]
    head = [(0.065, 0.46 * f), (0.0, 0.58 * f), (-0.065, 0.46 * f)]
    # 押し出しは Z。(x, y) → (x, z)、Z → 下向き（-Y）にして貼る
    T = np.array([[1, 0, 0, 0], [0, 0, -1, t + 0.002], [0, 1, 0, 0]], float)
    for pts in (shaft, head):
        parts.append((ml.CrossSection.hull_points(pts).extrude(0.003).transform(T), "hx_mark"))
    for k in range(4):
        a = math.pi / 2 * k
        parts.append((ml.box(0.012, 0.003, 0.05).translate([0, t + 0.0005, g.TABLE_R - 0.035])
                      .rotate([0, math.degrees(a), 0]), "hx_mark"))
    return parts


def build_cylinder(sign):
    """脚の座標系（X = 軸の上向き、原点 = 下のピン）で作り、重心を原点へずらす。"""
    X, Y, Z = np.eye(3)
    parts = []
    eye = ml.cyl_between(-Z * 0.030, Z * 0.030, 1.56 * IN)
    neck = ml.box(0.045, 0.060, 0.055).translate([0.040, 0, 0])
    parts.append((eye + neck, "hx_eye"))
    # モーターの向き（Y から Z へ roll）のまわりの箱
    roll = sign * math.radians(g.MOTOR_ROLL)
    md = Y * math.cos(roll) + Z * math.sin(roll)
    R = np.column_stack([X, md, np.cross(X, md)])

    def blk(x0, x1, y0, y1, w, mat, r=0.012):
        cs = ml.CrossSection.square([y1 - y0 - 2 * r, w - 2 * r]).translate(
            [y0 + r, -w / 2 + r]).offset(r, ml_join(), 2.0, 24)
        m = cs.extrude(x1 - x0)
        # 押し出し Z → X、(x, y) → (md, 横)
        T = np.column_stack([R[:, 1], R[:, 2], R[:, 0], R @ np.array([x0, 0, 0])])
        parts.append((m.transform(T), mat))

    blk(0.0495, 0.101, -0.066, 0.233, 0.130, "hx_body")          # 後ろの歯付きベルトの覆い
    blk(0.101, 0.240, -0.094, 0.095, 0.150, "hx_body")           # ギヤハウジング
    blk(0.240, 0.358, -0.090, 0.090, 0.150, "hx_body", 0.045)
    blk(0.101, 0.377, 0.177 - 0.071, 0.177 + 0.071, 0.142, "hx_motor", 0.020)   # モーター
    for k in range(7):                                            # モーターの冷却フィン
        x = 0.150 + 0.030 * k
        blk(x, x + 0.006, 0.177 - 0.0735, 0.177 + 0.0735, 0.147, "hx_motor", 0.020)
    cone = ml.cyl(0.075, 0.024, 48, False, 0.044).transform(
        np.column_stack([Y, Z, X, X * 0.358]))
    parts.append((cone, "hx_body"))
    parts.append((ml.cyl_between(X * 0.380, X * 0.392, 0.044), "hx_eye"))      # シール
    return [(m.translate(list(-cyl_cog(sign))), mat) for m, mat in parts]


def ml_join():
    from manifold3d import JoinType
    return JoinType.Round


def cyl_cog(sign):
    """シリンダ本体の重心（脚の座標系、下のピンから）。"""
    roll = sign * math.radians(g.MOTOR_ROLL)
    m = g.M_CYL_HOUSING + g.M_CYL_MOTOR
    s = (g.M_CYL_HOUSING * g.S_HOUSING + g.M_CYL_MOTOR * g.S_MOTOR) / m
    off = g.M_CYL_MOTOR * g.MOTOR_OFF / m
    return np.array([s, off * math.cos(roll), off * math.sin(roll)])


def build_rod():
    """脚の座標系（原点 = 上のピン、-X が下）で作り、重心を原点へずらす。"""
    X, Y, Z = np.eye(3)
    parts = []
    eye = ml.cyl_between(-Z * 0.030, Z * 0.030, 1.20 * IN)
    neck = ml.box(0.05, 0.055, 0.056).translate([-0.040, 0, 0])
    parts.append((eye + neck, "hx_eye"))
    parts.append((ml.cyl_between(-X * 0.036, -X * 0.076, 0.054), "hx_eye"))
    for k in range(8):
        a = 2 * math.pi * (k + 0.5) / 8
        c = Y * 0.045 * math.cos(a) + Z * 0.045 * math.sin(a)
        parts.append((ml.cyl_between(c - X * 0.076, c - X * 0.084, 0.0055, 12), "hx_motor"))
    parts.append((ml.cyl_between(-X * 0.076, -X * 0.400, 0.038), "hx_rod"))
    return [(m.translate([g.ROD_COG, 0, 0]), mat) for m, mat in parts]


BUILD = dict(base=build_base, platform=build_platform, table=build_table,
             cyl_a=lambda: build_cylinder(1), cyl_b=lambda: build_cylinder(-1), rod=build_rod)


def solid(parts, skip=("hx_pin", "hx_eye")):
    return ml.union([m for m, mat in parts if isinstance(m, M) and mat not in skip])


def check():
    """部品どうしの食い込みの体積 (cm^3)。ピンとロッドエンドは耳の間に入る部品なので除く。"""
    base, plat = solid(build_base()), solid(build_platform())
    cyl = {1: solid(build_cylinder(1)), -1: solid(build_cylinder(-1))}
    rod = solid(build_rod())
    poses = [("home", g.UP * g.Y_HOME, np.eye(3)), ("mid", *g.pose()),
             ("top", g.UP * g.height_for(g.L_SAFE), np.eye(3))]
    for a in g.AXES:
        for s in (-1, 1):
            poses.append((f"{a}{'+' if s > 0 else '-'}", *g.pose(**{a: s * g.axis_limit(a, s)})))
    worst = 0.0
    for name, c, R in poses:
        items = [("base", base.translate(list(g.UP * g.ORIGIN_Y))),
                 ("platform", to_frame(plat, R, c + R @ (g.UP * PLATFORM_COG)))]
        for i in range(6):
            tip = c + R @ g.P0[i]
            u = g.unit(tip - g.B[i])
            e = g.unit(np.cross(u, g.UP))
            F = np.column_stack([u, np.cross(e, u), e])
            s = 1 if i % 2 == 0 else -1
            items.append((f"cyl{i + 1}", to_frame(cyl[s], F, g.B[i] + F @ cyl_cog(s))))
            items.append((f"rod{i + 1}", to_frame(rod, F, tip - u * g.ROD_COG)))
        hits = []
        for x in range(len(items)):
            for y in range(x + 1, len(items)):
                nx, ny = items[x][0], items[y][0]
                if nx[:3] == "cyl" and ny == "rod" + nx[3:]:
                    continue                    # ロッドは自分の筒の中
                v = (items[x][1] ^ items[y][1]).volume() * 1e6
                if v > 0.01:
                    hits.append(f"{nx}-{ny} {v:.1f}")
                    worst = max(worst, v)
        print(f"  {name:7s}", ", ".join(hits) if hits else "なし")
    return worst


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--check", action="store_true")
    ap.add_argument("--roll", type=float, help="モーターの向きを変えて試す（--check と一緒に）")
    args = ap.parse_args()
    if args.roll is not None:
        g.MOTOR_ROLL = args.roll
    if args.check:
        print(f"食い込み (cm^3)、モーターの向き {g.MOTOR_ROLL:.0f} deg:")
        check()
        return
    os.makedirs(OUT, exist_ok=True)
    for name, fn in BUILD.items():
        m = ml.Model()
        for s, mat in fn():
            m.add(s, mat)
        size, tris = m.export(os.path.join(OUT, name + ".glb"))
        print(f"{name:9s} {size / 1024:7.0f} KB  {tris} triangles")


if __name__ == "__main__":
    main()
