#!/usr/bin/env python3
"""Model 3 Performance 相当の電気自動車の部品メッシュ（assets/models/model3/*.glb）を作る。

  pip install manifold3d trimesh numpy scipy networkx
  python meshes.py

寸法は gen.py が唯一の定義。サスペンション・ホイール・ドライブシャフトは samples/rz34/meshes.py の
部品の関数をそのまま使う（この車の寸法で組む）。車体は「中身が見える車」: 床下の電池パック
（モジュールとセルの列が見える）・前後の駆動ユニット（カットしたステータ・減速機・インバータ）・
高電圧ケーブル・シートと、4 ドアセダンの寸法だけを合わせた骨組みの線（製品の形は写していない）。
"""
import math
import os
import sys

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, "..", "v6_engine"))

import gen  # noqa: E402

# rz34 の meshes.py は「gen」を読む: この車の寸法に差し替えた写しを渡す
sys.modules["gen"] = gen.base
rz = gen.load_module("model3_rz_meshes", os.path.join(HERE, "..", "rz34", "meshes.py"))
sys.modules["gen"] = gen
import meshlib as ml  # noqa: E402

OUT = os.path.join(gen.ROOT, "assets", "models", "model3")
CAR = rz.CAR
X, Y, Z = rz.X, rz.Y, rz.Z
abox, obox, cyl_along, sphere = rz.abox, rz.obox, rz.cyl_along, rz.sphere
ZF, ZR = gen.ZF, gen.ZR

ml.MATS.update({
    "body":     ((0.55, 0.012, 0.02), 0.3, 0.25),    # ボディの骨組み（赤）
    "rim":      ((0.06, 0.06, 0.065), 0.8, 0.30),    # 黒いホイール
    "seat2":    ((0.30, 0.30, 0.31), 0.0, 0.7),
    "packcase": ((0.45, 0.46, 0.48), 0.9, 0.45),     # 電池パックのケース
    "cell":     ((0.10, 0.32, 0.55), 0.3, 0.40),     # セル
    "celltop":  ((0.75, 0.76, 0.78), 1.0, 0.30),
    "hv":       ((0.95, 0.30, 0.01), 0.0, 0.45),     # 高電圧ケーブル（橙）
    "stator":   ((0.28, 0.29, 0.31), 0.8, 0.45),
    "winding":  ((0.80, 0.38, 0.16), 1.0, 0.35),
    "inverter": ((0.60, 0.61, 0.63), 0.85, 0.40),
    "magnet":   ((0.08, 0.35, 0.60), 0.3, 0.35),
})

# 全長 4720・全幅 1850・全高 1431 mm、前後のオーバーハング 868 / 977 mm
L_FRONT, L_REAR = ZF - 0.868, ZR + 0.977
HALF_W, ROOF_H = 0.925, 1.431
PACK_Y0, PACK_Y1, PACK_Z0, PACK_Z1, PACK_X = 0.135, 0.255, -1.00, 1.02, 0.70


# ---- 車体の外形（4 ドアセダンの線）------------------------------------------------------
def roof_profile():
    pts = ml.bezier((L_FRONT, 0.52), (L_FRONT + 0.02, 0.66), (L_FRONT + 0.30, 0.76), (-1.30, 0.93), 12)
    pts += ml.bezier((-1.30, 0.93), (-0.95, 1.02), (-0.70, 1.27), (-0.20, 1.385), 12)[1:]
    pts += ml.bezier((-0.20, 1.385), (0.15, ROOF_H + 0.02), (0.45, ROOF_H + 0.005), (0.85, 1.36), 10)[1:]
    pts += ml.bezier((0.85, 1.36), (1.25, 1.27), (1.65, 1.10), (2.00, 1.06), 12)[1:]
    pts += ml.bezier((2.00, 1.06), (2.20, 1.05), (2.30, 1.06), (L_REAR, 1.05), 6)[1:]
    pts += ml.bezier((L_REAR, 1.05), (L_REAR + 0.02, 0.85), (L_REAR + 0.01, 0.65), (L_REAR - 0.04, 0.45), 8)[1:]
    return [np.array(p) for p in pts]


