# 汎用の VR コントローラの 3D モデル（assets/models/xr/generic_controller.glb）を作る。
#
# OpenXR のランタイムがコントローラの本物のモデルをくれないとき（PC の Meta のランタイム・
# 拡張の無いランタイム）に、XR の手へ描く代わりの見た目（src/app/XrControllerModels.cpp）。
# 特定の製品を写したものではなく、握り・頭・スティック・ボタン 2 つ・トリガー・握りボタンの
# よくある形。標準ライブラリだけで動く（numpy / trimesh / manifold3d は要らない）:
#
#     python samples/xr_controller/gen_controller.py
#
# 座標は OpenXR の握りの姿勢（grip pose）そのもの = glTF のルートを握りの姿勢に置けば合う:
#   -Z = 握りの筒の軸に沿って親指の側（上・やや前）、+X = 右、+Y = 手の甲の側（使う人の方）、
#   -Y = 指を回す側（トリガーと握りボタンはこちら）。単位はメートル。左右で同じモデルを使う。
#
# 動くノード（エンジンは置いた姿勢に「重ねて」動かす = 名前と動き方を変えたら
# XrControllerModels.cpp も直す）:
#   trigger    … 原点 = 回転の軸。押すと X 軸まわりに -kTriggerDeg（下端が握りの方へ）
#   squeeze    … 押すと +Y へ kSqueezeTravel（握りへ沈む）
#   thumbstick … 原点 = 頭の上面、向き = 上面（-Z = スティックの軸）。倒すと X / Y 軸まわりに傾く
#   button_1 / button_2 … 上面のボタン（動かさない）
import json
import math
import os
import struct

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.normpath(os.path.join(HERE, "..", "..", "assets", "models", "xr", "generic_controller.glb"))

# ---- 寸法（m）------------------------------------------------------------------
HEAD_CENTER = (0.0, -0.004, -0.050)   # 頭の中心
HEAD_HALF = (0.029, 0.034, 0.013)     # 頭の半寸法（X 幅・Y 奥行・Z 厚み）
HEAD_TILT_DEG = 20.0                   # 上面を使う人の方（+Y）へ傾ける
TRIGGER_PIVOT = (0.0, -0.024, -0.044)  # トリガーの回転の軸（頭の前の下）
TRIGGER_CENTER = (0.0, -0.029, -0.030)
TRIGGER_HALF = (0.0085, 0.0065, 0.0135)
SQUEEZE_CENTER = (0.0, -0.0195, 0.012)
SQUEEZE_HALF = (0.0095, 0.0045, 0.017)
STICK_AT = (0.0, -0.006)               # 上面の上のスティックの位置（上面の X, Y）
BUTTONS_AT = [(-0.0095, 0.012), (0.0095, 0.012)]

# ---- 材質（色はリニア値）-------------------------------------------------------------
MATERIALS = [
    {"name": "body", "baseColorFactor": [0.030, 0.032, 0.036, 1.0], "metallicFactor": 0.0, "roughnessFactor": 0.55},
    {"name": "face", "baseColorFactor": [0.012, 0.013, 0.015, 1.0], "metallicFactor": 0.0, "roughnessFactor": 0.35},
    {"name": "rubber", "baseColorFactor": [0.008, 0.008, 0.009, 1.0], "metallicFactor": 0.0, "roughnessFactor": 0.9},
    {"name": "button", "baseColorFactor": [0.10, 0.105, 0.115, 1.0], "metallicFactor": 0.0, "roughnessFactor": 0.4},
    {"name": "accent", "baseColorFactor": [0.05, 0.22, 0.55, 1.0], "metallicFactor": 0.2, "roughnessFactor": 0.3},
]
M_BODY, M_FACE, M_RUBBER, M_BUTTON, M_ACCENT = range(5)


# ---- 小さなベクトル -------------------------------------------------------------------
def add(a, b): return (a[0] + b[0], a[1] + b[1], a[2] + b[2])
def sub(a, b): return (a[0] - b[0], a[1] - b[1], a[2] - b[2])
def mul(a, s): return (a[0] * s, a[1] * s, a[2] * s)
def cross(a, b): return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])
def norm(a):
    l = math.sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2])
    return (a[0] / l, a[1] / l, a[2] / l) if l > 1e-12 else (0.0, 0.0, 0.0)


