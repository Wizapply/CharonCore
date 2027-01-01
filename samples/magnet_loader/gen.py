"""MagpylibLab の loader_field.npz から電磁石の試験シーンを組み立てる。"""
import argparse
import math
from pathlib import Path
import random
from xml.sax.saxutils import quoteattr

import numpy as np

HERE = Path(__file__).resolve().parent
SCENE = HERE.parents[1] / "assets/scenes/magnet_loader.xml"
PIVOT = 0.62  # 電磁石の中心から自在継手までの高さ
RAM_MASS = 80
RAM_LENGTH = 1.96
SLEEVE_BOTTOM, SLEEVE_TOP = 2.5, 4.41
# 直動軸の基準をストロークの中間付近にそろえ、長い腕で拘束誤差が増えるのを防ぐ。
GUIDE_Y = 1.507


def numbers(values):
    return " ".join(f"{v:.9g}" for v in values)


def coefficients(values):
    return "[" + ",".join(f"{v:.6g}" for v in values) + "]"


def field_table(path):
    # 元の表は上向きが Z。下面の近くと極の境界を細かく残し、遠方は間引く。
    with np.load(path, allow_pickle=False) as data:
        if not np.allclose([data[k].item() for k in ("R_OUT", "H_TOT", "R_CORE", "R_RING", "NI")],
                           [0.46, 0.154, 0.2, 0.32, 35000]):
            raise ValueError("Unexpected loader dimensions or excitation")
        r, d = data["r"], data["d"]
        br, by = data["Br"].astype(float), data["Bz"].astype(float)
    if (len(r), len(d)) != (121, 146) or not np.isfinite([br, by]).all():
        raise ValueError("Invalid field grid")
    rr, rd = np.gradient(br, r, d)
    yr, yd = np.gradient(by, r, d)
    ri = [0, 3, 6, 9, 12, 14, *range(15, 36), 37, 39, 41, 43, 45, 47, 50, 55, 60, 70, 90, 120]
    di = [0, 2, 3, 4, 5, 6, 8, 10, 13, 16, 20, 25, 30, 40, 50, 60, 65, 70, 85, 110, 145]
    axes = coefficients(r[ri]) + "," + coefficients(d[di])
    lines = []
    for name, table in (("br", br), ("by", by), ("rr", rr), ("ry", -rd), ("yr", yr), ("yy", -yd)):
        values = coefficients(table[np.ix_(ri, di)].ravel())
        lines.append(f"  {name} = valid*lookup2(r,d,{axes},{values})")
    return "\n".join(lines)


def susceptibility(a, b, c):
    # MagpylibLab の Aharoni (1998) の直方体の反磁場係数。c 軸方向、長さの比だけで決まる。
    abc = math.hypot(a, b, c)
    ab, ac, bc = math.hypot(a, b), math.hypot(a, c), math.hypot(b, c)
    t = (b*b-c*c)/(2*b*c) * math.log((abc-a)/(abc+a))
    t += (a*a-c*c)/(2*a*c) * math.log((abc-b)/(abc+b))
    t += b/(2*c) * math.log((ab+a)/(ab-a)) + a/(2*c) * math.log((ab+b)/(ab-b))
    t += c/(2*a) * math.log((bc-b)/(bc+b)) + c/(2*b) * math.log((ac-a)/(ac+a))
    t += 2*math.atan(a*b/(c*abc)) + c*(ac+bc)/(a*b)
    t += (a**3+b**3-2*c**3 + (a*a+b*b-2*c*c)*abc - ab**3-bc**3-ac**3)/(3*a*b*c)
    return 1/(t/math.pi + 1/5000)


