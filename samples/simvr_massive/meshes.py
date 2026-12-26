#!/usr/bin/env python3
"""SIMVR MASSIVE の部品メッシュ（assets/models/simvr_massive/*.glb）を CAD から作る。

  python meshes.py cad.npz          # 書き出し（cad.npz は cad_tess.py が IGES から作る）
  python meshes.py cad.npz --mass   # CAD の体積から見積もった質量・重心・慣性だけを出す

.glb はそのボディの座標系（gen.py が置く原点と向き）で作る:
  base          … ワールドそのまま（原点 = 床の上、6 つの B 点の中心）
  platform      … 原点 = 重心（P 点の面の中心から PLATFORM_COG 上）
  cyl_a / cyl_b … シリンダ本体（奇数の脚 / 偶数の脚 = 鏡映し）。脚の座標系で原点 = 重心
  rod_a / rod_b … ロッドと上のロッドエンド。同じく
材質は CAD のレイヤ（部品の種類）と製品の写真から決めた。
"""
import argparse
import os
import sys

import numpy as np
import trimesh

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, "..", "v6_engine"))

import massgeom as g  # noqa: E402
import meshlib as ml  # noqa: E402

OUT = os.path.join(HERE, "..", "..", "assets", "models", "simvr_massive")

ml.MATS.update({
    "mv_top":    ((0.012, 0.012, 0.014), 0.0, 0.32),   # 天板（黒の塗装）
    "mv_black":  ((0.015, 0.015, 0.017), 0.0, 0.45),   # 足フレーム・角のカバー（黒）
    "mv_alu":    ((0.72, 0.73, 0.75), 0.9, 0.38),      # アルミフレーム・シリンダの筒（アルマイト）
    "mv_housing": ((0.50, 0.51, 0.53), 0.7, 0.48),     # シリンダの端のハウジング
    "mv_flange": ((0.055, 0.057, 0.062), 0.3, 0.50),   # シリンダの下端の円筒（ダークグレー）
    "mv_motor":  ((0.020, 0.021, 0.024), 0.1, 0.42),   # モーター
    "mv_zinc":   ((0.62, 0.62, 0.60), 0.9, 0.35),      # 金具・ネジ（めっき）
    "mv_chrome": ((0.86, 0.87, 0.89), 1.0, 0.10),      # ロッド
    "mv_steel":  ((0.55, 0.56, 0.58), 1.0, 0.28),      # ロッドエンド
    "mv_dark":   ((0.10, 0.10, 0.11), 0.6, 0.50),      # 継手の軸受け
    "mv_plate":  ((0.055, 0.057, 0.062), 0.3, 0.50),   # 電装の板（ダークグレー）
    "mv_amp":    ((0.018, 0.018, 0.020), 0.0, 0.45),   # サーボアンプ（黒）
    "mv_power":  ((0.62, 0.61, 0.57), 0.0, 0.55),      # 電源などの箱（明るい灰）
    "mv_plc":    ((0.05, 0.055, 0.06), 0.0, 0.50),     # 制御装置
})

# ---- 部品の見分け方: (レイヤ, 面の数)。番号は CAD を書き出すたびに変わるので使わない ----------------
# レイヤ: 0 = 無し（ネジ・購入品）、1 取付金具、2 上面フレーム、3 アクチュエータ及びロッドエンド、4 土台フレーム、
#         5 下部電装、6 足フレームカバー、7 上面アルミ、8 下部電装板金、9 ネジ類
CYL_KIND = {(3, 97): "tube", (3, 223): "motor", (3, 9): "flange", (3, 22): "eye"}
ROD_KIND = {(3, 18): "rod", (3, 7): "nut", (0, 44): "end"}
REP = (4, 3)                                             # 代表にする脚 5・4（奇数 / 偶数）。脚 3 のロッドエンドは
                                                        # IGES から読んだ球の面が崩れるので使わない
NUT_OR_BALL = (3, 6)                                    # 上 = ロッドのナットの側面、下 = 下の継手の球（ボルトの側）
LEVEL_MAT = {0: "mv_zinc", 1: "mv_zinc", 2: "mv_alu", 3: "mv_steel", 4: "mv_alu", 5: "mv_amp", 6: "mv_black",
             7: "mv_top", 8: "mv_plate", 9: "mv_zinc"}
