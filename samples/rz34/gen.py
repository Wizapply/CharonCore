#!/usr/bin/env python3
"""フェアレディ Z（RZ34、9AT）相当の車のシーン（assets/scenes/rz34.xml）を作る。

エンジン → AT → プロペラシャフト → 終減速とデフ → ドライブシャフト → 車輪 → タイヤ → 路面を
全部 Chrono の中でつないだ「走る車」:

  * エンジン   … v6_engine.xml の V6（VR30DDTT 相当）の機構と燃焼の式をそのまま読み込み、
                 車体の上へ移す（ワールドに留めていたジョイントは全部エンジンブロックへ、
                 ブロックは車体へ weld）。ピストンへの筒内圧の力は**ピストンのローカル**で掛け、
                 同じ大きさの反力をブロック（シリンダヘッド）へ返す = 走って向きが変わっても
                 力の向きが車体と一緒に回り、燃焼の反トルクで車体がロールする。
  * AT         … JATCO JR913E（<transmission>、Chrono の 1D シャフト網）。入力軸はクランクの
                 剛体に直結（input="body"）、ケースは車体の回転に結び（<output case>）、出力は
                 load="axle" = 傘歯車の終減速（反トルクは車体へ）→ デフ（遊星 + LSD のクラッチ）→
                 左右のドライブシャフト（ねじりばね）→ 後輪の剛体（ChShaftBodyRotation）。
  * サスペンション … 前はダブルウィッシュボーン（samples/double_wishbone と同じ組み方:
                 A アームは車体へ hinge、ナックルへ ball、タイロッドは universal + ball、
                 コイルオーバーは universal + slide + ball + spring）で、タイロッドは
                 ステアリングラック（車体へ slide の位置モータ）につなぐ。後ろはダブルウィッシュ
                 ボーンを元にしたマルチリンク（実車と同じ形）: アッパー A アーム + 前後 2 本の
                 ロアリンク（車体側 universal・ナックル側 ball、コイルは後ろのスプリングリンクに
                 載る）+ 車体に留めたトーコントロールリンク。運動学は CornerKin.solve_multilink
                 （ナックルの向きを 3 本のリンクの長さで解く）。スタビライザは制御器が前はロアアーム、
                 後ろはアッパーアームへトルクで掛ける。
  * タイヤ     … 計算式の関数ファイル assets/formulas/lib/tire.fml（接地面の摩擦 = ブラシモデル: 食いつく
                 部分は静摩擦・滑る部分は動摩擦 + 緩和長 + 荷重感度、路面は y = 0 の平面）。車輪の剛体に力とトルクを掛ける。
                 見た目は車輪の剛体のソフトタイヤ（<softtire>）: サイドウォールと肩のある断面の
                 質点ばねが接地で潰れて膨らみ、式の力（var:tire_<輪>.x/y/z）で接地面がずれる。
  * ブレーキ   … 制御器が車輪とナックルの間にトルク（車輪に掛けた反トルクはナックルへ）。

寸法・質量・ばねはこのスクリプトが唯一の定義（数値は公表値か、無いものは仮定 = 下の注記）。

  python3 gen.py --report      # 表だけ
  python3 gen.py --write       # XML を ../../assets/scenes/rz34.xml へ
  （部品のメッシュは meshes.py。gen.py の寸法を変えたら両方作り直す）
"""
import argparse
import copy
import math
import os
import sys
import xml.etree.ElementTree as ET

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, "..", ".."))
V6_XML = os.path.join(ROOT, "assets", "scenes", "v6_engine.xml")
OUT = os.path.join(ROOT, "assets", "scenes", "rz34.xml")
MESH_DIR = "models/rz34"

G = 9.81

# ---- 車の諸元（座標: +Y 上、+X 右、前 = -Z、原点 = ホイールベースの中央の路面）-----------------
# 公表値（RZ34 Version ST 9AT 相当）: ホイールベース 2550 mm、トレッド 前 1550 / 後 1590 mm、
# タイヤ 前 255/40R19・後 275/35R19、終減速比 3.133（9AT）。車重は乗員込みで 1690 kg（仮定）、
# 前後の重量配分 54 : 46（仮定）、重心高 0.48 m 前後（仮定 = 車体の重心の高さで決める）。
WB = 2.55
ZF, ZR = -WB / 2, WB / 2
TRACK = dict(f=1.55, r=1.59)
TIRE = dict(f=dict(R=0.3433, W=0.255), r=dict(R=0.3376, W=0.275))   # 無負荷の半径・幅
RIM_R = 0.2413                       # 19 インチ
RIM_W = dict(f=0.2413, r=0.254)      # リム幅（前 9.5J・後 10J）
# タイヤの見た目 = 車輪の剛体のソフトタイヤ（<softtire>、components/SoftTireComponent）。
# 形は無負荷の半径・幅・リム、接地面のずれは chassis の式が出す路面の力（var:tire_<輪>.x/y/z）。
SOFT_TIRE = dict(segments=64, rows=8, sidewall=4, pressure=341325)   # 空気圧 240 kPa（ゲージ）
M_TOTAL = 1690.0
FRONT_SHARE = 0.54
CHASSIS_Y = 0.50                     # 車体（ばね上の残り）の重心の高さ
CHASSIS_INERTIA = (1600.0, 1800.0, 420.0)   # 車体の主慣性（x = ピッチ、y = ヨー、z = ロール）

# タイヤ（lib/tire.fml の引数）
KZ = 260000.0       # 縦ばね (N/m)
CZ = 400.0          # 縦の減衰 (N s/m)
MU = dict(f=1.20, r=1.30)   # 路面との静摩擦係数の既定値（高性能の夏タイヤ・乾いた路面。制御盤で変える）
FZ0 = 4000.0        # 荷重感度の基準 (N)
MU_SLIDE = 0.8      # 速く滑ったときの動摩擦 ÷ 静摩擦
# トレッドの硬さ (N/m^2 = 接地長 1 m・変形 1 m あたり)。接地幅に比例するとして 幅 × この値 (N/m^3)。
# 乾いた路面でスリップ比 約 0.1・滑り角 約 7 度で力が山になるように選んだ
TREAD_X = 35.5e6
TREAD_Y = 31.8e6
SIGMA_X = 0.15      # 縦の緩和長 (m)
SIGMA_A = 0.45      # 横の緩和長 (m)
CRR = 0.012

# サスペンション（仮定）
RIDE_HZ = dict(f=1.60, r=1.80)       # ばね上の固有振動数（タイヤと直列）
DAMPING_RATIO = 0.30
ARB_WHEEL = dict(f=26000.0, r=12000.0)  # スタビライザの片輪あたりのロール剛性 (N/m)

# ブレーキ（車輪 1 本の最大トルク N m。合計 ≈ 1.1 G）
BRAKE = dict(f=3500.0, r=2500.0)   # 容量はグリップより大きい（限界は ABS が決める）
HANDBRAKE = 1500.0

# 空力（Cd × 前面投影面積）
CD = 0.3557          # 空気抵抗係数（指定値）
FRONTAL_AREA = 1.96  # 前面投影面積 m^2（仮定: 全幅 1.845 × 全高 1.315 × 0.81）
CDA = round(CD * FRONTAL_AREA, 4)
RHO = 1.2

