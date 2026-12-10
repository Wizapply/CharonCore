"""FBX のメッシュ + Unity の材質（Standard シェーダの .mat）→ .glb。

Unity の Standard と glTF の金属 / 粗さのモデルの対応:
    _MainTex / _Color          -> baseColorTexture / baseColorFactor（色は sRGB → リニア）
    _MetallicGlossMap (R, A)   -> metallicRoughnessTexture の B（金属）と G（粗さ = 1 − A × _GlossMapScale）
    _OcclusionMap (G)          -> 同じテクスチャの R（occlusionTexture）
    _BumpMap / _BumpScale      -> normalTexture / scale
    _EmissionMap / _EmissionColor（キーワード _EMISSION）-> emissiveTexture / emissiveFactor
    _Mode 1 (cutout) / 2・3 (fade / transparent) -> alphaMode MASK / BLEND
タイル（m_Scale / m_Offset）は UV に焼く（Standard は全部のマップに同じタイルを掛ける）。

頂点は呼び手が渡す 4×4 行列で焼く（置き場所ごと 1 つのメッシュにまとめるため）。
"""

from __future__ import annotations

import io
import json
import os
import struct

import numpy as np
from PIL import Image

import unityyaml as uy

Image.MAX_IMAGE_PIXELS = None


# ---- FBX のメッシュ → 三角形 ----------------------------------------------------
def triangulate(mesh):
    """ポリゴンを扇形に割る。戻り値: (三角形ごとのポリゴン頂点 3 個, 三角形ごとのポリゴン番号)。"""
    tris, polys = [], []
    counts = mesh.poly_count
    for n in np.unique(counts):
        if n < 3:
            continue
        sel = np.nonzero(counts == n)[0]
        start = mesh.poly_start[sel]
        for i in range(1, int(n) - 1):
            tris.append(np.stack([start, start + i, start + i + 1], axis=1))
            polys.append(sel)
    if not tris:
        return np.zeros((0, 3), dtype=np.int64), np.zeros(0, dtype=np.int64)
    return np.concatenate(tris), np.concatenate(polys)


def mesh_parts(mesh, unit: float):
    """FbxMesh → 材質スロット（Unity のサブメッシュ番号）ごとの三角形の束。

    戻り値: {slot: (positions (N,3), normals (N,3), uvs (N,2))}（三角形ごとに 3 頂点、
    まだ共有していない）。位置は m。"""
    tri, poly = triangulate(mesh)
    if len(tri) == 0:
        return {}
    corners = tri.reshape(-1)
    pos = mesh.positions[mesh.corner_point[corners]] * unit
    if mesh.corner_normal is not None:
        nrm = mesh.corner_normal[corners]
    else:
        p = pos.reshape(-1, 3, 3)
        face = np.cross(p[:, 1] - p[:, 0], p[:, 2] - p[:, 0])
        nrm = np.repeat(face, 3, axis=0)
    uv = mesh.corner_uv[corners] if mesh.corner_uv is not None else np.zeros((len(corners), 2))
    mat = np.repeat(mesh.poly_material[poly], 3)
    used = sorted(set(mesh.poly_material.tolist()))
    out = {}
    for slot, index in enumerate(used):
        sel = mat == index
        if sel.any():
            out[slot] = (pos[sel], nrm[sel], uv[sel])
    return out


def bake(positions, normals, matrix):
    """4×4 行列で位置と法線を焼く。行列式が負なら巻き方を反転する。"""
    m3 = matrix[:3, :3]
    p = positions @ m3.T + matrix[:3, 3]
    det = np.linalg.det(m3)
    if abs(det) < 1e-12:
        n = normals.copy()
    else:
        n = normals @ np.linalg.inv(m3)
    length = np.linalg.norm(n, axis=1, keepdims=True)
    n = n / np.where(length < 1e-12, 1.0, length)
    return p, n, det < 0


# ---- 材質 -----------------------------------------------------------------------
def srgb_to_linear(c):
    c = np.asarray(c, dtype=np.float64)
    return np.where(c <= 0.04045, c / 12.92, ((c + 0.055) / 1.055) ** 2.4)


