"""FBX（バイナリ 7.x と ASCII 6.1）からメッシュとノードの木を読む最小の読み手。

Blender も FBX SDK も使わない（ライセンスのあるモデルを外へ出さず、手元の
Python だけで .glb にするため）。読むのは静的なメッシュに要るものだけ:
ノードの木と TRS、頂点・法線・UV0・ポリゴンごとの材質番号、材質の名前。
スキン・アニメーション・ピボット・ジオメトリ変換は見ない（あれば warnings）。

    scene = load_fbx(path)
    scene.up_axis, scene.unit_scale     # GlobalSettings
    scene.roots -> [FbxModel]           # .children でたどる
    model.mesh -> FbxMesh | None
"""

from __future__ import annotations

import re
import struct
import zlib
from dataclasses import dataclass, field

import numpy as np


# ---- 汎用の木 ----------------------------------------------------------------
class Node:
    __slots__ = ("name", "props", "children")

    def __init__(self, name, props=None, children=None):
        self.name = name
        self.props = props if props is not None else []
        self.children = children if children is not None else []

    def find(self, name):
        for c in self.children:
            if c.name == name:
                return c
        return None

    def all(self, name):
        return [c for c in self.children if c.name == name]

    def value(self, name, default=None):
        c = self.find(name)
        if c is None or not c.props:
            return default
        return c.props[0]

    def array(self, name):
        """子ノード name の値を数値の配列で（バイナリは配列 1 個、ASCII は値の並び）。"""
        c = self.find(name)
        if c is None:
            return None
        if len(c.props) == 1 and isinstance(c.props[0], np.ndarray):
            return c.props[0]
        return np.array([p for p in c.props if isinstance(p, (int, float))], dtype=np.float64)


# ---- バイナリ ------------------------------------------------------------------
def _read_binary(data: bytes) -> Node:
    version = struct.unpack_from("<I", data, 23)[0]
    wide = version >= 7500
    head = struct.Struct("<QQQB" if wide else "<IIIB")
    null_len = 25 if wide else 13
    array_types = {b"f": "<f4", b"d": "<f8", b"l": "<i8", b"i": "<i4", b"b": "u1"}

    def read_node(pos):
        end, nprops, _plen, nlen = head.unpack_from(data, pos)
        if end == 0:
            return None, pos + null_len
        pos += head.size
        name = data[pos:pos + nlen].decode("ascii", "replace")
        pos += nlen
        props = []
        for _ in range(nprops):
            t = data[pos:pos + 1]
            pos += 1
            if t == b"Y":
                props.append(struct.unpack_from("<h", data, pos)[0]); pos += 2
            elif t == b"C":
                props.append(data[pos] != 0); pos += 1
            elif t == b"I":
                props.append(struct.unpack_from("<i", data, pos)[0]); pos += 4
            elif t == b"F":
                props.append(struct.unpack_from("<f", data, pos)[0]); pos += 4
            elif t == b"D":
                props.append(struct.unpack_from("<d", data, pos)[0]); pos += 8
            elif t == b"L":
                props.append(struct.unpack_from("<q", data, pos)[0]); pos += 8
            elif t in array_types:
                count, enc, clen = struct.unpack_from("<III", data, pos)
                pos += 12
                raw = data[pos:pos + clen]
                pos += clen
                if enc == 1:
                    raw = zlib.decompress(raw)
                props.append(np.frombuffer(raw, dtype=array_types[t], count=count))
            elif t in (b"S", b"R"):
                n = struct.unpack_from("<I", data, pos)[0]
                pos += 4
                raw = data[pos:pos + n]
                pos += n
                props.append(raw.decode("utf-8", "replace") if t == b"S" else raw)
            else:
                raise ValueError(f"unknown FBX property type {t!r}")
        node = Node(name, props)
        while pos < end:
            child, pos = read_node(pos)
            if child is not None:
                node.children.append(child)
        return node, end

    root = Node("")
    pos = 27
    while pos < len(data) - null_len:
        node, pos = read_node(pos)
        if node is None:
            break
        root.children.append(node)
    return root


