#!/usr/bin/env python3
"""SIMVR MASSIVE の見本シーン（assets/scenes/simvr_massive.xml）を作る。

寸法と性能は massgeom.py が唯一の定義、制御器の式は motion.txt と massive.txt（{…} に値を埋める）、見た目は meshes.py。

  python gen.py            # ../../assets/scenes/simvr_massive.xml を書く
"""
import math
import os

import numpy as np

import massgeom as g

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, "..", "..", "assets", "scenes", "simvr_massive.xml")
NAMES = dict(surge="前後（+ 前）", sway="左右（+ 右）", heave="上下（+ 上）",
             roll="ロール（+ 右下がり）", pitch="ピッチ（+ 頭上げ）", yaw="ヨー（+ 右回り）")


def fmt(*v, n=5):
    out = []
    for x in v:
        s = f"{float(x):.{n}f}"
        s = s.rstrip("0").rstrip(".") if "." in s else s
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


def fill(name):
    t = open(os.path.join(HERE, name), encoding="utf-8").read()
    deg = math.degrees
    val = {"FRONT": fmt(g.FRONT), "BY": fmt(g.BY, n=6), "Y_MID": fmt(g.Y_MID, n=6), "COG": fmt(g.PLATFORM_COG, n=6),
           "INITIAL": fmt(g.INITIAL_HEIGHT / 1000, n=6), "L_MIN": fmt(g.L_MIN, n=6), "L_MAX": fmt(g.L_MAX, n=6),
           "ST_LO": f"{1000 * (g.L_MIN - g.L_MID):.1f}", "ST_HI": f"{1000 * (g.L_MAX - g.L_MID):.1f}",
           "CYL_V": fmt(g.CYL_V), "CYL_A": fmt(g.CYL_A), "THRUST": fmt(g.THRUST),
           "RANGE_LIN": fmt(g.RANGE["surge"]), "RANGE_ROT": fmt(deg(g.RANGE["roll"])),
           "SPEED_LIN": fmt(g.SPEED["surge"]), "SPEED_ROT": fmt(deg(g.SPEED["roll"])),
           "ACCEL_LIN": fmt(g.ACCEL["surge"]), "ACCEL_RP": fmt(deg(g.ACCEL["roll"])),
           "ACCEL_YAW": fmt(deg(g.ACCEL["yaw"])), "COMBINED": fmt(g.COMBINED)}
    for k, a, c in (("PX", g.P0, 0), ("PZ", g.P0, 2), ("BX", g.B, 0), ("BZ", g.B, 2)):
        val[k] = ", ".join(fmt(x, n=6) for x in a[:, c])
    for k, v in val.items():
        t = t.replace("{" + k + "}", v)
    return t


