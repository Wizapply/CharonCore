#!/usr/bin/env python3
"""RZ34 相当の車のシーンの部品メッシュ（assets/models/rz34/*.glb）を作る。

  pip install manifold3d trimesh numpy scipy networkx
  python3 meshes.py

寸法は gen.py が唯一の定義。部品は設計姿勢のワールド座標で組み、最後にそのボディの
座標系（gen の Corner.frames() と車体・ラック・プロペラシャフトの中心）へ直して書き出す。
サスペンションの部品は samples/double_wishbone/meshes.py と同じ作り（4 輪ぶん、左は鏡写しの
ハードポイントから組む）。車体は「中身が見える車」: フレーム・床・バルクヘッド・トンネル・
シート・ダッシュボードとハンドル・燃料タンク・デフケースと、ボディの外形を太い線でなぞった
骨組み（ルーフ・ウエスト・フェンダーのアーチ・窓枠。特定の製品の形は写さず、寸法だけ合わせた
2 ドアクーペの線）。
"""
import math
import os
import sys

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, "..", "v6_engine"))

import gen  # noqa: E402
import meshlib as ml  # noqa: E402

OUT = os.path.join(HERE, "..", "..", "assets", "models", "rz34")

ml.MATS.update({
    "frame":   ((0.10, 0.11, 0.12), 0.6, 0.45),   # フレーム・床（黒に近い鋼）
    "body":    ((0.80, 0.55, 0.02), 0.3, 0.28),   # ボディの骨組み（黄）
    "glass":   ((0.03, 0.04, 0.05), 0.0, 0.05),
    "seat":    ((0.05, 0.05, 0.055), 0.0, 0.8),
    "seat2":   ((0.45, 0.06, 0.04), 0.0, 0.7),
    "lower":   ((0.90, 0.32, 0.04), 0.0, 0.40),   # ロアアーム（橙）
    "upper":   ((0.08, 0.45, 0.14), 0.0, 0.40),   # アッパーアーム（緑）
    "knuckle": ((0.70, 0.71, 0.72), 0.9, 0.40),
    "tierod":  ((0.05, 0.22, 0.75), 0.0, 0.35),
    "coil":    ((0.75, 0.04, 0.03), 0.2, 0.35),
    "damper":  ((0.03, 0.03, 0.035), 0.3, 0.50),
    "chrome":  ((0.85, 0.86, 0.88), 1.0, 0.08),
    "ball":    ((0.85, 0.62, 0.20), 1.0, 0.30),
    "bush":    ((0.015, 0.015, 0.015), 0.0, 0.75),
    "tire":    ((0.02, 0.02, 0.022), 0.0, 0.85),
    "rim":     ((0.55, 0.56, 0.58), 1.0, 0.25),
    "disc":    ((0.40, 0.40, 0.41), 1.0, 0.35),
    "caliper": ((0.75, 0.05, 0.03), 0.0, 0.35),
    "shaft":   ((0.30, 0.31, 0.33), 1.0, 0.35),
    "cvboot":  ((0.02, 0.02, 0.02), 0.0, 0.6),
    "atcase":  ((0.55, 0.56, 0.57), 0.85, 0.5),
    "lamp":    ((0.9, 0.9, 0.85), 0.0, 0.2),
    "taillamp": ((0.6, 0.02, 0.02), 0.0, 0.3),
})

X = np.array([1.0, 0, 0])
Y = np.array([0, 1.0, 0])
Z = np.array([0, 0, 1.0])

CAR = gen.design_car()


def cyl_along(center, axis, length, r, seg=None):
    axis = gen.unit(np.asarray(axis, float))
    c = np.asarray(center, float)
    return ml.cyl_between(c - axis * length / 2, c + axis * length / 2, r, seg)


def sphere(center, r):
    return ml.Manifold.sphere(r, 32).translate(list(center))


def obox(center, xdir, ydir, size):
    return ml.tri_box(center, gen.unit(np.asarray(xdir, float)), gen.unit(np.asarray(ydir, float)), size)


def abox(lo, hi):
    lo, hi = np.asarray(lo, float), np.asarray(hi, float)
    return obox(0.5 * (lo + hi), X, Y, hi - lo)


