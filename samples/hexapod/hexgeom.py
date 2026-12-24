#!/usr/bin/env python3
"""ヘキサポッド（スチュワートプラットフォーム）の寸法の唯一の定義と逆運動学。

設計値は下の SPEC_*（mm / inch）。座標は Charon Core と同じ右手系・Y が上。

  python hexgeom.py      # 設計値の 4 つの高さとの照合・可動範囲・関節の角度の表
"""
import math

import numpy as np

INCH = 0.0254

# ---- 設計値 ------------------------------------------------------------------------
# P 点（プラットフォーム側）と B 点（ベース側）の X, Z (mm)。脚 i は B[i] と P[i] を結ぶ。
SPEC_P_MM = [(469.2, 406.53), (-469.2, 406.53), (-586.66, 203.07),
             (-117.47, -609.6), (117.47, -609.6), (586.66, 203.07)]
SPEC_B_MM = [(126.98, 711.22), (-126.98, 711.22), (-679.43, -245.65),
             (-552.45, -465.58), (552.45, -465.58), (679.43, -245.65)]
SPEC_B_Y_MM = -0.03
# 代表の高さ: (シリンダ長 mm, そのときの P 点の高さ Y mm, 名前)
SPEC_POSES = [(527.05, 260.41, "最も縮んだ位置（通常動作範囲外）"),
              (530.225, 266.78, "ホームポジション"),
              (752.475, 596.85, "安全可動域の最大伸び"),
              (755.65, 600.85, "全伸び（安全可動域外）")]
BASE_BOTTOM_TO_B = 0.073025     # ベース底面と B 点の距離 (m)
P_TO_TOP = 0.1563504            # P 点とプラットフォーム天面の距離 (m)
L_MIN, L_HOME = 20.75 * INCH, 20.875 * INCH      # 機械端 / ホーム = 安全可動域の下限
L_SAFE, L_MAX = 29.625 * INCH, 29.75 * INCH      # 安全可動域の上限 / 機械端

# ---- 設計値の無い所の仮定（変えたらこのフォルダの gen.py と meshes.py で作り直す）--------------
FRONT = -1.0          # 前の向き（-1 = -Z、+1 = +Z）。前後の指定が無い
M_CYL_HOUSING = 24.0  # シリンダ本体（ギヤハウジング側）の質量 (kg)
M_CYL_MOTOR = 16.0    # モーター部の質量 (kg)
M_ROD = 8.0           # ロッドの質量 (kg)
M_PLATFORM = 140.0    # プラットフォームの輪 + ブラケット (kg)
V_MAX = 0.6           # シリンダの速さの上限 (m/s)
A_MAX = 10.0          # シリンダの加速度の上限 (m/s^2)
# 回転盤（輪の上に旋回ベアリングで載る円盤。無限回転）。値は全部仮定
TABLE_R = 0.70        # 半径 (m)
TABLE_T = 0.030       # 厚さ (m)
TABLE_HOLE = 0.060    # 中心の配線の穴の半径 (m)
BEARING_H = 0.035     # 旋回ベアリングの高さ (m、輪の天面から盤の下面まで)
M_TABLE = 80.0        # 質量 (kg)
TABLE_RPM = 30.0      # 回転数の上限 (rpm)
TABLE_ACC = 2.0       # 角加速度の上限 (rad/s^2)

# ---- 部品の寸法（見た目だけの仮の値）-------------------
RING_RO, RING_RI, RING_T = 0.728, 0.496, 0.0508   # プラットフォームの輪
PLATE_T = 0.028                                   # ベースの角の板の厚さ
S_HOUSING = 0.23      # 下のピンからシリンダ本体の重心まで
S_MOTOR = 0.24        # 下のピンからモーターの重心まで
MOTOR_OFF = 0.177     # シリンダの軸からモーターの軸まで
MOTOR_ROLL = 90.0     # モーターを出す向き（脚の軸まわり、度。0 = 真上、90 = 横）
ROD_COG = 0.17        # 上のピンからロッドの重心まで

ORIGIN_Y = BASE_BOTTOM_TO_B - SPEC_B_Y_MM / 1000.0   # 設計値の原点のワールドでの高さ
UP = np.array([0.0, 1.0, 0.0])

B = np.array([[x / 1000, ORIGIN_Y + SPEC_B_Y_MM / 1000, z / 1000] for x, z in SPEC_B_MM])
P0 = np.array([[x / 1000, 0.0, z / 1000] for x, z in SPEC_P_MM])   # P 点の面の中心が原点


def unit(v):
    v = np.asarray(v, float)
    return v / np.linalg.norm(v)


def height_for(length):
    """水平のまま全部の脚を length にしたときの P 点の面の高さ（ワールド）。"""
    d2 = np.mean(np.sum((P0 - B)[:, [0, 2]] ** 2, axis=1))
    return B[0, 1] + math.sqrt(length ** 2 - d2)