class UnityMaterial:
    def __init__(self, pack, path: str | None):
        self.path = path
        self.name = os.path.splitext(os.path.basename(path))[0] if path else "default"
        self.tex: dict[str, str] = {}
        self.scale = (1.0, 1.0)
        self.offset = (0.0, 0.0)
        self.floats: dict[str, float] = {}
        self.colors: dict[str, list] = {}
        self.keywords: set[str] = set()
        if not path or not os.path.exists(path):
            return
        for obj in uy.load_objects(path).values():
            d = obj.data
            self.keywords = set(str(d.get("m_ShaderKeywords", "") or "").split())
            saved = d.get("m_SavedProperties") or {}
            for item in saved.get("m_TexEnvs") or []:
                for key, value in item.items():
                    if not isinstance(value, dict):
                        continue
                    tex = pack.path((value.get("m_Texture") or {}).get("guid"))
                    if tex:
                        self.tex[key] = tex
                    if key == "_MainTex":
                        self.scale = tuple(uy.vec(value.get("m_Scale"), "xy", 1.0))
                        self.offset = tuple(uy.vec(value.get("m_Offset"), "xy", 0.0))
            for item in saved.get("m_Floats") or []:
                for key, value in item.items():
                    self.floats[key] = uy.fnum(value)
            for item in saved.get("m_Colors") or []:
                for key, value in item.items():
                    self.colors[key] = uy.vec(value, "rgba", 1.0)

    @property
    def mode(self) -> int:
        return int(self.floats.get("_Mode", 0))


class TextureCache:
    """テクスチャを縮めて PNG / JPEG のバイト列にする（同じ入力は 1 回だけ）。"""

    def __init__(self):
        self._images: dict[str, Image.Image] = {}
        self._encoded: dict[tuple, tuple] = {}

    def _open(self, path: str) -> Image.Image:
        if path not in self._images:
            if len(self._images) > 24:
                self._images.clear()
            im = Image.open(path)
            im.load()
            self._images[path] = im
        return self._images[path]

    def _resized(self, path: str, mode: str, size: int) -> Image.Image:
        im = self._open(path).convert(mode)
        if max(im.size) > size:
            scale = size / max(im.size)
            im = im.resize((max(1, round(im.size[0] * scale)), max(1, round(im.size[1] * scale))),
                           Image.LANCZOS)
        return im

    @staticmethod
    def _encode(im: Image.Image, jpeg: bool) -> tuple:
        buf = io.BytesIO()
        if jpeg:
            im.convert("RGB").save(buf, "JPEG", quality=88, optimize=True)
            return buf.getvalue(), "image/jpeg"
        im.save(buf, "PNG", optimize=True)
        return buf.getvalue(), "image/png"

    def color(self, path: str, size: int, alpha: bool) -> tuple:
        key = ("color", path, size, alpha)
        if key not in self._encoded:
            if alpha:
                self._encoded[key] = self._encode(self._resized(path, "RGBA", size), False)
            else:
                self._encoded[key] = self._encode(self._resized(path, "RGB", size), True)
        return self._encoded[key]

    def normal(self, path: str, size: int) -> tuple:
        key = ("normal", path, size)
        if key not in self._encoded:
            self._encoded[key] = self._encode(self._resized(path, "RGB", size), True)
        return self._encoded[key]

    def orm(self, metal_path, occlusion_path, size: int, gloss_scale: float,
            metallic: float, roughness: float) -> tuple:
        """R = 遮蔽、G = 粗さ、B = 金属。マップの無い成分は一様な値で埋める。"""
        key = ("orm", metal_path, occlusion_path, size, round(gloss_scale, 4),
               round(metallic, 4), round(roughness, 4))
        if key in self._encoded:
            return self._encoded[key]
        base = metal_path or occlusion_path
        ref = self._resized(base, "RGBA", size)
        w, h = ref.size
        if metal_path:
            mg = np.asarray(self._resized(metal_path, "RGBA", size).resize((w, h)), dtype=np.float32) / 255.0
            metal = mg[..., 0]
            rough = 1.0 - mg[..., 3] * gloss_scale
        else:
            metal = np.full((h, w), metallic, dtype=np.float32)
            rough = np.full((h, w), roughness, dtype=np.float32)
        if occlusion_path:
            occ = np.asarray(self._resized(occlusion_path, "RGB", size).resize((w, h)), dtype=np.float32)[..., 1] / 255.0
        else:
            occ = np.ones((h, w), dtype=np.float32)
        rgb = np.stack([occ, np.clip(rough, 0.04, 1.0), metal], axis=-1)
        im = Image.fromarray(np.clip(rgb * 255.0 + 0.5, 0, 255).astype(np.uint8), "RGB")
        self._encoded[key] = self._encode(im, True)
        return self._encoded[key]


