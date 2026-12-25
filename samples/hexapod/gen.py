#!/usr/bin/env python3
"""ヘキサポッドの見本シーン（assets/scenes/hexapod.xml）を作る。

寸法は hexgeom.pyが唯一の定義、制御器の式は motion.txt と
hexapod.txt と external.txt と csv.txt（{…} に寸法を埋める）、見た目は meshes.py。

  python gen.py            # ../../assets/scenes/hexapod.xml と assets/data/hexapod_sample.csv を書く
"""
import math
import os

import numpy as np

import hexgeom as g
from hexgeom import unit

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, "..", "..", "assets", "scenes", "hexapod.xml")
SAMPLE_CSV = "data/hexapod_sample.csv"
PLATFORM_COG = g.P_TO_TOP - g.RING_T / 2


def fmt(*v, n=5):
    out = []
    for x in v:
        s = f"{float(x):.{n}f}".rstrip("0").rstrip(".")
        out.append("0" if s in ("-0", "") else s)
    return " ".join(out)


def euler_deg(R):
    """R = Rz Ry Rx の (x, y, z) 度（エンジンの並び）。"""
    return np.degrees([math.atan2(R[2, 1], R[2, 2]), math.asin(max(-1, min(1, -R[2, 0]))),
                       math.atan2(R[1, 0], R[0, 0])])


def esc(t):
    return t.replace("&", "&amp;").replace("<", "&lt;").replace(">", "&gt;").replace('"', "&quot;")


def box_inertia(m, x, y, z):
    return m / 12 * np.array([y * y + z * z, x * x + z * z, x * x + y * y])


def shift(m, d):
    d = np.asarray(d, float)
    return m * (np.dot(d, d) - d * d)


def cyl_cog(sign):
    roll = sign * math.radians(g.MOTOR_ROLL)
    m = g.M_CYL_HOUSING + g.M_CYL_MOTOR
    s = (g.M_CYL_HOUSING * g.S_HOUSING + g.M_CYL_MOTOR * g.S_MOTOR) / m
    off = g.M_CYL_MOTOR * g.MOTOR_OFF / m
    return np.array([s, off * math.cos(roll), off * math.sin(roll)])


def inertias():
    c = cyl_cog(1)
    r = math.radians(g.MOTOR_ROLL)
    cyl = (box_inertia(g.M_CYL_HOUSING, 0.31, 0.19, 0.15) +
           shift(g.M_CYL_HOUSING, np.array([g.S_HOUSING, 0, 0]) - c) +
           box_inertia(g.M_CYL_MOTOR, 0.276, 0.142, 0.142) +
           shift(g.M_CYL_MOTOR, np.array([g.S_MOTOR, g.MOTOR_OFF * math.cos(r),
                                          g.MOTOR_OFF * math.sin(r)]) - c))
    a, L = 0.038, 0.40
    rod = g.M_ROD * np.array([a * a / 2, a * a / 4 + L * L / 12, a * a / 4 + L * L / 12])
    q = g.RING_RO ** 2 + g.RING_RI ** 2
    ring = g.M_PLATFORM * np.array([q / 4 + g.RING_T ** 2 / 12, q / 2, q / 4 + g.RING_T ** 2 / 12])
    r2 = g.TABLE_R ** 2 + g.TABLE_HOLE ** 2
    table = g.M_TABLE * np.array([r2 / 4 + g.TABLE_T ** 2 / 12, r2 / 2, r2 / 4 + g.TABLE_T ** 2 / 12])
    return cyl, rod, ring, table


def limits():
    return {a: min(g.axis_limit(a, -1), g.axis_limit(a, 1)) for a in g.AXES}


