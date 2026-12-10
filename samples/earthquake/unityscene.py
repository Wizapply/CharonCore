"""Unity のシーン（.unity）を「メッシュの置き場所の一覧」に平らにする。

古い形式のプレハブ（Unity 2018.2 以前の `Prefab:` オブジェクト）が相手:
シーンにはプレハブのインスタンスが「元 + 上書きの一覧」で入っているので、
元（.prefab か .fbx）を読んで上書きを当て、親子をたどってワールド行列を出す。

座標は Unity のまま（左手系・Y 上）で返す。右手系への直しは使う側
（`to_engine`）。

    pack = UnityPack(root)                 # *.meta から guid の表を作る
    flat = flatten_scene(pack, scene_path)
    flat.renderers -> [Renderer]           # メッシュ 1 個の置き場所
    flat.lights    -> [Light]
"""

from __future__ import annotations

import glob
import os
from dataclasses import dataclass, field

import numpy as np

import fbxread
import unityyaml as uy


# ---- 行列 ---------------------------------------------------------------------
def quat_matrix(q) -> np.ndarray:
    x, y, z, w = q
    n = x * x + y * y + z * z + w * w
    if n < 1e-20:
        return np.eye(3)
    s = 2.0 / n
    return np.array([
        [1 - s * (y * y + z * z), s * (x * y - z * w), s * (x * z + y * w)],
        [s * (x * y + z * w), 1 - s * (x * x + z * z), s * (y * z - x * w)],
        [s * (x * z - y * w), s * (y * z + x * w), 1 - s * (x * x + y * y)],
    ])


def trs(position, rotation, scale) -> np.ndarray:
    m = np.eye(4)
    m[:3, :3] = quat_matrix(rotation) * np.asarray(scale, dtype=np.float64)[None, :]
    m[:3, 3] = position
    return m


_FLIP = np.diag([-1.0, 1.0, 1.0, 1.0])


def to_engine(matrix: np.ndarray) -> np.ndarray:
    """Unity（左手系）のワールド行列 → 右手系（X を反転）。メッシュの頂点は FBX の
    ままでよい（Unity が読み込みで X を反転したぶんと打ち消す）。"""
    return _FLIP @ matrix @ _FLIP


# ---- アセットパック -----------------------------------------------------------
class UnityPack:
    def __init__(self, root: str):
        self.root = root
        self.guid_path: dict[str, str] = {}
        for meta in glob.glob(os.path.join(root, "**", "*.meta"), recursive=True):
            data = uy.load_meta(meta)
            guid = data.get("guid")
            if guid:
                self.guid_path[guid] = meta[:-5].replace("\\", "/")
        self._prefabs: dict[str, "Source"] = {}
        self._fbx: dict[str, fbxread.FbxScene] = {}
        self._meta: dict[str, dict] = {}

    def path(self, guid) -> str | None:
        return self.guid_path.get(guid)

    def fbx(self, path: str) -> fbxread.FbxScene:
        if path not in self._fbx:
            self._fbx[path] = fbxread.load_fbx(path)
        return self._fbx[path]

    def meta(self, path: str) -> dict:
        if path not in self._meta:
            self._meta[path] = uy.load_meta(path + ".meta")
        return self._meta[path]

    def material_by_name(self, fbx_path: str, name: str) -> str | None:
        """FBX の材質名 → .mat（Unity の「名前で探す」と externalObjects の対応）。"""
        importer = self.meta(fbx_path).get("ModelImporter", {})
        for item in importer.get("externalObjects", []) or []:
            first = item.get("first", {})
            if first.get("name") == name:
                path = self.path(item.get("second", {}).get("guid"))
                if path:
                    return path
        guess = os.path.join(os.path.dirname(fbx_path), "Materials", name + ".mat").replace("\\", "/")
        return guess if os.path.exists(guess) else None

    def source(self, guid: str) -> "Source | None":
        path = self.path(guid)
        if path is None:
            return None
        if path not in self._prefabs:
            if path.lower().endswith(".prefab"):
                self._prefabs[path] = _source_from_prefab(self, path)
            elif path.lower().endswith(".fbx"):
                self._prefabs[path] = _source_from_fbx(self, path)
            else:
                return None
        return self._prefabs[path]


