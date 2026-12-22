#!/usr/bin/env python3
"""テスラ Model 3 Performance（2024〜）相当の電気自動車のシーン（assets/scenes/model3.xml）を作る。

電池 → インバータ → 前後 2 つのモーター → 減速機（1 段固定）→ オープンデフ → ドライブシャフト →
車輪 → タイヤ → 路面。サスペンション・ステアリング・タイヤの組み方は samples/rz34/gen.py と同じ
（運動学・ばねの設計の関数をそのまま借り、寸法だけをここで差し替える）。違うのは駆動系:

  * 電池・モーター・駆動ユニット … 計算式の関数ファイル assets/formulas/lib/edrive.fml を powertrain.txt が呼ぶ
    （開回路電圧と内部抵抗 → 端子電圧、トルク一定 → 出力一定のモーター、損失、ローターの慣性、
    ドライブシャフトのねじれ）。車輪の剛体へトルク、反作用は車体へ。
  * 前輪にもドライブシャフト（コイルオーバーは車軸を避けて前へずらす）。

寸法・質量・ばね・電気の数値はこのファイルが唯一の定義（公表値か、無いものは仮定 = 下の注記）。

  python gen.py --report     # 設計値の表
  python gen.py --write      # assets/scenes/model3.xml
  （部品のメッシュは meshes.py。寸法を変えたら両方作り直す）
"""
import argparse
import importlib.util
import os
import xml.etree.ElementTree as ET

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, "..", ".."))
OUT = os.path.join(ROOT, "assets", "scenes", "model3.xml")
MESH_DIR = "models/model3"