def rot_x(deg):
    a = math.radians(deg); c, s = math.cos(a), math.sin(a)
    return lambda p: (p[0], p[1] * c - p[2] * s, p[1] * s + p[2] * c)


def quat_x(deg):
    a = math.radians(deg) * 0.5
    return [math.sin(a), 0.0, 0.0, math.cos(a)]  # x y z w


def spow(v, e):
    return math.copysign(abs(v) ** e, v)


# ---- 網の目のメッシュ（P(u, v) を格子で張り、法線は面の法線の平均）-------------------------
def grid_mesh(fn, nu, nv, wrap_u=True):
    """fn(i/nu, j/nv) -> 点。u は wrap_u なら輪。三角形は外向き（呼び手が向きを合わせる）。"""
    cols = nu if wrap_u else nu + 1
    pts = [fn(i / nu, j / nv) for j in range(nv + 1) for i in range(cols)]
    tris = []
    for j in range(nv):
        for i in range(nu):
            i1 = (i + 1) % cols if wrap_u else i + 1
            a, b = j * cols + i, j * cols + i1
            c, d = (j + 1) * cols + i, (j + 1) * cols + i1
            tris.append((a, b, d))
            tris.append((a, d, c))
    return pts, tris


def smooth_normals(pts, tris):
    acc = [(0.0, 0.0, 0.0)] * len(pts)
    for a, b, c in tris:
        n = cross(sub(pts[b], pts[a]), sub(pts[c], pts[a]))  # 面積の重み
        acc[a] = add(acc[a], n); acc[b] = add(acc[b], n); acc[c] = add(acc[c], n)
    # 極（同じ位置の点）の法線をそろえる
    by_pos = {}
    for i, p in enumerate(pts):
        by_pos.setdefault((round(p[0], 7), round(p[1], 7), round(p[2], 7)), []).append(i)
    out = list(acc)
    for idx in by_pos.values():
        if len(idx) > 1:
            s = (0.0, 0.0, 0.0)
            for i in idx: s = add(s, acc[i])
            for i in idx: out[i] = s
    return [norm(n) for n in out]


def orient_outward(pts, tris, center):
    """全体として中心から外向きになるように三角形の巻きをそろえる。"""
    score = 0.0
    for a, b, c in tris:
        n = cross(sub(pts[b], pts[a]), sub(pts[c], pts[a]))
        m = mul(add(add(pts[a], pts[b]), pts[c]), 1.0 / 3.0)
        score += n[0] * (m[0] - center[0]) + n[1] * (m[1] - center[1]) + n[2] * (m[2] - center[2])
    return tris if score >= 0 else [(a, c, b) for a, b, c in tris]


def lathe(profile, seg=48):
    """Z 軸まわりの回転体。profile = [(半径, z), ...]（端は半径 0 で閉じる）。"""
    n = len(profile) - 1
    def fn(u, v):
        r, z = profile[min(n, int(round(v * n)))]
        a = 2 * math.pi * u
        return (r * math.cos(a), r * math.sin(a), z)
    pts, tris = grid_mesh(fn, seg, n)
    cz = sum(z for _, z in profile) / len(profile)
    return pts, orient_outward(pts, tris, (0, 0, cz))


def superellipsoid(half, e_ns=0.4, e_ew=0.55, nu=40, nv=24):
    """角の丸い箱（超楕円体）。原点中心、半寸法 half。"""
    ax, ay, az = half
    def fn(u, v):
        th = 2 * math.pi * u            # 経度
        ph = -math.pi / 2 + math.pi * v  # 緯度
        cp, sp = math.cos(ph), math.sin(ph)
        return (ax * spow(cp, e_ns) * spow(math.cos(th), e_ew),
                ay * spow(cp, e_ns) * spow(math.sin(th), e_ew),
                az * spow(sp, e_ns))
    pts, tris = grid_mesh(fn, nu, nv)
    return pts, orient_outward(pts, tris, (0, 0, 0))