def half_width(z):
    if z < -1.7:
        t = (z - L_FRONT) / (-1.7 - L_FRONT)
        return 0.62 + (HALF_W - 0.62) * math.sin(max(t, 0) * math.pi / 2)
    if z > 1.8:
        t = (L_REAR - z) / (L_REAR - 1.8)
        return 0.74 + (HALF_W - 0.74) * math.sin(max(t, 0) * math.pi / 2)
    return HALF_W


def body_lines():
    lines = []
    for s in (-1, 1):
        # 屋根の輪郭: 高いところほど内へ絞る
        lines.append([np.array([s * half_width(z) * (0.96 - 0.26 * min(max((y - 0.92) / 0.45, 0), 1)), y, z])
                      for z, y in roof_profile()])
        lines.append([np.array([s * half_width(z) * 0.99, 0.86 + 0.03 * (z + 1.0) / 2, z])
                      for z in np.linspace(L_FRONT + 0.22, L_REAR - 0.05, 40)])
        lines.append([np.array([s * 0.90, 0.28, z]) for z in np.linspace(-1.00, 1.02, 10)])
        for a in "fr":
            zc = ZF if a == "f" else ZR
            r = gen.TIRE[a]["R"] + 0.05
            lines.append([np.array([s * half_width(zc + r * math.cos(t)) * 0.98,
                                    CAR["wc_y"][a] + r * math.sin(t), zc + r * math.cos(t)])
                          for t in np.linspace(0.05, math.pi - 0.05, 18)])
        # ドアの切れ目 3 本と A / B / C ピラー
        for z in (-0.92, 0.18):
            lines.append([np.array([s * 0.915, y, z]) for y in np.linspace(0.28, 0.87, 6)])
        lines.append([np.array([s * 0.915, 0.87, 1.10]), np.array([s * 0.915, 0.60, 1.02]),
                      np.array([s * 0.91, 0.40, 0.98])])
        lines.append([np.array([s * 0.90, 0.87, 0.18]), np.array([s * 0.68, 1.41, 0.22])])
        lines.append([np.array([s * 0.90, 0.88, 1.35]), np.array([s * 0.70, 1.27, 1.20])])
        lines.append([np.array([s * half_width(z) * 0.95, 0.22, z])
                      for z in np.linspace(L_FRONT + 0.08, ZF - 0.42, 8)])
        lines.append([np.array([s * half_width(z) * 0.95, 0.28, z])
                      for z in np.linspace(ZR + 0.42, L_REAR - 0.05, 8)])
    for z, y, w in ((L_FRONT, 0.52, 0.60), (L_REAR - 0.04, 0.45, 0.71), (-0.20, 1.385, 0.65),
                    (0.85, 1.36, 0.66), (-1.30, 0.93, 0.88), (L_REAR, 1.05, 0.57), (2.00, 1.06, 0.66),
                    (L_FRONT + 0.08, 0.22, 0.62), (L_REAR - 0.05, 0.28, 0.72)):
        lines.append([np.array([x, y, z]) for x in np.linspace(-w, w, 12)])
    return lines


def build_body():
    m = ml.Model()
    for pts in body_lines():
        m.add(ml.tube(pts, 0.012, seg=10), "body")
    for s in (-1, 1):
        m.add(obox(np.array([s * 0.62, 0.68, L_FRONT + 0.20]), X, Y, (0.28, 0.05, 0.12)), "lamp")
        m.add(obox(np.array([s * 0.58, 0.90, L_REAR - 0.02]), X, Y, (0.34, 0.06, 0.05)), "taillamp")
    return m