def load_module(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


# rz34 の gen.py を自分専用の写しとして読み、寸法の定数を差し替える（rz34 の側には影響しない）
base = load_module("model3_base", os.path.join(HERE, "..", "rz34", "gen.py"))
G = base.G

# ---- 車の諸元（座標: +Y 上、+X 右、前 = -Z、原点 = ホイールベースの中央の路面）-----------------
# 公表値（諸元表サイト）: ホイールベース 2875 mm、トレッド 前 1584 / 後 1570 mm、全長 4720・全幅 1850・
# 全高 1431 mm、最低地上高 128 mm、車重 1851 kg、タイヤ 前 235/35R20（9J）・後 275/30R20（10J）、
# Cd 0.23、減速比 9.03、前 158 kW（誘導）・後 303 kW（永久磁石）、合計トルク 741 N m、電池 96 直列 46 並列・
# 約 78 kWh・357 V。仮定: 乗員 1 人 75 kg、前後の重量配分 48 : 52、重心高 0.46 m、前面投影面積。
WB = 2.875
ZF, ZR = -WB / 2, WB / 2
base.WB, base.ZF, base.ZR = WB, ZF, ZR
base.TRACK = TRACK = dict(f=1.584, r=1.570)
base.TIRE = TIRE = dict(f=dict(R=0.3363, W=0.235), r=dict(R=0.3365, W=0.275))
base.RIM_R = RIM_R = 0.2540                       # 20 インチ
base.RIM_W = RIM_W = dict(f=0.2286, r=0.2540)
SOFT_TIRE = dict(segments=64, rows=8, sidewall=4)
base.M_TOTAL = M_TOTAL = 1926.0
base.FRONT_SHARE = FRONT_SHARE = 0.48
CG_Y = 0.46
CHASSIS_INERTIA = (2250.0, 2500.0, 560.0)         # 車体の主慣性（ピッチ・ヨー・ロール、仮定）

# タイヤ（lib/tire.fml の引数。仮定）
base.KZ = KZ = 270000.0
base.CZ = CZ = 400.0
base.MU = MU = dict(f=1.20, r=1.25)
base.FZ0 = FZ0 = 4700.0
base.CRR = CRR = 0.010

# サスペンション（仮定。車重なりに硬め）
base.RIDE_HZ = dict(f=1.60, r=1.80)
base.DAMPING_RATIO = 0.32
base.ARB_WHEEL = dict(f=30000.0, r=20000.0)

BRAKE = dict(f=4000.0, r=2600.0)    # 1 輪の最大トルク (N m)。限界は ABS が決める
HANDBRAKE = 1800.0

CD = 0.23
FRONTAL_AREA = 2.22                 # 全幅 × 全高 × 0.84（仮定）
CDA = round(CD * FRONTAL_AREA, 4)
RHO = 1.2

# ---- 駆動系 -----------------------------------------------------------------------------
RATIO = 9.03
MOTOR = dict(f=dict(T=219.0, P=158000.0, J=0.045, kcu=0.30, kfe=0.6, kw=0.0003),   # 誘導
             r=dict(T=522.0, P=303000.0, J=0.060, kcu=0.085, kfe=1.2, kw=0.0005))  # 永久磁石
# 後ろのトルクは合計 741 − 前 219（前は同じ型のモーター 3D3 の値）。慣性と損失の係数は仮定
KINV = 0.012
WMAX = 2150.0                       # ローターの最高角速度 (rad/s)。最高速は driver が 262 km/h で絞る
VMAX = 262.0
KS, CS, ETA = 7000.0, 60.0, 0.975   # ドライブシャフト 1 本（仮定）・減速機の効率（仮定）
NS, QAH = 96, 218.0                 # 78 kWh / 357 V
R0, R1, TAU1 = 0.040, 0.020, 15.0   # パックの抵抗 (ohm、仮定)
VREF = 340.0                        # モーターの最大出力を出せる端子電圧（仮定）
IDIS, ICHG, PRGN = 1200.0, 450.0, 85000.0   # 放電 / 充電の最大電流 (A)・回生の最大電力 (W)、仮定
PAUX = 500.0
AREG = 2.0                          # 回生だけの減速度 (m/s^2)、仮定
VISUAL_SPIN = 0.05                  # ローターの見た目の回転の倍率
M_ROTOR = dict(f=9.0, r=12.0)

# ---- ハードポイント: 前もドライブシャフトが通るので、コイルオーバーを車軸の前へずらす ----------
HP_F = dict(base.HP["f"])
HP_F.update(CL=(-0.22, -0.14, -0.0933), CU=(-0.31, 0.47, -0.0933))
base.HP = HP = dict(f=HP_F, r=base.HP["r"])
DIFF_HALF, HS_OUT = 0.16, base.HS_OUT
MOTOR_Z = dict(f=-0.20, r=-0.21)    # モーターの軸（車軸からの前後のずれ。模式的な配置）
MOTOR_Y = 0.05
M_HALFSHAFT = base.M_HALFSHAFT

unit, fmt, sub, CORNERS = base.unit, base.fmt, base.sub, base.CORNERS


class Kin(base.CornerKin):
    """前輪にも外側のドライブシャフトの重さを足した運動学。"""

    def centers(self, s):
        c = super().centers(s)
        c["hs_out"] = s["wc"] + np.array([-HS_OUT * 0.5 - 0.15, 0, 0])
        return c

    def masses(self):
        m = super().masses()
        m["hs_out"] = M_HALFSHAFT
        return m


class Corner(base.Corner):
    def hs_points(self):
        hi = np.array([self.side * DIFF_HALF, self.WC[1], ZF if self.axle == "f" else ZR])
        return hi, self.WC + np.array([-self.side * HS_OUT, 0.0, 0.0])

    def frames(self):
        f = super().frames()
        hi, ho = self.hs_points()
        mid = 0.5 * (hi + ho)
        R = base.rot_from_to(np.array([1.0, 0, 0]), unit(ho - hi))
        f["hs_in"] = (0.5 * (hi + mid), R)
        f["hs_out"] = (0.5 * (mid + ho), R)
        return f


def design_car():
    kins = {a: Kin(a) for a in "fr"}
    loads = dict(f=M_TOTAL * G * FRONT_SHARE / 2, r=M_TOTAL * G * (1 - FRONT_SHARE) / 2)
    wc_y = {a: TIRE[a]["R"] - loads[a] / KZ for a in "fr"}
    corners = {n: Corner(n, kins[n[0]], wc_y[n[0]]) for n in CORNERS}
    des = {a: kins[a].design(loads[a], base.RIDE_HZ[a], base.ARB_WHEEL[a]) for a in "fr"}
    m_other, mom = 0.0, np.zeros(3)

    def add(m, p):
        nonlocal m_other, mom
        m_other += m
        mom = mom + m * np.asarray(p, float)

    for c in corners.values():
        fr = c.frames()
        for k, mk in c.kin.masses().items():
            add(mk, fr[k][0])
        add(M_HALFSHAFT, fr["hs_in"][0])
    ti = corners["fr"].hp("TI")
    rack_pos = np.array([0.0, ti[1], ti[2]])
    add(base.M_RACK, rack_pos)
    motor_pos = {a: np.array([-0.13, wc_y[a] + MOTOR_Y, (ZF if a == "f" else ZR) + MOTOR_Z[a]])
                 for a in "fr"}
    for a in "fr":
        add(M_ROTOR[a], motor_pos[a])
    m_ch = M_TOTAL - m_other
    cg = np.array([0.0, CG_Y, ZR - FRONT_SHARE * WB])
    chassis_pos = (M_TOTAL * cg - mom) / m_ch
    chassis_pos[0] = 0.0
    return dict(kins=kins, corners=corners, des=des, loads=loads, wc_y=wc_y, m_chassis=m_ch,
                chassis_pos=chassis_pos, y_cg=CG_Y, z_cg=cg[2], rack_pos=rack_pos,
                motor_pos=motor_pos, engine_moving=0.0)


base.design_car = design_car


# ---- 計算式 -----------------------------------------------------------------------------
def fill(name, **kw):
    with open(os.path.join(HERE, name), encoding="utf-8") as f:
        t = f.read().rstrip("\n") + "\n"
    for k, v in kw.items():
        t = t.replace("{" + k + "}", f"{v:.6g}" if isinstance(v, float) else str(v))
    return t


def corner_text(c):
    n, a = c.name, c.axle
    w = f"body:wheel_{n}"
    tmax = (f"(var:brake * {BRAKE[a]:.0f} + vdc_{n} + blsd_{n}) * abs_{n} + var:fric_{a} * abs_{n}" +
            (f" + var:handbrake * {HANDBRAKE:.0f}" if a == "r" else ""))
    return f"""
# ---- {n}
ax_{n}, ay_{n}, az_{n} = wheel_axis({w}.qw, {w}.qx, {w}.qy, {w}.qz)
fx_{n}, fy_{n}, fz_{n}, tx_{n}, ty_{n}, tz_{n}, Fz_{n}, kap_{n}, alpha_{n} = tire({w}.x, {w}.y, {w}.z, {w}.vx, {w}.vy, {w}.vz, {w}.wx, {w}.wy, {w}.wz, ax_{n}, ay_{n}, az_{n}, {TIRE[a]['R']:.4f}, KZ, CZ, MU_{a.upper()} * MU_ALL{' * MU_LEFT' if c.side < 0 else ''}, FZ0, KPK, APK, SX, SA, CRR)
abs_{n} = ratelimit(select(ABS_ON, clamp(1 - 10 * max(-kap_{n} - 0.12, 0), 0, 1), 1), 5, 50)
Tb_{n} = wheel_brake(joint:hub_{n}.rate, {tmax}, CB, KB)
# 車軸（右向き）まわりのトルク: ブレーキ − 駆動（前へ転がる向き = 負）
Tw_{n} = Tb_{n} - var:drive_{a}
{w}.fx = fx_{n}
{w}.fy = fy_{n}
{w}.fz = fz_{n}
var:tire_{n}.x = fx_{n}
var:tire_{n}.y = fy_{n}
var:tire_{n}.z = fz_{n}
{w}.tx = tx_{n} + Tw_{n} * ax_{n}
{w}.ty = ty_{n} + Tw_{n} * ay_{n}
{w}.tz = tz_{n} + Tw_{n} * az_{n}
body:upright_{n}.tx = -Tb_{n} * ax_{n}
body:upright_{n}.ty = -Tb_{n} * ay_{n}
body:upright_{n}.tz = -Tb_{n} * az_{n}
scope:Fz_{n}_N = Fz_{n}
scope:slip_{n} = kap_{n}
scope:alpha_{n}_deg = alpha_{n} * 180 / pi"""


def texts(car):
    des, wy = car["des"], car["wc_y"]
    driver = fill("driver.txt", VMAX=VMAX, RACK_GAIN=round(des["f"]["g_rack"], 5))
    mf, mr = MOTOR["f"], MOTOR["r"]
    # 車体の原点（速度を読む点）から前後の車軸までの距離
    zc = car["chassis_pos"][2]
    geo = dict(LF=round(zc - ZF, 4), LR=round(ZR - zc, 4), TRACK_F=TRACK["f"], TRACK_R=TRACK["r"])
    power = fill("powertrain.txt", RATIO=RATIO, JM_F=mf["J"], JM_R=mr["J"], KS=KS, CS=CS, ETA=ETA,
                 TF=mf["T"], PF=mf["P"], TR=mr["T"], PR=mr["P"], WMAX=WMAX, NS=NS, QAH=QAH, R0=R0,
                 R1=R1, TAU1=TAU1, VREF=VREF, IDIS=IDIS, ICHG=ICHG, PRGN=PRGN, PAUX=PAUX,
                 MASS=M_TOTAL, AREG=AREG, RWF=round(wy["f"], 4), RW=round(wy["r"], 4),
                 FSHARE=FRONT_SHARE, HL=round(CG_Y / WB, 4), KCU_F=mf["kcu"], KFE_F=mf["kfe"],
                 KW_F=mf["kw"], KCU_R=mr["kcu"], KFE_R=mr["kfe"], KW_R=mr["kw"], KINV=KINV,
                 VIS=VISUAL_SPIN, **geo)
    kw = dict(KZ=KZ, CZ=CZ, MU_F=MU["f"], MU_R=MU["r"], FZ0=FZ0, KPK=base.KPK, APK=base.APK,
              SX=base.SIGMA_X, SA=base.SIGMA_A, CRR=CRR, WB=WB, MU_REF=MU["f"],
              R_TIRE=round(wy["f"], 4), RWF=round(wy["f"], 4), RWR=round(wy["r"], 4),
              KARB_F=round(des["f"]["k_arb"]),
              KARB_R=round(des["r"]["k_arb"]), CD=CD, AREA=FRONTAL_AREA, CDA=CDA, RHO=RHO, **geo)
    chassis = (fill("chassis.txt", **kw) + "".join(corner_text(car["corners"][n]) for n in CORNERS)
               + "\n" + fill("chassis_tail.txt", **kw))
    return dict(driver=driver, powertrain=power, chassis=chassis)


HEADER = """テスラ Model 3 Performance（2024〜）相当の電気自動車: 電池 → 前後 2 つのモーター → 減速機 →
     オープンデフ → ドライブシャフト → 車輪 → タイヤ → 路面。
     samples/model3/gen.py が作った文書（寸法・質量・ばね・電気の数値はそちらが唯一の定義。手で直すより
     gen.py を直して作り直す。部品のメッシュは samples/model3/meshes.py。公式のデータではなく、公表の
     諸元と仮定から組んだ模型）。

     駆動系     … 式 powertrain（関数ファイル assets/formulas/lib/edrive.fml）。電池 = 96 直列の開回路電圧 +
                  内部抵抗 + 分極（最大電流で出力が頭打ち）、モーター = 低速はトルク一定・上は出力一定（端子電圧で
                  下がる）+ 損失、駆動ユニット = ローターの慣性・減速比 9.03・オープンデフ・ドライブシャフトの
                  ねじれ。車輪へ掛けたトルクの反作用は車体へ返る（加速で鼻先が上がる）。
     制御       … 前後の配分（軽い駆動は後ろだけ、強い駆動は荷重の割合）、軸ごとのスリップ制御、ワンペダル
                  （アクセルを戻すと回生、足りない分と止まる直前は摩擦ブレーキ、止まったらそのまま保持）、ABS、
                  横滑り防止、空転側のブレーキ。どれも制御盤のスイッチ。
     車台       … 前 = ダブルウィッシュボーン + ラック、後 = マルチリンク（samples/rz34 と同じ組み方）、
                  タイヤ = lib/tire.fml、見た目 = ソフトタイヤ。

     運転（シミュレート中、どのカメラのページからでも）: W = アクセル、S = ブレーキ、A / D = ハンドル、
     Space = ハンドブレーキ（ゲームパッドも可）。制御盤の「運転のしかた」で 全開加速 / 一定速 / 定常円旋回の
     自動運転、「駆動する軸」で前後 / 前だけ / 後だけ、「回生の強さ」「充電率」「路面の摩擦」を変えられる。
     カメラ: Camera 1 = 車の後ろを追う、Camera 2 = 車に付いて回る。

     物理は 240 Hz × 5 サブステップ = 1200 Hz（クランクもピストンも無いので rz34.xml の 3840 Hz より粗くてよい）。"""

PARAMS = [
    dict(name="program", value="0", min="0", max="3", step="1", label="運転のしかた",
         options="手動（キー・パッド）|全開加速|一定速|定常円旋回"),
    dict(name="shifter", value="3", min="0", max="3", step="1", label="セレクタ", options="P|R|N|D"),
    dict(name="after", value="0", min="0", max="2", step="1", label="全開加速: 指定の車速に届いたら",
         options="そのまま|フルブレーキ|アクセルを離す（回生）"),
    dict(name="cruise_kmh", value="100", min="5", max="260", step="5", label="指定の車速 (km/h)"),
    dict(name="steer_cmd", value="0.3", min="-1", max="1", step="0.05", label="定常円のハンドル（+ = 左）"),
    dict(name="axles", value="0", min="0", max="2", step="1", label="駆動する軸", options="前後|前だけ|後だけ"),
    dict(name="regen", value="1", min="0", max="1", step="0.05", label="回生の強さ（0 = 惰行）"),
    dict(name="soc", value="80", min="2", max="100", step="1", label="始めの充電率 (%)"),
    dict(name="tcs", value="1", min="0", max="1", step="1", label="トラクションコントロール"),
    dict(name="abs", value="1", min="0", max="1", step="1", label="ABS"),
    dict(name="vdc", value="1", min="0", max="1", step="1", label="横滑り防止"),
    dict(name="blsd", value="1", min="0", max="1", step="1", label="空転側のブレーキ"),
    dict(name="mu", value="1", min="0.1", max="1", step="0.05", label="路面の摩擦（倍率。濡れ 0.7・雪 0.25）"),
    dict(name="mu_left", value="1", min="0.1", max="1", step="0.05", label="左の車輪だけの摩擦（倍率）"),
    dict(name="whine", value="0.5", min="0", max="1", step="0.05", label="モーターの音量"),
]
P, C, D = "powertrain/scope:", "chassis/scope:", "driver/scope:"
CHARTS = [
    ("車速 (km/h)", [C + "speed_kmh"]),
    ("電池の電力・モーターの機械出力・損失 (kW)", [P + "battery_kW", P + "mech_kW", P + "loss_kW"]),
    ("モーターのトルク (N m) 前・後（負 = 回生）", [P + "motor_f_Nm", P + "motor_r_Nm"]),
    ("モーターの出力 (kW) 前・後", [P + "motor_f_kW", P + "motor_r_kW"]),
    ("モーターの回転数 (rpm) 前・後", [P + "motor_f_rpm", P + "motor_r_rpm"]),
    ("電池の電圧 (V)", [P + "battery_V"]),
    ("電池の電流 (A)", [P + "battery_A"]),
    ("充電率 (%)", [P + "soc_pct"]),
    ("使った電力量・回生で戻した電力量 (Wh)", [P + "used_Wh", P + "regen_Wh"]),
    ("電費 (Wh/km)", [P + "Wh_per_km"]),
    ("駆動・回生・ブレーキの要求", [D + "drv", D + "rgn", D + "brake"]),
    ("前後・横の加速度 (G)", [C + "ax_g", C + "ay_g"]),
    ("接地荷重 (N)", [C + f"Fz_{n}_N" for n in CORNERS]),
    ("スリップ比", [C + f"slip_{n}" for n in CORNERS]),
    ("滑り角 (度)", [C + f"alpha_{n}_deg" for n in CORNERS]),
    ("ロール・ピッチ (度)", [C + "roll_deg", C + "pitch_deg"]),
    ("ヨーレート (度/s): 実際と目標・横滑り角 (度)", [C + "yaw_rate_dps", C + "yaw_ref_dps", C + "beta_deg"]),
]


def build_xml(car):
    corners, des = car["corners"], car["des"]
    root = ET.Element("wizengine", model="model3", version="4")
    sub(root, "option", gravity="0 -9.81 0", rate="240", substeps="5", iterations="80",
        envelope="0.002", recovery="10", friction="0.9", restitution="0", lineardamping="0",
        angulardamping="0", sleeping="false", solver="bb")
    vis = sub(root, "visual")
    sub(vis, "quality", shadowMap="2048", cascades="3", shadow="pcss", contactShadows="true",
        msaa="4", taa="false", fxaa="true")
    sub(vis, "postprocess", enabled="true", ssao="true", ssaoIntensity="1", bloom="0.04",
        ssr="false", dof="0", dofBlur="1", vignette="0.2")

    asset = sub(root, "asset")
    for name, text in texts(car).items():
        base.formula(asset, name, text)
    meshes = ["chassis", "body", "battery", "drive_f", "drive_r", "motor_f", "motor_r", "rack"]
    meshes += [f"{k}_{n}" for n in CORNERS for k in corners[n].frames()]
    for name in meshes:
        sub(asset, "mesh", name=f"m3_{name}", file=f"{MESH_DIR}/{name}.glb", scale="1")

    def mesh_prefab(name, *names, extra=()):
        pf = sub(asset, "prefab", name=name)
        for m in names:
            sub(pf, "part", name=m, type="mesh", mesh=f"m3_{m}", size="1 1 1")
        for e in extra:
            sub(pf, "part", **e)

    cpos = car["chassis_pos"]
    mesh_prefab("chassis", "chassis", "body", "battery", "drive_f", "drive_r", extra=[
        dict(name="floor_hit", type="box", pos=fmt(*(np.array([0.0, 0.19, 0.0]) - cpos)),
             size="1.4 0.1 2.1", collide="true", visible="false", rgba="0.2 0.2 0.2 1")])
    for k in ("rack", "motor_f", "motor_r"):
        mesh_prefab(k, k)
    for n in CORNERS:
        for k in corners[n].frames():
            mesh_prefab(f"{k}_{n}", f"{k}_{n}")
    sub(asset, "event", name="camera_control", file="events/camera_control.xml")
    sub(asset, "event", name="follow_car", file="events/follow_car.xml")
    ev = sub(asset, "event", name="orbit_car")
    sub(ev, "node", id="1", type="onUpdate", pos="40 60")
    sub(ev, "node", id="2", type="cameraLookAt", pos="300 20", target="2", other="-1", height="0.1")
    sub(ev, "node", id="3", type="cameraOrbit", pos="300 140", target="2", distance="6", elevation="14")
    sub(ev, "wire", from_="1", to="2")
    sub(ev, "wire", from_="1", to="3")
    pf = sub(asset, "prefab", name="track_marks")
    for i, z in enumerate(np.arange(-12.0, -900.0, -6.0)):
        sub(pf, "part", name=f"dash{i}", type="box", pos=fmt(0, 0.002, z), size="0.12 0.004 3",
            rgba="0.85 0.85 0.8 1", roughness="0.8")
    for i, z in enumerate(np.arange(0.0, -901.0, -100.0)):
        sub(pf, "part", name=f"line{i}", type="box", pos=fmt(0, 0.002, z), size="8 0.004 0.25",
            rgba="0.9 0.75 0.1 1", roughness="0.8")

    wb = sub(root, "worldbody")
    sub(wb, "environment", hdr="env/ocean_sky.hdr", intensity="30000", skybox="true")
    sub(wb, "ground", size="1000", visual="1000", texture="textures/ground.png", tile="3",
        rgba="0.55 0.56 0.58 1", roughness="0.85")
    sub(wb, "light", name="sun", type="sun", pos="0 10 0", euler="45 -140 0",
        diffuse="1 0.96 0.9 1", intensity="100000", castshadow="true")
    sub(wb, "camera", name="cam0", target="0 0.5 0", azimuth="140", elevation="22", radius="7")
    sub(wb, "camera", name="cam1", target="0 0.8 0", azimuth="0", elevation="14", radius="9")
    sub(wb, "camera", name="cam2", target="0 0.4 0", azimuth="215", elevation="14", radius="6")

    def body(name, pos, R=None, mass=None, prefab=None, inertia=None, fixed=False, comment=None):
        if comment:
            wb.append(ET.Comment(f" {comment} "))
        b = sub(wb, "body", name=name, pos=fmt(*pos))
        if R is not None and np.max(np.abs(base.euler_deg(R))) > 1e-4:
            b.set("euler", fmt(*base.euler_deg(R)))
        if fixed:
            b.set("fixed", "true")
        b.set("mass", f"{mass:g}")
        if inertia is not None:
            b.set("inertia", fmt(*inertia))
        if prefab:
            sub(b, "prefab", name=prefab)
        return b

    ch = body("chassis", cpos, mass=round(car["m_chassis"], 2), prefab="chassis",
              inertia=CHASSIS_INERTIA, comment="車体（ばね上の残り。電池と駆動ユニットのケースを含む）。重心 = 原点")
    sub(ch, "event", name="follow_car")
    sub(ch, "event", name="orbit_car")
    body("track", np.zeros(3), fixed=True, mass=1, prefab="track_marks", comment="路面の目印（見た目だけ）")
    body("rack", car["rack_pos"], mass=base.M_RACK, prefab="rack",
         comment="ステアリングラック（車体へ slide の位置モータ。目標は driver の式）")
    for a, label in (("f", "前"), ("r", "後")):
        body(f"motor_{a}", car["motor_pos"][a], mass=M_ROTOR[a], prefab=f"motor_{a}",
             inertia=(0.02, 0.03, 0.03),
             comment=f"{label}のモーターのローター（見た目。慣性の効果は powertrain の式の側）")
    for n in CORNERS:
        c = corners[n]
        masses = c.kin.masses()
        for k, (pos, R) in c.frames().items():
            b = body(f"{k}_{n}", pos, R, mass=M_HALFSHAFT if k == "hs_in" else masses[k],
                     prefab=f"{k}_{n}", inertia=base.WHEEL_INERTIA if k == "wheel" else None)
            if k == "wheel":
                t = TIRE[c.axle]
                sub(b, "softtire", radius=f"{t['R']:.4f}", width=f"{t['W']:.3f}",
                    rimradius=f"{RIM_R:.4f}", rimwidth=f"{RIM_W[c.axle]:.4f}", force=f"tire_{n}",
                    **{k2: str(v) for k2, v in SOFT_TIRE.items()})
    for a in "fr":
        sub(wb, "audiosource", name=f"whine_{a}", body="chassis",
            pos=fmt(*(car["motor_pos"][a] - cpos)), clip="audio/ev_whine.wav", loop="true",
            volume="0", spatialblend="1", mindistance="3", maxdistance="60", doppler="0.5")

    eq = sub(root, "equality")

    def joint(name, type_, b1, b2, anchor, axis, **kw):
        j = sub(eq, "joint", name=name, type=type_, body1=b1, body2=b2, anchor=fmt(*anchor),
                axis=fmt(*unit(axis)))
        for k, v in kw.items():
            j.set(k, str(v))

    joint("rack", "slide", "rack", "chassis", car["rack_pos"], (1, 0, 0), motor="position", target="0")
    for a in "fr":
        joint(f"motor_{a}", "hinge", f"motor_{a}", "chassis", car["motor_pos"][a], (1, 0, 0),
              motor="speed", target="0")
    for n in CORNERS:
        c = corners[n]
        d = des[c.axle]
        h = {k: c.hp(k) for k in c.kin.h}
        fr = c.frames()
        kp, sd, tr = (unit(h[q] - h[p]) for p, q in (("LBJ", "UBJ"), ("CL", "CU"), ("TI", "TO")))
        joint(f"upper_pivot_{n}", "hinge", f"upper_arm_{n}", "chassis", h["UP"], (0, 0, 1))
        joint(f"upper_ball_{n}", "ball", f"upright_{n}", f"upper_arm_{n}", h["UBJ"], kp)
        if c.kin.multilink:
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
        rod, tube = fr["shock_rod"][0], fr["shock_body"][0]
        joint(f"strut_top_{n}", "universal", f"shock_rod_{n}", "chassis", h["CU"], sd)
        joint(f"strut_slide_{n}", "slide", f"shock_body_{n}", f"shock_rod_{n}", 0.5 * (rod + tube), sd)
        joint(f"strut_bottom_{n}", "ball", f"shock_body_{n}",
              f"lower_rear_{n}" if c.kin.multilink else f"lower_arm_{n}", h["CL"], sd)
        joint(f"coil_{n}", "spring", f"shock_body_{n}", f"shock_rod_{n}", rod, sd,
              distance=f"{d['rest']:.5f}", stiffness=f"{d['k_spring']:.0f}", damping=f"{d['c_damper']:.0f}")
        hi, ho = c.hs_points()
        hd = unit(ho - hi)
        joint(f"hs_inner_{n}", "universal", f"hs_in_{n}", "chassis", hi, hd)
        joint(f"hs_slide_{n}", "slide", f"hs_out_{n}", f"hs_in_{n}", 0.5 * (hi + ho), hd)
        joint(f"hs_outer_{n}", "ball", f"hs_out_{n}", f"upright_{n}", ho, hd)

    sub(sub(root, "events"), "event", name="camera_control")
    ctl = sub(root, "control")
    for f in ("driver", "powertrain", "chassis"):
        sub(ctl, "controller", formula=f, period="0")
    for p in PARAMS:
        sub(ctl, "param", **p)
    for title, signals in CHARTS:
        sub(ctl, "chart", title=title, signals=" ".join(signals), span="30")
    ET.indent(root, space="  ")
    return ('<?xml version="1.0" encoding="UTF-8"?>\n<!-- ' + HEADER + " -->\n"
            + ET.tostring(root, encoding="unicode") + "\n")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--report", action="store_true")
    ap.add_argument("--write", action="store_true")
    ap.add_argument("--out", default=OUT)
    args = ap.parse_args()
    car = design_car()
    if args.report or not args.write:
        base.report(car)
    if args.write:
        with open(args.out, "w", encoding="utf-8", newline="\n") as f:
            f.write(build_xml(car))
        print("wrote", os.path.relpath(args.out))


if __name__ == "__main__":
    main()