# エンジン（v6_engine.xml の座標 → 車の座標: 平行移動だけ。クランク軸は Z = 車の前後）。
# クランクの中心を前車軸の真上の前後位置・高さ 0.375 m へ（実車のエンジンルームの写真で、前輪の
# ストラットタワーを結ぶバーがエンジンカバーの真ん中あたりを横切る = エンジンのほぼ半分が前車軸より前）。
# ブロックの前の面（タイミングカバー）は前車軸の約 21 cm 前、後ろの面はダッシュパネル（z = -0.92）の
# 約 18 cm 前。0.30 m 後ろではエンジンの後ろ 13 cm がダッシュパネルを抜けて室内へ出ていて、0.17 m
# 後ろでも左バンクの排気管がダッシュパネルと床を抜けていた。AT はエンジンと一体で動き、プロペラ
# シャフトが伸びる。重量配分は車体の重心で 54 : 46 に合わせ直す（design_car）。
V6_CRANK = np.array([0.0, 0.55, 0.0])
CRANK = np.array([0.0, 0.375, ZF])
ENGINE_OFFSET = CRANK - V6_CRANK
BLOCK_MASS = 250.0   # エンジン（動く部品を除く）+ AT
PROP_Y = CRANK[1]    # プロペラシャフトの高さ（AT の出力軸 = クランクと同軸）
AT_END_Z = CRANK[2] + 1.095   # AT の後端（出力のフランジ）。クランクの中心から 1.095 m 後ろ
DIFF_Z = ZR
DIFF_HALF = 0.14     # デフの出力（ドライブシャフトの内側の継手）までの横の距離

# ---- 1 輪のハードポイント（右側の車輪、車輪の中心からの相対。左は x を反転）---------------
# samples/double_wishbone/gen.py と同じ形（ロアアームが長く、アッパーが短い SLA）。
HP_COMMON = dict(
    LBJ=(-0.08, -0.17, 0.0),   # ロアのボールジョイント
    UBJ=(-0.13, 0.23, 0.0),    # アッパーのボールジョイント
    LP=(-0.50, -0.15, 0.0),    # ロアアームの車体側の回転軸（Z 軸まわり）
    UP=(-0.35, 0.20, 0.0),     # アッパーアームの車体側の回転軸
)
HP = dict(
    # 前: タイロッドは車軸の後ろ（ナックルアームは内へ向けてアッカーマン）、コイルオーバーは車軸上
    f=dict(HP_COMMON, TI=(-0.47, -0.066, 0.16), TO=(-0.11, -0.07, 0.16),
           CL=(-0.22, -0.14, 0.0), CU=(-0.31, 0.47, 0.0)),
    # 後: ダブルウィッシュボーンを元にしたマルチリンク（実車と同じ形）。アッパーは A アームのまま、
    # ロアは A アームを前後の 2 本のリンクに分ける（前のロアリンク LFI → LFO と、コイルを載せる
    # 後ろのロアリンク = スプリングリンク LRI → LRO）。どちらも車体側 universal・ナックル側 ball の
    # 2 力部材に近いリンク。トーコントロールリンクは車軸の前。LBJ は 2 本の外側の中点（ナックルの
    # 形と、キングピンの向きの目安にだけ使う）。前のロアリンクは前へ斜めに、後ろはほぼ真横に張り、
    # 平面で見た 2 本の延長の交点（仮想の回転中心）は車輪の外側 = 制動・横力でトーインに向かう。
    # コイルオーバーはスプリングリンクの上に載せ、ドライブシャフトを避けて車軸の後ろへずらす。
    r=dict(HP_COMMON, LBJ=(-0.08, -0.17, 0.01),
           LFI=(-0.47, -0.15, -0.22), LFO=(-0.08, -0.17, -0.06),
           LRI=(-0.50, -0.16, 0.12), LRO=(-0.08, -0.17, 0.08),
           TI=(-0.47, -0.068, -0.14), TO=(-0.10, -0.07, -0.14),
           CL=(-0.22, -0.14, 0.0933), CU=(-0.31, 0.47, 0.0933)),
)
MULTILINK = dict(f=False, r=True)
LEG = dict(L=0.16, U=0.12)          # A アームの車体側の取り付けの前後の幅（半分、見た目）
TUBE_OFF = 0.12                     # コイルオーバーの上端 → 上のボディの中心
ROD_OFF = 0.12                      # 下端 → 下のボディの中心
HS_OUT = 0.10                       # 後輪: ドライブシャフトの外側の継手（車輪の中心から内へ）

# 質量 (kg)。ばね下は 1 輪ぶん（ホイール = ホイール + タイヤ + ディスク）。
M_CORNER = dict(lower_arm=4.5, upper_arm=2.5, upright=11.0, tie_rod=1.0, shock_rod=1.2,
                shock_body=2.0)
M_MULTILINK = dict(lower_front=1.6, lower_rear=3.0)   # マルチリンクのロア 2 本（A アームの代わり）
M_WHEEL = dict(f=30.0, r=31.0)
WHEEL_INERTIA = (1.6, 1.0, 1.0)     # 車輪の主慣性（x = 回転軸）
M_HALFSHAFT = 2.5                   # 後輪のドライブシャフト 1 本の内側 / 外側それぞれ
M_RACK = 4.0
M_PROP = 9.0

CORNERS = ("fl", "fr", "rl", "rr")


def unit(v):
    v = np.asarray(v, float)
    return v / np.linalg.norm(v)


def rot_z(a):
    c, s = math.cos(a), math.sin(a)
    return np.array([[c, -s, 0], [s, c, 0], [0, 0, 1.0]])


def rot_axis(axis, a):
    axis = unit(axis)
    x, y, z = axis
    c, s, C = math.cos(a), math.sin(a), 1 - math.cos(a)
    return np.array([[c + x * x * C, x * y * C - z * s, x * z * C + y * s],
                     [y * x * C + z * s, c + y * y * C, y * z * C - x * s],
                     [z * x * C - y * s, z * y * C + x * s, c + z * z * C]])


def rot_from_to(a, b):
    a, b = unit(a), unit(b)
    v = np.cross(a, b)
    s = np.linalg.norm(v)
    c = float(np.dot(a, b))
    if s < 1e-12:
        if c > 0:
            return np.eye(3)
        return rot_axis(np.array([0, 1.0, 0]) if abs(a[1]) < 0.9 else np.array([1.0, 0, 0]), math.pi)
    return rot_axis(v, math.atan2(s, c))


def euler_deg(R):
    """R = Rz * Ry * Rx の (x, y, z) 度（エンジンの SceneMath と同じ並び）。"""
    y = math.asin(max(-1.0, min(1.0, -R[2, 0])))
    x = math.atan2(R[2, 1], R[2, 2])
    z = math.atan2(R[1, 0], R[0, 0])
    return np.degrees([x, y, z])


def circle_intersect(c1, r1, c2, r2, near):
    d = np.linalg.norm(c2 - c1)
    a = (r1 * r1 - r2 * r2 + d * d) / (2 * d)
    h = math.sqrt(max(0.0, r1 * r1 - a * a))
    p = c1 + a * (c2 - c1) / d
    perp = np.array([-(c2 - c1)[1], (c2 - c1)[0]]) / d
    s1, s2 = p + h * perp, p - h * perp
    return s1 if np.linalg.norm(s1 - near) < np.linalg.norm(s2 - near) else s2


def deriv(fn, h=1e-6):
    return (fn(h) - fn(-h)) / (2 * h)