# ---- インスタンスの元（プレハブ / FBX）-----------------------------------------
@dataclass
class SrcTransform:
    file_id: int
    name: str = ""
    position: list = field(default_factory=lambda: [0.0, 0.0, 0.0])
    rotation: list = field(default_factory=lambda: [0.0, 0.0, 0.0, 1.0])
    scale: list = field(default_factory=lambda: [1.0, 1.0, 1.0])
    father: int = 0
    game_object: int = 0
    active: bool = True
    mesh: tuple | None = None            # (fbx のパス, メッシュ名)
    materials: list = field(default_factory=list)   # .mat のパス（無ければ None）
    renderer_enabled: bool = True
    renderer_id: int = 0
    filter_id: int = 0
    light: dict | None = None


@dataclass
class Source:
    path: str
    transforms: dict = field(default_factory=dict)     # Transform の fileID -> SrcTransform
    by_object: dict = field(default_factory=dict)      # GameObject / 部品の fileID -> Transform の fileID
    root: int = 0


def _mesh_ref(pack: UnityPack, ref: dict):
    path = pack.path(ref.get("guid"))
    if path is None or not path.lower().endswith(".fbx"):
        return None
    names = pack.meta(path).get("ModelImporter", {}).get("fileIDToRecycleName", {}) or {}
    name = names.get(str(ref.get("fileID")))
    if name is None:
        return None
    if name == "//RootNode":
        name = None
    return (path, name)


def _light_info(data: dict) -> dict:
    color = data.get("m_Color", {})
    return {
        "type": int(uy.fnum(data.get("m_Type"), 2)),      # 0 spot / 1 directional / 2 point / 3 area
        "color": uy.vec(color, "rgb", 1.0),
        "intensity": uy.fnum(data.get("m_Intensity"), 1.0),
        "range": uy.fnum(data.get("m_Range"), 10.0),
        "spot": uy.fnum(data.get("m_SpotAngle"), 30.0),
        "enabled": str(data.get("m_Enabled", "1")) != "0",
        "shadows": int(uy.fnum((data.get("m_Shadows") or {}).get("m_Type"), 0)) if isinstance(data.get("m_Shadows"), dict) else 0,
        "baked": int(uy.fnum(data.get("m_Lightmapping"), 4)),
    }


def collect_objects(pack: UnityPack, objects: dict, source: Source):
    """YAML のオブジェクト群（プレハブ 1 個ぶん、またはシーン直下ぶん）を Source に入れる。"""
    for obj in objects.values():
        if obj.class_id != 4 or obj.stripped:
            continue
        d = obj.data
        t = SrcTransform(obj.file_id)
        t.position = uy.vec(d.get("m_LocalPosition"))
        t.rotation = uy.vec(d.get("m_LocalRotation"), "xyzw")
        if abs(sum(c * c for c in t.rotation)) < 1e-12:
            t.rotation = [0.0, 0.0, 0.0, 1.0]
        t.scale = uy.vec(d.get("m_LocalScale"), default=1.0)
        t.father = int(uy.fnum((d.get("m_Father") or {}).get("fileID"), 0))
        t.game_object = int(uy.fnum((d.get("m_GameObject") or {}).get("fileID"), 0))
        source.transforms[obj.file_id] = t
        source.by_object[obj.file_id] = obj.file_id
        source.by_object[t.game_object] = obj.file_id
    for obj in objects.values():
        if obj.stripped:
            continue
        d = obj.data
        if obj.class_id == 1:
            tid = source.by_object.get(obj.file_id)
            if tid is None:
                continue
            t = source.transforms[tid]
            t.name = str(d.get("m_Name", ""))
            t.active = str(d.get("m_IsActive", "1")) != "0"
            continue
        go = int(uy.fnum((d.get("m_GameObject") or {}).get("fileID"), 0)) if isinstance(d, dict) else 0
        tid = source.by_object.get(go)
        if tid is None:
            continue
        t = source.transforms[tid]
        source.by_object[obj.file_id] = tid
        if obj.class_id == 33:
            t.filter_id = obj.file_id
            t.mesh = _mesh_ref(pack, d.get("m_Mesh") or {})
        elif obj.class_id == 23:
            t.renderer_id = obj.file_id
            t.renderer_enabled = str(d.get("m_Enabled", "1")) != "0"
            t.materials = [pack.path(m.get("guid")) if isinstance(m, dict) else None
                           for m in (d.get("m_Materials") or [])]
        elif obj.class_id == 108:
            t.light = _light_info(d)


def _source_from_prefab(pack: UnityPack, path: str) -> Source:
    source = Source(path)
    collect_objects(pack, uy.load_objects(path), source)
    for tid, t in source.transforms.items():
        if t.father == 0:
            source.root = tid
    return source