KIND_MAT = {(1, 36): "mv_black",                        # 三角の角のカバー
            (0, 2278): "mv_plc", (0, 576): "mv_plc", (0, 127): "mv_plc", (0, 354): "mv_plc", (0, 945): "mv_plc",
            (5, 22): "mv_power", (5, 10): "mv_power",
            (0, 1112): "mv_amp", (5, 62): "mv_alu"}        # 制御装置、サーボアンプ、制御装置のレール
LOW = 300                                               # これより下 = 土台側、上 = 天板側 (CAD の Z、mm)
N_PARTS, N_FACES = 490, 20582                           # WPMV2001BK.igs（2026-12-25 の 2 回目）
DENSITY = {"mv_alu": 2700, "mv_zinc": 7850, "mv_chrome": 7850, "mv_steel": 7850, "mv_dark": 7850,
           "mv_housing": 2700, "mv_motor": 3200}


def unit_rows(v):
    return v / np.maximum(np.linalg.norm(v, axis=1), 1e-30)[:, None]


def shade(m, deg=35.0):
    """折り目 deg で頂点を分け、頂点ごとの法線を付ける。同じ点に集まる面のうち、向きが deg 以内のものだけを角の大きさと
    面積で重み付けして平均する（隣どうしのつながりを見ないので、両面にした面や縁だけで接した形でも乱れない）。"""
    pid = np.unique(np.round(m.vertices, 6), axis=0, return_inverse=True)[1].ravel()
    f = m.faces
    t = m.vertices[f]
    n = np.cross(t[:, 1] - t[:, 0], t[:, 2] - t[:, 0])
    a = np.linalg.norm(n, axis=1)
    f, t, n = f[a > 1e-14], t[a > 1e-14], n[a > 1e-14] / a[a > 1e-14][:, None]
    e = np.stack([unit_rows(t[:, (k + 1) % 3] - t[:, k]) for k in range(3)], 1)
    ang = np.stack([np.arccos(np.clip(-(e[:, k] * e[:, k - 1]).sum(1), -1, 1)) for k in range(3)], 1).ravel()
    w = ang * np.repeat(a[a > 1e-14], 3)                                    # 角の大きさ × 面積（広い平面を角の丸みに引っ張らせない）
    fc, pc = np.repeat(np.arange(len(f)), 3), pid[f].ravel()                # 角ごとの面と点
    order = np.argsort(pc, kind="stable")
    start = np.searchsorted(pc[order], np.arange(pc.max() + 2))
    cnt = (start[1:] - start[:-1])[pc]                                      # 角ごとの相手の数
    left = np.repeat(np.arange(len(pc)), cnt)
    right = order[np.arange(cnt.sum()) - np.repeat(np.cumsum(cnt) - cnt, cnt) + np.repeat(start[pc], cnt)]
    ok = (n[fc[left]] * n[fc[right]]).sum(1) > np.cos(np.radians(deg))
    left, right = left[ok], right[ok]
    vn = np.stack([np.bincount(left, w[right] * n[fc[right], c], len(pc)) for c in range(3)], 1)
    vn = unit_rows(vn)
    key = np.column_stack([pc, np.round(vn, 3)])
    _, first, inv = np.unique(key, axis=0, return_index=True, return_inverse=True)
    return trimesh.Trimesh(m.vertices[f.ravel()[first]], inv.reshape(-1, 3), vertex_normals=vn[first], process=False)


def export(parts, path):
    """[(メッシュ, 材質)] → .glb。法線は部品ごとに作る（別の部品と混ぜない）。(バイト数, 三角形の数)"""
    by_mat = {}
    for m, mat in parts:
        by_mat.setdefault(mat, []).append(shade(ml.to_tri(m) if isinstance(m, ml.Manifold) else m))
    scene = trimesh.Scene()
    for k, (mat, ms) in enumerate(by_mat.items()):
        off = np.cumsum([0] + [len(m.vertices) for m in ms])
        t = trimesh.Trimesh(np.vstack([m.vertices for m in ms]), np.vstack([m.faces + o for m, o in zip(ms, off)]),
                            vertex_normals=np.vstack([m.vertex_normals for m in ms]), process=False)
        col, metal, rough = ml.MATS[mat]
        t.visual = trimesh.visual.TextureVisuals(material=trimesh.visual.material.PBRMaterial(
            name=mat, baseColorFactor=[*col, 1.0], metallicFactor=metal, roughnessFactor=rough, doubleSided=False))
        scene.add_geometry(t, node_name=f"{mat}_{k}", geom_name=f"{mat}_{k}")
    data = trimesh.exchange.gltf.export_glb(scene, include_normals=True)
    with open(path, "wb") as fh:
        fh.write(data)
    return len(data), sum(len(m.faces) for ms in by_mat.values() for m in ms)