def torus(R, r, nu=48, nv=16):
    """Z 軸まわりの輪（XY 面の上）。"""
    def fn(u, v):
        a, b = 2 * math.pi * u, 2 * math.pi * v
        return ((R + r * math.cos(b)) * math.cos(a), (R + r * math.cos(b)) * math.sin(a), r * math.sin(b))
    pts, tris = grid_mesh(fn, nu, nv)
    # 輪は中心からの向きでは決まらないので、管の中心から外向きにそろえる
    good = []
    for a, b, c in tris:
        n = cross(sub(pts[b], pts[a]), sub(pts[c], pts[a]))
        m = mul(add(add(pts[a], pts[b]), pts[c]), 1.0 / 3.0)
        ring = norm((m[0], m[1], 0.0))
        tube = sub(m, mul(ring, R))
        good.append((a, b, c) if n[0] * tube[0] + n[1] * tube[1] + n[2] * tube[2] >= 0 else (a, c, b))
    return pts, good


def transform(mesh, f):
    pts, tris = mesh
    return [f(p) for p in pts], tris


def translate(mesh, t):
    return transform(mesh, lambda p: add(p, t))


# ---- 部品 ----------------------------------------------------------------------------
tilt = rot_x(HEAD_TILT_DEG)
face_origin = add(HEAD_CENTER, tilt((0.0, 0.0, -HEAD_HALF[2])))  # 頭の上面の中心


def on_face(x, y, lift=0.0):
    """上面の上の点（上面の座標 x, y と、上面から上への持ち上げ）。"""
    return add(face_origin, tilt((x, y, -lift)))


# 握り（回転体。下端が丸く、上ほど少し太い。上端は頭の中に隠れる）
handle_profile = [(0.0, 0.064), (0.008, 0.0628), (0.0125, 0.0600), (0.0158, 0.0555), (0.0172, 0.0480),
                  (0.0180, 0.0300), (0.0188, 0.0100), (0.0196, -0.0100), (0.0204, -0.0300),
                  (0.0190, -0.0420), (0.0, -0.0440)]
handle = lathe(handle_profile, 56)
head = transform(superellipsoid(HEAD_HALF, 0.35, 0.6, 56, 28), lambda p: add(HEAD_CENTER, tilt(p)))
# 上面のつやのある板（頭の上面に薄く重ねる）
face_plate = transform(superellipsoid((HEAD_HALF[0] - 0.003, HEAD_HALF[1] - 0.003, 0.0012), 0.3, 0.6, 56, 12),
                       lambda p: add(face_origin, tilt(add(p, (0.0, 0.0, -0.0004)))))
# スティックの根元の輪（色の差し）
stick_ring = transform(torus(0.0112, 0.0011, 48, 10),
                       lambda p: on_face(STICK_AT[0] + p[0], STICK_AT[1] + p[1], 0.0012 + p[2]))

# スティック（ノードの座標 = 上面の座標、原点 = 上面のスティックの位置。-Z が軸）
stick_shaft = lathe([(0.0, 0.0005), (0.0036, 0.0005), (0.0036, -0.0060), (0.0, -0.0060)], 24)
stick_cap = lathe([(0.0, -0.0105), (0.0060, -0.0102), (0.0088, -0.0096), (0.0096, -0.0088),
                   (0.0096, -0.0068), (0.0082, -0.0058), (0.0, -0.0058)], 40)
# ボタン（ノードの座標 = 上面の座標、原点 = 上面のボタンの位置）
button = lathe([(0.0, -0.0028), (0.0038, -0.0027), (0.0046, -0.0022), (0.0047, 0.0002), (0.0, 0.0002)], 32)
# トリガー（ノードの原点 = 回転の軸）と握りボタン（ノードの原点 = その中心）
trigger = translate(superellipsoid(TRIGGER_HALF, 0.45, 0.5, 32, 20), sub(TRIGGER_CENTER, TRIGGER_PIVOT))
squeeze = superellipsoid(SQUEEZE_HALF, 0.45, 0.5, 32, 20)