def scraps():
    # 最初の 3 個は参照試験の中央・極間・リング。残りも Reset で同じ条件を再現する。
    rng = random.Random(920)
    items = [(0, 0, 0, 100, 100, 100), (0.26, 0, 0, 150, 50, 50), (-0.39, 0, 0, 100, 100, 100)]
    # 寸法は mm。元の 20 個の配置を保ち、鋼板・角棒・丸棒・円板を 3 個ずつ加える。
    rounds = {"bar": (180, 65, 65), "disc": (40, 130, 130)}
    extras = [(190, 25, 110), (210, 45, 45), rounds["bar"], rounds["disc"]] * 3
    for i in range(17 + len(extras)):
        sx, sy, sz = (tuple(rng.randrange(50, 151, 5) for _ in range(3))
                      if i < 17 else extras[i-17])
        footprint = sz if (sx, sy, sz) == rounds["disc"] else math.hypot(sx, sz)
        for _ in range(500):
            x, z = (rng.randint(-750, 750)/1000 for _ in range(2))
            if math.hypot(x, z) <= 0.75 and all(
                math.hypot(x-p, z-q) > (footprint+math.hypot(a, c))/2000 + 0.015
                for p, q, _, a, _, c in items
            ):
                items.append((x, z, rng.randrange(180), sx, sy, sz))
                break
        else:
            raise ValueError("No clear space for scrap")
    bodies, rows, prefabs = [], [], []
    for kind, dims in rounds.items():
        size = numbers(v/1000 for v in dims)
        color = "0.47 0.28 0.16" if kind == "bar" else "0.38 0.43 0.46"
        prefabs.append(f'''    <prefab name="iron_{kind}">
      <part name="steel" type="cylinder" size="{size}" collide="true" rgba="{color} 1" metallic="0.75" roughness="0.48"/>
    </prefab>''')
    for i, (x, z, yaw, a, b, c) in enumerate(items, 1):
        sx, sy, sz = a/1000, b/1000, c/1000
        kind = next((k for k, dims in rounds.items() if dims == (a, b, c)), None)
        # 円柱は X 軸方向。磁化率だけを同じ断面積の角柱で近似する。
        dy, dz = (sy*math.sqrt(math.pi/4),)*2 if kind else (sy, sz)
        chi = [susceptibility(dy, dz, sx), susceptibility(dz, sx, dy), susceptibility(sx, dy, dz)]
        rows.append([sx, sy, sz, *chi, int(bool(kind))])
        pos = numbers((x, (sx if kind == "disc" else sy)/2 + 0.001, z))
        mass = sx*dy*dz*7870
        if kind:
            rotation = "0 0 90" if kind == "disc" else f"0 {yaw} 0"
            bodies.append(f'''    <body name="iron{i}" pos="{pos}" euler="{rotation}" mass="{mass:.9g}">
      <prefab name="iron_{kind}"/>
    </body>''')
            continue
        size = numbers((sx/2, sy/2, sz/2))
        color = ["0.39 0.18 0.09", "0.24 0.28 0.31", "0.29 0.12 0.06", "0.42 0.35 0.27"][i % 4]
        bodies.append(f'''    <body name="iron{i}" pos="{pos}" euler="0 {yaw} 0">
      <geom type="box" size="{size}" mass="{mass:.9g}" rgba="{color} 1" metallic="0.55" roughness="0.61"/>
    </body>''')
    columns = [f"N = {len(items)}"]
    for name, values in zip(("sx", "sy", "sz", "cx", "cy", "cz", "cyl"), zip(*rows)):
        columns.append(f"{name} = {coefficients(values)}")
    return "\n".join(bodies), "\n".join(columns), "\n".join(prefabs), len(items)


def formula(name, **fields):
    text = (HERE / f"{name}.txt").read_text(encoding="utf-8")
    for key, value in fields.items():
        text = text.replace("@" + key, str(value))
    lines = [f"      <source line={quoteattr(line)}/>" for line in text.splitlines()]
    return "\n".join([f'    <formula name="{name}">', *lines, "    </formula>"])


# キー → 計算式 hoist の変数。hold = 押している間 1、press = 押した 1 ステップだけ 1。
KEYS = (
    ("w", "hold", "move_up"), ("s", "hold", "move_down"), ("d", "hold", "move_right"), ("a", "hold", "move_left"),
    ("e", "hold", "move_front"), ("q", "hold", "move_back"), ("right", "hold", "roll_right"),
    ("left", "hold", "roll_left"), ("down", "hold", "pitch_front"), ("up", "hold", "pitch_back"),
    ("m", "press", "toggle_power"), ("k", "press", "to_manual"), ("r", "press", None),
)