class Cad:
    def __init__(self, path):
        self.d = np.load(path)
        self.kind = [(int(a), int(b)) for a, b in zip(self.d["level"], self.d["faces"])]
        self.n = len(self.kind)
        if (self.n, sum(k[1] for k in self.kind)) != (N_PARTS, N_FACES):
            sys.exit(f"CAD の部品が {self.n} 個・面が {sum(k[1] for k in self.kind)} 枚（{N_PARTS}・{N_FACES} のはず）。"
                     "部品の見分け方を見直すこと")
        self.mid = np.array([(self.d[f"v{i}"].max(0) + self.d[f"v{i}"].min(0)) / 2 for i in range(self.n)])
        self.legs = [dict(cyl={}, rod={}) for _ in range(6)]
        for i, k in enumerate(self.kind):
            if k in CYL_KIND:
                side, name = "cyl", CYL_KIND[k]
            elif k in ROD_KIND:
                side, name = "rod", ROD_KIND[k]
            elif k == NUT_OR_BALL and self.mid[i, 2] > LOW:
                side, name = "rod", "nut_side"
            else:
                continue
            p = g.from_cad(self.mid[i])[0]               # 脚 = 軸がいちばん近いもの
            u = [g.unit(b - a) for a, b in zip(g.CAD_Bw, g.CAD_Pw)]
            leg = int(np.argmin([np.linalg.norm(np.cross(p - a, v)) for a, v in zip(g.CAD_Bw, u)]))
            assert name not in self.legs[leg][side], f"脚 {leg + 1} の {name} が 2 つある"
            self.legs[leg][side][name] = i
        assert all(len(x["cyl"]) == 4 and len(x["rod"]) == 4 for x in self.legs), "脚の部品が足りない"
        self.in_leg = {i for x in self.legs for s in x.values() for i in s.values()}

    def mesh(self, i):
        return trimesh.Trimesh(g.from_cad(self.d[f"v{i}"]), self.d[f"f{i}"], process=False)


def local(m, R, o):
    """ワールドのメッシュを、原点 o・向き R の座標系へ。"""
    return trimesh.Trimesh((m.vertices - o) @ R, m.faces, process=False)


def split(m, mask):
    return [(m.submesh([np.where(s)[0]], append=True)) for s in (mask, ~mask) if s.any()]


def cylinder_parts(cad, k):
    """脚の座標系（原点 = B 点、X = 軸の上向き）。"""
    leg = REP[k]
    F, ids = g.leg_frame(leg, g.CAD_Bw, g.CAD_Pw), cad.legs[leg]["cyl"]
    out = []
    for name, i in ids.items():
        m = local(cad.mesh(i), F, g.CAD_Bw[leg])
        if name == "motor":                              # 端のハウジングとモーターが 1 つのソリッド
            c = m.triangles_center
            r = np.hypot(c[:, 1], c[:, 2])
            motor, housing = split(m, (c[:, 0] > 0.143) & (r > 0.052))
            out += [(motor, "mv_motor"), (housing, "mv_housing")]
        else:
            out.append((m, dict(tube="mv_alu", flange="mv_flange", eye="mv_steel")[name]))
    return out


def rod_parts(cad, k):
    leg = REP[k]
    F = g.leg_frame(leg, g.CAD_Bw, g.CAD_Pw)
    mat = dict(rod="mv_chrome", nut="mv_zinc", nut_side="mv_zinc", end="mv_steel")
    return [(local(cad.mesh(i), F, g.CAD_Pw[leg]), mat[n]) for n, i in cad.legs[leg]["rod"].items()]