def build_chassis():
    m = ml.Model()
    for s in (-1, 1):
        m.add(abox((s * 0.80 - 0.07, 0.15, -1.02), (s * 0.80 + 0.07, 0.29, 1.04)), "frame")   # サイドシル
        m.add(abox((s * 0.62 - 0.045, 0.36, L_FRONT + 0.12), (s * 0.62 + 0.045, 0.46, -1.02)), "frame")
        m.add(abox((s * 0.60 - 0.045, 0.36, 1.04), (s * 0.60 + 0.045, 0.46, L_REAR - 0.12)), "frame")
    m.add(abox((-0.66, 0.36, L_FRONT + 0.08), (0.66, 0.46, L_FRONT + 0.15)), "frame")
    m.add(abox((-0.64, 0.36, L_REAR - 0.15), (0.64, 0.46, L_REAR - 0.08)), "frame")
    m.add(abox((-0.80, 0.26, -1.06), (0.80, 0.78, -1.03)), "frame")            # 前の隔壁
    m.add(abox((-0.80, 0.26, 1.05), (0.80, 0.50, 1.08)), "frame")
    for z in (-0.35, 0.30):                                                     # 床のクロスメンバー（座席の下）
        m.add(abox((-0.75, 0.262, z - 0.04), (0.75, 0.31, z + 0.04)), "frame")
    for a in "fr":
        zc = ZF if a == "f" else ZR
        cr = CAR["corners"][a + "r"]
        lp, up, cu = cr.hp("LP"), cr.hp("UP"), cr.hp("CU")
        for e in (-1, 1):                                                       # サブフレーム
            m.add(abox((-lp[0], lp[1] - 0.06, zc + e * 0.25 - 0.025), (lp[0], lp[1] - 0.02, zc + e * 0.25 + 0.025)), "frame")
        for s in (-1, 1):
            m.add(abox((s * lp[0] - 0.025, lp[1] - 0.06, zc - 0.27), (s * lp[0] + 0.025, lp[1] - 0.02, zc + 0.27)), "frame")
            if cr.kin.multilink:
                for k in ("LFI", "LRI"):
                    q = cr.hp(k)
                    m.add(abox((s * q[0] - 0.03, q[1] - 0.05, q[2] - 0.04), (s * q[0] + 0.03, q[1] + 0.04, q[2] + 0.04)), "frame")
            for e in (-1, 1):
                if not cr.kin.multilink:
                    zz = zc + e * gen.base.LEG["L"]
                    m.add(abox((s * lp[0] - 0.03, lp[1] - 0.05, zz - 0.04), (s * lp[0] + 0.03, lp[1] + 0.04, zz + 0.04)), "frame")
                zz = zc + e * gen.base.LEG["U"]
                m.add(abox((s * up[0] - 0.03, up[1] - 0.04, zz - 0.035), (s * up[0] + 0.03, up[1] + 0.05, zz + 0.035)), "frame")
                m.add(ml.cyl_between(np.array([s * up[0], up[1] + 0.03, zz]), np.array([s * cu[0], cu[1] + 0.02, cu[2]]), 0.018), "frame")
                m.add(ml.cyl_between(np.array([s * lp[0], lp[1], zc + e * 0.25]), np.array([s * up[0], up[1], zz]), 0.02), "frame")
            m.add(abox((s * cu[0] - 0.08, cu[1] + 0.02, cu[2] - 0.07), (s * cu[0] + 0.08, cu[1] + 0.045, cu[2] + 0.07)), "frame")
    # シート（前 2 脚と後ろのベンチ）
    back = gen.unit(np.array([0, 1.0, 0.30]))
    for s in (-1, 1):
        m.add(abox((s * 0.39 - 0.24, 0.33, -0.45), (s * 0.39 + 0.24, 0.46, 0.05)), "seat")
        m.add(obox(np.array([s * 0.39, 0.77, 0.12]), X, back, (0.46, 0.64, 0.10)), "seat")
        m.add(obox(np.array([s * 0.39, 0.77, 0.113]), X, back, (0.18, 0.60, 0.10)), "seat2")
    m.add(abox((-0.64, 0.31, 0.55), (0.64, 0.45, 1.00)), "seat")
    m.add(obox(np.array([0, 0.75, 1.08]), X, back, (1.26, 0.60, 0.10)), "seat")
    # ダッシュボード・中央の画面・ハンドル（右ハンドル）
    m.add(abox((-0.78, 0.70, -1.00), (0.78, 0.82, -0.78)), "seat")
    m.add(obox(np.array([0, 0.93, -0.72]), X, gen.unit(np.array([0, 1.0, -0.15])), (0.37, 0.22, 0.012)), "glass")
    hub, col = np.array([0.39, 0.86, -0.56]), gen.unit(np.array([0, 0.40, 1.0]))
    m.add(ml.cyl_between(hub - col * 0.30, hub, 0.022), "frame")
    up2 = gen.unit(np.cross(col, X))
    m.add(ml.tube([hub + 0.18 * (math.cos(t) * X + math.sin(t) * up2) for t in np.linspace(0, 2 * math.pi, 49)],
                  0.015, seg=10, closed=True), "seat")
    m.add(cyl_along(hub, col, 0.04, 0.055), "seat")
    m.add(obox(hub, X, up2, (0.34, 0.03, 0.02)), "seat")
    ti = CAR["corners"]["fr"].hp("TI")                                          # ラックのハウジング
    m.add(ml.cyl_between(np.array([-ti[0] + 0.08, ti[1], ti[2]]), np.array([ti[0] - 0.08, ti[1], ti[2]]), 0.028), "frame")
    return m