# ---- ASCII ---------------------------------------------------------------------
_TOKEN = re.compile(
    r'''\s*(?:
        (?P<comment>;[^\n]*)
      | (?P<string>"(?:[^"])*")
      | (?P<key>[A-Za-z_][\w]*)\s*:
      | (?P<num>[-+]?(?:\d+\.?\d*(?:[eE][-+]?\d+)?|\.\d+(?:[eE][-+]?\d+)?))
      | (?P<open>\{)
      | (?P<close>\})
      | (?P<comma>,)
      | (?P<star>\*)
      | (?P<word>[A-Za-z_+\-][\w+\-]*)
    )''',
    re.VERBOSE,
)


def _read_ascii(text: str) -> Node:
    root = Node("")
    stack = [root]
    current = None      # いま値を集めているノード
    pos = 0
    n = len(text)
    while pos < n:
        m = _TOKEN.match(text, pos)
        if not m:
            pos += 1
            continue
        pos = m.end()
        kind = m.lastgroup
        if kind == "comment" or kind == "comma" or kind == "star":
            continue
        if kind == "key":
            current = Node(m.group("key"))
            stack[-1].children.append(current)
        elif kind == "open":
            if current is None:
                current = Node("")
                stack[-1].children.append(current)
            stack.append(current)
            current = None
        elif kind == "close":
            if len(stack) > 1:
                stack.pop()
            current = None
        elif current is not None:
            if kind == "string":
                current.props.append(m.group("string")[1:-1])
            elif kind == "num":
                s = m.group("num")
                current.props.append(float(s) if any(c in s for c in ".eE") else int(s))
            else:
                current.props.append(m.group("word"))
    return root


# ---- 取り出した形 ---------------------------------------------------------------
@dataclass
class FbxMesh:
    positions: np.ndarray          # (P, 3) 制御点（ファイルの単位のまま）
    poly_start: np.ndarray         # ポリゴンごとの、頂点の並びの始まり
    poly_count: np.ndarray         # ポリゴンごとの頂点数
    corner_point: np.ndarray       # ポリゴン頂点 → 制御点
    corner_normal: np.ndarray | None   # (C, 3)
    corner_uv: np.ndarray | None       # (C, 2)
    poly_material: np.ndarray      # ポリゴン → モデルの材質番号


@dataclass
class FbxModel:
    name: str
    kind: str
    translation: tuple = (0.0, 0.0, 0.0)
    rotation: tuple = (0.0, 0.0, 0.0)       # 度、オイラー XYZ（R = Rz Ry Rx）
    scaling: tuple = (1.0, 1.0, 1.0)
    pre_rotation: tuple = (0.0, 0.0, 0.0)
    post_rotation: tuple = (0.0, 0.0, 0.0)
    mesh: FbxMesh | None = None
    materials: list = field(default_factory=list)
    children: list = field(default_factory=list)
    warnings: list = field(default_factory=list)


@dataclass
class FbxScene:
    version: int
    ascii: bool
    up_axis: int = 1
    unit_scale: float = 1.0
    creator: str = ""
    roots: list = field(default_factory=list)
    warnings: list = field(default_factory=list)

    def walk(self):
        stack = list(reversed(self.roots))
        while stack:
            m = stack.pop()
            yield m
            stack.extend(reversed(m.children))


def _layer(geom: Node, layer_name: str, data_name: str, index_name: str, width: int,
           corner_point, poly_of_corner, n_poly):
    """LayerElement（法線 / UV）をポリゴン頂点ごとの配列に直す。"""
    layer = geom.find(layer_name)
    if layer is None:
        return None
    values = layer.array(data_name)
    if values is None or len(values) == 0:
        return None
    values = np.asarray(values, dtype=np.float64).reshape(-1, width)
    mapping = str(layer.value("MappingInformationType", "ByPolygonVertex"))
    reference = str(layer.value("ReferenceInformationType", "Direct"))
    n_corner = len(corner_point)
    if mapping in ("ByPolygonVertex",):
        base = np.arange(n_corner)
    elif mapping in ("ByVertice", "ByVertex", "ByControlPoint"):
        base = corner_point
    elif mapping == "ByPolygon":
        base = poly_of_corner
    elif mapping == "AllSame":
        base = np.zeros(n_corner, dtype=np.int64)
    else:
        return None
    if reference in ("IndexToDirect", "Index"):
        index = layer.array(index_name)
        if index is None:
            return None
        index = np.asarray(index, dtype=np.int64)
        base = np.where(base < len(index), base, 0)
        base = index[base]
    base = np.clip(base, 0, len(values) - 1)
    return values[base]


