"""地震体験のシーン（assets/scenes/earthquake.xml）と、そのモデルを作る。

入力（リポジトリに入れない。.gitignore 済み）:
    ConfidentialAssets/JP_Apartment/   … 購入した Unity のアセットパック
        Scenes/Apartment.unity          … 部屋のレイアウト（デモシーン）
        Meshes/*.fbx, Meshes/Materials/*.mat, Textures/*
出力:
    assets/confidential/jp_apartment/*.glb   … 部屋（動かない物を 1 つに焼いたもの）と家具（.gitignore 済み）
    assets/scenes/earthquake.xml             … シーン文書（レイアウトを含むので .gitignore 済み）

    py -3.14 samples/earthquake/build_scene.py            # 全部作る
    py -3.14 samples/earthquake/build_scene.py --no-glb   # シーン文書だけ作り直す
    py -3.14 samples/earthquake/build_scene.py --report   # 仕分けと箱の数の一覧だけ

作り方:
  * Unity のシーンを平らにして、メッシュの置き場所を「家具ごと」にまとめる（unityscene.py）
  * 家具を名前で仕分ける: 動く物（DYNAMIC の表 = 質量と当たり判定の箱の数）/ 動かない物
  * 動かない物は部屋のローカル座標へ焼いて 1 つの .glb に（材質ごとに 1 メッシュ）。
    当たり判定は、躯体（床・壁・天井）= 表面の格子から箱、設備 = メッシュごとの外接箱
  * 動く物は家具ごとの .glb（原点 = 外接箱の中心 = 重心と見なす）+ 当たり判定の箱
  * 部屋は 3 本の直動モータ（X / Z / Y）で揺らす。目標は制御器 quake（quake.txt）が
    CSV の加速度（<control><table>）から作る
"""

from __future__ import annotations

import argparse
import hashlib
import math
import os
import re
import sys

import numpy as np
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

import collision  # noqa: E402
import glbwrite  # noqa: E402
import unityscene as us  # noqa: E402

REPO = os.path.normpath(os.path.join(HERE, "..", ".."))
PACK = os.path.join(REPO, "ConfidentialAssets", "JP_Apartment")
OUT_DIR = os.path.join(REPO, "assets", "confidential", "jp_apartment")
OUT_REL = "confidential/jp_apartment"
SCENE_PATH = os.path.join(REPO, "assets", "scenes", "earthquake.xml")
WAVE_FILE = "data/quake_sample.csv"
CRASH_CLIP = "audio/quake_crash.wav"  # 物がぶつかったときのガシャン（gen_wave.py が作る）

# ---- 仕分け -------------------------------------------------------------------
# 動く物: FBX の名前の頭 → (質量 kg、当たり判定の箱の最大数)。上から順に見るので、
# 鉢と植物・皿とドーナツのように 1 つにまとまった物は上にある方の規則で決まる。
# 箱の数: 1 = 外接箱、2 以上 = 格子から作る箱（開いた棚・脚のある物）、負 = 上下に
# 輪切りにした箱（丸い物・傾いた物）。質量は実物の目安（倍率を掛けて置いた物は 3 乗で直す）。
DYNAMIC = [
    ("fridge01", 60.0, 1), ("washing-machine01", 35.0, 1), ("microwave01", 12.0, 1),
    ("cabinet01", 35.0, 20), ("cabinet02", 32.0, 20), ("sideboard01", 28.0, 14),
    ("shelf02", 10.0, 16), ("bed01", 55.0, 8), ("chair01", 30.0, 6), ("chair02", 5.0, 20),
    ("table01", 12.0, 20), ("table02", 10.0, 10), ("table03", 22.0, 16),
    ("tv01", 9.0, -3), ("mirror03", 6.0, -3), ("lamp05", 4.0, -4), ("lamp03", 1.5, -3),
    ("hdd-recoder01", 2.5, 1), ("box01", 2.0, 1), ("box02", 0.8, 1), ("box03", 1.5, 1),
    ("book01", 0.5, 1), ("bottle01", 0.6, 1), ("cup01", 0.25, 1), ("plate01", 0.5, 1),
    ("pot01", 3.0, -2), ("pot02", 1.2, -2), ("basket01", 1.0, 1), ("coffee-pot01", 0.8, 1),
    ("pillow0", 0.5, 1), ("remote-control03", 0.15, 1),
    ("shampoo01", 0.5, 1),
]
# 上の頭に当たっても動かさない物（別の FBX）。
NEVER_DYNAMIC = {"washing-machine01_pan"}
# 単独では物にならず、近くの相手に載っている物（相手の頭、探す距離 m）。
RIDERS = {"blanket01": ("bed01", 3.0), "plant01": ("pot0", 0.5), "plant02": ("pot0", 0.5),
          "donuts01": ("plate01", 0.5)}
# 相手が見つからなかった載り物の質量（単独の動く物にする）。
RIDER_ALONE_MASS = 0.3