# ---- サスペンション（1 輪、ワールドの設計姿勢）---------------------------------------
def arm(m, pivot, leg, bj, mat, r_tube, r_bush):
    for s in (-1, 1):
        p = pivot + Z * (s * leg)
        m.add(ml.cyl_between(p, bj, r_tube), mat)
        m.add(cyl_along(p, Z, 0.055, r_bush), "bush")
        m.add(cyl_along(p, Z, 0.07, r_bush * 0.45), "chrome")
    a = pivot + Z * (-leg) + 0.45 * (bj - (pivot + Z * (-leg)))
    b = pivot + Z * (leg) + 0.45 * (bj - (pivot + Z * (leg)))
    m.add(ml.cyl_between(a, b, r_tube * 0.8), mat)
    m.add(cyl_along(bj, Y, 0.045, r_tube * 2.0), mat)
    m.add(sphere(bj, r_tube * 1.7), "ball")


def build_lower_arm(c):
    m = ml.Model()
    arm(m, c.hp("LP"), gen.LEG["L"], c.hp("LBJ"), "lower", 0.017, 0.030)
    m.add(obox(c.hp("CL") - Y * 0.025, X, Y, (0.07, 0.025, 0.09)), "lower")
    return m


def link_bar(m, pi, po, mat, r_tube, r_bush):
    """マルチリンクのリンク 1 本: 車体側にブッシュ（リンクの軸に直角な筒）、ナックル側にボール。"""
    d = gen.unit(po - pi)
    side = gen.unit(np.cross(d, Y))
    m.add(ml.cyl_between(pi + d * 0.02, po - d * 0.02, r_tube), mat)
    m.add(cyl_along(pi, side, 0.055, r_bush), "bush")
    m.add(cyl_along(pi, side, 0.07, r_bush * 0.45), "chrome")
    m.add(sphere(po, r_tube * 1.7), "ball")


def build_lower_front(c):
    m = ml.Model()
    link_bar(m, c.hp("LFI"), c.hp("LFO"), "lower", 0.015, 0.028)
    return m


def build_lower_rear(c):
    """後ろのロアリンク = スプリングリンク: 太めのリンクの上にコイルの受け皿。"""
    m = ml.Model()
    link_bar(m, c.hp("LRI"), c.hp("LRO"), "lower", 0.019, 0.030)
    d = gen.unit(c.hp("LRO") - c.hp("LRI"))
    m.add(obox(c.hp("CL") - Y * 0.025, d, Y, (0.10, 0.025, 0.08)), "lower")
    return m


def build_upper_arm(c):
    m = ml.Model()
    arm(m, c.hp("UP"), gen.LEG["U"], c.hp("UBJ"), "upper", 0.014, 0.026)
    return m


def build_upright(c):
    m = ml.Model()
    lbj, ubj, to, wc = c.hp("LBJ"), c.hp("UBJ"), c.hp("TO"), c.WC
    kp = gen.unit(ubj - lbj)
    out = X * c.side
    m.add(ml.cyl_between(lbj + kp * 0.02, ubj - kp * 0.02, 0.024), "knuckle")
    t = (wc[1] - lbj[1]) / (ubj[1] - lbj[1])
    base = lbj + t * (ubj - lbj)
    m.add(ml.cyl_between(base, wc - out * 0.085, 0.055), "knuckle")
    m.add(ml.cyl_between(wc - out * 0.09, wc + out * 0.03, 0.022), "chrome")
    t2 = (to[1] - lbj[1]) / (ubj[1] - lbj[1])
    m.add(ml.cyl_between(lbj + t2 * (ubj - lbj), to, 0.015), "knuckle")
    if c.kin.multilink:
        # マルチリンク: 下のナックルを前後の 2 本のリンクの外側の点まで伸ばす
        for k in ("LFO", "LRO"):
            m.add(ml.cyl_between(lbj + kp * 0.01, c.hp(k), 0.018), "knuckle")
    # キャリパ（ディスクの後ろ上）
    zc = 0.12 if c.axle == "f" else -0.12
    cal = wc - out * 0.06 + Y * 0.10 + Z * (abs(zc) * (1 if c.axle == "f" else 1))
    m.add(obox(cal, X, gen.unit(np.array([0, 0.75, 0.66])), (0.07, 0.13, 0.05)), "caliper")
    m.add(ml.cyl_between(base, cal - out * 0.02, 0.012), "knuckle")
    return m


