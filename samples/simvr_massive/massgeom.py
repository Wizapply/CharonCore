#!/usr/bin/env python3
"""SIMVR MASSIVE（WPMV2001BK）の寸法・性能の唯一の定義と逆運動学。

機構の寸法は実機の制御の設定値（B 点・P 点の円の直径、中立の高さ、シリンダの最短・最長）、角度と床からの高さ・
見た目は CAD（WPMV2001BK.igs、mm・Z が上）、性能は公開の仕様表
（https://motion.wizapply.com/files/WPMV2001BK_SPEC.html）。エンジンの座標は右手系・Y が上・前 = -Z。

  python massgeom.py      # 設定値と CAD の差、仕様表の範囲・速度・加速度とシリンダの上限の照合
"""
import itertools
import math

import numpy as np

# ---- 実機の制御の設定値 (mm) -----------------------------------------------------------
BASE_DIAMETER = 1225.6
TOP_DIAMETER = 670.4
INITIAL_HEIGHT = 480.8                # 中立での B 点の面と P 点の面の距離
ACTUATOR_MIN, ACTUATOR_MAX = 580.8, 780.8
# 角度（度。上から見て前から時計回り。並びはアクチュエータの番号 1..6）。設定値の表が手元に無いので CAD の継手の位置から:
# B 点は三角の土台の頂点（0・120・240）から ±3.067、P 点は辺の真ん中（60・180・300）から ±5.261
BASE_ANGLES = [243.067, 116.933, 3.067, 236.933, 123.067, 356.933]
TOP_ANGLES = [294.739, 65.261, 54.739, 185.261, 174.739, 305.261]

# ---- CAD から読んだ値 (mm) ------------------------------------------------------------
CAD_CENTER = (653.0055, 686.908)      # 6 つの B 点の中心 (X, Y)
CAD_FLOOR = -1.001                    # 足フレームの底の Z
# 並びはアクチュエータの番号（実機に合わせた）: 上から見て右前から時計回りに 3・2・5・4・1・6
CAD_B = [(1198.309, 963.952), (107.702, 963.952), (620.281, 76.139),
         (1165.585, 1020.633), (140.426, 1020.633), (685.730, 76.139)]
CAD_P = [(956.953, 546.867), (349.058, 546.867), (379.743, 493.719),
         (683.700, 1020.155), (622.330, 1020.155), (926.268, 493.719)]
CAD_BZ, CAD_PZ = 103.205, 584.832
CAD_TOP = 665.0                       # 天板の上面
# ピストン（ロッドの下端のつば）が筒の中で動ける量: CAD の姿勢から下へ 108 mm、上へ 100 mm
MECH_DOWN, MECH_UP = 0.108, 0.100

# ---- 仕様表 ---------------------------------------------------------------------------
AXES = ["surge", "sway", "heave", "roll", "pitch", "yaw"]
LINEAR = AXES[:3]
RANGE = dict(surge=0.090, sway=0.090, heave=0.090,
             roll=math.radians(20), pitch=math.radians(20), yaw=math.radians(20))
SPEED = {a: 0.100 if a in LINEAR else math.radians(20) for a in AXES}
ACCEL = dict(surge=5.0, sway=5.0, heave=5.0,
             roll=math.radians(650), pitch=math.radians(650), yaw=math.radians(600))
COMBINED = 0.75                       # 複合動作で保証される範囲の割合
CYL_V, CYL_A = 0.100, 5.0             # アクチュエータの最高速度 (m/s) と最大加減速度 (m/s^2)
THRUST = 2790.0                       # 機械推力 (N/本)
LATENCY = 0.050                       # 追従遅れ (s)
MASS_TOTAL = 90.0                     # 本体の重量 (kg)

# ---- 仮定 -----------------------------------------------------------------------------
PAYLOAD = 200.0                       # 天板に載せる重り (kg。仕様表の消費電力の条件と同じ)
PAYLOAD_SIZE = (0.50, 0.128, 0.40)    # 鋼の板を重ねた大きさ (m)
# 質量・重心・慣性（脚の座標系。meshes.py --mass が CAD の体積と密度から見積もる。[0] = 奇数の脚、[1] = 偶数の脚）
M_CYL, M_ROD = 6.79, 3.27             # シリンダ本体（モーター込み）・ロッド (kg)
CYL_COG = [np.array([0.2084, -0.0208, -0.0002]), np.array([0.2084, -0.0208, 0.0002])]     # B 点から
ROD_COG = [np.array([-0.2133, 0.0001, -0.0003]), np.array([-0.2133, 0.0001, 0.0003])]     # P 点から
CYL_I, ROD_I = (0.01598, 0.07383, 0.08331), (0.00204, 0.03170, 0.03172)
M_PLATFORM = 12.0                     # 天板とその下のフレーム (kg)
PLATFORM_COG = 0.055                  # P 点の面から台の重心まで (m)
M_BASE = MASS_TOTAL - 6 * (M_CYL + M_ROD) - M_PLATFORM   # 残り = 土台・電装・足フレーム

FRONT = -1.0                          # 前 = -Z（CAD の -Y = 三角の土台の頂点の側。製品の写真で乗る人の向き）
UP = np.array([0.0, 1.0, 0.0])
FWD = np.array([0.0, 0.0, FRONT])
RIGHT = np.cross(FWD, UP)