# ---- 1 輪の運動学（右側・車輪の中心を原点に。車体は固定で見る）----------------------
class CornerKin:
    def __init__(self, axle):
        self.axle = axle
        h = {k: np.array(v, float) for k, v in HP[axle].items()}
        self.h = h
        self.WC = np.zeros(3)
        self.r_ua = np.linalg.norm((h["UBJ"] - h["UP"])[:2])
        self.l_kp = np.linalg.norm(h["UBJ"] - h["LBJ"])
        self.l_tr = np.linalg.norm(h["TO"] - h["TI"])
        self.multilink = MULTILINK[axle]
        if self.multilink:
            self.l_lf = np.linalg.norm(h["LFO"] - h["LFI"])
            self.l_lr = np.linalg.norm(h["LRO"] - h["LRI"])

    def solve_multilink(self, phi, rack=0.0):
        """マルチリンク: アッパーアームを phi 回した姿勢。UBJ はアッパーアームで決まり、ナックルの
        向き（UBJ まわりの回転 3 つ）を前後のロアリンクとトーコントロールリンクの長さ 3 つで解く
        （ニュートン法、数値のヤコビアン）。"""
        h = self.h
        ubj = h["UP"] + rot_z(phi) @ (h["UBJ"] - h["UP"])
        ti = h["TI"] + np.array([rack, 0.0, 0.0])

        def rot(v):
            a = np.linalg.norm(v)
            return np.eye(3) if a < 1e-15 else rot_axis(v / a, a)

        def resid(v):
            R = rot(v)
            q = lambda k: ubj + R @ (h[k] - h["UBJ"])
            return np.array([np.linalg.norm(q("LFO") - h["LFI"]) - self.l_lf,
                             np.linalg.norm(q("LRO") - h["LRI"]) - self.l_lr,
                             np.linalg.norm(q("TO") - ti) - self.l_tr])

        v = getattr(self, "_ml_guess", np.zeros(3)).copy()
        for _ in range(60):
            e = resid(v)
            if np.max(np.abs(e)) < 1e-13:
                break
            J = np.zeros((3, 3))
            for i in range(3):
                dv = np.zeros(3)
                dv[i] = 1e-7
                J[:, i] = (resid(v + dv) - e) / 1e-7
            v = v - np.linalg.solve(J, e)
        self._ml_guess = v
        Ru = rot(v)
        q = lambda k: ubj + Ru @ (h[k] - h["UBJ"])
        lro = q("LRO")
        # スプリングリンクの向き（車体側の universal = 自分の軸まわりには回らない = 最短の回転）
        Rl = rot_from_to(h["LRO"] - h["LRI"], lro - h["LRI"])
        cl = h["LRI"] + Rl @ (h["CL"] - h["LRI"])
        axle = Ru @ np.array([1.0, 0, 0])
        return dict(lbj=q("LBJ"), ubj=ubj, lfo=q("LFO"), lro=lro, to=q("TO"),
                    wc=ubj + Ru @ (self.WC - h["UBJ"]), cl=cl, Ru=Ru,
                    axle=axle, steer=math.atan2(-axle[2], axle[0]))

    def solve(self, phi, rack=0.0):
        """ロアアーム（マルチリンクはアッパーアーム）を phi 回し、タイロッドの内側を x へ rack
        ずらした姿勢。"""
        if self.multilink:
            return self.solve_multilink(phi, rack)
        h = self.h
        Rl = rot_z(phi)
        lbj = h["LP"] + Rl @ (h["LBJ"] - h["LP"])
        ubj2 = circle_intersect(h["UP"][:2], self.r_ua, lbj[:2], self.l_kp, h["UBJ"][:2])
        ubj = np.array([ubj2[0], ubj2[1], 0.0])
        R0 = rot_from_to(h["UBJ"] - h["LBJ"], ubj - lbj)
        ti = h["TI"] + np.array([rack, 0.0, 0.0])

        def pose(theta):
            return rot_axis(ubj - lbj, theta) @ R0

        def f(theta):
            to = lbj + pose(theta) @ (h["TO"] - h["LBJ"])
            return np.linalg.norm(to - ti) - self.l_tr

        th = 0.0
        for _ in range(60):
            e = f(th)
            d = (f(th + 1e-7) - e) / 1e-7
            th -= e / d
            if abs(e) < 1e-13:
                break
        Ru = pose(th)
        wc = lbj + Ru @ (self.WC - h["LBJ"])
        cl = h["LP"] + Rl @ (h["CL"] - h["LP"])
        axle = Ru @ np.array([1.0, 0, 0])
        return dict(lbj=lbj, ubj=ubj, to=lbj + Ru @ (h["TO"] - h["LBJ"]), wc=wc, cl=cl, Ru=Ru,
                    axle=axle, steer=math.atan2(-axle[2], axle[0]))

    def centers(self, s):
        h = self.h
        d = unit(h["CU"] - s["cl"])
        c = dict(upper_arm=0.5 * (h["UP"] + s["ubj"]),
                 upright=0.5 * (s["lbj"] + s["ubj"]), wheel=s["wc"],
                 tie_rod=0.5 * (h["TI"] + s["to"]), shock_rod=h["CU"] - TUBE_OFF * d,
                 shock_body=s["cl"] + ROD_OFF * d)
        if self.multilink:
            c["lower_front"] = 0.5 * (h["LFI"] + s["lfo"])
            c["lower_rear"] = 0.5 * (h["LRI"] + s["lro"])
        else:
            c["lower_arm"] = 0.5 * (h["LP"] + s["lbj"])
        if self.axle == "r":
            # 外側のドライブシャフトは車輪と一緒に上下する（重さのぶんだけ）
            c["hs_out"] = s["wc"] + np.array([-HS_OUT * 0.5 - 0.15, 0, 0])
        return c

    def spring_len(self, s):
        c = self.centers(s)
        return np.linalg.norm(c["shock_rod"] - c["shock_body"])

    def masses(self):
        m = dict(M_CORNER)
        if self.multilink:
            del m["lower_arm"]
            m.update(M_MULTILINK)
        m["wheel"] = M_WHEEL[self.axle]
        if self.axle == "r":
            m["hs_out"] = M_HALFSHAFT
        return m

    def design(self, corner_load, ride_hz, arb_wheel):
        """設計姿勢で釣り合うコイル（ばね定数・減衰・予圧）とスタビライザのトルク剛性。"""
        s0 = self.solve(0.0)
        assert np.allclose(s0["wc"], 0.0, atol=1e-9)
        dyw = deriv(lambda p: self.solve(p)["wc"][1])
        dls = deriv(lambda p: self.spring_len(self.solve(p)))
        mr = abs(dls / dyw)
        m = self.masses()
        m_unsprung = sum(m.values())
        m_sprung = corner_load / G - m_unsprung
        k_ride = m_sprung * (2 * math.pi * ride_hz) ** 2
        k_wheel = k_ride * KZ / (KZ - k_ride)
        k_spring = k_wheel / mr ** 2
        c_wheel = DAMPING_RATIO * 2 * math.sqrt(k_wheel * m_sprung)
        c_damper = c_wheel / mr ** 2
        q_grav = 0.0
        for k, mk in m.items():
            q_grav += -mk * G * deriv(lambda p, k=k: self.centers(self.solve(p))[k][1])
        fs = -(q_grav + corner_load * dyw) / dls
        l0 = self.spring_len(s0)
        # スタビライザ: U = ½ k (φR − φL)²。片輪のロール剛性 arb_wheel (N/m) = 2 k / lever²
        k_arb = arb_wheel * dyw * dyw / 2.0
        # ステアリング: 舵角（+ = 左）あたりのラックの変位（キングピンまわりにナックルを回して
        # タイロッドの長さを保つ = 運動学で数値的に）
        g_rack = None
        if self.axle == "f":
            def steer_of(rack):
                return self.solve(0.0, rack)["steer"]
            g_rack = 1.0 / deriv(steer_of, 1e-5)
        return dict(s0=s0, mr=mr, dyw=dyw, k_wheel=k_wheel, k_spring=k_spring,
                    c_damper=c_damper, fs=fs, l0=l0, rest=l0 + fs / k_spring, k_arb=k_arb,
                    m_unsprung=m_unsprung, m_sprung=m_sprung, g_rack=g_rack)

    def sweep(self):
        rows = []
        for mm in (-60, -30, 0, 30, 60):
            p = 0.0
            for _ in range(40):
                e = self.solve(p)["wc"][1] - mm / 1000.0
                p -= e / deriv(lambda q: self.solve(p + q)["wc"][1])
                if abs(e) < 1e-12:
                    break
            s = self.solve(p)
            camber = math.degrees(math.atan2(-s["axle"][1], s["axle"][0]))
            toe = math.degrees(math.atan2(s["axle"][2], s["axle"][0]))
            rows.append((mm, camber, toe))
        return rows