def _mesh_from(geom: Node) -> FbxMesh | None:
    verts = geom.array("Vertices")
    index = geom.array("PolygonVertexIndex")
    if verts is None or index is None or len(verts) == 0 or len(index) == 0:
        return None
    positions = np.asarray(verts, dtype=np.float64).reshape(-1, 3)
    index = np.asarray(index, dtype=np.int64)
    ends = np.nonzero(index < 0)[0]
    corner_point = np.where(index < 0, -index - 1, index)
    poly_start = np.concatenate(([0], ends[:-1] + 1))
    poly_count = ends - poly_start + 1
    n_poly = len(ends)
    poly_of_corner = np.repeat(np.arange(n_poly), poly_count)
    n_corner = int(poly_count.sum())
    corner_point = corner_point[:n_corner]

    normals = _layer(geom, "LayerElementNormal", "Normals", "NormalsIndex", 3,
                     corner_point, poly_of_corner, n_poly)
    uvs = _layer(geom, "LayerElementUV", "UV", "UVIndex", 2,
                 corner_point, poly_of_corner, n_poly)

    poly_material = np.zeros(n_poly, dtype=np.int64)
    layer = geom.find("LayerElementMaterial")
    if layer is not None:
        mats = layer.array("Materials")
        mapping = str(layer.value("MappingInformationType", "AllSame"))
        if mats is not None and len(mats):
            mats = np.asarray(mats, dtype=np.int64)
            if mapping == "ByPolygon" and len(mats) >= n_poly:
                poly_material = mats[:n_poly]
            else:
                poly_material[:] = mats[0]
    return FbxMesh(positions, poly_start, poly_count, corner_point, normals, uvs, poly_material)


def _props70(node: Node) -> dict:
    out = {}
    block = node.find("Properties70")
    if block is not None:
        for p in block.all("P"):
            if p.props:
                out[str(p.props[0])] = p.props[4:]
    block = node.find("Properties60")
    if block is not None:
        for p in block.all("Property"):
            if p.props:
                out[str(p.props[0])] = p.props[3:]
    return out


def _vec3(props: dict, key: str, default):
    v = props.get(key)
    if v is None or len(v) < 3:
        return default
    return (float(v[0]), float(v[1]), float(v[2]))


def _clean_name(raw: str) -> str:
    raw = str(raw)
    if "\x00\x01" in raw:           # バイナリ: "name\0\1Model"
        raw = raw.split("\x00\x01")[0]
    if "::" in raw:                 # ASCII: "Model::name"
        raw = raw.split("::", 1)[1]
    return raw


def _fill_model(model: FbxModel, node: Node):
    props = _props70(node)
    model.translation = _vec3(props, "Lcl Translation", (0.0, 0.0, 0.0))
    model.rotation = _vec3(props, "Lcl Rotation", (0.0, 0.0, 0.0))
    model.scaling = _vec3(props, "Lcl Scaling", (1.0, 1.0, 1.0))
    model.pre_rotation = _vec3(props, "PreRotation", (0.0, 0.0, 0.0))
    model.post_rotation = _vec3(props, "PostRotation", (0.0, 0.0, 0.0))
    for key in ("RotationPivot", "ScalingPivot", "RotationOffset", "ScalingOffset",
                "GeometricTranslation", "GeometricRotation"):
        v = _vec3(props, key, (0.0, 0.0, 0.0))
        if any(abs(c) > 1e-6 for c in v):
            model.warnings.append(f"{key}={v}")
    v = _vec3(props, "GeometricScaling", (1.0, 1.0, 1.0))
    if any(abs(c - 1.0) > 1e-6 for c in v):
        model.warnings.append(f"GeometricScaling={v}")
    order = props.get("RotationOrder")
    if order and int(order[0]) != 0:
        model.warnings.append(f"RotationOrder={order[0]}")