# 動かない物のうち、当たり判定を持つ物（FBX の名前の頭）。メッシュ 1 個ずつ、その
# メッシュの向きの格子から箱を作る（壁の棚は板と腕木、ドアは枠と扉、流し台は箱）。
# ここに無い物（カーテン・照明・時計・絵・ラグ・スイッチなど）は当たらない。
STATIC_COLLIDE = ("kitchen-cabinet", "bathtub01", "toilet01", "sink0", "shoe-cabinet", "shelf01",
                  "door0", "window0", "range-hood01", "stove01", "mirror02", "ac01")
# その中でも当たり判定にしないメッシュ（水面・小さな金具）。
STATIC_COLLIDE_SKIP = re.compile(r"(_water$|_lock$|_handle\d*$|_closer\d*$|_bar$)")
# メッシュ 1 個あたりの箱の最大数。
STATIC_MAX_BOXES = 14
# 描かない物（影を落とすためだけの外殻）。
SKIP = {"apartment01_shadow"}
SHELL = "apartment01"
# 描かない材質: 窓のガラス。エンジン（Filament）では半透明の面も影を落とすので、
# 残すと窓から日が入らない。
NO_DRAW = re.compile(r"^window\d+_glass")

# 消す場所: 洗面所（洗濯機・洗面台）と風呂場 = 部屋の北西の一角（x, z の範囲 m、エンジンの
# 座標）。XR カメラ cam0 の席から見えないので、中の物・照明・躯体の床 / 天井 / 内壁をまとめて
# 描かない（動く物が減って軽くなる）。中心がこの範囲にあるまとまりと、頂点が全部この範囲に
# ある躯体の三角形を落とす。廊下側の壁の面（x = -0.43）は範囲の外なので残る。
REMOVED_AREA = (-4.0, -0.5, 0.0, 5.5)
# 消す場所の入口で開いている扉を閉める（空になった洗面所が廊下から見えないように）。
# まとまりの名前 → (Y まわりに回す角 度, 閉めた扉の中心の x, z)。枠（_frame）は動かさない。
# 角度は開いた扉の板の向き（-X から 9.5° 開いた所）を -Z（枠の向き）へ揃える値。
CLOSE_DOORS = {"door03": (-99.5, -0.51, 2.20)}

ROOM_NAME = "room"
# 布（<cloth>）にする物。部屋のモデルには焼かず、エンジンが Chrono の FEA のシェルで揺らす
# （見た目は色 1 つ + ひだ。元のメッシュとテクスチャは使わない）。
CLOTH = {"curtain01"}
# 布の後ろの面（窓ガラス）までの距離。いちばん窓に近い布からこれだけ後ろに面を置く。
CLOTH_WALL_GAP = 0.04


def stem(path: str) -> str:
    return os.path.splitext(os.path.basename(path))[0]


def dynamic_rule(stems):
    for prefix, mass, boxes in DYNAMIC:
        for s in stems:
            if s.startswith(prefix) and s not in NEVER_DYNAMIC:
                return prefix, mass, boxes
    return None


def rider_rule(stems):
    """全部のメッシュが載り物なら (相手の頭, 距離)。"""
    rule = None
    for s in stems:
        hit = next((v for k, v in RIDERS.items() if s.startswith(k)), None)
        if hit is None:
            return None
        rule = hit
    return rule


# ---- 小さな数学 -----------------------------------------------------------------
def in_removed_area(x: float, z: float) -> bool:
    x0, x1, z0, z1 = REMOVED_AREA
    return x0 <= x <= x1 and z0 <= z <= z1


def rot_y(deg: float) -> np.ndarray:
    a = np.radians(deg)
    c, s_ = np.cos(a), np.sin(a)
    return np.array([[c, 0.0, s_], [0.0, 1.0, 0.0], [-s_, 0.0, c]])


def orthonormal(m3: np.ndarray) -> np.ndarray:
    u, _, vt = np.linalg.svd(m3)
    r = u @ vt
    if np.linalg.det(r) < 0:
        u[:, -1] *= -1
        r = u @ vt
    return r


def euler_deg(r: np.ndarray):
    """R = Rz Ry Rx（エンジンのオイラー角の約束、度）。"""
    sy = -r[2, 0]
    ry = math.asin(max(-1.0, min(1.0, sy)))
    if abs(sy) < 0.99999:
        rx = math.atan2(r[2, 1], r[2, 2])
        rz = math.atan2(r[1, 0], r[0, 0])
    else:
        rx = math.atan2(-r[1, 2], r[1, 1])
        rz = 0.0
    return [math.degrees(rx), math.degrees(ry), math.degrees(rz)]