def fill(name, lim):
    t = open(os.path.join(HERE, name), encoding="utf-8").read()
    val = {"FRONT": fmt(g.FRONT), "BY": fmt(g.B[0, 1], n=6), "COG": fmt(PLATFORM_COG, n=6),
           "Y_HOME": fmt(g.Y_HOME, n=6), "Y_MID": fmt(g.Y_MID, n=6), "V_MAX": fmt(g.V_MAX), "A_MAX": fmt(g.A_MAX),
           "TABLE_MAX": fmt(g.TABLE_RPM * math.pi / 30, n=6), "TABLE_ACC": fmt(g.TABLE_ACC),
           "L_MIN": fmt(g.L_MIN, n=6), "L_HOME": fmt(g.L_HOME, n=6), "L_SAFE": fmt(g.L_SAFE, n=6),
           "L_MAX": fmt(g.L_MAX, n=6)}
    for k, a, c in (("PX", g.P0, 0), ("PZ", g.P0, 2), ("BX", g.B, 0), ("BZ", g.B, 2)):
        val[k] = ", ".join(fmt(x) for x in a[:, c])
    for a in g.AXES:   # 表の限界を少しだけ内側へ丸める
        val["MAX_" + a] = fmt(math.floor(lim[a] * 1000) / 1000)
    for k, v in val.items():
        t = t.replace("{" + k + "}", v)
    return t


def sample_csv():
    """CSV 再生の見本（合成した動き）: ホームから上がり、揺れながら回転盤が 1 回転して、ホームへ戻る 24 秒。"""
    def ease(x):
        x = min(1.0, max(0.0, x))
        return x * x * x * (x * (6 * x - 15) + 10)
    out = ["Frame (@30FPS),Time (s)," + ",".join(f"DOF_{i} Extension (in)" for i in range(1, 7)) + ",Yaw (deg)"]
    for n in range(24 * 30 + 1):
        t = n / 30
        up, on = ease(t / 4) * ease((24 - t) / 4), ease((t - 4) / 2) * ease((20 - t) / 2)
        wave = lambda a, f, p=0.0: on * a * math.sin(2 * math.pi * f * t + p)
        c, R = g.pose(surge=wave(0.03, 0.25), sway=wave(0.03, 0.2, 1), heave=wave(0.03, 0.4, 2), roll=wave(0.07, 0.3),
                      pitch=wave(0.07, 0.23, 1), yaw=wave(0.04, 0.17), y0=g.Y_HOME + (g.Y_MID - g.Y_HOME) * up)
        ext = (g.lengths(c, R) - g.L_HOME) / g.INCH
        assert ext.min() > -1e-3 and ext.max() < 8.75
        out.append(f"{n},{t:.6f}," + ",".join(f"{max(0.0, x):.6f}" for x in ext) + f",{360 * ease((t - 5) / 14):.4f}")
    return "\n".join(out) + "\n"