# ---- 1 輪をワールドへ置く --------------------------------------------------------------
class Corner:
    def __init__(self, name, kin, wc_y):
        self.name = name
        self.axle = name[0]
        self.side = 1.0 if name[1] == "r" else -1.0
        self.kin = kin
        z = ZF if self.axle == "f" else ZR
        self.WC = np.array([self.side * TRACK[self.axle] / 2, wc_y, z])
        self.S = np.diag([self.side, 1.0, 1.0])

    def p(self, local):
        return self.WC + self.S @ np.asarray(local, float)

    def hp(self, key):
        return self.p(self.kin.h[key])

    def mirror_R(self, R):
        """右側の回転 R を左右反転した回転（S R S、S = diag(side, 1, 1)）。"""
        return self.S @ R @ self.S

    def frames(self):
        """各ボディの設計姿勢（中心・回転）。"""
        h = {k: self.hp(k) for k in self.kin.h}
        I = np.eye(3)

        def link(p, q, long_axis=(1.0, 0, 0)):
            return 0.5 * (p + q), rot_from_to(np.array(long_axis), q - p)

        sd = unit(h["CU"] - h["CL"])
        st_R = rot_from_to(np.array([0, 1.0, 0]), sd)
        f = dict(
            upper_arm=link(h["UP"], h["UBJ"]),
            upright=link(h["LBJ"], h["UBJ"], (0, 1.0, 0)),
            wheel=(self.WC, I),
            tie_rod=link(h["TI"], h["TO"]),
            shock_rod=(h["CU"] - TUBE_OFF * sd, st_R),
            shock_body=(h["CL"] + ROD_OFF * sd, st_R),
        )
        if self.kin.multilink:
            f["lower_front"] = link(h["LFI"], h["LFO"])
            f["lower_rear"] = link(h["LRI"], h["LRO"])
        else:
            f["lower_arm"] = link(h["LP"], h["LBJ"])
        if self.axle == "r":
            hi, ho = self.hs_points()
            mid = 0.5 * (hi + ho)
            d = unit(ho - hi)
            R = rot_from_to(np.array([1.0, 0, 0]), d)
            f["hs_in"] = (0.5 * (hi + mid), R)
            f["hs_out"] = (0.5 * (mid + ho), R)
        return f

    def hs_points(self):
        """ドライブシャフトの内側（デフの出力）と外側（ハブ）の継手の中心。"""
        hi = np.array([self.side * DIFF_HALF, self.WC[1], DIFF_Z])
        ho = self.WC + np.array([-self.side * HS_OUT, 0.0, 0.0])
        return hi, ho


# ---- 全体の設計 -----------------------------------------------------------------------
def design_car():
    kins = dict(f=CornerKin("f"), r=CornerKin("r"))
    # 静止荷重（前後の配分で決める）→ タイヤのたわみ → 車輪の中心の高さ
    loads = dict(f=M_TOTAL * G * FRONT_SHARE / 2, r=M_TOTAL * G * (1 - FRONT_SHARE) / 2)
    wc_y = {a: TIRE[a]["R"] - loads[a] / KZ for a in "fr"}
    corners = {n: Corner(n, kins[n[0]], wc_y[n[0]]) for n in CORNERS}
    des = {a: kins[a].design(loads[a], RIDE_HZ[a], ARB_WHEEL[a]) for a in "fr"}

    # エンジンの動く部品の質量（v6_engine.xml から）
    v6 = ET.parse(V6_XML).getroot()
    engine_moving = 0.0
    engine_moment = np.zeros(3)
    for b in v6.find("worldbody").findall("body"):
        if b.get("name") == "block":
            continue
        m = float(b.get("mass", "0") or 0)
        g = b.find("geom")
        if g is not None:
            m = float(g.get("mass", "0"))
        p = np.array([float(x) for x in b.get("pos").split()]) + ENGINE_OFFSET
        engine_moving += m
        engine_moment += m * p

    # 車体以外の質量と重心のモーメント
    m_other = 0.0
    mom = np.zeros(3)
    for c in corners.values():
        fr = c.frames()
        for k, mk in c.kin.masses().items():
            pos = fr[k][0] if k in fr else c.WC
            m_other += mk
            mom += mk * pos
        if c.axle == "r":
            m_other += M_HALFSHAFT
            mom += M_HALFSHAFT * fr["hs_in"][0]
    block_pos = CRANK.copy()
    rack_pos = np.array([0.0, corners["fr"].hp("TI")[1], corners["fr"].hp("TI")[2]])
    prop_pos = np.array([0.0, PROP_Y, 0.5 * (AT_END_Z + DIFF_Z - 0.18)])
    for m, p in ((BLOCK_MASS, block_pos), (M_RACK, rack_pos), (M_PROP, prop_pos)):
        m_other += m
        mom += m * p
    m_other += engine_moving
    mom += engine_moment
    m_chassis = M_TOTAL - m_other
    # 重心の前後: 前輪の荷重の割合が FRONT_SHARE になる位置（横は 0、高さは CHASSIS_Y）
    z_cg = ZR - FRONT_SHARE * WB
    zc = (M_TOTAL * z_cg - mom[2]) / m_chassis
    chassis_pos = np.array([0.0, CHASSIS_Y, zc])
    y_cg = (mom[1] + m_chassis * CHASSIS_Y) / M_TOTAL
    return dict(kins=kins, corners=corners, des=des, loads=loads, wc_y=wc_y,
                m_chassis=m_chassis, chassis_pos=chassis_pos, y_cg=y_cg, z_cg=z_cg,
                block_pos=block_pos, rack_pos=rack_pos, prop_pos=prop_pos,
                engine_moving=engine_moving)


def report(car):
    print(f"chassis mass {car['m_chassis']:.1f} kg at {car['chassis_pos']}, "
          f"engine moving parts {car['engine_moving']:.1f} kg")
    print(f"center of gravity: y {car['y_cg']:.3f} m, z {car['z_cg']:.3f} m")
    for a in "fr":
        d = car["des"][a]
        print(f"[{a}] load {car['loads'][a]:.0f} N/wheel, wheel center y {car['wc_y'][a]:.4f}, "
              f"MR {d['mr']:.3f}, wheel rate {d['k_wheel'] / 1000:.1f} kN/m, "
              f"spring {d['k_spring'] / 1000:.1f} kN/m (preload {d['fs']:.0f} N, rest "
              f"{d['rest']:.4f} / len {d['l0']:.4f}), damper {d['c_damper']:.0f} N s/m, "
              f"ARB {d['k_arb']:.0f} N m/rad, sprung {d['m_sprung']:.0f} kg, unsprung "
              f"{d['m_unsprung']:.1f} kg" + (f", rack {d['g_rack']:.4f} m/rad" if d['g_rack'] else ""))
        for row in car["kins"][a].sweep():
            print("    travel %+4d mm  camber %+6.2f  toe %+6.2f" % row)


# ---- XML ------------------------------------------------------------------------------
def fmt(*v):
    out = []
    for x in v:
        x = float(x)
        if abs(x) < 5e-7:
            x = 0.0
        s = f"{x:.5f}".rstrip("0").rstrip(".")
        out.append("0" if s in ("-0", "") else s)
    return " ".join(out)


def vec(e, key):
    return np.array([float(x) for x in e.get(key).split()])


def sub(parent, tag, **attrs):
    e = ET.SubElement(parent, tag)
    for k, v in attrs.items():
        e.set(k.rstrip("_"), str(v))
    return e


def formula(parent, name, text):
    f = sub(parent, "formula", name=name)
    for line in text.rstrip("\n").split("\n"):
        sub(f, "source", line=line)
    return f


def read_text(name):
    with open(os.path.join(HERE, name), encoding="utf-8") as f:
        return f.read()