def solid_mass(cad, k):
    """CAD の体積と密度から (質量, 重心, 慣性の対角) を脚の座標系で。原点は筒 = B 点、ロッド = P 点。"""
    leg = REP[k]
    F = g.leg_frame(leg, g.CAD_Bw, g.CAD_Pw)
    res = []
    for ids, o, mats in ((cad.legs[leg]["cyl"], g.CAD_Bw[leg], dict(tube="mv_alu", motor="mv_motor", flange="mv_steel",
                                                            eye="mv_steel")),
                         (cad.legs[leg]["rod"], g.CAD_Pw[leg], dict(rod="mv_chrome", end="mv_steel"))):
        parts = []
        for n, mat in mats.items():
            m = local(cad.mesh(ids[n]), F, o)
            mass = abs(m.volume) * DENSITY[mat]
            c = m.center_mass
            ext = m.extents
            parts.append((mass, c, mass / 12 * (np.dot(ext, ext) - ext ** 2)))   # 慣性は外形の箱で近似
        M = sum(p[0] for p in parts)
        com = sum(p[0] * p[1] for p in parts) / M
        I = sum(p[2] + p[0] * (np.dot(p[1] - com, p[1] - com) - (p[1] - com) ** 2) for p in parts)
        res.append((M, com, I))
    return res


def base_material(cad, i):
    if cad.kind[i] == (5, 16) and cad.mid[i, 2] > LOW:   # 天板の下の振動装置
        return "mv_black"
    if cad.kind[i] in ((3, 21), NUT_OR_BALL):            # 下の継手のボルトと球
        return "mv_steel"
    return KIND_MAT.get(cad.kind[i], LEVEL_MAT[cad.kind[i][0]])


def build(cad):
    base, plat = [], []
    o = g.UP * (float(g.CAD_Pw[0, 1]) + g.PLATFORM_COG)
    for i in range(cad.n):
        if i in cad.in_leg:
            continue
        low = cad.mid[i, 2] < LOW                        # 高さで土台と天板側に分かれる
        m = cad.mesh(i)
        mat = base_material(cad, i)
        if low:
            base.append((m, mat))
        else:
            plat.append((trimesh.Trimesh(m.vertices - o, m.faces, process=False), mat))
    y = float(g.from_cad([(0, 0, g.CAD_TOP)])[0, 1]) - o[1] + 0.0004                            # 前を示す矢印（天板。CAD には無い）
    f = g.FRONT
    T = np.array([[1, 0, 0, 0], [0, 0, -1, y], [0, 1, 0, 0]], float)
    plat.append((ml.CrossSection.hull_points([(-0.022, 0.405 * f), (0.022, 0.405 * f), (0, 0.445 * f)])
                 .extrude(0.0006).transform(T), "mv_alu"))
    out = dict(base=base, platform=plat)
    for k, s in enumerate("ab"):
        (_, cc, _), (_, rc, _) = solid_mass(cad, k)
        out["cyl_" + s] = [(trimesh.Trimesh(m.vertices - g.CYL_COG[k], m.faces, process=False), mat)
                           for m, mat in cylinder_parts(cad, k)]
        out["rod_" + s] = [(trimesh.Trimesh(m.vertices - g.ROD_COG[k], m.faces, process=False), mat)
                           for m, mat in rod_parts(cad, k)]
        assert np.allclose(cc, g.CYL_COG[k], atol=2e-4) and np.allclose(rc, g.ROD_COG[k], atol=2e-4), \
            "重心が massgeom.py と違う（--mass の値に直す）"
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("cad")
    ap.add_argument("--mass", action="store_true")
    a = ap.parse_args()
    cad = Cad(a.cad)
    if a.mass:
        for k in range(2):
            for n, (m, c, I) in zip(("cyl", "rod"), solid_mass(cad, k)):
                print(f"{n}_{'ab'[k]}  {m:.2f} kg  重心 {np.round(c, 4).tolist()}  慣性 {np.round(I, 5).tolist()}")
        return
    os.makedirs(OUT, exist_ok=True)
    for name, parts in build(cad).items():
        size, tris = export(parts, os.path.join(OUT, name + ".glb"))
        print(f"{name:9s} {size / 1024:7.0f} KB  {tris} triangles")


if __name__ == "__main__":
    main()