def _source_from_fbx(pack: UnityPack, path: str) -> Source:
    """FBX をそのまま置いたインスタンス。Unity が割り振る fileID は .meta の
    fileIDToRecycleName（1000xx GameObject / 4000xx Transform / 2300xx MeshRenderer /
    3300xx MeshFilter / 4300xx Mesh）。このパックの FBX はノードが 1 段で
    変換は全部単位行列（確認済み。違えば警告を出す）。"""
    source = Source(path)
    scene = pack.fbx(path)
    names = pack.meta(path).get("ModelImporter", {}).get("fileIDToRecycleName", {}) or {}
    models = {m.name: m for m in scene.walk()}
    single = len(models) == 1
    by_name: dict[str, SrcTransform] = {}
    root = SrcTransform(400000, name=os.path.splitext(os.path.basename(path))[0])
    source.transforms[400000] = root
    source.root = 400000
    by_name["//RootNode"] = root
    for fid, name in names.items():
        fid = int(fid)
        if 400000 <= fid < 500000 and name != "//RootNode":
            t = SrcTransform(fid, name=name, father=400000)
            source.transforms[fid] = t
            by_name[name] = t
    for fid, name in names.items():
        fid = int(fid)
        t = by_name.get(name)
        if t is None:
            continue
        source.by_object[fid] = t.file_id
        if 2300000 <= fid < 2400000:
            t.renderer_id = fid
        elif 3300000 <= fid < 3400000:
            t.filter_id = fid
    for name, t in by_name.items():
        model = None
        if name == "//RootNode":
            model = next(iter(models.values())) if single else None
            mesh_name = None
        else:
            model = models.get(name)
            mesh_name = name
        if model is None or model.mesh is None:
            continue
        t.mesh = (path, mesh_name)
        used = sorted(set(model.mesh.poly_material.tolist()))
        t.materials = [pack.material_by_name(path, model.materials[i]) if i < len(model.materials) else None
                       for i in used]
    return source


# ---- 平らにした結果 -----------------------------------------------------------
@dataclass
class Renderer:
    name: str                 # ゲームオブジェクトの名前
    path: str                 # シーンの木での道筋（"Apartment/table01/cup01"）
    fbx: str
    mesh: str | None
    materials: list
    world: np.ndarray         # Unity のワールド行列
    instance: int             # プレハブのインスタンスの番号（シーン直下の物は 0）
    instance_name: str = ""   # インスタンスの根の名前
    source: str = ""          # インスタンスの元（.prefab / .fbx のパス）
    owner: int = 0            # このインスタンス（か物）がぶら下がっている先のインスタンス
    group: tuple = ()         # 一番上の親（シーンの根のすぐ下）の節。同じ家具の部品は同じ値
    group_name: str = ""
    group_world: np.ndarray | None = None   # その親の Unity のワールド行列


@dataclass
class Light:
    name: str
    world: np.ndarray
    info: dict


@dataclass
class Flat:
    renderers: list = field(default_factory=list)
    lights: list = field(default_factory=list)
    warnings: list = field(default_factory=list)


def _apply_modification(t: SrcTransform, prop: str, value, ref, pack: UnityPack):
    axis = {"x": 0, "y": 1, "z": 2, "w": 3}
    if prop.startswith("m_LocalPosition."):
        t.position[axis[prop[-1]]] = uy.fnum(value)
    elif prop.startswith("m_LocalRotation."):
        t.rotation[axis[prop[-1]]] = uy.fnum(value)
    elif prop.startswith("m_LocalScale."):
        t.scale[axis[prop[-1]]] = uy.fnum(value, 1.0)
    elif prop == "m_Name":
        t.name = str(value)
    elif prop == "m_IsActive":
        t.active = str(value) != "0"
    elif prop == "m_Enabled":
        t.renderer_enabled = str(value) != "0"
    elif prop.startswith("m_Materials.Array.data["):
        index = int(prop[len("m_Materials.Array.data["):-1])
        while len(t.materials) <= index:
            t.materials.append(None)
        t.materials[index] = pack.path(ref.get("guid")) if isinstance(ref, dict) else None