# ---- glTF（GLB）に書く -----------------------------------------------------------------
class Glb:
    def __init__(self):
        self.bin = bytearray()
        self.views, self.accessors, self.meshes, self.nodes = [], [], [], []

    def _view(self, data, target):
        while len(self.bin) % 4: self.bin.append(0)
        off = len(self.bin)
        self.bin += data
        self.views.append({"buffer": 0, "byteOffset": off, "byteLength": len(data), "target": target})
        return len(self.views) - 1

    def primitive(self, mesh, material):
        pts, tris = mesh
        nrm = smooth_normals(pts, tris)
        pos = b"".join(struct.pack("<3f", *p) for p in pts)
        nor = b"".join(struct.pack("<3f", *n) for n in nrm)
        idx = b"".join(struct.pack("<3I", *t) for t in tris)
        lo = [min(p[k] for p in pts) for k in range(3)]
        hi = [max(p[k] for p in pts) for k in range(3)]
        vp = self._view(pos, 34962); vn = self._view(nor, 34962); vi = self._view(idx, 34963)
        a0 = len(self.accessors)
        self.accessors += [
            {"bufferView": vp, "componentType": 5126, "count": len(pts), "type": "VEC3", "min": lo, "max": hi},
            {"bufferView": vn, "componentType": 5126, "count": len(pts), "type": "VEC3"},
            {"bufferView": vi, "componentType": 5125, "count": len(tris) * 3, "type": "SCALAR"},
        ]
        return {"attributes": {"POSITION": a0, "NORMAL": a0 + 1}, "indices": a0 + 2, "material": material}

    def mesh(self, name, parts):
        self.meshes.append({"name": name, "primitives": [self.primitive(m, mat) for m, mat in parts]})
        return len(self.meshes) - 1

    def node(self, **kw):
        self.nodes.append({k: v for k, v in kw.items() if v is not None})
        return len(self.nodes) - 1

    def write(self, path, root):
        doc = {
            "asset": {"version": "2.0", "generator": "Charon samples/xr_controller/gen_controller.py"},
            "scene": 0, "scenes": [{"nodes": [root]}],
            "nodes": self.nodes, "meshes": self.meshes, "materials": [
                {"name": m["name"], "pbrMetallicRoughness": {k: m[k] for k in
                                                              ("baseColorFactor", "metallicFactor", "roughnessFactor")}}
                for m in MATERIALS],
            "accessors": self.accessors, "bufferViews": self.views,
            "buffers": [{"byteLength": len(self.bin)}],
        }
        js = json.dumps(doc, separators=(",", ":")).encode("utf-8")
        js += b" " * ((4 - len(js) % 4) % 4)
        bn = bytes(self.bin) + b"\0" * ((4 - len(self.bin) % 4) % 4)
        total = 12 + 8 + len(js) + 8 + len(bn)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "wb") as f:
            f.write(struct.pack("<III", 0x46546C67, 2, total))
            f.write(struct.pack("<II", len(js), 0x4E4F534A)); f.write(js)
            f.write(struct.pack("<II", len(bn), 0x004E4942)); f.write(bn)
        return total


def main():
    g = Glb()
    face_q = quat_x(HEAD_TILT_DEG)
    children = []
    children.append(g.node(name="body", mesh=g.mesh("body", [(handle, M_BODY), (head, M_BODY),
                                                            (face_plate, M_FACE), (stick_ring, M_ACCENT)])))
    stick_mesh = g.mesh("thumbstick", [(stick_shaft, M_RUBBER), (stick_cap, M_RUBBER)])
    children.append(g.node(name="thumbstick", mesh=stick_mesh,
                           translation=list(on_face(*STICK_AT)), rotation=face_q))
    button_mesh = g.mesh("button", [(button, M_BUTTON)])
    for k, (x, y) in enumerate(BUTTONS_AT):
        children.append(g.node(name="button_%d" % (k + 1), mesh=button_mesh,
                               translation=list(on_face(x, y)), rotation=face_q))
    children.append(g.node(name="trigger", mesh=g.mesh("trigger", [(trigger, M_BODY)]),
                           translation=list(TRIGGER_PIVOT)))
    children.append(g.node(name="squeeze", mesh=g.mesh("squeeze", [(squeeze, M_BODY)]),
                           translation=list(SQUEEZE_CENTER)))
    root = g.node(name="generic_controller", children=children)
    size = g.write(OUT, root)
    print("wrote %s (%d bytes)" % (os.path.relpath(OUT), size))


if __name__ == "__main__":
    main()