def direction_euler(direction: np.ndarray):
    """(0, -1, 0) を direction へ回す最短の回転 → オイラー角（度）。"""
    a = np.array([0.0, -1.0, 0.0])
    b = direction / np.linalg.norm(direction)
    axis = np.cross(a, b)
    s, c = float(np.linalg.norm(axis)), float(a @ b)
    if s < 1e-9:
        return [0.0, 0.0, 0.0] if c > 0 else [180.0, 0.0, 0.0]
    k = axis / s
    kx = np.array([[0, -k[2], k[1]], [k[2], 0, -k[0]], [-k[1], k[0], 0]])
    return euler_deg(np.eye(3) + s * kx + (1 - c) * (kx @ kx))


def fmt(values, digits=4) -> str:
    out = []
    for v in values:
        s = f"{float(v):.{digits}f}"
        if "." in s:
            s = s.rstrip("0").rstrip(".")
        out.append("0" if s in ("-0", "") else s)
    return " ".join(out)


def texture_size(extent: float, tiled: bool) -> int:
    if tiled or extent > 2.0:
        return 1024
    if extent > 0.8:
        return 512
    return 256


# ---- まとまり（家具 1 個）--------------------------------------------------------
class Group:
    def __init__(self, key, name):
        self.key = key
        self.name = name
        self.renderers = []
        self.world = None          # まとまりの根の行列（右手系）

    @property
    def stems(self):
        seen = []
        for r in self.renderers:
            s = stem(r.fbx)
            if s not in seen:
                seen.append(s)
        return seen

    def center(self):
        return np.mean([us.to_engine(r.world)[:3, 3] for r in self.renderers], axis=0)


class Baker:
    """レンダラ 1 個ぶんの三角形を、右手系のワールドへ焼いて返す。"""

    def __init__(self, pack):
        self.pack = pack
        self.materials: dict = {}

    def material(self, path):
        if path not in self.materials:
            self.materials[path] = glbwrite.UnityMaterial(self.pack, path)
        return self.materials[path]

    def parts(self, renderer):
        scene = self.pack.fbx(renderer.fbx)
        models = list(scene.walk())
        model = None
        if renderer.mesh is None:
            model = next((m for m in models if m.mesh is not None), None)
        else:
            model = next((m for m in models if m.name == renderer.mesh), None)
        if model is None or model.mesh is None:
            return []
        unit = scene.unit_scale / 100.0
        world = us.to_engine(renderer.world)
        out = []
        for slot, (pos, nrm, uv) in glbwrite.mesh_parts(model.mesh, unit).items():
            p, n, flip = glbwrite.bake(pos, nrm, world)
            mat_path = renderer.materials[slot] if slot < len(renderer.materials) else None
            out.append((self.material(mat_path), p, n, uv, flip))
        return out