def flatten_scene(pack: UnityPack, scene_path: str) -> Flat:
    import copy

    flat = Flat()
    objects = uy.load_objects(scene_path)

    # 節 = (インスタンス番号, Transform の fileID)。シーン直下の物はインスタンス 0。
    nodes: dict[tuple, SrcTransform] = {}
    parent: dict[tuple, tuple | None] = {}
    inst_source: dict[int, str] = {}
    inst_root: dict[int, tuple] = {}

    own = Source(scene_path)
    collect_objects(pack, objects, own)

    # stripped な Transform: シーンの fileID -> (インスタンス, 元の fileID)
    stripped: dict[int, tuple] = {}
    for obj in objects.values():
        if obj.stripped and obj.class_id == 4:
            inst = int(uy.fnum((obj.data.get("m_PrefabInternal") or {}).get("fileID"), 0))
            src = int(uy.fnum((obj.data.get("m_PrefabParentObject") or {}).get("fileID"), 0))
            stripped[obj.file_id] = (inst, src)

    def resolve(file_id: int):
        if file_id == 0:
            return None
        if file_id in stripped:
            return stripped[file_id]
        return (0, file_id)

    for tid, t in own.transforms.items():
        nodes[(0, tid)] = t
        parent[(0, tid)] = resolve(t.father)

    for obj in objects.values():
        if obj.class_id != 1001:
            continue
        d = obj.data
        guid = (d.get("m_ParentPrefab") or {}).get("guid")
        source = pack.source(guid)
        if source is None:
            flat.warnings.append(f"instance {obj.file_id}: unknown source {guid}")
            continue
        inst = obj.file_id
        inst_source[inst] = source.path
        local = {tid: copy.deepcopy(t) for tid, t in source.transforms.items()}
        mod = d.get("m_Modification") or {}
        for item in mod.get("m_Modifications") or []:
            target = item.get("target") or {}
            tid = source.by_object.get(int(uy.fnum(target.get("fileID"), 0)))
            if tid is None:
                continue
            _apply_modification(local[tid], str(item.get("propertyPath", "")), item.get("value"),
                                item.get("objectReference"), pack)
        for tid, t in local.items():
            nodes[(inst, tid)] = t
            if t.father == 0:
                parent[(inst, tid)] = resolve(int(uy.fnum((mod.get("m_TransformParent") or {}).get("fileID"), 0)))
                inst_root[inst] = (inst, tid)
            else:
                parent[(inst, tid)] = (inst, t.father)

    world_cache: dict[tuple, np.ndarray] = {}

    def world(key):
        if key in world_cache:
            return world_cache[key]
        t = nodes[key]
        m = trs(t.position, t.rotation, t.scale)
        p = parent.get(key)
        if p is not None and p in nodes:
            m = world(p) @ m
        world_cache[key] = m
        return m

    def active(key):
        while key is not None and key in nodes:
            if not nodes[key].active:
                return False
            key = parent.get(key)
        return True

    def path_of(key):
        parts = []
        while key is not None and key in nodes:
            parts.append(nodes[key].name)
            key = parent.get(key)
        return "/".join(reversed(parts))

    def owner_of(key):
        """この節のインスタンスの根がぶら下がっている先のインスタンス（無ければ 0）。"""
        inst = key[0]
        root = inst_root.get(inst, key) if inst else key
        # シーン直下の物は、自分の親をたどって最初に出会うインスタンス。
        p = parent.get(root)
        while p is not None and p in nodes:
            if p[0] != 0:
                return p[0]
            p = parent.get(p)
        return 0

    def group_of(key):
        """シーンの根（"Apartment" のようなまとめ役）のすぐ下の節。"""
        chain = []
        while key is not None and key in nodes:
            chain.append(key)
            key = parent.get(key)
        if len(chain) >= 2 and nodes[chain[-1]].mesh is None:
            return chain[-2]
        return chain[-1]

    for key, t in nodes.items():
        if not active(key):
            continue
        if t.light is not None:
            flat.lights.append(Light(t.name, world(key), t.light))
        if t.mesh is None or not t.renderer_enabled:
            continue
        inst = key[0]
        root = inst_root.get(inst)
        flat.renderers.append(Renderer(
            name=t.name, path=path_of(key), fbx=t.mesh[0], mesh=t.mesh[1],
            materials=list(t.materials), world=world(key), instance=inst,
            instance_name=nodes[root].name if root else t.name,
            source=inst_source.get(inst, ""), owner=owner_of(key)))
        g = group_of(key)
        flat.renderers[-1].group = g
        flat.renderers[-1].group_name = nodes[g].name
        flat.renderers[-1].group_world = world(g)
    return flat