def build_wheel(c):
    m = ml.Model()
    R = gen.TIRE[c.axle]["R"]
    W = gen.TIRE[c.axle]["W"]
    rw = W / 2
    rim_r = gen.RIM_R
    sh = 0.03
    poly = [(rim_r, -rw + 0.012), (R - 0.06, -rw - 0.004)]
    poly += [(R - sh + sh * math.cos(a), -rw + sh + sh * math.sin(a))
             for a in np.linspace(-math.pi / 2, 0, 8)]
    poly += [(R - sh + sh * math.cos(a), rw - sh + sh * math.sin(a))
             for a in np.linspace(0, math.pi / 2, 8)]
    poly += [(R - 0.06, rw + 0.004), (rim_r, rw - 0.012)]
    wc = c.WC
    # タイヤはここでは作らない（シーンの <softtire> = 変形するソフトタイヤで描く）。poly は
    # リムの胴の幅を決めるのにだけ使う。
    del poly
    barrel = ml.revolve_z([(rim_r - 0.012, -rw + 0.01), (rim_r + 0.006, -rw + 0.01),
                           (rim_r + 0.006, rw - 0.01), (rim_r - 0.012, rw - 0.01)], 96)
    m.add(barrel.rotate([0, 90, 0]).translate(list(wc)), "rim")
    out = X * c.side
    face = wc + out * (rw - 0.035)
    for k in range(10):   # 10 本スポーク（細いのを 2 本ずつ）
        a = 2 * math.pi * (k // 2) / 5 + (0.09 if k % 2 else -0.09)
        d = np.array([0, math.cos(a), math.sin(a)])
        m.add(obox(face + d * 0.13, X, d, (0.022, 0.21, 0.022)), "rim")
    m.add(cyl_along(face, X, 0.04, 0.06), "rim")
    m.add(cyl_along(face + out * 0.02, X, 0.012, 0.03), "chrome")
    disc = ml.revolve_z([(0.09, -0.014), (0.18, -0.014), (0.18, 0.014), (0.09, 0.014)], 72)
    m.add(disc.rotate([0, 90, 0]).translate(list(wc - out * 0.06)), "disc")
    m.add(cyl_along(wc - out * 0.025, X, 0.06, 0.08), "disc")
    return m


def build_tie_rod(c):
    m = ml.Model()
    ti, to = c.hp("TI"), c.hp("TO")
    d = gen.unit(to - ti)
    m.add(ml.cyl_between(ti + d * 0.02, to - d * 0.04, 0.010), "tierod")
    m.add(cyl_along(to - d * 0.05, d, 0.05, 0.016), "tierod")
    m.add(sphere(ti, 0.020), "ball")
    m.add(sphere(to, 0.018), "ball")
    return m


SEAT_LO, SEAT_HI, COIL_R, WIRE_R, TURNS = 0.12, 0.06, 0.050, 0.0075, 6.5


def coil_points(c, t0, t1):
    cl, cu = c.hp("CL"), c.hp("CU")
    sd = gen.unit(cu - cl)
    e1 = gen.unit(np.cross(sd, Z))
    e2 = np.cross(sd, e1)
    p0 = cl + sd * SEAT_LO
    L = np.linalg.norm(cu - cl) - SEAT_LO - SEAT_HI
    pts = []
    n = int(TURNS * 48 * (t1 - t0)) + 2
    for t in np.linspace(t0, t1, n):
        th = 2 * math.pi * TURNS * t
        pts.append(p0 + sd * (L * t) + COIL_R * (math.cos(th) * e1 + math.sin(th) * e2))
    return pts


def build_shock_body(c):
    m = ml.Model()
    cl, cu = c.hp("CL"), c.hp("CU")
    sd = gen.unit(cu - cl)
    m.add(ml.cyl_between(cl + sd * 0.03, cl + sd * 0.33, 0.026), "damper")
    m.add(cyl_along(cl, Z, 0.05, 0.022), "bush")
    m.add(cyl_along(cl + sd * (SEAT_LO - 0.006), sd, 0.01, 0.062), "chrome")
    m.add(ml.tube(coil_points(c, 0.0, 0.5), WIRE_R, seg=12), "coil")
    return m


def build_shock_rod(c):
    m = ml.Model()
    cl, cu = c.hp("CL"), c.hp("CU")
    sd = gen.unit(cu - cl)
    m.add(ml.cyl_between(cu - sd * 0.42, cu - sd * 0.03, 0.009), "chrome")
    m.add(cyl_along(cu, sd, 0.03, 0.045), "bush")
    m.add(cyl_along(cu - sd * (SEAT_HI - 0.006), sd, 0.01, 0.062), "chrome")
    m.add(ml.tube(coil_points(c, 0.5, 1.0), WIRE_R, seg=12), "coil")
    return m


def build_hs_in(c):
    m = ml.Model()
    hi, ho = c.hs_points()
    d = gen.unit(ho - hi)
    mid = 0.5 * (hi + ho)
    m.add(sphere(hi, 0.045), "shaft")                       # 内側の等速ジョイント
    m.add(ml.cyl_between(hi + d * 0.03, hi + d * 0.11, 0.04, None, 0.022), "cvboot")
    m.add(ml.cyl_between(hi, mid + d * 0.02, 0.016), "shaft")
    return m


def build_hs_out(c):
    m = ml.Model()
    hi, ho = c.hs_points()
    d = gen.unit(ho - hi)
    mid = 0.5 * (hi + ho)
    m.add(ml.cyl_between(mid - d * 0.06, ho - d * 0.08, 0.021), "shaft")
    m.add(ml.cyl_between(ho - d * 0.11, ho - d * 0.03, 0.022, None, 0.042), "cvboot")
    m.add(sphere(ho, 0.046), "shaft")                       # 外側の等速ジョイント
    return m


CORNER_BUILDERS = dict(lower_arm=build_lower_arm, lower_front=build_lower_front,
                       lower_rear=build_lower_rear, upper_arm=build_upper_arm,
                       upright=build_upright, wheel=build_wheel, tie_rod=build_tie_rod,
                       shock_rod=build_shock_rod, shock_body=build_shock_body,
                       hs_in=build_hs_in, hs_out=build_hs_out)


# ---- 車体 -------------------------------------------------------------------------------
# ボディの外形（2 ドアクーペ。全長 4.38 m・全幅 1.845 m・全高 1.315 m に寸法だけ合わせた線）。
# 前端 z = -2.17、後端 z = +2.21。屋根の線（側面の上の輪郭）と、ウエスト（肩）の線。
L_FRONT, L_REAR = -2.17, 2.21
HALF_W = 0.92
ROOF_H = 1.315


def roof_profile():
    """側面の上の輪郭 (z, y) の折れ線: 鼻先 → ボンネット → 窓の下 → フロントガラス → 屋根 → リア。"""
    pts = ml.bezier((L_FRONT, 0.55), (L_FRONT + 0.05, 0.70), (L_FRONT + 0.40, 0.74), (-1.00, 0.84), 10)
    pts += ml.bezier((-1.00, 0.84), (-0.70, 0.90), (-0.55, 1.10), (-0.20, 1.29), 10)[1:]
    pts += ml.bezier((-0.20, 1.29), (0.15, ROOF_H + 0.01), (0.45, 1.29), (0.80, 1.17), 10)[1:]
    pts += ml.bezier((0.80, 1.17), (1.25, 1.02), (1.80, 0.93), (L_REAR, 0.86), 10)[1:]
    pts += ml.bezier((L_REAR, 0.86), (L_REAR + 0.03, 0.75), (L_REAR + 0.02, 0.62), (L_REAR - 0.02, 0.50), 6)[1:]
    return [np.array(p) for p in pts]


def half_width(z):
    """平面の外形（前後で絞る）。"""
    if z < -1.6:
        t = (z - L_FRONT) / (-1.6 - L_FRONT)
        return 0.62 + (HALF_W - 0.62) * math.sin(t * math.pi / 2)
    if z > 1.7:
        t = (L_REAR - z) / (L_REAR - 1.7)
        return 0.70 + (HALF_W - 0.70) * math.sin(t * math.pi / 2)
    return HALF_W


def body_frame_lines():
    lines = []
    prof = roof_profile()
    # 側面の上の輪郭（左右）: 屋根の部分は内へ絞る（キャビンの幅）
    for s in (-1, 1):
        pts = []
        for z, y in prof:
            cab = -0.75 < z < 1.2 and y > 0.95
            w = half_width(z) * (0.72 if cab else 0.96)
            if -0.95 < z < -0.75 or 1.0 < z < 1.2:
                w = half_width(z) * 0.84
            pts.append(np.array([s * w, y, z]))
        lines.append(pts)
        # ウエスト（肩）の線
        lines.append([np.array([s * half_width(z) * 0.99, 0.80 + 0.04 * (z > 0.9) * (z - 0.9), z])
                      for z in np.linspace(L_FRONT + 0.12, L_REAR - 0.08, 40)])
        # サイドシル
        lines.append([np.array([s * 0.88, 0.30, z]) for z in np.linspace(-0.85, 0.95, 10)])
        # フェンダーのアーチ
        for a in "fr":
            zc = gen.ZF if a == "f" else gen.ZR
            r = gen.TIRE[a]["R"] + 0.05
            yc = CAR["wc_y"][a]
            lines.append([np.array([s * half_width(zc + r * math.cos(t)) * 0.98,
                                    yc + r * math.sin(t), zc + r * math.cos(t)])
                          for t in np.linspace(0.05, math.pi - 0.05, 18)])
        # ドアの切れ目・A / B / C ピラー
        lines.append([np.array([s * 0.90, y, -0.80 + 0.02 * (y - 0.3)]) for y in np.linspace(0.30, 0.86, 6)])
        lines.append([np.array([s * 0.90, y, 0.90]) for y in np.linspace(0.30, 0.86, 6)])
        lines.append([np.array([s * 0.86, 0.86, -0.80]), np.array([s * 0.66, 1.29, -0.20])])
        lines.append([np.array([s * 0.86, 0.88, 0.62]), np.array([s * 0.66, 1.24, 0.55])])
        lines.append([np.array([s * 0.80, 0.92, 1.15]), np.array([s * 0.66, 1.17, 0.80])])
        # バンパーの下の線
        lines.append([np.array([s * half_width(z) * 0.95, 0.24, z]) for z in np.linspace(L_FRONT + 0.06, gen.ZF - 0.42, 8)])
        lines.append([np.array([s * half_width(z) * 0.95, 0.30, z]) for z in np.linspace(gen.ZR + 0.42, L_REAR - 0.05, 8)])
    # 前後・屋根の横の線
    for z, y, w in ((L_FRONT + 0.02, 0.55, 0.62), (L_REAR - 0.02, 0.50, 0.70), (-0.20, 1.29, 0.66),
                    (0.80, 1.17, 0.66), (-1.00, 0.84, 0.80), (L_REAR, 0.86, 0.70),
                    (L_FRONT + 0.08, 0.24, 0.58), (L_REAR - 0.05, 0.30, 0.66)):
        lines.append([np.array([x, y, z]) for x in np.linspace(-w, w, 12)])
    return lines


def build_body():
    m = ml.Model()
    for pts in body_frame_lines():
        if len(pts) >= 2:
            m.add(ml.tube(pts, 0.012, seg=10), "body")
    # ヘッドランプ・テールランプ（横長の箱）
    for s in (-1, 1):
        m.add(obox(np.array([s * 0.58, 0.66, L_FRONT + 0.16]), X, Y, (0.30, 0.05, 0.10)), "lamp")
        m.add(obox(np.array([s * 0.62, 0.78, L_REAR - 0.03]), X, Y, (0.36, 0.04, 0.05)), "taillamp")
    return m


def build_chassis():
    m = ml.Model()
    # 床（バスタブの底）とサイドシル・フレームレール
    m.add(abox((-0.80, 0.16, -0.95), (0.80, 0.19, 1.05)), "frame")
    for s in (-1, 1):
        m.add(abox((s * 0.80 - 0.07, 0.16, -0.95), (s * 0.80 + 0.07, 0.30, 1.05)), "frame")
        # 前のフレーム（サイドメンバー）: 車輪の内側を鼻先まで
        m.add(abox((s * 0.62 - 0.05, 0.28, -2.05), (s * 0.62 + 0.05, 0.40, -0.90)), "frame")
        m.add(abox((s * 0.55 - 0.05, 0.30, 1.00), (s * 0.55 + 0.05, 0.42, 2.10)), "frame")
    # 前後のクロスメンバー・バンパーの補強
    m.add(abox((-0.62, 0.30, -2.08), (0.62, 0.40, -2.00)), "frame")
    m.add(abox((-0.55, 0.32, 2.06), (0.55, 0.42, 2.14)), "frame")
    # サブフレーム（アームの車体側の取り付けを結ぶ）
    for a in "fr":
        zc = gen.ZF if a == "f" else gen.ZR
        cr = CAR["corners"][a + "r"]
        lp = cr.hp("LP")
        up = cr.hp("UP")
        cu = cr.hp("CU")
        m.add(abox((-lp[0], lp[1] - 0.06, zc - 0.22), (lp[0], lp[1] - 0.03, zc + 0.22)), "frame")
        for s in (-1, 1):
            if cr.kin.multilink:
                # マルチリンクのロアリンク 2 本の車体側の受け
                for k in ("LFI", "LRI"):
                    q = cr.hp(k)
                    m.add(abox((s * q[0] - 0.03, q[1] - 0.05, q[2] - 0.04), (s * q[0] + 0.03, q[1] + 0.04, q[2] + 0.04)), "frame")
            for e in (-1, 1):
                if not cr.kin.multilink:
                    zz = zc + e * gen.LEG["L"]
                    m.add(abox((s * lp[0] - 0.03, lp[1] - 0.05, zz - 0.04), (s * lp[0] + 0.03, lp[1] + 0.04, zz + 0.04)), "frame")
                zz = zc + e * gen.LEG["U"]
                m.add(abox((s * up[0] - 0.03, up[1] - 0.04, zz - 0.035), (s * up[0] + 0.03, up[1] + 0.05, zz + 0.035)), "frame")
            # ストラットタワー
            m.add(abox((s * cu[0] - 0.08, cu[1] + 0.02, cu[2] - 0.07), (s * cu[0] + 0.08, cu[1] + 0.045, cu[2] + 0.07)), "frame")
            m.add(ml.cyl_between(np.array([s * up[0], up[1] + 0.05, zc]), np.array([s * cu[0], cu[1] + 0.02, cu[2]]), 0.025), "frame")
            m.add(ml.cyl_between(np.array([s * lp[0], lp[1], zc]), np.array([s * up[0], up[1], zc]), 0.025), "frame")
    # バルクヘッド（エンジンルームと室内の仕切り）とトンネル
    m.add(abox((-0.78, 0.19, -0.92), (0.78, 0.85, -0.89)), "frame")
    m.add(abox((-0.16, 0.19, -0.89), (-0.14, 0.50, 0.95)), "frame")
    m.add(abox((0.14, 0.19, -0.89), (0.16, 0.50, 0.95)), "frame")
    m.add(abox((-0.16, 0.48, -0.89), (0.16, 0.50, 0.95)), "frame")
    m.add(abox((-0.78, 0.19, 0.93), (0.78, 0.62, 0.96)), "frame")   # 後ろの隔壁
    # シート（2 脚）
    for s in (-1, 1):
        x = s * 0.40
        m.add(abox((x - 0.24, 0.25, -0.05), (x + 0.24, 0.36, 0.45)), "seat")
        m.add(obox(np.array([x, 0.66, 0.50]), X, gen.unit(np.array([0, 1.0, 0.25])), (0.46, 0.62, 0.10)), "seat")
        m.add(obox(np.array([x, 0.66, 0.51]), X, gen.unit(np.array([0, 1.0, 0.25])), (0.18, 0.58, 0.105)), "seat2")
    # ダッシュボードとハンドル（右ハンドル）
    m.add(abox((-0.78, 0.62, -0.88), (0.78, 0.78, -0.62)), "seat")
    hub = np.array([0.40, 0.78, -0.48])
    col = gen.unit(np.array([0, 0.45, 1.0]))
    m.add(ml.cyl_between(hub - col * 0.35, hub, 0.025), "frame")
    rim = [hub + 0.185 * (math.cos(t) * X + math.sin(t) * gen.unit(np.cross(col, X)))
           for t in np.linspace(0, 2 * math.pi, 49)]
    m.add(ml.tube(rim, 0.016, seg=10, closed=True), "seat")
    m.add(cyl_along(hub, col, 0.05, 0.06), "seat")
    # 燃料タンク（後輪の前、床の下）
    m.add(abox((-0.45, 0.16, 0.55), (0.45, 0.30, 0.90)), "frame")
    # デフケースとマウント（後輪の車軸）
    dz = gen.DIFF_Z
    dy = CAR["wc_y"]["r"]
    m.add(sphere(np.array([0, dy, dz]), 0.14), "atcase")
    m.add(cyl_along(np.array([0, dy, dz]), X, 0.26, 0.10), "atcase")
    m.add(ml.cyl_between(np.array([0, gen.PROP_Y, dz - 0.10]), np.array([0, gen.PROP_Y, dz - 0.22]), 0.06), "atcase")
    m.add(abox((-0.35, dy + 0.10, dz - 0.04), (0.35, dy + 0.14, dz + 0.04)), "frame")
    # ラックのハウジング（前輪の車軸の後ろ）
    fr = CAR["corners"]["fr"]
    ti = fr.hp("TI")
    m.add(ml.cyl_between(np.array([-ti[0] + 0.08, ti[1], ti[2]]), np.array([ti[0] - 0.08, ti[1], ti[2]]), 0.03), "frame")
    return m


def build_at_case():
    """AT（JR913E）のケース: ベルハウジング → 本体 → テールハウジング（ブロックの座標）。"""
    m = ml.Model()
    c0 = gen.CRANK
    z0 = 0.40 + c0[2]            # クランクのフライホイールの後ろ（ワールド）
    z1 = gen.AT_END_Z
    prof = [(0.0, z0), (0.20, z0), (0.22, z0 + 0.04), (0.20, z0 + 0.18), (0.15, z0 + 0.28),
            (0.145, z1 - 0.22), (0.10, z1 - 0.12), (0.06, z1 - 0.04), (0.05, z1), (0.0, z1)]
    m.add(ml.revolve_z(prof, 72).translate([0, c0[1], 0]), "atcase")
    m.add(abox((-0.11, c0[1] - 0.22, z0 + 0.30), (0.11, c0[1] - 0.15, z1 - 0.20)), "darksteel")   # オイルパン
    return m


def build_propshaft():
    m = ml.Model()
    p = CAR["prop_pos"]
    z0, z1 = gen.AT_END_Z, gen.DIFF_Z - 0.22
    a = np.array([0, p[1], z0])
    b = np.array([0, p[1], z1])
    m.add(ml.cyl_between(a + Z * 0.06, b - Z * 0.06, 0.035), "shaft")
    for q in (a, b):
        m.add(cyl_along(q, Z, 0.05, 0.05), "darksteel")
    m.add(cyl_along(0.5 * (a + b), Z, 0.06, 0.045), "rubber")    # センターベアリング
    m.add(obox(0.5 * (a + b) + X * 0.02, X, Y, (0.02, 0.02, 0.5)), "body")   # 回っているのが分かる帯
    return m


def build_rack():
    m = ml.Model()
    fr = CAR["corners"]["fr"]
    ti = fr.hp("TI")
    m.add(ml.cyl_between(np.array([-ti[0], ti[1], ti[2]]), np.array([ti[0], ti[1], ti[2]]), 0.014), "chrome")
    return m


def to_local(model, center, R):
    T = np.eye(4)
    T[:3, :3] = R.T
    T[:3, 3] = -R.T @ center
    parts = []
    for t, mat in model.parts:
        t = t.copy()
        t.apply_transform(T)
        parts.append((t, mat))
    model.parts = parts
    return model


def main():
    os.makedirs(OUT, exist_ok=True)
    I = np.eye(3)
    jobs = [("chassis", build_chassis, CAR["chassis_pos"], I),
            ("body", build_body, CAR["chassis_pos"], I),
            ("at_case", build_at_case, CAR["block_pos"], I),
            ("propshaft", build_propshaft, CAR["prop_pos"], I),
            ("rack", build_rack, CAR["rack_pos"], I)]
    for n in gen.CORNERS:
        c = CAR["corners"][n]
        for k, (pos, R) in c.frames().items():
            jobs.append((f"{k}_{n}", (lambda c=c, k=k: CORNER_BUILDERS[k](c)), pos, R))
    total = 0
    for name, fn, pos, R in jobs:
        m = to_local(fn(), pos, R)
        size, nt = m.export(os.path.join(OUT, f"{name}.glb"))
        total += size
        print(f"{name:16s} {nt:7d} tris {size / 1024:7.1f} KB")
    print(f"total {total / 1024:.0f} KB")


if __name__ == "__main__":
    main()