def adapt_combustion(lines, v6_root):
    """v6 の combustion の式を、走る車の上で使えるように直す。

    * アクセルは制御器の変数 var:throttle（driver が書く）
    * 見出し「力の掛け先」の段を差し替える: ピストンへの力はピストンのローカル（lfy = シリンダの軸の
      向き）で掛け、同じ大きさの反力をブロック（ヘッド）へ返す（ワールドの向きで掛けると、車が向きを
      変えたときに力が車体と一緒に回らない / 反力が無いと燃焼の力が車を押してしまう）。摩擦のトルクも
      クランクのローカルで掛け、反トルクをブロックへ
    """
    heads = [i for i, l in enumerate(lines) if l.startswith("# ----")]
    start = next(i for i in heads if "力の掛け先" in lines[i])
    end = next(i for i in heads if i > start)
    out = lines[:start] + engine_reaction_lines(v6_root) + [""] + lines[end:]
    return [l.replace("param:throttle", "var:throttle") for l in out]


def engine_reaction_lines(v6_root):
    """筒内圧の力をピストンのローカルで掛け、反力をブロックへ（ブロックのローカル）。"""
    bores = {}
    for j in v6_root.find("equality").findall("joint"):
        n = j.get("name")
        if n.startswith("bore"):
            bores[int(n[4:])] = (vec(j, "anchor") - V6_CRANK, unit(vec(j, "axis")))
    L = ["# ---- 力の掛け先: ピストンのローカルの -Y（シリンダの軸の内向き）へ F、同じ大きさの反力を",
         "# ブロック（シリンダヘッド）へ。軸はクランクの中心線を通るので、ブロックの中心（= クランクの",
         "# 中心）まわりのモーメントは z × F u（u = シリンダの軸の向き、z = 気筒の前後の位置）。",
         "for i in 1, 2, 3, 4, 5, 6",
         "  body:piston{i}.lfy = -F{i}",
         "end"]
    fx, fy, tx, ty = [], [], [], []
    for i in range(1, 7):
        p, u = bores[i]
        fx.append(f"{u[0]:+.6f} * F{i}")
        fy.append(f"{u[1]:+.6f} * F{i}")
        tx.append(f"{-p[2] * u[1]:+.7f} * F{i}")
        ty.append(f"{p[2] * u[0]:+.7f} * F{i}")
    L.append("body:block.lfx = " + " ".join(fx))
    L.append("body:block.lfy = " + " ".join(fy))
    L.append("body:block.ltx = " + " ".join(tx))
    L.append("body:block.lty = " + " ".join(ty))
    L += ["# 機械損失（摩擦）をクランクへ、反トルクをブロックへ",
          "T_drag = -T_fric * clamp(w * 0.5, -1, 1)",
          "body:crank.ltz = T_drag",
          "body:block.ltz = -T_drag"]
    return L


def chassis_text(car):
    des = car["des"]
    text = read_text("chassis.txt")
    return (text.replace("{KZ}", f"{KZ:.0f}").replace("{CZ}", f"{CZ:.0f}")
                .replace("{CPX_F}", f"{TREAD_X * TIRE['f']['W']:.0f}").replace("{CPX_R}", f"{TREAD_X * TIRE['r']['W']:.0f}")
                .replace("{CPY_F}", f"{TREAD_Y * TIRE['f']['W']:.0f}").replace("{CPY_R}", f"{TREAD_Y * TIRE['r']['W']:.0f}")
                .replace("{FZ0}", f"{FZ0:.0f}").replace("{SX}", f"{SIGMA_X}")
                .replace("{SA}", f"{SIGMA_A}").replace("{CRR}", f"{CRR}")
                .replace("{KARB_F}", f"{des['f']['k_arb']:.0f}")
                .replace("{KARB_R}", f"{des['r']['k_arb']:.0f}")
                .replace("{CDA}", f"{CDA}").replace("{CD}", f"{CD}")
                .replace("{AREA}", f"{FRONTAL_AREA}").replace("{RHO}", f"{RHO}")
                .replace("{WB}", f"{WB}")
                .replace("{R_TIRE}", f"{TIRE['f']['R']:.3f}").replace("{TRACK_F}", f"{TRACK['f']}")
                .replace("{R_F}", f"{TIRE['f']['R']:.4f}").replace("{R_R}", f"{TIRE['r']['R']:.4f}")
                .replace("{BRAKE_F}", f"{BRAKE['f']:.0f}").replace("{BRAKE_R}", f"{BRAKE['r']:.0f}")
                .replace("{HANDBRAKE}", f"{HANDBRAKE:.0f}")
                .replace("{R_REAR}", f"{car['wc_y']['r']:.4f}")
                .replace("{LR}", f"{ZR - car['chassis_pos'][2]:.4f}").replace("{TRACK_R}", f"{TRACK['r']}"))


def driver_text(car):
    t = read_text("driver.txt")
    return t.replace("{RACK_GAIN}", f"{car['des']['f']['g_rack']:.5f}")


HEADER = """フェアレディ Z（RZ34、9AT）相当の車: エンジン → AT → プロペラシャフト → 終減速とデフ →
     ドライブシャフト → 車輪 → タイヤ → 路面を全部 Chrono の中でつないだ「走る車」。
     samples/rz34/gen.py が作った文書（寸法・質量・ばねはそちらが唯一の定義。手で直すより
     gen.py を直して作り直す。部品のメッシュは samples/rz34/meshes.py）。

     エンジン   … v6_engine.xml の V6（VR30DDTT 相当）の機構と燃焼・動弁の式をそのまま車体へ
                  載せたもの。ワールドに留めていたジョイントは全部エンジンブロック（block）へ、
                  ブロックは車体（chassis）へ weld。ピストンへの筒内圧の力はピストンのローカルで
                  掛け、同じ大きさの反力をブロックへ返す（燃焼の反トルクで車体がロールする）。
     AT         … JATCO JR913E（<control> の <transmission>）。入力軸はクランクの剛体に直結
                  （input="body"）、ケースは車体の回転に結ぶ（<output case="chassis">）。出力は
                  load="axle": 傘歯車の終減速 3.133（反トルクは車体へ）→ デフ（遊星 + LSD の
                  クラッチ、LSD の値は仮定）→ 左右のドライブシャフト（ねじりばね）→ 後輪の剛体。
     サスペンション … 前はダブルウィッシュボーン（A アーム = hinge + ball、タイロッド =
                  universal + ball、コイルオーバー = universal + slide + ball + spring）で、
                  タイロッドはステアリングラック（rack、車体へ slide の位置モータ）へ。後ろは
                  ダブルウィッシュボーンを元にしたマルチリンク（実車と同じ形）: アッパー A アーム
                  + 前後 2 本のロアリンク（車体側 universal・ナックル側 ball、コイルは後ろの
                  スプリングリンクに載る）+ 車体に留めたトーコントロールリンク。スタビライザは
                  制御器 chassis が前はロアアーム、後ろはアッパーアームへトルクで掛ける。
     タイヤ     … 計算式の関数ファイル assets/formulas/lib/tire.fml（接地面の摩擦 =
                  ブラシモデル: つぶれ量から接地面の長さと圧力を出し、食いつく部分は静摩擦・滑る部分は
                  動摩擦。緩和長・荷重感度、路面は y = 0 の平面。摩擦係数は制御盤の mu_f / mu_r /
                  mu_slide / mu）を chassis の式が 4 本
                  呼んで、車輪の剛体へ力とトルクを掛ける。車輪には当たり判定が無い（路面との
                  接触はこの式だけ）。車体の床下には見えない当たり判定の箱がある（腹を擦る）。
                  見た目は車輪の剛体のソフトタイヤ（<softtire>。255/40R19・275/35R19 の断面、
                  空気圧 240 kPa）: 接地で潰れてサイドウォールが膨らみ、chassis の式が出す路面の
                  力（var:tire_<輪>.x/y/z）で接地面がリムに対して横・前後へずれる（物理には力を返さない）。
     ブレーキ   … chassis の式が車輪とナックルの間にトルク（容量は前 3500・後 2500 N m = グリップより
                  大きく、限界は ABS が決める。ハンドブレーキは後輪）。
     運転支援（制御盤のスイッチ。どれも既定で入り）:
       ABS        … 車速 2 m/s 以上で、その輪のスリップ比が -0.12 を超えたらブレーキを緩める。
       TCS        … 後輪のスリップ比（周速と車速の差）を 0.12 に保つようにエンジンへのアクセルを PI で絞る
                    （driver）。変速中は TCU のトルク要求にも従う。
       VDC        … 舵角と車速から目標のヨーレート（定常円 + 弱アンダー、摩擦で頭打ち）を出し、
                    実際のヨーレートとの差・横滑り角が大きすぎる分を打ち消すヨーモーメントを
                    4 輪の個別のブレーキで作る（オーバーステア = 外側の前輪、アンダーステア =
                    内側の後輪）。働いている間はエンジンへのアクセルも絞る。
       ブレーキ LSD … 後輪の片側が空転したら（左右の速さの差から旋回ぶんを引いた残りが 1 m/s 超）、
                    空転している側にブレーキを掛けて、デフを通して反対側へ駆動力を回す。
       「左の車輪の路面の摩擦」（mu_left）を下げると片側だけ滑りやすい路面（μ スプリット）になる。

     運転（シミュレート中、どのカメラのページからでも）: W = アクセル、S = ブレーキ、A / D =
     ハンドル、Space = ハンドブレーキ（ゲームパッドも可。式は drive:<量> で読む）。セレクタ
     （P R N D M）と M レンジの段は制御盤のパラメータ。制御盤の「運転のしかた」で 全開加速
     （ローンチコントロール = 2 秒ブレーキを踏んだままアクセル全開で回転を launch_rpm に保ってから発進。
     「cruise_kmh でフルブレーキ」を入れると、その車速でフルブレーキして止まる）/ 一定速 /
     定常円旋回 / 実車の記録の再生（表 obd = 実車の OBD の CSV の車速に合わせて走る。デジタルツインの
     試験。samples/rz34/twin.py と docs/dev/rz34-twin.md）の自動運転もできる。カメラ: Camera 1 = 車の後ろを追う（follow_car）、
     Camera 2 = 車に付いて回る（矢印キーで回り込める。マウスで回すなら camera_control を付ける）。

     物理は v6_engine.xml と同じ 240 Hz × 16 サブステップ = 3840 Hz（6800 rpm のクランク）。
     反復回数は 80（50 だとスピンのような大きな力のときにソルバが収束しきらず、車輪が振動して
     破綻した）。ボディ約 75・ジョイント約 90 なので実時間の約 0.2 倍で回る（制御器の時刻は物理の
     時刻なので結果は同じ。オーバーレイの speed が実時間との比）。"""