Y_HOME = height_for(L_HOME)
L_MID = 0.5 * (L_HOME + L_SAFE)
Y_MID = height_for(L_MID)          # 中立（安全可動域の真ん中）


def axis_rot(axis, a):
    x, y, z = unit(axis)
    c, s, k = math.cos(a), math.sin(a), 1 - math.cos(a)
    return np.array([[c + x * x * k, x * y * k - z * s, x * z * k + y * s],
                     [y * x * k + z * s, c + y * y * k, y * z * k - x * s],
                     [z * x * k - y * s, z * y * k + x * s, c + z * z * k]])


FWD = np.array([0.0, 0.0, FRONT])
RIGHT = np.cross(FWD, UP)


def pose(surge=0, sway=0, heave=0, roll=0, pitch=0, yaw=0, y0=None):
    """指令（m, rad）→ P 点の面の中心と回転。前・右・上、ロール = 右下がり、ピッチ = 頭上げ、
    ヨー = 右回りが正。回す順はロール → ピッチ → ヨー（R = Ryaw Rpitch Rroll）。"""
    c = UP * ((Y_MID if y0 is None else y0) + heave) + FWD * surge + RIGHT * sway
    R = axis_rot(-UP, yaw) @ axis_rot(RIGHT, pitch) @ axis_rot(FWD, roll)
    return c, R


def legs(c, R):
    return (c + P0 @ R.T) - B


def lengths(c, R):
    return np.linalg.norm(legs(c, R), axis=1)


def leg_frame(i, y=None):
    """脚 i の座標系: X = 軸（B → P）、Z = ピンの軸（水平で脚に直交）、Y = その上向き。"""
    u = unit(P0[i] + UP * (Y_HOME if y is None else y) - B[i])
    e = unit(np.cross(u, UP))
    return np.column_stack([u, np.cross(e, u), e])


def motor_roll(i):
    """モーターの向き（脚の座標系の Y から Z へ、rad）。左右で鏡映し。"""
    return math.radians(MOTOR_ROLL) * (1 if i % 2 == 0 else -1)


AXES = ["surge", "sway", "heave", "roll", "pitch", "yaw"]


def axis_limit(name, sign):
    """中立から 1 軸だけ動かして、全部の脚が安全可動域に収まる限界（m / rad）。"""
    lo, hi = 0.0, 1.2
    ok = lambda v: np.all((lengths(*pose(**{name: sign * v})) <= L_SAFE + 1e-9) &
                          (lengths(*pose(**{name: sign * v})) >= L_HOME - 1e-9))
    v = 0.0
    while v < hi and ok(v + 0.002):   # 最初に外れる所まで（その先でまた入っても数えない）
        v += 0.002
    lo, hi = v, v + 0.002
    for _ in range(40):
        m = 0.5 * (lo + hi)
        lo, hi = (m, hi) if ok(m) else (lo, m)
    return lo


def spec_check():
    worst = 0.0
    for L, y, name in SPEC_POSES:
        c = UP * (ORIGIN_Y + y / 1000)
        e = (lengths(c, np.eye(3)) - L / 1000) * 1e6
        worst = max(worst, float(np.max(np.abs(e))))
        print(f"  L {L:8.3f} mm  P高さ {y:7.2f} mm  脚長の誤差 {e.min():+5.1f}..{e.max():+5.1f} um  {name}")
    return worst


def main():
    print("P 点・B 点から計算したシリンダ長と、設計値のシリンダ長の差:")
    spec_check()
    print(f"P 点の面の高さ（床から）: ホーム {Y_HOME:.4f} m、中立 {Y_MID:.4f} m（脚 {L_MID * 1000:.2f} mm）、"
          f"天面は + {P_TO_TOP:.4f} m")
    print("中立から 1 軸だけ動かしたときの限界（安全可動域）:")
    for a in AXES:
        n, p = axis_limit(a, -1), axis_limit(a, 1)
        k, u = (1000, "mm") if a in ("surge", "sway", "heave") else (180 / math.pi, "deg")
        print(f"  {a:6s} -{n * k:6.1f} .. +{p * k:6.1f} {u}")
    # 関節の振れ: ホームの向きからの脚の角度（1 軸ずつの限界の範囲で）
    b0 = [unit(v) for v in legs(UP * Y_HOME, np.eye(3))]
    mb = mp = 0.0
    for a in AXES:
        for s in (-1, 1):
            c, R = pose(**{a: s * axis_limit(a, s)})
            for i, v in enumerate(legs(c, R)):
                mb = max(mb, math.degrees(math.acos(np.clip(unit(v) @ b0[i], -1, 1))))
                mp = max(mp, math.degrees(math.acos(np.clip((R.T @ unit(v)) @ b0[i], -1, 1))))
    print(f"継手の振れの最大（ホームの向きから）: ベース側 {mb:.1f} deg、プラットフォーム側 {mp:.1f} deg")


if __name__ == "__main__":
    main()