def build():
    L = []
    a = L.append
    a('<?xml version="1.0" encoding="UTF-8"?>')
    a(f'''<!-- SIMVR MASSIVE（型番 WPMV2001BK）= 6 軸の電動モーションプラットフォーム。
     寸法・性能・仮定の唯一の定義は samples/simvr_massive/massgeom.py（直したら gen.py で作り直す）。
       機構 = 実機の制御の設定値: B 点の円 {g.BASE_DIAMETER} mm・P 点の円 {g.TOP_DIAMETER} mm・中立の高さ {g.INITIAL_HEIGHT} mm・
              シリンダ {g.ACTUATOR_MIN}〜{g.ACTUATOR_MAX} mm（中立 {1000 * g.L_MID:.1f} mm）
       見た目と点の角度 = CAD（WPMV2001BK.igs）
       上限 = 公開の仕様表: 並進 ±90 mm・100 mm/s・5 m/s²、回転 ±20 度・20 度/s・650 度/s²（ヨー 600）、
              アクチュエータ 100 mm/s・5000 mm/s²・2790 N/本、追従遅れ 50 ms

     機構（Chrono の拘束、冗長なし）: 脚ごとに B 点 = universal（土台 ⇄ シリンダ本体）、act1..6 = slide の位置モータ
       （本体 ⇄ ロッド）、P 点 = ball（ロッド ⇄ 天板）。6 本の長さが決まると姿勢が 1 つに決まる。
     脚の番号（実機のアクチュエータの番号）: 上から見て右前から時計回りに 3・2・5・4・1・6。前 = -Z（三角の土台の頂点の側、製品の写真から）。
     仮定: 質量の配分（合計 {g.MASS_TOTAL:.0f} kg は仕様表）、天板の上の重り {g.PAYLOAD:.0f} kg（要らなければ payload を消す）。

     使い方: シミュレートすると中立（高さ 666 mm）から 1 軸ずつ順に動く。制御盤（Scene タブ「🎛 制御盤（コントローラ）」）で
     動かし方（手動 / 順送り / 正弦 / 合成波 / 外部）・振幅・周波数・追従遅れを選ぶ。config.json で massive_roll を
     登録すると開始時に Python からロールを動かす（samples/simvr_massive/README.md）。カメラ: cam0 = 斜め前、front = 正面、
     side = 右、top = 真上、ride = 天板に乗った視点（XR カメラ。CharonCore xr simvr_massive で HMD から乗れる）。 -->''')
    a('<wizengine model="simvr_massive" version="4">')
    a('  <option gravity="0 -9.81 0" rate="240" substeps="4" iterations="100" envelope="0.002"')
    a('          recovery="10" friction="0.6" restitution="0" lineardamping="0"')
    a('          angulardamping="0" sleeping="false" solver="bb"/>')
    a('  <visual>')
    a('    <quality shadowMap="2048" cascades="3" shadow="pcss" msaa="4" fxaa="true"/>')
    a('    <postprocess ssao="true" bloom="0.03" vignette="0.15"/>')
    a('  </visual>')
    a('  <asset>')
    a('    <event name="massive_commands">')
    a('      <node id="1" type="onStart" pos="40 30"/>')
    a('      <wire from="1" to="3"/>')
    for i, cmd in enumerate(("massive_roll", "massive_demo", "massive_home", "massive_release", "massive_emu")):
        n, y = 2 + 2 * i, 140 + 150 * i
        a(f'      <node id="{n}" type="onMessage" message="{cmd}" pos="40 {y}"/>')
        a(f'      <node id="{n+1}" type="runCommand" command="{cmd}" pos="380 {y}"/>')
        a(f'      <wire from="{n}" to="{n+1}"/>')
    a('    </event>')
    for name in ("motion", "massive"):
        a(f'    <formula name="{name}">')
        for line in fill(name + ".txt").rstrip("\n").split("\n"):
            a(f'      <source line="{esc(line)}"/>')
        a('    </formula>')
    for m in ("base", "platform", "cyl_a", "cyl_b", "rod_a", "rod_b"):
        a(f'    <mesh name="mv_{m}" file="models/simvr_massive/{m}.glb" scale="1"/>')
    a('  </asset>')
    a('  <worldbody>')
    a('    <environment hdr="env/engine_studio.hdr" intensity="26000" skybox="false"/>')
    a('    <ground size="6" visual="5" tile="1" rgba="0.36 0.37 0.39 1" roughness="0.75"/>')
    a('    <light name="key" type="sun" pos="0 5 0" euler="38 150 0" intensity="70000" castshadow="true"/>')
    a('    <light name="fill" type="point" pos="-2.2 1.4 -2" intensity="60000" falloff="10" castshadow="false"/>')
    a('    <camera name="cam0" target="0 0.36 0" azimuth="215" elevation="16" radius="2.5"/>')
    a('    <camera name="front" target="0 0.4 0" azimuth="180" elevation="3" radius="2.4"/>')
    a('    <camera name="side" target="0 0.4 0" azimuth="90" elevation="3" radius="2.4"/>')
    a('    <camera name="top" target="0 0.4 0" azimuth="180" elevation="85" radius="2.8"/>')
    cog = g.UP * (g.Y_MID + g.PLATFORM_COG)
    a(f'    <camera name="ride" type="xr" body="platform" pos="0 {fmt(g.TOP - cog[1])} 0" yaw="180" height="1.1"/>')

    def body(name, geom, mass, pos, R=None, inertia=None, fixed=False):
        s = f'    <body name="{name}" pos="{fmt(*pos, n=6)}"'
        if R is not None:
            s += f' euler="{fmt(*euler_deg(R))}"'
        a(s + (' fixed="true">' if fixed else ">"))
        i = f' inertia="{fmt(*inertia)}"' if inertia is not None else ""
        a(f'      <geom {geom} mass="{fmt(mass)}"{i}/>')
        a("    </body>")

    def mesh(n):
        return f'type="mesh" mesh="mv_{n}" collision="none" size="0.1"'

    body("base", mesh("base"), g.M_BASE, (0, 0, 0), fixed=True)
    body("platform", mesh("platform"), g.M_PLATFORM, cog, inertia=box_inertia(g.M_PLATFORM, 0.96, 0.05, 0.94))
    w = np.array(g.PAYLOAD_SIZE)
    pay = g.UP * (g.TOP + w[1] / 2)
    body("payload", f'type="box" size="{fmt(*(w / 2))}" rgba="0.10 0.11 0.13 1" roughness="0.45" metallic="0.7"',
         g.PAYLOAD, pay)
    J = [f'<joint name="payload" type="weld" body1="payload" body2="platform" anchor="{fmt(0, g.TOP, 0, n=6)}" axis="0 1 0"/>']
    for i in range(6):
        F, n, k = g.leg_frame(i), i + 1, i % 2
        u, p, b = F[:, 0], g.P[i], g.B[i]
        body(f"cyl{n}", mesh("cyl_" + "ab"[k]), g.M_CYL, b + F @ g.CYL_COG[k], F, g.CYL_I)
        body(f"rod{n}", mesh("rod_" + "ab"[k]), g.M_ROD, p + F @ g.ROD_COG[k], F, g.ROD_I)
        ax = fmt(*u, n=7)
        J += [f'<joint name="B{n}" type="universal" body1="cyl{n}" body2="base" anchor="{fmt(*b, n=6)}" axis="{ax}"/>',
              f'<joint name="act{n}" type="slide" body1="rod{n}" body2="cyl{n}" anchor="{fmt(*(0.5 * (p + b)), n=6)}" axis="{ax}" motor="position" target="0"/>',
              f'<joint name="P{n}" type="ball" body1="rod{n}" body2="platform" anchor="{fmt(*p, n=6)}" axis="{ax}"/>']
    for i in range(6):                                   # 脚の番号の名札（土台の外側）
        out = g.unit(g.B[i] * [1, 0, 1])
        a(f'    <canvas name="B{i + 1}" mode="world" body="base" follow="position" billboard="full" '
          f'pos="{fmt(*(g.B[i] + out * 0.13 + g.UP * 0.03))}" size="0.10 0.07" height="90">')
        a(f'      <text id="1" name="t" anchor="0 0 1 1" pos="0 0" size="0 0" text="{i + 1}" '
          'fontSize="72" align="center" color="1 0.75 0.2 1" outline="0.12" outlineColor="0 0 0 1"/>')
        a('    </canvas>')
    a('  </worldbody>')
    a('  <equality>')
    L.extend("    " + j for j in J)
    a('  </equality>')
    a('  <events>')
    a('    <event name="massive_commands"/>')
    a('  </events>')
    a('  <control>')
    a('    <controller formula="motion" period="0"/>')
    a('    <controller formula="massive" period="0"/>')
    a('    <param name="power" value="1" min="0" max="1" step="1" label="動かす（切ると中立へ戻す）"/>')
    a('    <param name="mode" value="1" min="0" max="4" step="1" label="動かし方" options="手動|1 軸ずつ順送り|正弦|合成波|外部（共有メモリ）"/>')
    for k in g.AXES:
        lin = k in g.LINEAR
        r = g.RANGE[k] * 1000 if lin else math.degrees(g.RANGE[k])
        a(f'    <param name="{k}" value="0" min="{-r:g}" max="{r:g}" step="{1 if lin else 0.1}" '
          f'label="手動: {NAMES[k]} {"mm" if lin else "度"}"/>')
    a('    <param name="axis" value="2" min="0" max="5" step="1" label="正弦: 軸" options="前後|左右|上下|ロール|ピッチ|ヨー"/>')
    a('    <param name="amp" value="100" min="0" max="100" step="5" label="正弦: 振幅（その周波数で出せる最大に対する %）"/>')
    a('    <param name="freq" value="0.5" min="0.05" max="20" step="0.05" label="正弦: 周波数 (Hz)"/>')
    a('    <param name="gain" value="0.3" min="0" max="0.6" step="0.05" label="合成波: 強さ（複合動作の範囲 = 75% に対して）"/>')
    a(f'    <param name="latency" value="{1000 * g.LATENCY:g}" min="0" max="200" step="5" label="追従遅れ (ms、仕様表の実測 50。0 = 理想)"/>')
    a('    <param name="labels" value="1" min="0" max="1" step="1" label="脚の番号の名札"/>')

    def sig(*n, of="massive"):
        return " ".join(f"{of}/scope:{x}" for x in n)

    st = f"{1000 * (g.L_MIN - g.L_MID):.0f}〜+{1000 * (g.L_MAX - g.L_MID):.0f}"
    for title, s in (
            ("位置 (mm、上限 ±90): 前後・左右・上下", sig("surge_mm", "sway_mm", "heave_mm")),
            ("姿勢 (度、上限 ±20): ロール・ピッチ・ヨー", sig("roll_deg", "pitch_deg", "yaw_deg")),
            ("上下: 指令と実際 (mm)", sig("cmd_heave_mm", "heave_mm")),
            ("速度 (mm/s、上限 100)", sig("surge_mm_s", "sway_mm_s", "heave_mm_s")),
            ("角速度 (度/s、上限 20)", sig("roll_deg_s", "pitch_deg_s", "yaw_deg_s")),
            ("加速度 (m/s²、上限 5)", sig("surge_m_s2", "sway_m_s2", "heave_m_s2")),
            (f"シリンダの伸び (mm、中立から {st})", sig(*[f"stroke{i}_mm" for i in range(1, 7)])),
            ("いちばん速いシリンダ (mm/s、上限 100)", sig("cyl_speed_mm_s")),
            ("シリンダの力 (N、機械推力 2790)", sig(*[f"force{i}_N" for i in range(1, 7)])),
            ("ストロークの端までの残り (mm)", sig("margin_mm")),
            ("指令の縮小 (%、100 = そのまま)", sig("scale_pct")),
            ("正弦: この周波数で出せる片振幅 (mm・度)", sig("sine_limit", of="motion")),
            ("指令とのずれ (mm・度、遅れを除く)", sig("err_mm", "err_deg"))):
        a(f'    <chart title="{title}" signals="{s}" span="30"/>')
    a('  </control>')
    a('</wizengine>')
    return "\n".join(L) + "\n"


if __name__ == "__main__":
    with open(OUT, "w", encoding="utf-8", newline="\n") as f:
        f.write(build())
    print("wrote", os.path.relpath(OUT))