def build_xml(car):
    v6 = ET.parse(V6_XML).getroot()
    corners = car["corners"]
    des = car["des"]

    root = ET.Element("wizengine", model="rz34", version="4")
    sub(root, "option", gravity="0 -9.81 0", rate="240", substeps="16", iterations="80",
        envelope="0.002", recovery="10", friction="0.9", restitution="0", lineardamping="0",
        angulardamping="0", sleeping="false", solver="bb")
    vis = sub(root, "visual")
    sub(vis, "quality", shadowMap="2048", cascades="3", shadow="pcss", contactShadows="true",
        msaa="4", taa="false", fxaa="true")
    sub(vis, "postprocess", enabled="true", ssao="true", ssaoIntensity="1", bloom="0.04",
        ssr="false", dof="0", dofBlur="1", vignette="0.2")

    asset = sub(root, "asset")
    # ---- 計算式
    formula(asset, "driver", driver_text(car))
    v6f = {f.get("name"): [s.get("line") for s in f.findall("source")]
           for f in v6.find("asset").findall("formula")}
    formula(asset, "valvetrain", "\n".join(l.replace("param:throttle", "var:throttle")
                                           for l in v6f["valvetrain"]))
    formula(asset, "combustion", "\n".join(adapt_combustion(v6f["combustion"], v6)))
    formula(asset, "chassis", chassis_text(car))
    # ---- メッシュとプレハブ（エンジンは v6 のもの）
    for m in v6.find("asset").findall("mesh"):
        if m.get("name") == "v6_stand":
            continue
        asset.append(copy.deepcopy(m))
    car_meshes = ["chassis", "body", "at_case", "propshaft", "rack"]
    for n in CORNERS:
        car_meshes += [f"{k}_{n}" for k in corners[n].frames()]
    for name in car_meshes:
        sub(asset, "mesh", name=f"rz_{name}", file=f"{MESH_DIR}/{name}.glb", scale="1")
    for p in v6.find("asset").findall("prefab"):
        p = copy.deepcopy(p)
        if p.get("name") == "engine_block":
            for part in list(p):
                if part.get("name") == "stand":
                    p.remove(part)
            sub(p, "part", name="at_case", type="mesh", mesh="rz_at_case", size="1 1 1")
        asset.append(p)

    def mesh_prefab(name, mesh, extra=()):
        pf = sub(asset, "prefab", name=name)
        sub(pf, "part", name="mesh", type="mesh", mesh=mesh, size="1 1 1")
        for e in extra:
            sub(pf, "part", **e)

    # 車体: フレーム・内装・ボディの外形（見た目）と、床下の見えない当たり判定の箱
    cpos = car["chassis_pos"]
    floor_c = np.array([0.0, 0.17, 0.0]) - cpos
    mesh_prefab("chassis", "rz_chassis", [
        dict(name="body", type="mesh", mesh="rz_body", size="1 1 1"),
        dict(name="floor_hit", type="box", pos=fmt(*floor_c), size="1.3 0.08 3.6",
             collide="true", visible="false", rgba="0.2 0.2 0.2 1"),
    ])
    mesh_prefab("propshaft", "rz_propshaft")
    mesh_prefab("rack", "rz_rack")
    for n in CORNERS:
        for k in corners[n].frames():
            mesh_prefab(f"{k}_{n}", f"rz_{k}_{n}")
    sub(asset, "event", name="follow_car", file="events/follow_car.xml")
    # 車に付いて回るカメラ（Camera 2）。方位は決めない（後ろへ回るは繋いでいない）
    ev = sub(asset, "event", name="orbit_car")
    sub(ev, "node", id="1", type="onUpdate", pos="40 60")
    sub(ev, "node", id="2", type="cameraLookAt", pos="300 20", target="2", other="-1",
        height="0.1")
    sub(ev, "node", id="3", type="cameraOrbit", pos="300 140", target="2", distance="5.5",
        elevation="12")
    sub(ev, "wire", from_="1", to="2")
    sub(ev, "wire", from_="1", to="3")
    # 路面の目印（センターラインの破線と 100 m ごとの横線）
    pf = sub(asset, "prefab", name="track_marks")
    for i, z in enumerate(np.arange(-12.0, -600.0, -6.0)):
        sub(pf, "part", name=f"dash{i}", type="box", pos=fmt(0, 0.002, z), size="0.12 0.004 3",
            rgba="0.85 0.85 0.8 1", roughness="0.8")
    for i, z in enumerate(np.arange(0.0, -601.0, -100.0)):
        sub(pf, "part", name=f"line{i}", type="box", pos=fmt(0, 0.002, z), size="8 0.004 0.25",
            rgba="0.9 0.75 0.1 1", roughness="0.8")

    # ---- ワールド
    wb = sub(root, "worldbody")
    sub(wb, "environment", hdr="env/ocean_sky.hdr", intensity="30000", skybox="true")
    sub(wb, "ground", size="800", visual="400", texture="textures/ground.png", tile="3",
        rgba="0.55 0.56 0.58 1", roughness="0.85")
    sub(wb, "light", name="sun", type="sun", pos="0 10 0", euler="45 -140 0",
        diffuse="1 0.96 0.9 1", intensity="100000", castshadow="true")
    sub(wb, "camera", name="cam0", target=fmt(0, 0.5, 0), azimuth="140", elevation="18",
        radius="6.5")
    sub(wb, "camera", name="cam1", target=fmt(0, 0.8, 0), azimuth="0", elevation="14",
        radius="9")
    sub(wb, "camera", name="cam2", target=fmt(0, 0.4, 0), azimuth="215", elevation="12",
        radius="5.5")

    def body(name, pos, R=None, mass=None, prefab=None, inertia=None, fixed=False, comment=None):
        if comment:
            wb.append(ET.Comment(" " + comment + " "))
        b = sub(wb, "body", name=name, pos=fmt(*pos))
        if R is not None:
            e = euler_deg(R)
            if np.max(np.abs(e)) > 1e-4:
                b.set("euler", fmt(*e))
        if fixed:
            b.set("fixed", "true")
        if mass is not None:
            b.set("mass", f"{mass:g}")
        if inertia is not None:
            b.set("inertia", fmt(*inertia))
        if prefab:
            sub(b, "prefab", name=prefab)
        return b

    ch = body("chassis", cpos, mass=round(car["m_chassis"], 2), prefab="chassis",
              inertia=CHASSIS_INERTIA, comment="車体（ばね上の残り）。重心 = 原点")
    sub(ch, "event", name="follow_car")
    sub(ch, "event", name="orbit_car")
    body("track", np.zeros(3), fixed=True, mass=1, prefab="track_marks",
         comment="路面の目印（見た目だけ）")
    # エンジン（v6_engine.xml の剛体を平行移動）
    for b in v6.find("worldbody").findall("body"):
        b = copy.deepcopy(b)
        p = vec(b, "pos") + ENGINE_OFFSET
        b.set("pos", fmt(*p))
        if b.get("name") == "block":
            b.attrib.pop("fixed", None)
            b.set("mass", f"{BLOCK_MASS:g}")
        wb.append(b)
    for tag in ("emitter", "audiosource"):
        for e in v6.find("worldbody").findall(tag):
            wb.append(copy.deepcopy(e))
    body("rack", car["rack_pos"], mass=M_RACK, prefab="rack",
         comment="ステアリングラック（車体へ slide の位置モータ。目標は driver の式）")
    body("propshaft", car["prop_pos"], mass=M_PROP, prefab="propshaft",
         comment="プロペラシャフト（見た目: AT の出力軸の回転で回す速度モータ）")
    for n in CORNERS:
        c = corners[n]
        masses = dict(c.kin.masses())
        masses.pop("hs_out", None)
        for k, (pos, R) in c.frames().items():
            m = M_HALFSHAFT if k in ("hs_in", "hs_out") else masses[k]
            b = body(f"{k}_{n}", pos, R, mass=m, prefab=f"{k}_{n}",
                     inertia=WHEEL_INERTIA if k == "wheel" else None)
            if k == "wheel":
                # タイヤはホイールのモデルに入れず、変形するソフトタイヤで描く。
                t = TIRE[c.axle]
                sub(b, "softtire", radius=f"{t['R']:.4f}", width=f"{t['W']:.3f}",
                    rimradius=f"{RIM_R:.4f}", rimwidth=f"{RIM_W[c.axle]:.4f}",
                    force=f"tire_{n}", segments=str(SOFT_TIRE["segments"]),
                    rows=str(SOFT_TIRE["rows"]), sidewall=str(SOFT_TIRE["sidewall"]))

    # ---- ジョイント
    eq = sub(root, "equality")

    def joint(name, type_, b1, b2, anchor, axis=None, **kw):
        j = sub(eq, "joint", name=name, type=type_, body1=b1, body2=b2, anchor=fmt(*anchor))
        if axis is not None:
            j.set("axis", fmt(*unit(axis)))
        for k, v in kw.items():
            j.set(k, str(v))
        return j

    for j in v6.find("equality").findall("joint"):
        j = copy.deepcopy(j)
        j.set("anchor", fmt(*(vec(j, "anchor") + ENGINE_OFFSET)))
        if j.get("body2") == "world":
            j.set("body2", "block")
        eq.append(j)
    joint("engine_mount", "weld", "block", "chassis", car["block_pos"])
    joint("rack", "slide", "rack", "chassis", car["rack_pos"], (1, 0, 0),
          motor="position", target="0")
    joint("propshaft", "hinge", "propshaft", "chassis", car["prop_pos"], (0, 0, 1),
          motor="speed", target="0")
    for n in CORNERS:
        c = corners[n]
        d = des[c.axle]
        h = {k: c.hp(k) for k in c.kin.h}
        fr = c.frames()
        kp = unit(h["UBJ"] - h["LBJ"])
        sd = unit(h["CU"] - h["CL"])
        tr = unit(h["TO"] - h["TI"])
        joint(f"upper_pivot_{n}", "hinge", f"upper_arm_{n}", "chassis", h["UP"], (0, 0, 1))
        joint(f"upper_ball_{n}", "ball", f"upright_{n}", f"upper_arm_{n}", h["UBJ"], kp)
        if c.kin.multilink:
            # ロアリンク 2 本: 車体側 universal（自分の軸まわりの回転を止める = 冗長な自由度を
            # 残さない）・ナックル側 ball。アッパー A アーム（2）+ ロア 2 本（1 + 1）+ トー
            # コントロールリンク（1）= ナックルの 5 自由度を止める = 残りは上下の 1 つ。
            for k, pi, po in (("lower_front", "LFI", "LFO"), ("lower_rear", "LRI", "LRO")):
                ld = unit(h[po] - h[pi])
                joint(f"{k}_inner_{n}", "universal", f"{k}_{n}", "chassis", h[pi], ld)
                joint(f"{k}_outer_{n}", "ball", f"{k}_{n}", f"upright_{n}", h[po], ld)
        else:
            joint(f"lower_pivot_{n}", "hinge", f"lower_arm_{n}", "chassis", h["LP"], (0, 0, 1))
            joint(f"lower_ball_{n}", "ball", f"upright_{n}", f"lower_arm_{n}", h["LBJ"], kp)
        joint(f"tie_rod_inner_{n}", "universal", f"tie_rod_{n}",
              "rack" if c.axle == "f" else "chassis", h["TI"], tr)
        joint(f"tie_rod_outer_{n}", "ball", f"tie_rod_{n}", f"upright_{n}", h["TO"], tr)
        joint(f"hub_{n}", "hinge", f"wheel_{n}", f"upright_{n}", c.WC, (1, 0, 0))
        tube_c, rod_c = fr["shock_rod"][0], fr["shock_body"][0]
        joint(f"strut_top_{n}", "universal", f"shock_rod_{n}", "chassis", h["CU"], sd)
        joint(f"strut_slide_{n}", "slide", f"shock_body_{n}", f"shock_rod_{n}",
              0.5 * (tube_c + rod_c), sd)
        joint(f"strut_bottom_{n}", "ball", f"shock_body_{n}",
              f"lower_rear_{n}" if c.kin.multilink else f"lower_arm_{n}", h["CL"], sd)
        joint(f"coil_{n}", "spring", f"shock_body_{n}", f"shock_rod_{n}", tube_c, sd,
              distance=f"{d['rest']:.5f}", stiffness=f"{d['k_spring']:.0f}",
              damping=f"{d['c_damper']:.0f}")
        if c.axle == "r":
            hi, ho = c.hs_points()
            hd = unit(ho - hi)
            joint(f"hs_inner_{n}", "universal", f"hs_in_{n}", "chassis", hi, hd)
            joint(f"hs_slide_{n}", "slide", f"hs_out_{n}", f"hs_in_{n}", 0.5 * (hi + ho), hd)
            joint(f"hs_outer_{n}", "ball", f"hs_out_{n}", f"upright_{n}", ho, hd)

    sub(root, "events")  # 空の節 = 既定の掴み（pickup）も付けない

    # ---- 制御
    ctl = sub(root, "control")
    for f in ("driver", "valvetrain", "combustion", "chassis"):
        sub(ctl, "controller", formula=f, period="0")
    P = [
        dict(name="program", value="0", min="0", max="4", step="1", label="運転のしかた",
             options="手動（キー・パッド）|全開加速|一定速|定常円旋回|実車の記録の再生"),
        dict(name="shifter", value="3", min="0", max="4", step="1", label="セレクタ",
             options="P|R|N|D|M"),
        dict(name="at_manual", value="1", min="1", max="9", step="1", label="M レンジの段"),
        dict(name="cruise_kmh", value="60", min="5", max="250", step="5",
             label="一定速 / 定常円の車速 (km/h)"),
        dict(name="steer_cmd", value="0.3", min="-1", max="1", step="0.05",
             label="定常円のハンドル（+ = 左）"),
        dict(name="tcs", value="1", min="0", max="1", step="1",
             label="トラクションコントロール"),
        dict(name="abs", value="1", min="0", max="1", step="1", label="ABS"),
        dict(name="vdc", value="1", min="0", max="1", step="1", label="VDC（横滑り防止）"),
        dict(name="blsd", value="1", min="0", max="1", step="1", label="ブレーキ LSD"),
        dict(name="mu_f", value=f"{MU['f']}", min="0.1", max="2", step="0.05", label="タイヤと路面の摩擦係数（前輪、静摩擦）"),
        dict(name="mu_r", value=f"{MU['r']}", min="0.1", max="2", step="0.05", label="タイヤと路面の摩擦係数（後輪、静摩擦）"),
        dict(name="mu_slide", value=f"{MU_SLIDE}", min="0.3", max="1", step="0.05", label="速く滑ったときの摩擦（動摩擦 ÷ 静摩擦）"),
        dict(name="mu", value="1", min="0.1", max="1", step="0.05", label="路面の摩擦の倍率（濡れ 0.7・雪 0.25）"),
        dict(name="mu_left", value="1", min="0.1", max="1", step="0.05",
             label="左の車輪の路面の摩擦（倍率。μ スプリットの試験）"),
        dict(name="launch_rpm", value="1500", min="800", max="3000", step="100",
             label="全開加速: ローンチコントロールで保つ回転 (rpm)"),
        dict(name="launch_stop", value="0", min="0", max="1", step="1",
             label="全開加速: cruise_kmh でフルブレーキ"),
        dict(name="obd_stop", value="0", min="0", max="1", step="1",
             label="実車の記録の再生: 最後まで流したら止める"),
    ]
    for p in P:
        sub(ctl, "param", **p)
    for p in v6.find("control").findall("param"):
        if p.get("name") in ("torque_limit", "boost", "turbo_inertia", "intercooler", "afr",
                             "ambient", "flame", "ignition_sound"):
            ctl.append(copy.deepcopy(p))
    charts = [
        ("実車の記録の再生: 車速 (km/h) モデル・記録", "driver/scope:speed_kmh driver/scope:obd_speed_kmh", 60),
        ("実車の記録の再生: エンジン回転数 (rpm) モデル・記録", "driver/scope:rpm driver/scope:obd_rpm", 60),
        ("車速 (km/h): 車体と後輪の回転から", "chassis/scope:speed_kmh driver/scope:wheel_kmh", 30),
        ("エンジン回転数・タービン回転数 (rpm) と段", "driver/scope:rpm driver/scope:turbine_rpm driver/scope:gear_x1000", 30),
        ("ペダル・エンジンへのアクセル（TCS 後）・ブレーキ", "driver/scope:pedal driver/scope:throttle driver/scope:brake", 30),
        ("スロットル (%): OBD の絶対スロットル位置の目盛り（閉 11.4・全開 約 50）", "driver/scope:throttle_obd_pct", 30),
        ("ハンドル（前輪の舵角、度）", "driver/scope:steer_deg", 30),
        ("出力軸トルク (N m)・車軸 (kN m)・ロックアップ", "driver/scope:output_Nm driver/scope:axle_kNm driver/scope:lockup", 30),
        ("後輪の回転数 (rpm) 左右・LSD (N m)", "driver/scope:wheel_l_rpm driver/scope:wheel_r_rpm driver/scope:lsd_Nm", 30),
        ("前後・横の加速度 (G)", "chassis/scope:ax_g chassis/scope:ay_g", 30),
        ("接地荷重 (N)", "chassis/scope:Fz_fl_N chassis/scope:Fz_fr_N chassis/scope:Fz_rl_N chassis/scope:Fz_rr_N", 30),
        ("使っている摩擦（路面に沿う力 ÷ 接地荷重）", "chassis/scope:use_fl chassis/scope:use_fr chassis/scope:use_rl chassis/scope:use_rr", 30),
        ("接地面で滑っている割合 (%)", "chassis/scope:slide_fl_pct chassis/scope:slide_fr_pct chassis/scope:slide_rl_pct chassis/scope:slide_rr_pct", 30),
        ("スリップ比（後輪）", "chassis/scope:slip_rl chassis/scope:slip_rr", 30),
        ("滑り角 (度)", "chassis/scope:alpha_fl_deg chassis/scope:alpha_fr_deg chassis/scope:alpha_rl_deg chassis/scope:alpha_rr_deg", 30),
        ("ロール・ピッチ (度)", "chassis/scope:roll_deg chassis/scope:pitch_deg", 30),
        ("ヨーレート (度/s): 実際と VDC の目標・横滑り角 (度)", "chassis/scope:yaw_rate_dps chassis/scope:yaw_ref_dps chassis/scope:beta_deg", 30),
        ("VDC のヨーモーメント (N m)・ブレーキ LSD の空転 (m/s)", "chassis/scope:vdc_Nm chassis/scope:blsd_spin", 30),
        ("吸気圧・目標過給圧 (bar 絶対圧)", "combustion/scope:boost_bar combustion/scope:target_bar", 30),
        ("筒内圧 (bar、1 番 / 4 番)", "combustion/scope:p1_bar combustion/scope:p4_bar", 0.2),
    ]
    for t, s, span in charts:
        sub(ctl, "chart", title=t, signals=s, span=f"{span:g}")
    # 実車の記録（obd_log.py の CSV）。付けてあるのはモデル自身の出力から作った見本（twin.py --make-sample）で、
    # 実車の値ではない。自分の記録は制御盤の「表（CSV）」で差し替えるか、twin.py に渡す
    sub(ctl, "table", name="obd", file="data/rz34_obd_sample.csv", time="time")
    # AT: v6_engine.xml の JR913E を写して、出力を axle にする
    tr = copy.deepcopy(v6.find("control").find("transmission"))
    tr.set("load", "axle")
    o = tr.find("output")
    for k in ("mass", "wheelInertia", "crr", "cda", "rho", "brake"):
        o.attrib.pop(k, None)
    o.set("wheelRadius", f"{car['wc_y']['r']:.4f}")
    o.set("stiffness", "8000")
    o.set("damping", "40")
    o.set("case", "chassis")
    o.set("left", "wheel_rl")
    o.set("right", "wheel_rr")
    o.set("axle", "-1 0 0")
    o.set("diffInertia", "0.05")
    o.set("sideInertia", "0.01")
    o.set("lsdPreload", "40")
    o.set("lsdLock", "0.25")
    # 全開の上げ変速のトルクダウン（イナーシャ相）: 4 割では落ちるエンジンの回転の慣性のトルクで
    # 後輪が空転した（スリップ比 0.5）ので 6 割に
    tr.find("shift").set("reduction", "0.6")
    ctl.append(tr)

    ET.indent(root, space="  ")
    body_xml = ET.tostring(root, encoding="unicode")
    return ('<?xml version="1.0" encoding="UTF-8"?>\n<!-- ' + HEADER + " -->\n" + body_xml + "\n")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--report", action="store_true")
    ap.add_argument("--write", action="store_true")
    ap.add_argument("--out", default=OUT)
    args = ap.parse_args()
    car = design_car()
    if args.report or not args.write:
        report(car)
    if args.write:
        with open(args.out, "w", encoding="utf-8", newline="\n") as f:
            f.write(build_xml(car))
        print("wrote", os.path.relpath(args.out))


if __name__ == "__main__":
    main()