def from_cad(p):
    """CAD の点 (mm、N×3) → エンジンのワールド (m)。前 = CAD の -Y、右 = CAD の -X。"""
    p = np.atleast_2d(np.asarray(p, float))
    return np.column_stack([CAD_CENTER[0] - p[:, 0], p[:, 2] - CAD_FLOOR, p[:, 1] - CAD_CENTER[1]]) / 1000


# CAD の継手の位置（見た目の部品を切り出すときの基準）
CAD_Bw = from_cad([(x, y, CAD_BZ) for x, y in CAD_B])
CAD_Pw = from_cad([(x, y, CAD_PZ) for x, y in CAD_P])


def circle(diameter, angles, y):
    a = np.radians(angles)
    return diameter / 2000 * (np.outer(np.sin(a), RIGHT) + np.outer(np.cos(a), FWD)) + UP * y


BY = float(CAD_Bw[0, 1])              # B 点の床からの高さ（CAD）
Y_MID = BY + INITIAL_HEIGHT / 1000    # 中立での P 点の面の高さ
B = circle(BASE_DIAMETER, BASE_ANGLES, BY)
P0 = circle(TOP_DIAMETER, TOP_ANGLES, 0.0)
P = P0 + UP * Y_MID
TOP = Y_MID + (CAD_TOP - CAD_PZ) / 1000   # 天面
L_MIN, L_MAX = ACTUATOR_MIN / 1000, ACTUATOR_MAX / 1000


def unit(v):
    v = np.asarray(v, float)
    return v / np.linalg.norm(v)


def axis_rot(axis, a):
    x, y, z = unit(axis)
    c, s, k = math.cos(a), math.sin(a), 1 - math.cos(a)
    return np.array([[c + x * x * k, x * y * k - z * s, x * z * k + y * s],
                     [y * x * k + z * s, c + y * y * k, y * z * k - x * s],
                     [z * x * k - y * s, z * y * k + x * s, c + z * z * k]])


def pose(surge=0, sway=0, heave=0, roll=0, pitch=0, yaw=0):
    """指令（m, rad）→ P 点の面の中心と回転。前・右・上、右下がり・頭上げ・右回りが正。"""
    c = UP * (Y_MID + heave) + FWD * surge + RIGHT * sway
    return c, axis_rot(-UP, yaw) @ axis_rot(RIGHT, pitch) @ axis_rot(FWD, roll)


def lengths(c, R):
    return np.linalg.norm(c + P0 @ R.T - B, axis=1)


L0 = lengths(*pose())
L_MID = float(L0.mean())


def leg_frame(i, b=B, p=P):
    """脚 i の座標系: X = 軸（B → P）、Z = 水平で脚に直交、Y = その上向き。"""
    u = unit(p[i] - b[i])
    e = unit(np.cross(u, UP))
    return np.column_stack([u, np.cross(e, u), e])


def main():
    print(f"中立のシリンダ長 {1000 * L_MID:.2f} mm（伸び {1000 * (L_MAX - L_MID):+.1f} / 縮み {1000 * (L_MIN - L_MID):+.1f} mm）、"
          f"P 点の高さ {1000 * Y_MID:.1f} mm、天面 {1000 * TOP:.1f} mm")
    L_cad = np.linalg.norm(CAD_Pw - CAD_Bw, axis=1)
    print(f"CAD との差: B 点 {1000 * np.linalg.norm(B - CAD_Bw, axis=1).max():.2f} mm、P 点 "
          f"{1000 * np.linalg.norm(P - CAD_Pw, axis=1).max():.2f} mm、シリンダ長 {1000 * (L_MID - L_cad.mean()):+.2f} mm")
    print(f"CAD のピストンの動ける長さ {1000 * (L_cad.mean() - MECH_DOWN):.1f} .. {1000 * (L_cad.mean() + MECH_UP):.1f} mm、"
          f"設定値 {ACTUATOR_MIN} .. {ACTUATOR_MAX} mm")
    print(f"仕様表の範囲・速度・加速度を 1 軸ずつ出すときのシリンダ（上限 {1000 * CYL_V:.0f} mm/s・{1000 * CYL_A:.0f} mm/s^2）:")
    for a in AXES:
        L = np.concatenate([lengths(*pose(**{a: s * RANGE[a]})) for s in (-1, 1)])
        h = 1e-5
        J = np.abs(lengths(*pose(**{a: h})) - lengths(*pose(**{a: -h}))).max() / (2 * h)
        ok = L.min() >= L_MIN and L.max() <= L_MAX
        print(f"  {a:6s} {1000 * L.min():6.1f} .. {1000 * L.max():5.1f} mm {'OK' if ok else '範囲外'}  {1000 * J * SPEED[a]:5.1f} mm/s  "
              f"{1000 * J * ACCEL[a]:5.0f} mm/s^2")
    w = [lengths(*pose(**{a: s * COMBINED * RANGE[a] for a, s in zip(AXES, m)})) for m in itertools.product((-1, 1), repeat=6)]
    print(f"全 6 軸を同時に 75% にした角: {1000 * np.min(w):.0f} .. {1000 * np.max(w):.0f} mm（シーンは姿勢ごと縮めて収める）")


if __name__ == "__main__":
    main()