def load_fbx(path: str) -> FbxScene:
    with open(path, "rb") as fh:
        data = fh.read()
    is_binary = data.startswith(b"Kaydara FBX Binary")
    if is_binary:
        root = _read_binary(data)
        version = struct.unpack_from("<I", data, 23)[0]
    else:
        root = _read_ascii(data.decode("utf-8", "replace"))
        header = root.find("FBXHeaderExtension")
        version = int(header.value("FBXVersion", 6100)) if header is not None else 6100
    scene = FbxScene(version=version, ascii=not is_binary)
    header = root.find("FBXHeaderExtension")
    if header is not None:
        scene.creator = str(header.value("Creator", "") or "")
    if not scene.creator:
        scene.creator = str(root.value("Creator", "") or "")

    settings = root.find("GlobalSettings")
    if settings is None:            # 6.1 は Version5 の下にあることがある
        v5 = root.find("Version5")
        if v5 is not None:
            settings = v5.find("GlobalSettings")
    if settings is not None:
        props = _props70(settings)
        if "UpAxis" in props and props["UpAxis"]:
            scene.up_axis = int(props["UpAxis"][0])
        if "UnitScaleFactor" in props and props["UnitScaleFactor"]:
            scene.unit_scale = float(props["UnitScaleFactor"][0])

    objects = root.find("Objects")
    connections = root.find("Connections")
    if objects is None:
        scene.warnings.append("no Objects")
        return scene

    if scene.version >= 7000:
        models, geoms, materials = {}, {}, {}
        for node in objects.children:
            if not node.props:
                continue
            oid = node.props[0]
            if node.name == "Model":
                kind = str(node.props[2]) if len(node.props) > 2 else ""
                m = FbxModel(_clean_name(node.props[1]), kind)
                _fill_model(m, node)
                models[oid] = m
            elif node.name == "Geometry":
                geoms[oid] = node
            elif node.name == "Material":
                materials[oid] = _clean_name(node.props[1])
        parented = set()
        if connections is not None:
            for c in connections.all("C"):
                if len(c.props) < 3 or c.props[0] != "OO":
                    continue
                child, parent = c.props[1], c.props[2]
                if child in models:
                    if parent in models:
                        models[parent].children.append(models[child])
                        parented.add(child)
                elif child in geoms and parent in models:
                    models[parent].mesh = _mesh_from(geoms[child])
                elif child in materials and parent in models:
                    models[parent].materials.append(materials[child])
        scene.roots = [m for oid, m in models.items() if oid not in parented]
    else:
        models, materials = {}, set()
        for node in objects.children:
            if not node.props:
                continue
            full = str(node.props[0])
            if node.name == "Model":
                kind = str(node.props[1]) if len(node.props) > 1 else ""
                m = FbxModel(_clean_name(full), kind)
                _fill_model(m, node)
                if kind == "Mesh":
                    m.mesh = _mesh_from(node)
                models[full] = m
            elif node.name == "Material":
                materials.add(full)
        parented = set()
        if connections is not None:
            for c in connections.all("Connect"):
                if len(c.props) < 3 or c.props[0] != "OO":
                    continue
                child, parent = str(c.props[1]), str(c.props[2])
                if child in models and parent in models:
                    models[parent].children.append(models[child])
                    parented.add(child)
                elif child in materials and parent in models:
                    models[parent].materials.append(_clean_name(child))
        scene.roots = [m for full, m in models.items() if full not in parented]

    # カメラ・ライトなどメッシュを持たない葉は、Unity のゲームオブジェクトにはなるが
    # ここでは形が無いので落とさない（番号の対応を崩さないため）。
    for m in scene.walk():
        for w in m.warnings:
            scene.warnings.append(f"{m.name}: {w}")
    return scene