def build(args):
    pack = us.UnityPack(PACK)
    flat = us.flatten_scene(pack, os.path.join(PACK, "Scenes", "Apartment.unity"))
    for w in flat.warnings:
        print("warning:", w)
    baker = Baker(pack)
    textures = glbwrite.TextureCache()

    groups: dict = {}
    for r in flat.renderers:
        if stem(r.fbx) in SKIP:
            continue
        g = groups.setdefault(r.group, Group(r.group, r.group_name))
        g.renderers.append(r)
        g.world = us.to_engine(r.group_world)
    # 洗面所と風呂場（REMOVED_AREA）の中の物を落とす。躯体（中心が原点）と閉める扉は残す。
    removed = [k for k, g in groups.items()
               if g.name not in CLOSE_DOORS and SHELL not in g.stems
               and in_removed_area(g.center()[0], g.center()[2])]
    for k in removed:
        del groups[k]
    print(f"removed area: {len(removed)} groups dropped")

    # 載り物を相手のまとまりへ移す。
    riders = []
    for g in list(groups.values()):
        rule = rider_rule(g.stems)
        if rule is None:
            continue
        host_prefix, reach = rule
        c = g.center()
        best, best_d = None, reach
        for h in groups.values():
            if h is g or not any(s.startswith(host_prefix) for s in h.stems):
                continue
            d = float(np.linalg.norm((h.center() - c)[[0, 2]]))
            if d < best_d:
                best, best_d = h, d
        if best is not None:
            best.renderers.extend(g.renderers)
            del groups[g.key]
        else:
            riders.append(g.key)

    static_groups, dynamic_groups = [], []
    for g in groups.values():
        rule = dynamic_rule(g.stems)
        if rule is not None:
            dynamic_groups.append((g, rule))
        elif g.key in riders:
            dynamic_groups.append((g, (g.stems[0], RIDER_ALONE_MASS, 1)))
        else:
            static_groups.append(g)
    dynamic_groups.sort(key=lambda item: (item[1][0], tuple(np.round(item[0].center(), 3))))

    report = []
    xml_assets, xml_bodies, xml_crash = [], [], []

    # ---- 部屋（動かない物）---------------------------------------------------
    per_material: dict = {}
    room_boxes = []       # (名前, 中心, 大きさ, オイラー角)
    world_boxes = []      # めり込みの点検用: (持ち主, 中心, 半分の大きさ, 回転)
    shell_tris = []
    cloth_items = []      # (レンダラ, 材質, 最小の角, 最大の角)
    for g in static_groups:
        stems_ = g.stems
        # 閉める扉: 枠以外（扉の板と取っ手）をまとめて Y まわりに回し、中心を閉めた位置へ。
        door_fix = None
        if g.name in CLOSE_DOORS:
            deg, cx, cz = CLOSE_DOORS[g.name]
            leaf = [p for r in g.renderers if not (r.mesh or r.name).endswith("_frame")
                    for _, p, _, _, _ in baker.parts(r)]
            pts = np.concatenate(leaf)
            c = 0.5 * (pts.min(axis=0) + pts.max(axis=0))
            door_fix = (rot_y(deg), c, np.array([cx, c[1], cz]))
        for r in g.renderers:
            parts = baker.parts(r)
            if door_fix is not None and not (r.mesh or r.name).endswith("_frame"):
                R, c, target = door_fix
                parts = [(mat, (p - c) @ R.T + target, n @ R.T, uv, flip) for mat, p, n, uv, flip in parts]
            if stem(r.fbx) == SHELL:
                # 躯体のうち、消す場所に収まる三角形（床・天井・内壁）を落とす。
                kept = []
                for mat, p, n, uv, flip in parts:
                    t = p.reshape(-1, 3, 3)
                    inside = ((t[:, :, 0] >= REMOVED_AREA[0]) & (t[:, :, 0] <= REMOVED_AREA[1]) &
                              (t[:, :, 2] >= REMOVED_AREA[2]) & (t[:, :, 2] <= REMOVED_AREA[3])).all(axis=1)
                    keep = np.repeat(~inside, 3)
                    if keep.any():
                        kept.append((mat, p[keep], n[keep], uv[keep], flip))
                parts = kept
            if stem(r.fbx) in CLOTH and parts:
                pts = np.concatenate([p for _, p, _, _, _ in parts])
                cloth_items.append((r, parts[0][0], pts.min(axis=0), pts.max(axis=0)))
                continue
            is_shell = stem(r.fbx) == SHELL
            for mat, p, n, uv, flip in parts:
                if NO_DRAW.search(mat.name):
                    continue
                slot = per_material.setdefault(mat.path, {"mat": mat, "p": [], "n": [], "uv": [],
                                                           "extent": 0.0, "shell": False})
                if flip:      # 巻き方をここで直しておく（まとめた後は区別できない）
                    p = p.reshape(-1, 3, 3)[:, ::-1].reshape(-1, 3)
                    n = n.reshape(-1, 3, 3)[:, ::-1].reshape(-1, 3)
                    uv = uv.reshape(-1, 3, 2)[:, ::-1].reshape(-1, 2)
                slot["p"].append(p)
                slot["n"].append(n)
                slot["uv"].append(uv)
                slot["extent"] = max(slot["extent"], float(np.max(p.max(axis=0) - p.min(axis=0))))
                slot["shell"] = slot["shell"] or is_shell
                if is_shell:
                    shell_tris.append(p.reshape(-1, 3, 3))
            # 設備の当たり判定: メッシュ 1 個ずつ、そのメッシュの向きの格子から箱を作る。
            if any(s.startswith(STATIC_COLLIDE) for s in stems_) and parts:
                label = r.mesh or r.name
                if STATIC_COLLIDE_SKIP.search(label):
                    continue
                world = us.to_engine(r.world)
                rot = orthonormal(world[:3, :3])
                if door_fix is not None and not label.endswith("_frame"):
                    rot = door_fix[0] @ rot   # 閉めた扉の向き（部品の点は上で回してある）
                local = np.concatenate([p for _, p, _, _, _ in parts]) @ rot    # = rot^T · p
                extent = local.max(axis=0) - local.min(axis=0)
                pitch = float(np.clip(extent.max() / 40.0, 0.015, 0.04))
                pts, nrm = collision.sample_surface(local.reshape(-1, 3, 3), None, pitch * 0.5)
                boxes, _ = collision.boxes_from_points(pts, nrm, pitch, True, STATIC_MAX_BOXES,
                                                       min_cells=3)
                if not boxes:
                    boxes = [collision.bounding_box(local)]
                for center, size in boxes:
                    room_boxes.append((label, rot @ center, np.maximum(size, 0.01), euler_deg(rot)))
                    world_boxes.append((ROOM_NAME, rot @ center, 0.5 * np.maximum(size, 0.01), rot))

    # 躯体（床・壁・天井）: 面の向きごとの板（表は面の位置ぴったり、裏へ厚み）。
    if shell_tris:
        tris = np.concatenate(shell_tris)
        boxes, skew = collision.shell_slabs(tris, args.shell_pitch, 0.15)
        for center, size in boxes:
            room_boxes.append(("shell", center, size, [0.0, 0.0, 0.0]))
            world_boxes.append((ROOM_NAME, center, 0.5 * size, np.eye(3)))
        report.append(f"shell: {len(boxes)} slabs" +
                      (f" ({skew} triangles are not axis-aligned - no collision)" if skew else ""))

    room_file = os.path.join(OUT_DIR, "room.glb")
    if not args.no_glb and not args.report:
        builder = glbwrite.GlbBuilder(textures)
        for path, slot in sorted(per_material.items(), key=lambda kv: str(kv[0])):
            mat = slot["mat"]
            tiled = mat.scale[0] > 1.5 or mat.scale[1] > 1.5
            builder.add_mesh(mat.name, np.concatenate(slot["p"]), np.concatenate(slot["n"]),
                             np.concatenate(slot["uv"]), False, mat,
                             texture_size(slot["extent"], tiled), double_sided=slot["shell"])
        builder.write(room_file)
        print(f"room.glb: {os.path.getsize(room_file) / 1e6:.1f} MB, {len(per_material)} materials")
    report.append(f"room: {len(static_groups)} static objects, {len(per_material)} materials, "
                  f"{len(room_boxes)} collision boxes")

    xml_assets.append(f'    <mesh name="jp_room" file="{OUT_REL}/room.glb" scale="1"/>')
    lines = ['    <prefab name="room">',
             '      <part name="room" type="mesh" mesh="jp_room" size="1 1 1"/>']
    for i, (label, center, size, euler) in enumerate(room_boxes):
        rot = "" if max(abs(e) for e in euler) < 1e-3 else f' euler="{fmt(euler, 2)}"'
        lines.append(f'      <part name="c{i}_{label[:40]}" type="box" pos="{fmt(center)}"{rot} '
                     f'size="{fmt(size)}" collide="true" visible="false"/>')
    lines.append("    </prefab>")
    xml_assets.extend(lines)

    # ---- 布（カーテン）--------------------------------------------------------
    # 外接箱の薄い向きが布の法線。上の辺の中央が pos、表（+Z）は部屋の中心の側へ向ける。
    xml_cloths = []
    wall_at: dict = {}    # (薄い軸, 向き) → 布の後ろの面の位置（いちばん窓に近い布から）
    cloth_specs = []
    for r, mat, lo, hi in cloth_items:
        ext = hi - lo
        thin = 2 if ext[2] <= ext[0] else 0
        wide = 0 if thin == 2 else 2
        center = 0.5 * (lo + hi)
        facing = 1.0 if center[thin] <= 0.0 else -1.0     # 部屋の中心（原点）の側
        key = (thin, facing)
        back = center[thin] - facing * (0.5 * ext[thin] + CLOTH_WALL_GAP)
        wall_at[key] = back if key not in wall_at else (min(wall_at[key], back) if facing > 0
                                                       else max(wall_at[key], back))
        cloth_specs.append((r, mat, lo, hi, thin, wide, facing, key))
    cloth_specs.sort(key=lambda s: (s[4], round(float(0.5 * (s[2] + s[3])[s[5]]), 2),
                                    round(float(0.5 * (s[2] + s[3])[s[4]]), 3)))
    for i, (r, mat, lo, hi, thin, wide, facing, key) in enumerate(cloth_specs):
        ext = hi - lo
        center = 0.5 * (lo + hi)
        width, height = float(ext[wide]), float(ext[1])
        pos = [float(center[0]), float(hi[1]), float(center[2])]
        if thin == 2:
            yaw = 0.0 if facing > 0 else 180.0
        else:
            yaw = 90.0 if facing > 0 else -90.0
        # 色: 材質の色 × テクスチャの平均（文書の rgba はリニア）。透ける材質はレース。
        rgb = np.array(mat.colors.get("_Color", [1.0, 1.0, 1.0, 1.0])[:3], dtype=float)
        alpha = 1.0
        tex = mat.tex.get("_MainTex")
        if tex and os.path.exists(tex):
            im = np.asarray(Image.open(tex).convert("RGBA").resize((32, 32)), dtype=float) / 255.0
            rgb = rgb * im[..., :3].reshape(-1, 3).mean(axis=0)
            alpha = float(im[..., 3].mean())
        lace = mat.mode != 0 or alpha < 0.9
        linear = glbwrite.srgb_to_linear(rgb)
        # このパックのカーテンは窓の脇へ寄せて束ねた形（幅 0.3〜0.4 m）。束ねた布は幅あたりの
        # 重さが増えるので面密度を上げ、ひだは元の束の厚みぶんの深さにする。
        nx = int(np.clip(round(width / 0.13), 3, 10))
        depth = float(np.clip(ext[thin], 0.02, 0.12))
        attrs = [f'name="curtain{i + 1}"', f'body="{ROOM_NAME}"', f'pos="{fmt(pos)}"']
        if yaw:
            attrs.append(f'euler="0 {fmt([yaw], 1)} 0"')
        attrs += [f'size="{fmt([width, height], 3)}"', f'segments="{nx} 14"']
        if lace:
            attrs += ['density="0.08"', 'stretch="300"', 'bend="0.00002"',
                      f'pleats="{max(3, round(width / 0.11))}"', 'pleatdepth="0.03"']
        else:
            attrs += ['density="0.6"', f'pleats="{max(3, round(width / 0.07))}"',
                      f'pleatdepth="{fmt([depth], 3)}"']
        attrs += [f'rgba="{fmt(list(linear) + [1.0], 3)}"', 'roughness="0.95"']
        plane = [0.0, 0.0, 0.0]
        plane[thin] = float(wall_at[key])
        normal = [0.0, 0.0, 0.0]
        normal[thin] = facing
        lines = ["    <cloth " + " ".join(attrs) + ">",
                 f'      <plane pos="{fmt(plane)}" normal="{fmt(normal, 0)}"/>']
        if lo[1] > 0.005:      # 床（y = 0）より上で終わる布は、床を越えない
            lines.append('      <plane pos="0 0 0" normal="0 1 0"/>')
        lines.append("    </cloth>")
        xml_cloths.extend(lines)
        report.append(f"cloth curtain{i + 1}: {width:.2f} x {height:.2f} m at ({pos[0]:.2f}, "
                      f"{pos[1]:.2f}, {pos[2]:.2f}), bottom {lo[1]:.3f}, {'lace' if lace else 'drape'}, "
                      f"material {mat.name} (mode {mat.mode}, alpha {alpha:.2f})")

    # ---- 動く物 --------------------------------------------------------------
    made: dict = {}       # 中身のハッシュ → プレハブ名
    asset_boxes: dict = {}
    counters: dict = {}
    names_used: dict = {}
    for g, (prefix, mass, max_boxes) in dynamic_groups:
        rot = orthonormal(g.world[:3, :3])
        scale = float(np.mean(np.linalg.norm(g.world[:3, :3], axis=0)))
        baked, solid = [], []
        for r in g.renderers:
            parts = baker.parts(r)
            baked.extend(parts)
            # 葉・掛け布団のような載り物は当たり判定の形に入れない（葉先まで箱にすると
            # 壁や隣の物にめり込む）。
            if not any(stem(r.fbx).startswith(k) for k in RIDERS):
                solid.extend(parts)
        if not baked:
            continue
        if not solid:
            solid = baked
        all_world = np.concatenate([p for _, p, _, _, _ in baked])
        local_all = all_world @ rot
        lo, hi = local_all.min(axis=0), local_all.max(axis=0)
        # 原点（= 重心）は載り物を除いた本体の外接箱の中心。葉や掛け布団まで入れると、
        # 花びんや鉢の重心が本体より上へ出て、置いただけで倒れる。
        solid_local = np.concatenate([p for _, p, _, _, _ in solid]) @ rot
        center_local = 0.5 * (solid_local.min(axis=0) + solid_local.max(axis=0))
        origin = rot @ center_local
        extent = hi - lo

        local_parts = []
        for mat, p, n, uv, flip in baked:
            local_parts.append((mat, p @ rot - center_local, n @ rot, uv, flip))
        solid_pts = np.concatenate([p for _, p, _, _, _ in solid]) @ rot - center_local
        # 同じ物を同じ大きさで置いたものは 1 つのモデルを使い回す（向きの違いで座標の
        # 端数が変わるので、形そのものではなく名前・材質・大きさ・頂点数で見分ける）。
        key = hashlib.sha1(repr((sorted(g.stems), sorted(str(m.path) for m, *_ in baked),
                                 len(all_world), [round(float(v), 3) for v in extent],
                                 [round(float(v), 3) for v in local_all.mean(axis=0) - center_local]
                                 )).encode()).hexdigest()

        if key not in made:
            counters[prefix] = counters.get(prefix, 0) + 1
            asset = f"jp_{re.sub(r'[^A-Za-z0-9_]', '_', prefix)}_{counters[prefix]}"
            made[key] = asset
            if not args.no_glb and not args.report:
                builder = glbwrite.GlbBuilder(textures)
                size = texture_size(float(extent.max()), False)
                for mat, lp, ln, uv, flip in local_parts:
                    builder.add_mesh(mat.name, lp, ln, uv, flip, mat, size)
                builder.write(os.path.join(OUT_DIR, asset + ".glb"))
            # 当たり判定の箱（家具のローカル）。
            local_pts = solid_pts
            feet = 0
            if max_boxes == 1:
                c, sz = collision.bounding_box(local_pts)
                if prefix.startswith("pillow"):      # 柔らかい物は少し小さめに
                    sz = sz * 0.8
                boxes = [(c, sz)]
                cover = 1.0
            elif max_boxes < 0:
                boxes = collision.slab_boxes(local_pts, -max_boxes)
                cover = 1.0
            else:
                pitch = float(np.clip(extent.max() / 60.0, 0.012, 0.025))
                tris = local_pts.reshape(-1, 3, 3)
                pts, nrm = collision.sample_surface(tris, None, pitch * 0.5)
                # 物の「上」（ワールドの +Y）がローカルのどの軸か。軸に沿って置いた物だけ、
                # 底に接する箱（脚）を箱の数の上限とは別に残す（collision.py の 5）。
                up = rot.T @ np.array([0.0, 1.0, 0.0])
                k = int(np.argmax(np.abs(up)))
                down = (k, float(np.sign(up[k]))) if abs(up[k]) > 0.9 else None
                boxes, cover = collision.boxes_from_points(pts, nrm, pitch, True, max_boxes,
                                                           min_cells=4, down=down)
                feet = max(0, len(boxes) - max_boxes)
                if cover < 0.8:
                    report.append(f"  !! {asset}: boxes cover only {cover * 100:.0f}% of the solid cells")
            asset_boxes[asset] = boxes
            xml_assets.append(f'    <mesh name="{asset}" file="{OUT_REL}/{asset}.glb" scale="1"/>')
            lines = [f'    <prefab name="{asset}">',
                     f'      <part name="mesh" type="mesh" mesh="{asset}" size="1 1 1"/>']
            for i, (c, s) in enumerate(boxes):
                lines.append(f'      <part name="c{i}" type="box" pos="{fmt(c)}" size="{fmt(s)}" '
                             f'collide="true" visible="false"/>')
            lines.append("    </prefab>")
            xml_assets.extend(lines)
            feet_note = f" incl. {feet} feet" if max_boxes > 1 and feet > 0 else ""
            report.append(f"{asset}: extent {fmt(extent, 2)} m, {len(boxes)} boxes{feet_note} "
                          f"({cover * 100:.0f}%)")
        asset = made[key]

        base = re.sub(r"[^A-Za-z0-9_]", "_", prefix)
        names_used[base] = names_used.get(base, 0) + 1
        body = f"{base}_{names_used[base]}"
        for c, sz in asset_boxes[asset]:
            world_boxes.append((body, origin + rot @ c, 0.5 * np.asarray(sz), rot))
        m = max(0.05, mass * scale ** 3)
        e = euler_deg(rot)
        rot_attr = "" if max(abs(v) for v in e) < 1e-3 else f' euler="{fmt(e, 2)}"'
        xml_bodies.append(f'    <body name="{body}" pos="{fmt(origin)}"{rot_attr} mass="{fmt([m], 3)}">\n'
                          f'      <prefab name="{asset}"/>\n'
                          f'      <event name="crash"/>\n'
                          f'    </body>')
        # ぶつかったときのガシャン（イベント crash が鳴らす 3D の音。group="crash" = 待機中は
        # quake.txt の audiogroup:crash.volume が黙らせる）。重い物ほど低く、軽い物ほど
        # 高く鳴らす（5 kg で元の高さ）。部屋が揺れて動くのでドップラーは切る。
        pitch = float(np.clip((5.0 / m) ** 0.15, 0.7, 1.4))
        xml_crash.append(f'    <audiosource name="crash_{body}" body="{body}" clip="{CRASH_CLIP}" '
                         f'pitch="{fmt([pitch], 2)}" volume="0.35" group="crash" playonawake="false" spatialblend="1" mindistance="2" doppler="0"/>')
    report.append(f"dynamic: {len(xml_bodies)} bodies, {len(made)} unique models")

    # ---- めり込みの点検 -------------------------------------------------------
    # 置いた姿勢で当たり判定の箱どうしが深く重なっていると、始めた瞬間に押し出されて
    # 物が飛ぶ。持ち主の違う箱の組を全部調べて、深い順に出す。
    radius = [float(np.linalg.norm(h)) for _, _, h, _ in world_boxes]
    worst: dict = {}
    detail: dict = {}
    for i, (owner_a, ca, ha, ra) in enumerate(world_boxes):
        if owner_a == ROOM_NAME:
            continue
        for j, (owner_b, cb, hb, rb) in enumerate(world_boxes):
            if owner_b == owner_a or (owner_b != ROOM_NAME and j < i):
                continue
            if np.linalg.norm(ca - cb) > radius[i] + radius[j]:
                continue
            depth = collision.obb_penetration(ca, ha, ra, cb, hb, rb)
            if depth > args.overlap:
                pair = (owner_a, owner_b)
                if depth > worst.get(pair, 0.0):
                    worst[pair] = depth
                    detail[pair] = (f"box at {fmt(ca, 2)} size {fmt(2 * ha, 2)}  x  "
                                    f"box at {fmt(cb, 2)} size {fmt(2 * hb, 2)}")
    report.append(f"overlaps deeper than {args.overlap * 1000:.0f} mm: {len(worst)} pairs")
    for (owner_a, owner_b), depth in sorted(worst.items(), key=lambda kv: -kv[1])[:60]:
        report.append(f"  {owner_a} x {owner_b}: {depth * 1000:.0f} mm   ({detail[(owner_a, owner_b)]})")

    print("\n".join(report))
    if args.report:
        return

    # 室内の照明: Unity のシーンは同じ場所に「焼き込み用」と「実時間用」のライトを重ねて
    # 置いているので、近い物（0.6 m 以内）は 1 つにまとめる。スポットも点光源として置く
    # （どれも笠の中の電球で、円錐の角が 100° を超える）。面光源と平行光は使わない
    # （窓の光は太陽と環境光が受け持つ）。
    lamps = []
    for light in flat.lights:
        info = light.info
        if not info["enabled"] or info["type"] not in (0, 2):
            continue
        pos = us.to_engine(light.world)[:3, 3]
        if in_removed_area(pos[0], pos[2]):
            continue   # 消した洗面所・風呂場の照明
        near = next((l for l in lamps if np.linalg.norm(l["pos"] - pos) < 0.6), None)
        if near is None:
            lamps.append({"pos": pos, "color": np.asarray(info["color"][:3], dtype=float),
                          "intensity": float(info["intensity"]), "range": float(info["range"])})
        elif info["intensity"] > near["intensity"]:
            near["intensity"] = float(info["intensity"])
            near["range"] = max(near["range"], float(info["range"]))
    # 太陽: Unity の平行光の向き（ライトのローカル +Z が光の進む向き）。エンジンのライトは
    # 「回転ゼロ = 真下」なので、(0, -1, 0) をその向きへ回す最短の回転のオイラー角にする。
    sun_dir = np.array([0.40, -0.31, 0.86])
    for light in flat.lights:
        if light.info["enabled"] and light.info["type"] == 1:
            sun_dir = orthonormal(us.to_engine(light.world)[:3, :3])[:, 2].copy()
            break
    sun_dir /= np.linalg.norm(sun_dir)
    sun = (f'    <light name="sun" type="sun" pos="0 8 -8" euler="{fmt(direction_euler(sun_dir), 2)}" '
           f'diffuse="1 0.9 0.76" intensity="{fmt([args.sun_lux], 0)}" castshadow="true"/>')

    lights = []
    for i, lamp in enumerate(sorted(lamps, key=lambda l: tuple(np.round(l["pos"], 2)))):
        color = glbwrite.srgb_to_linear(lamp["color"])
        lights.append(f'    <light name="lamp{i + 1}" type="point" pos="{fmt(lamp["pos"], 3)}" '
                      f'diffuse="{fmt(color, 3)}" '
                      f'intensity="{fmt([args.lamp_lumen * lamp["intensity"]], 0)}" '
                      f'falloff="{fmt([max(4.0, 2.0 * lamp["range"])], 1)}" castshadow="false"/>')

    with open(os.path.join(HERE, "quake.txt"), "r", encoding="utf-8") as fh:
        formula_lines = [ln.rstrip("\n") for ln in fh]
    with open(os.path.join(HERE, "scene_template.xml"), "r", encoding="utf-8") as fh:
        template = fh.read()

    def xml_escape(text: str) -> str:
        return (text.replace("&", "&amp;").replace('"', "&quot;").replace("<", "&lt;")
                .replace(">", "&gt;"))

    source = "\n".join(f'      <source line="{xml_escape(ln)}"/>' for ln in formula_lines)
    text = (template
            .replace("{{ASSETS}}", "\n".join(xml_assets))
            .replace("{{BODIES}}", "\n".join(xml_bodies))
            .replace("{{CLOTHS}}", "\n".join(xml_cloths))
            .replace("{{CRASH_SOURCES}}", "\n".join(xml_crash))
            .replace("{{LIGHTS}}", "\n".join(lights))
            .replace("{{SUN}}", sun)
            .replace("{{ENV_FILE}}", f"{OUT_REL}/room_env.hdr")
            .replace("{{FORMULA_SOURCE}}", source)
            .replace("{{WAVE_FILE}}", WAVE_FILE))
    os.makedirs(os.path.dirname(SCENE_PATH), exist_ok=True)
    with open(SCENE_PATH, "w", encoding="utf-8", newline="\n") as fh:
        fh.write(text)
    print(f"wrote {os.path.relpath(SCENE_PATH, REPO)} ({len(text) / 1024:.0f} KB)")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--no-glb", action="store_true", help="モデルを書かず、シーン文書だけ作り直す")
    ap.add_argument("--report", action="store_true", help="仕分けと箱の数の一覧だけ出す")
    ap.add_argument("--shell-pitch", type=float, default=0.05, help="躯体の当たり判定の格子 (m)")
    ap.add_argument("--overlap", type=float, default=0.008,
                    help="めり込みの点検で報告する深さ (m)")
    ap.add_argument("--lamp-lumen", type=float, default=3000.0,
                    help="Unity のライトの強さ 1 あたりの光束 (lm)")
    ap.add_argument("--sun-lux", type=float, default=8000.0, help="太陽の照度 (lx)")
    build(ap.parse_args())


if __name__ == "__main__":
    main()