def key_event():
    nodes, wires = [], []
    for i, (key, when, var) in enumerate(KEYS):
        x, y, a, b = 40 + 560 * (i // 7), 40 + 160 * (i % 7), 2 * i + 1, 2 * i + 2
        nodes.append(f'      <node id="{a}" type="onKey" pos="{x} {y}" key="{key}" when="{when}"/>')
        action = f'type="setVar" pos="{x+260} {y}" var="{var}" value="1" mode="while"' if var else \
            f'type="appControl" pos="{x+260} {y}" do="reset"'
        nodes.append(f'      <node id="{b}" {action}/>')
        wires.append(f'      <wire from="{a}" to="{b}"/>')
    return "\n".join(['    <event name="keys">', *nodes, *wires, "    </event>"])


def generate(path):
    bodies, columns, prefabs, count = scraps()
    counts = "\n".join(
        f'      <text id="{10+i}" name="count{i}" parent="1" pos="215 10" size="180 46" '
        f'fontSize="32" align="center" text="浮上 {i} 個" visible="false"/>'
        for i in range(count + 1)
    )
    return f'''<?xml version="1.0" encoding="UTF-8"?>
<!-- samples/magnet_loader/gen.py で生成。操作と磁場の近似は docs/dev/magnet-loader.md。 -->
<wizengine model="magnet_loader" version="4">
  <option gravity="0 -9.81 0" rate="240" substeps="4" iterations="20" envelope="0.0005"
          recovery="0.2" friction="0.45" restitution="0" lineardamping="0" angulardamping="3" sleeping="false" solver="psor"/>
  <visual>
    <quality shadowMap="2048" cascades="3" shadow="pcf" msaa="4" fxaa="true"/>
    <postprocess ssao="true" bloom="0.02"/>
    <marks grid="false" icons="false" jointLines="false"/>
  </visual>
  <asset>
{formula("hoist", pivot=PIVOT, ram_mass=RAM_MASS, length=RAM_LENGTH,
         bottom=round(SLEEVE_BOTTOM-GUIDE_Y, 3), top=round(SLEEVE_TOP-GUIDE_Y, 3))}
{formula("magnet", scraps=columns, field=field_table(path))}
{key_event()}
{prefabs}
    <mesh name="magnet_head" file="models/magnet_loader.glb" scale="1"/>
    <prefab name="electromagnet">
      <part name="head" type="mesh" mesh="magnet_head" size="1 1 1"/>
      <part name="disc" type="cylinder" euler="0 0 90" size="0.154 0.92 0.92" visible="false" collide="true"/>
      <part name="rear_pin" type="cylinder" pos="0 0.475 -0.166" size="0.43 0.055 0.055" rgba="0.33 0.4 0.42 1" metallic="0.8"/>
      <part name="front_pin" type="cylinder" pos="0 0.32 0.166" size="0.43 0.055 0.055" rgba="0.33 0.4 0.42 1" metallic="0.8"/>
      <part name="yoke" type="box" pos="0 0.397 0" euler="25 0 0" size="0.21 0.112 0.47" rgba="0.78 0.32 0.035 1" metallic="0.4"/>
      <part name="collar" type="cylinder" pos="0 0.51 0" euler="0 0 90" size="0.2 0.152 0.152" rgba="0.11 0.14 0.17 1" metallic="0.65"/>
    </prefab>
    <prefab name="piston">
      <part name="pivot" type="sphere" size="0.19 0.19 0.19" rgba="0.34 0.38 0.41 1" metallic="0.8" roughness="0.32"/>
      <part name="ram" type="cylinder" pos="0 {RAM_LENGTH/2} 0" euler="0 0 90" size="{RAM_LENGTH} 0.09 0.09" rgba="0.44 0.49 0.53 1" metallic="0.9" roughness="0.24"/>
      <part name="socket" type="cylinder" pos="0 0.094 0" euler="0 0 90" size="0.072 0.156 0.156" rgba="0.75 0.31 0.03 1" metallic="0.4"/>
    </prefab>
    <prefab name="crossbeam">
      <part name="beam" type="box" pos="0 {4.72-GUIDE_Y:.3f} 0" size="0.19 0.22 4.7" rgba="0.78 0.32 0.035 1" metallic="0.35"/>
      <part name="rail" type="box" pos="0 {4.59-GUIDE_Y:.3f} 0" size="0.25 0.04 4.7" rgba="0.09 0.12 0.15 1"/>
      <part name="rear_shoe" type="box" pos="0 {4.86-GUIDE_Y:.3f} -2.3" size="0.4 0.06 0.22" rgba="0.09 0.12 0.15 1"/>
      <part name="front_shoe" type="box" pos="0 {4.86-GUIDE_Y:.3f} 2.3" size="0.4 0.06 0.22" rgba="0.09 0.12 0.15 1"/>
    </prefab>
    <prefab name="carriage">
      <part name="truck" type="box" pos="0 {4.49-GUIDE_Y:.3f} 0" size="0.42 0.16 0.4" rgba="0.12 0.16 0.2 1"/>
      <part name="sleeve" type="cylinder" pos="0 {(SLEEVE_TOP+SLEEVE_BOTTOM)/2-GUIDE_Y:.3f} 0" euler="0 0 90" size="{SLEEVE_TOP-SLEEVE_BOTTOM:.3f} 0.16 0.16" rgba="0.75 0.31 0.03 1"/>
      <part name="gland" type="cylinder" pos="0 {SLEEVE_BOTTOM+0.04-GUIDE_Y:.3f} 0" euler="0 0 90" size="0.08 0.19 0.19" rgba="0.12 0.16 0.2 1" metallic="0.5"/>
    </prefab>
    <prefab name="runway">
      <part name="track" type="box" pos="0 4.96 0" size="5.6 0.14 0.22" rgba="0.18 0.22 0.25 1" metallic="0.55"/>
      <part name="post_left" type="box" pos="-2.7 2.445 0" size="0.16 4.89 0.2" rgba="0.15 0.18 0.22 1"/>
      <part name="post_right" type="box" pos="2.7 2.445 0" size="0.16 4.89 0.2" rgba="0.15 0.18 0.22 1"/>
    </prefab>
    <prefab name="landing">
      <part name="left" type="box" pos="-0.6 0.001 0" size="0.032 0.002 1.232" rgba="0.95 0.52 0.05 1"/>
      <part name="right" type="box" pos="0.6 0.001 0" size="0.032 0.002 1.232" rgba="0.95 0.52 0.05 1"/>
      <part name="front" type="box" pos="0 0.001 0.6" size="1.168 0.002 0.032" rgba="0.95 0.52 0.05 1"/>
      <part name="back" type="box" pos="0 0.001 -0.6" size="1.168 0.002 0.032" rgba="0.95 0.52 0.05 1"/>
    </prefab>
  </asset>
  <worldbody>
    <environment hdr="studio.hdr" intensity="30000" skybox="false"/>
    <ground size="10" visual="30" texture="textures/stone_tiles.png" tile="4" rgba="0.42 0.47 0.52 1" roughness="0.85"/>
    <light name="key" type="sun" pos="0 6 0" euler="40 -32 0" intensity="95000" castshadow="true"/>
    <camera name="cam0" target="0.59 1.17 0" azimuth="18" elevation="10" radius="4.3"/>
    <camera name="pickup" target="0 0.26 0" azimuth="-22" elevation="10" radius="1.85" active="false"/>
    <camera name="overview" target="0 2.4 0" azimuth="22" elevation="18" radius="10.5" active="false"/>
    <canvas name="meter" height="1080">
      <image id="1" name="running" anchor="1 0 1 0" pivot="1 0" pos="-28 28" size="406 66" color="0.025 0.045 0.065 0.88" visible="false"/>
      <text id="2" name="coilOn" parent="1" pos="0 10" size="215 46" fontSize="32" align="center" color="1 0.78 0.22 1" text="電磁石 ON"/>
      <text id="3" name="coilOff" parent="1" pos="0 10" size="215 46" fontSize="32" align="center" color="0.74 0.8 0.85 1" text="電磁石 OFF" visible="false"/>
      <image id="4" name="divider" parent="1" pos="215 14" size="2 38" color="1 1 1 0.4"/>
{counts}
      <text id="5" name="autoHint" anchor="0 1 0 1" pivot="0 1" pos="32 -26" size="800 46" fontSize="30" outline="0.12" text="自動搬送　　K 手動へ　　R リセット" visible="false"/>
      <text id="6" name="keyHint" anchor="0 1 0 1" pivot="0 1" pos="32 -26" size="1800 46" fontSize="28" outline="0.12" text="長押しで連続操作　 W/S 上下　 A/D 左右　 Q/E 前後　 ←/→ ロール　 ↑/↓ ピッチ　 M 電磁石　 R リセット" visible="false"/>
      <text id="7" name="panelHint" anchor="0 1 0 1" pivot="0 1" pos="32 -26" size="800 46" fontSize="30" outline="0.12" text="制御盤で操作中　　R リセット" visible="false"/>
    </canvas>
    <body name="rear" pos="0 0 -2.3" fixed="true"><prefab name="runway"/></body>
    <body name="front" pos="0 0 2.3" fixed="true"><prefab name="runway"/></body>
    <body name="drop_zone" pos="1.4 0 0" fixed="true"><prefab name="landing"/></body>
    <body name="beam" mass="150" pos="0 {GUIDE_Y} 0"><prefab name="crossbeam"/></body>
    <body name="trolley" mass="100" pos="0 {GUIDE_Y} 0"><prefab name="carriage"/></body>
    <body name="rod" mass="{RAM_MASS}" pos="0 {0.997 + PIVOT:.3f} 0"><prefab name="piston"/></body>
    <body name="loader" mass="940" pos="0 0.997 0"><prefab name="electromagnet"/></body>
{bodies}
  </worldbody>
  <equality>
    <joint name="traverse" type="slide" body1="beam" body2="world" anchor="0 {GUIDE_Y} 0" axis="1 0 0"/>
    <joint name="reach" type="slide" body1="trolley" body2="beam" anchor="0 {GUIDE_Y} 0" axis="0 0 1"/>
    <joint name="lift" type="slide" body1="rod" body2="trolley" anchor="0 {GUIDE_Y} 0" axis="0 1 0"/>
    <joint name="tilt" type="universal" body1="loader" body2="rod" anchor="0 {0.997 + PIVOT:.3f} 0" axis="0 1 0"/>
  </equality>
  <control>
    <controller formula="hoist" period="0"/>
    <controller formula="magnet" period="0.00416666667"/>
    <param name="mode" value="2" min="0" max="2" step="1" label="操作" options="自動搬送|制御盤|手動（キー）"/>
    <param name="power" value="1" min="0" max="1" step="1" label="電磁石の電源"/>
    <param name="coupling" value="1" min="0" max="1" step="1" label="鉄片同士の磁気作用" options="無効|有効"/>
    <param name="height" value="0.92" min="0.02" max="1.62" step="0.01" label="制御盤：吊り点の高さ (m)"/>
    <param name="x" value="0" min="-2" max="2" step="0.01" label="制御盤：左右 X (m)"/>
    <param name="z" value="0" min="-2" max="2" step="0.01" label="制御盤：前後 Z (m)"/>
    <param name="roll" value="0" min="-25" max="25" step="1" label="制御盤：ロール（右が下 +、度）"/>
    <param name="pitch" value="0" min="-25" max="25" step="1" label="制御盤：ピッチ（前が下 +、度）"/>
    <chart title="下面と吊り点の高さ (m)" signals="hoist/scope:face_m hoist/scope:hook_m" span="12"/>
    <chart title="ロール・ピッチ (度)" signals="hoist/scope:roll_deg hoist/scope:pitch_deg" span="12"/>
    <chart title="浮いている鉄片の質量 (kg)" signals="magnet/scope:mass_kg" span="12"/>
    <chart title="鉛直磁力：計算値と制限後 (N)" signals="magnet/scope:total_N magnet/scope:applied_N" span="12"/>
    <chart title="鉄片間の合力の最大値 (N)" signals="magnet/scope:dipole_N" span="12"/>
    <chart title="吊り点の力 (kN)" signals="hoist/scope:lift_kN hoist/scope:side_kN" span="12"/>
  </control>
  <events>
    <event name="keys"/>
  </events>
</wizengine>
'''


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("field", type=Path, help="MagpylibLab/loader_field.npz")
    args = parser.parse_args()
    SCENE.write_text(generate(args.field), encoding="utf-8", newline="\n")