def build():
    lim = limits()
    I_cyl, I_rod, I_ring, I_table = inertias()
    L = []
    a = L.append
    rng = {k: f"-{g.axis_limit(k, -1) * s:.0f}..+{g.axis_limit(k, 1) * s:.0f}"
           for k, s in [(x, 1000) for x in g.AXES[:3]] + [(x, 180 / math.pi) for x in g.AXES[3:]]}
    a('<?xml version="1.0" encoding="UTF-8"?>')
    a(f'''<!-- ヘキサポッド（スチュワートプラットフォーム）のモーションシミュレータ。
     B 点（ベース側）・P 点（プラットフォーム側）の座標とシリンダ長から組んである（ベース底面が床に載るので、原点は床から {g.ORIGIN_Y * 1000:.3f} mm 上）。
     寸法と仮定の唯一の定義は samples/hexapod/hexgeom.py（直したら gen.py で作り直す）。

     機構（Chrono の拘束、冗長なし）: 脚ごとに
       B 点 = universal（ベース ⇄ シリンダ本体）、act1..6 = slide の位置モータ（本体 ⇄ ロッド）、
       P 点 = ball（ロッド ⇄ プラットフォーム）。6 本の長さが決まると姿勢が 1 つに決まる。
     回転盤: 輪の上に hinge の速度モータ（table）で載る。範囲が無い = 何回転でも回る（+ = 上から見て右回り）。
     シリンダ: 機械端 527.05〜755.65 mm、安全可動域 530.225（ホーム）〜752.475 mm。
     中立 = 安全可動域の真ん中（{g.L_MID * 1000:.2f} mm、ホームから {1000 * (g.Y_MID - g.Y_HOME):.0f} mm 上）。
     中立から 1 軸だけ動かしたときの限界: 前後 {rng["surge"]} / 左右 {rng["sway"]} / 上下 {rng["heave"]} mm、
       ロール {rng["roll"]} / ピッチ {rng["pitch"]} / ヨー {rng["yaw"]} 度（組み合わせると狭くなる）。
     向き: 前 = {"-Z" if g.FRONT < 0 else "+Z"}（指定が無いので仮定）。ロール = 右下がり、ピッチ = 頭上げ、ヨー = 右回りが正。
     設計値の無い所の仮定: 前の向き、質量（シリンダ {g.M_CYL_HOUSING + g.M_CYL_MOTOR + g.M_ROD:.0f} kg × 6・プラットフォーム {g.M_PLATFORM:.0f} kg・回転盤 {g.M_TABLE:.0f} kg）、
       シリンダの速さ・加速度の上限 {g.V_MAX} m/s・{g.A_MAX:g} m/s²、回転盤の寸法と
       上限（{g.TABLE_RPM:g} rpm・{g.TABLE_ACC:g} rad/s²）、部品の細かい形。

     使い方: シミュレートすると、ホームから 4 秒で中立へ上がり、1 軸ずつ順に動く。制御盤
     （Scene タブ「🎛 制御盤（コントローラ）」）で動かし方（手動 / 順送り / 正弦 / 合成波 / 外部入力 = 共有メモリ）・振幅・
     周波数・起動 / 格納を選ぶ。カメラ: cam0 = 斜め前、front = 正面、top = 真上、ride = 回転盤に
     乗った視点（XR カメラ。CharonCore xr hexapod で HMD から乗れる）。 -->''')
    a('<wizengine model="hexapod" version="4">')
    a('  <option gravity="0 -9.81 0" rate="240" substeps="4" iterations="100" envelope="0.002"')
    a('          recovery="10" friction="0.6" restitution="0" lineardamping="0"')
    a('          angulardamping="0" sleeping="false" solver="bb"/>')
    a('  <visual>')
    a('    <quality shadowMap="2048" cascades="3" shadow="pcss" msaa="4" fxaa="true"/>')
    a('    <postprocess ssao="true" bloom="0.03" vignette="0.15"/>')
    a('  </visual>')
    a('  <asset>')
    for name in ("external", "csv", "motion", "hexapod"):
        a(f'    <formula name="{name}">')
        for line in fill(name + ".txt", lim).rstrip("\n").split("\n"):
            a(f'      <source line="{esc(line)}"/>')
        a('    </formula>')
    for m in ("base", "platform", "table", "cyl_a", "cyl_b", "rod"):
        a(f'    <mesh name="hx_{m}" file="models/hexapod/{m}.glb" scale="1"/>')
    a('  </asset>')
    a('  <worldbody>')
    a('    <environment hdr="env/engine_studio.hdr" intensity="24000" skybox="false"/>')
    a('    <ground size="6" visual="5" tile="1" rgba="0.36 0.37 0.39 1" roughness="0.75"/>')
    a('    <light name="key" type="sun" pos="0 5 0" euler="38 150 0" intensity="70000" castshadow="true"/>')
    a('    <light name="fill" type="point" pos="-2.2 1.4 -2" intensity="60000" falloff="10" castshadow="false"/>')
    a('    <camera name="cam0" target="0 0.35 0" azimuth="215" elevation="18" radius="2.9"/>')
    a(f'    <camera name="front" target="0 0.4 0" azimuth="{180 if g.FRONT < 0 else 0}" elevation="3" radius="2.8"/>')
    a('    <camera name="top" target="0 0.4 0" azimuth="180" elevation="85" radius="3.4"/>')
    a(f'    <camera name="ride" type="xr" body="table" pos="0 {fmt(g.TABLE_T / 2)} 0" '
      f'yaw="{180 if g.FRONT < 0 else 0}" height="1.1"/>')

    def body(name, mesh, mass, pos, R=None, inertia=None, fixed=False):
        s = f'    <body name="{name}" pos="{fmt(*pos)}"'
        if R is not None:
            s += f' euler="{fmt(*euler_deg(R))}"'
        a(s + (' fixed="true">' if fixed else ">"))
        i = f' inertia="{fmt(*inertia)}"' if inertia is not None else ""
        a(f'      <geom type="mesh" mesh="hx_{mesh}" collision="none" size="0.1" mass="{mass:g}"{i}/>')
        a("    </body>")

    c = g.UP * g.Y_HOME
    body("base", "base", 120, g.UP * g.ORIGIN_Y, fixed=True)
    body("platform", "platform", g.M_PLATFORM, c + g.UP * PLATFORM_COG, inertia=I_ring)
    top = c + g.UP * g.P_TO_TOP
    tc = top + g.UP * (g.BEARING_H + g.TABLE_T / 2)
    body("table", "table", g.M_TABLE, tc, inertia=I_table)
    J = [f'<joint name="table" type="hinge" body1="table" body2="platform" anchor="{fmt(*tc)}" axis="0 -1 0" motor="speed" target="0"/>']
    for i in range(6):
        F, n = g.leg_frame(i), i + 1
        u, p, b = F[:, 0], c + g.P0[i], g.B[i]
        s = 1 if i % 2 == 0 else -1
        body(f"cyl{n}", "cyl_a" if s > 0 else "cyl_b", g.M_CYL_HOUSING + g.M_CYL_MOTOR,
             b + F @ cyl_cog(s), F, I_cyl)
        body(f"rod{n}", "rod", g.M_ROD, p - u * g.ROD_COG, F, I_rod)
        ax = fmt(*u, n=7)
        J += [f'<joint name="B{n}" type="universal" body1="cyl{n}" body2="base" anchor="{fmt(*b)}" axis="{ax}"/>',
              f'<joint name="act{n}" type="slide" body1="rod{n}" body2="cyl{n}" anchor="{fmt(*(0.5 * (p + b)))}" axis="{ax}" motor="position" target="0"/>',
              f'<joint name="P{n}" type="ball" body1="rod{n}" body2="platform" anchor="{fmt(*p)}" axis="{ax}"/>']

    def label(name, on, pos, color):
        a(f'    <canvas name="{name}" mode="world" body="{on}" follow="position" billboard="full" '
          f'pos="{fmt(*pos)}" size="0.13 0.09" height="90">')
        a(f'      <text id="1" name="t" anchor="0 0 1 1" pos="0 0" size="0 0" text="{name}" '
          f'fontSize="72" align="center" color="{color}" outline="0.12" outlineColor="0 0 0 1"/>')
        a('    </canvas>')

    for i in range(6):
        out = unit(g.B[i] * [1, 0, 1])
        label(f"B{i + 1}", "base", g.B[i] - g.UP * g.ORIGIN_Y + out * 0.17 + g.UP * 0.03, "1 0.75 0.2 1")
    a('  </worldbody>')
    at = L.index('  </worldbody>')
    tail = []
    for i in range(6):
        out = unit(g.P0[i])
        # 名札は位置だけ付いていく（傾いても P 点の外側に残るように輪の外へ出す）
        L_, L[:] = L[:], []
        label(f"P{i + 1}", "platform", g.P0[i] - g.UP * PLATFORM_COG + out * 0.17, "0.5 0.85 1 1")
        tail += L[:]
        L[:] = L_
    L[at:at] = tail
    a('  <equality>')
    for j in J:
        a("    " + j)
    a('  </equality>')
    a('  <events/>')
    a('  <control>')
    a('    <controller formula="external" period="0"/>')
    a('    <controller formula="csv" period="0"/>')
    a('    <controller formula="motion" period="0"/>')
    a('    <controller formula="hexapod" period="0"/>')
    a('    <param name="power" value="1" min="0" max="1" step="1" label="起動（切ると止めてホームへ下ろす）"/>')
    a('    <param name="mode" value="1" min="0" max="5" step="1" label="動かし方" options="手動|1 軸ずつ順送り|正弦|合成波|外部入力（共有メモリ）|CSV 再生"/>')
    a('    <param name="csv_play" value="0" min="0" max="1" step="1" label="CSV: 再生（切ると一時停止）"/>')
    a('    <param name="csv_reset" value="0" min="0" max="1" step="1" label="CSV: 先頭へ戻す"/>')
    a('    <param name="csv_order" value="0" min="0" max="1" step="1" label="CSV: DOF とシリンダの対応" options="DOF_1〜6 = 脚 1〜6|DOF_1〜6 = 脚 1, 6, 5, 4, 3, 2"/>')
    names = dict(surge="前後（+ 前）", sway="左右（+ 右）", heave="上下（+ 上）",
                 roll="ロール（+ 右下がり）", pitch="ピッチ（+ 頭上げ）", yaw="ヨー（+ 右回り）")
    for k in g.AXES:
        lin = k in ("surge", "sway", "heave")
        s, unit_, st = (1000, "mm", 5) if lin else (180 / math.pi, "度", 0.5)
        lo, hi = (math.floor(g.axis_limit(k, d) * s / st) * st for d in (-1, 1))
        a(f'    <param name="{k}" value="0" min="-{lo:g}" max="{hi:g}" step="{1 if lin else 0.1}" label="手動: {names[k]} {unit_}"/>')
    a('    <param name="table_mode" value="0" min="0" max="1" step="1" label="回転盤の指令" options="速さ|角度"/>')
    a('    <param name="table_angle" value="0" min="-180" max="180" step="1" label="回転盤の角度 (度、0 = 前、+ = 右回り。近い方へ回る)"/>')
    a(f'    <param name="table_rpm" value="6" min="-{g.TABLE_RPM:g}" max="{g.TABLE_RPM:g}" step="0.5" label="回転盤の速さ (rpm、+ = 右回り)"/>')
    a('    <param name="axis" value="2" min="0" max="5" step="1" label="正弦: 軸" options="前後|左右|上下|ロール|ピッチ|ヨー"/>')
    a('    <param name="amp" value="50" min="0" max="100" step="5" label="正弦: 振幅（1 軸の限界に対する %）"/>')
    a('    <param name="freq" value="0.5" min="0.1" max="5" step="0.1" label="正弦: 周波数 (Hz)"/>')
    a('    <param name="gain" value="0.3" min="0" max="0.6" step="0.05" label="合成波: 強さ"/>')
    a('    <param name="ext_fc" value="8" min="1" max="20" step="0.5" label="外部入力: ローパスの遮断周波数 (Hz)"/>')
    a('    <param name="labels" value="1" min="0" max="1" step="1" label="B 点・P 点の名札"/>')

    def sig(*n):
        return " ".join("hexapod/scope:" + x for x in n)

    a(f'    <chart title="位置 (mm): 前後・左右・上下" signals="{sig("surge_mm", "sway_mm", "heave_mm")}" span="30"/>')
    a(f'    <chart title="姿勢 (度): ロール・ピッチ・ヨー" signals="{sig("roll_deg", "pitch_deg", "yaw_deg")}" span="30"/>')
    a(f'    <chart title="回転盤の回転数 (rpm)" signals="{sig("table_rpm")}" span="30"/>')
    a(f'    <chart title="回転盤の向きと目標までの残り (度)" signals="{sig("table_deg", "table_err_deg")}" span="30"/>')
    a(f'    <chart title="回転盤の回った数 (回転)" signals="{sig("table_turns")}" span="0"/>')
    a(f'    <chart title="シリンダのストローク (mm、安全域 3.2〜225.4)" signals="{sig(*[f"stroke{i}_mm" for i in range(1, 7)])}" span="30"/>')
    a(f'    <chart title="シリンダのストローク (インチ、安全域 0.125〜8.875)" signals="{sig(*[f"stroke{i}_in" for i in range(1, 7)])}" span="30"/>')
    a(f'    <chart title="シリンダの力 (kN)" signals="{sig(*[f"force{i}_kN" for i in range(1, 7)])}" span="30"/>')
    a(f'    <chart title="安全可動域の端までの残り (mm)" signals="{sig("margin_mm")}" span="30"/>')
    a(f'    <chart title="指令の縮小 (%、100 = そのまま)" signals="{sig("scale_pct")}" span="30"/>')
    a(f'    <chart title="プラットフォームの加速度 (G)" signals="{sig("acc_surge_G", "acc_sway_G", "acc_heave_G")}" span="30"/>')
    a(f'    <chart title="指令とのずれ (mm・度)" signals="{sig("err_mm", "err_deg")}" span="30"/>')
    a(f'    <chart title="シリンダの目標の長さとのずれ (mm)" signals="{sig("length_err_mm")}" span="30"/>')
    a(f'    <table name="motion" file="{SAMPLE_CSV}" rate="30" time="Time (s)"/>')
    a('  </control>')
    a('</wizengine>')
    return "\n".join(L) + "\n"


if __name__ == "__main__":
    with open(OUT, "w", encoding="utf-8", newline="\n") as f:
        f.write(build())
    print("wrote", os.path.relpath(OUT))
    out = os.path.join(HERE, "..", "..", "assets", SAMPLE_CSV)
    with open(out, "w", encoding="utf-8", newline="\n") as f:
        f.write(sample_csv())
    print("wrote", os.path.relpath(out))