def build_battery():
    """床下の電池パック: ケース（底と縁）・4 列のモジュール・セルの列（見える上の面だけ円筒）。"""
    m = ml.Model()
    x, y0, y1, z0, z1 = PACK_X, PACK_Y0, PACK_Y1, PACK_Z0, PACK_Z1
    m.add(abox((-x, y0, z0), (x, y0 + 0.012, z1)), "packcase")
    for s in (-1, 1):
        m.add(abox((s * x - 0.015, y0, z0), (s * x + 0.015, y1, z1)), "packcase")
    for z in (z0, z1):
        m.add(abox((-x, y0, z - 0.015), (x, y1, z + 0.015)), "packcase")
    for xx in (-0.345, 0.0, 0.345):
        m.add(abox((xx - 0.008, y0, z0), (xx + 0.008, y1 - 0.01, z1)), "packcase")
    w = 0.30
    for k in range(4):
        xc = -0.5175 + 0.345 * k
        m.add(abox((xc - w / 2, y0 + 0.015, z0 + 0.05), (xc + w / 2, y0 + 0.075, z1 - 0.05)), "cell")
        nz, nx = 38, 6
        for i in range(nz):
            for j in range(nx):
                p = np.array([xc + (j - (nx - 1) / 2) * (w / nx) + (0.012 if i % 2 else -0.012), y0 + 0.085,
                              z0 + 0.08 + i * (z1 - z0 - 0.16) / (nz - 1)])
                m.add(cyl_along(p, Y, 0.022, 0.0195, 10), "cell" if (i // 2) % 4 else "celltop")
    m.add(abox((-0.45, y1 - 0.06, z1 - 0.02), (0.45, y1 + 0.13, z1 + 0.0)), "inverter")   # 充電器・接続箱（後席の下）
    return m


def drive_unit(a):
    """駆動ユニット: 上と前を切り取ったステータ（中のローターが見える）・巻線・減速機・インバータ。"""
    m = ml.Model()
    zc = ZF if a == "f" else ZR
    c = CAR["motor_pos"][a]
    wy = CAR["wc_y"][a]
    r_o, r_i, L = (0.115, 0.078, 0.20) if a == "f" else (0.130, 0.086, 0.24)
    ring = ml.revolve_z([(r_i, -L / 2), (r_o, -L / 2), (r_o, L / 2), (r_i, L / 2)], 72).rotate([0, 90, 0])
    coil = ml.revolve_z([(r_i + 0.004, -L / 2 - 0.028), (r_o - 0.012, -L / 2 - 0.028),
                         (r_o - 0.012, L / 2 + 0.028), (r_i + 0.004, L / 2 + 0.028)], 48).rotate([0, 90, 0])
    # 車輪と反対側（車の外から見える側）の上 1/4 を切り取る
    sgn = np.sign(gen.MOTOR_Z[a])
    cut = ml.box(L * 2, 0.3, 0.3).translate([0, 0.15, sgn * 0.15])
    ring_cut, coil_cut = ring - cut, coil - cut
    m.add(ring_cut.translate(list(c)), "stator")
    m.add((coil_cut - ring).translate(list(c)), "winding")
    # 減速機: モーターの軸 → 中間軸 → デフ（車軸）を包む平たいケース
    xg = c[0] + L / 2 + 0.075
    gear = ml.Manifold.batch_hull([cyl_along(np.array([xg, c[1], c[2]]), X, 0.07, 0.085, 48),
                                   cyl_along(np.array([xg, wy, zc]), X, 0.07, 0.115, 48)])
    m.add(gear, "atcase")
    m.add(cyl_along(np.array([0, wy, zc]), X, 2 * gen.DIFF_HALF - 0.03, 0.055), "atcase")
    # インバータ（モーターの上）
    inv = np.array([c[0] - 0.01, c[1] + r_o + 0.05, zc - sgn * 0.02])
    m.add(obox(inv, X, Y, (0.32, 0.07, 0.24)), "inverter")
    for k in range(5):
        m.add(obox(inv + np.array([0, 0.04, -0.08 + 0.04 * k]), X, Y, (0.28, 0.012, 0.012)), "inverter")
    # 高電圧ケーブル: 電池パックの端 → インバータ
    zp = PACK_Z0 if a == "f" else PACK_Z1
    for dx in (-0.03, 0.03):
        p0 = np.array([0.22 + dx, PACK_Y1 - 0.02, zp])
        p1 = inv + np.array([0.15, 0.0, 0.0]) + np.array([0, 0, dx])
        pts = [(1 - t) ** 3 * p0 + 3 * (1 - t) ** 2 * t * (p0 + np.array([0.02, 0.18, (zc - zp) * 0.25]))
               + 3 * (1 - t) * t ** 2 * (p1 + np.array([0.12, 0.04, 0])) + t ** 3 * p1 for t in np.linspace(0, 1, 24)]
        m.add(ml.tube(pts, 0.011, seg=12), "hv")
    m.add(abox((-0.36, c[1] - 0.03, zc + sgn * 0.33), (0.36, c[1] + 0.01, zc + sgn * 0.36)), "frame")   # マウント
    return m


def rotor(a):
    m = ml.Model()
    c = CAR["motor_pos"][a]
    r, L = (0.074, 0.20) if a == "f" else (0.082, 0.24)
    m.add(cyl_along(c, X, L, r, 64), "steel")
    m.add(cyl_along(c, X, L + 0.20, 0.018), "chrome")
    n = 16 if a == "f" else 6     # 前 = かご形の銅の棒、後 = 磁石の帯（回っているのが見える印）
    for k in range(n):
        t = 2 * math.pi * k / n
        d = np.array([0, math.cos(t), math.sin(t)])
        m.add(obox(c + d * r, X, d, (L * 0.96, 0.006, 0.010 if a == "f" else 0.045)),
              "winding" if a == "f" else "magnet")
    if a == "f":
        for s in (-1, 1):
            m.add(cyl_along(c + X * (s * (L / 2 + 0.006)), X, 0.012, r * 0.98), "winding")
    return m


def main():
    os.makedirs(OUT, exist_ok=True)
    I, cp = np.eye(3), CAR["chassis_pos"]
    jobs = [("chassis", build_chassis, cp, I), ("body", build_body, cp, I), ("battery", build_battery, cp, I),
            ("drive_f", lambda: drive_unit("f"), cp, I), ("drive_r", lambda: drive_unit("r"), cp, I),
            ("motor_f", lambda: rotor("f"), CAR["motor_pos"]["f"], I),
            ("motor_r", lambda: rotor("r"), CAR["motor_pos"]["r"], I),
            ("rack", rz.build_rack, CAR["rack_pos"], I)]
    for n in gen.CORNERS:
        c = CAR["corners"][n]
        for k, (pos, R) in c.frames().items():
            jobs.append((f"{k}_{n}", (lambda c=c, k=k: rz.CORNER_BUILDERS[k](c)), pos, R))
    total = 0
    for name, fn, pos, R in jobs:
        size, nt = rz.to_local(fn(), pos, R).export(os.path.join(OUT, f"{name}.glb"))
        total += size
        print(f"{name:16s} {nt:7d} tris {size / 1024:7.1f} KB")
    print(f"total {total / 1024:.0f} KB")


if __name__ == "__main__":
    main()