# ---- .glb -----------------------------------------------------------------------
class GlbBuilder:
    def __init__(self, textures: TextureCache):
        self.textures = textures
        self.bin = bytearray()
        self.views: list = []
        self.accessors: list = []
        self.images: list = []
        self.gl_textures: list = []
        self.materials: list = []
        self.meshes: list = []
        self.nodes: list = []
        self._image_index: dict = {}
        self._material_index: dict = {}

    def _view(self, data: bytes, target=None) -> int:
        while len(self.bin) % 4:
            self.bin.append(0)
        view = {"buffer": 0, "byteOffset": len(self.bin), "byteLength": len(data)}
        if target is not None:
            view["target"] = target
        self.bin.extend(data)
        self.views.append(view)
        return len(self.views) - 1

    def _accessor(self, array: np.ndarray, kind: str, component: int, target, bounds=False) -> int:
        view = self._view(array.tobytes(), target)
        acc = {"bufferView": view, "componentType": component, "count": int(len(array)), "type": kind}
        if bounds:
            acc["min"] = [float(v) for v in array.min(axis=0)]
            acc["max"] = [float(v) for v in array.max(axis=0)]
        self.accessors.append(acc)
        return len(self.accessors) - 1

    def _texture(self, encoded: tuple) -> int:
        data, mime = encoded
        key = (id(data), len(data))
        if key not in self._image_index:
            view = self._view(data)
            self.images.append({"bufferView": view, "mimeType": mime})
            self.gl_textures.append({"source": len(self.images) - 1, "sampler": 0})
            self._image_index[key] = len(self.gl_textures) - 1
        return self._image_index[key]

    def material(self, mat: UnityMaterial, size: int, double_sided: bool) -> int:
        key = (mat.path, size, double_sided)
        if key in self._material_index:
            return self._material_index[key]
        color = mat.colors.get("_Color", [1.0, 1.0, 1.0, 1.0])
        mode = mat.mode
        blend = mode in (2, 3)
        cutout = mode == 1
        pbr: dict = {}
        factor = list(srgb_to_linear(color[:3])) + [float(color[3]) if (blend or cutout) else 1.0]
        if mat.name.endswith("_water"):       # 水面（Unity の水のシェーダは持ってこられない）
            factor = [0.55, 0.78, 0.80, 0.45]
            blend = True
        pbr["baseColorFactor"] = [float(v) for v in factor]
        out: dict = {"name": mat.name, "pbrMetallicRoughness": pbr}
        if "_MainTex" in mat.tex:
            pbr["baseColorTexture"] = {"index": self._texture(
                self.textures.color(mat.tex["_MainTex"], size, blend or cutout))}
        metallic = float(mat.floats.get("_Metallic", 0.0))
        roughness = float(np.clip(1.0 - mat.floats.get("_Glossiness", 0.5), 0.04, 1.0))
        metal_map = mat.tex.get("_MetallicGlossMap") if "_METALLICGLOSSMAP" in mat.keywords else None
        occ_map = mat.tex.get("_OcclusionMap")
        if metal_map or occ_map:
            index = self._texture(self.textures.orm(
                metal_map, occ_map, size, float(mat.floats.get("_GlossMapScale", 1.0)),
                metallic, roughness))
            pbr["metallicRoughnessTexture"] = {"index": index}
            pbr["metallicFactor"] = 1.0
            pbr["roughnessFactor"] = 1.0
            if occ_map:
                out["occlusionTexture"] = {"index": index,
                                           "strength": float(mat.floats.get("_OcclusionStrength", 1.0))}
        else:
            pbr["metallicFactor"] = metallic
            pbr["roughnessFactor"] = roughness
        if "_BumpMap" in mat.tex and "_NORMALMAP" in mat.keywords:
            out["normalTexture"] = {"index": self._texture(self.textures.normal(mat.tex["_BumpMap"], size)),
                                    "scale": float(mat.floats.get("_BumpScale", 1.0))}
        if "_EMISSION" in mat.keywords:
            emission = mat.colors.get("_EmissionColor", [0.0, 0.0, 0.0, 1.0])[:3]
            if max(emission) > 1e-4:
                out["emissiveFactor"] = [float(min(1.0, v)) for v in emission]
                if "_EmissionMap" in mat.tex:
                    out["emissiveTexture"] = {"index": self._texture(
                        self.textures.color(mat.tex["_EmissionMap"], size, False))}
        if blend:
            out["alphaMode"] = "BLEND"
        elif cutout:
            out["alphaMode"] = "MASK"
            out["alphaCutoff"] = float(mat.floats.get("_Cutoff", 0.5))
        if double_sided or cutout:
            out["doubleSided"] = True
        self.materials.append(out)
        self._material_index[key] = len(self.materials) - 1
        return self._material_index[key]

    def add_mesh(self, name: str, positions, normals, uvs, flip, mat: UnityMaterial,
                 size: int, double_sided: bool = False):
        """三角形の束（3 頂点ずつ）を 1 つのメッシュ + ノードとして足す。"""
        if len(positions) == 0:
            return
        uv = uvs * np.asarray(mat.scale) + np.asarray(mat.offset)
        uv = np.stack([uv[:, 0], 1.0 - uv[:, 1]], axis=1)       # glTF の V は下向き
        packed = np.concatenate([positions, normals, uv], axis=1).astype(np.float32)
        unique, inverse = np.unique(np.round(packed, 5), axis=0, return_inverse=True)
        index = inverse.reshape(-1, 3).astype(np.uint32)
        if flip:
            index = index[:, ::-1]
        index = np.ascontiguousarray(index)
        prim = {
            "attributes": {
                "POSITION": self._accessor(np.ascontiguousarray(unique[:, 0:3]), "VEC3", 5126, 34962, True),
                "NORMAL": self._accessor(np.ascontiguousarray(unique[:, 3:6]), "VEC3", 5126, 34962),
                "TEXCOORD_0": self._accessor(np.ascontiguousarray(unique[:, 6:8]), "VEC2", 5126, 34962),
            },
            "indices": self._accessor(index.reshape(-1), "SCALAR", 5125, 34963),
            "material": self.material(mat, size, double_sided),
        }
        self.meshes.append({"name": name, "primitives": [prim]})
        self.nodes.append({"name": name, "mesh": len(self.meshes) - 1})

    def write(self, path: str):
        doc = {
            "asset": {"version": "2.0", "generator": "CharonCore samples/earthquake"},
            "scene": 0,
            "scenes": [{"nodes": list(range(len(self.nodes)))}],
            "nodes": self.nodes,
            "meshes": self.meshes,
            "materials": self.materials,
            "accessors": self.accessors,
            "bufferViews": self.views,
            "buffers": [{"byteLength": len(self.bin)}],
        }
        if self.images:
            doc["images"] = self.images
            doc["textures"] = self.gl_textures
            doc["samplers"] = [{"magFilter": 9729, "minFilter": 9987, "wrapS": 10497, "wrapT": 10497}]
        text = json.dumps(doc, separators=(",", ":")).encode("utf-8")
        while len(text) % 4:
            text += b" "
        binary = bytes(self.bin)
        while len(binary) % 4:
            binary += b"\0"
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "wb") as fh:
            fh.write(struct.pack("<4sII", b"glTF", 2, 12 + 8 + len(text) + 8 + len(binary)))
            fh.write(struct.pack("<I4s", len(text), b"JSON"))
            fh.write(text)
            fh.write(struct.pack("<I4s", len(binary), b"BIN\0"))
            fh.write(binary)
