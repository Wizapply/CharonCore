"""Unity の反射プローブ（焼いたキューブマップ）→ 室内の環境マップ（正距円筒の .hdr）。

アセットパックのシーンには、作者が部屋ごとに焼いた反射プローブ
（Scenes/Apartment/ReflectionProbe-N.exr、6 面を横に並べた帯）が入っている。リビングの
1 枚を、エンジンの環境光（<environment hdr>）が読む正距円筒のパノラマに組み直す。

なぜ要るか: 屋外の空の環境マップをそのまま光に使うと、壁に遮られずに部屋の中まで空の色で
照らしてしまう（天井まで青い）。室内の環境マップなら、窓の側が明るく・床の照り返しが
暖かい、という室内の光の向きと色になり、光沢のある面（床・テレビ・扉）には部屋が映る。

    py -3 samples/earthquake/probe_env.py            （リビング = 4 番を変換）
    py -3 samples/earthquake/probe_env.py --probe 1  （別の部屋のプローブ）

出力: assets/confidential/jp_apartment/room_env.hdr（アセットパックから作った物なので
      リポジトリには入れない = .gitignore）。

EXR（PIZ 圧縮）は自前で読まず、Filament 付属の mipgen で半分の解像度の .hdr にしてから読む
（mipgen は --mipgen か、build/CMakeCache.txt の FILAMENT_ROOT から探す）。

向きの約束:
  * Unity のキューブマップの帯は左から +X −X +Y −Y +Z −Z（左手系）。エンジンは右手系で
    X を反転して取り込んでいる（unityscene.to_engine）ので、エンジンの向き (x, y, z) は
    Unity の (−x, y, z)。
  * エンジンの正距円筒（render/EnvironmentLoader）は、画像の中央の列が +Z、上の行が +Y、
    右へ行くほど −X（+Z を向いて内側から見た絵がそのまま = 右手系では右が −X）。
    実機で、背景に出したパノラマと部屋の向きが合うことを確かめた。--mirror は左右の反転。

色の調整（既定で少し掛ける）: プローブは木の床と電球色の照明で全体に黄色い。そのまま光に
使うと白い天井と壁まで黄土色に染まるので、平均の色を無彩色へ寄せ（--balance）、彩度を
少し落とす（--saturation）。映り込みの色も同じだけ薄くなる。
下半分（床の側）は明るく・薄くする（--floor-gain / --floor-saturation）: 天井を照らすのは
この下半分だけで、プローブのままだと天井が壁の半分以下の明るさの黄土色になる。実物の部屋では
日の当たった床の照り返しが天井を明るくしているので、そのぶんを環境マップの側で補う
（下から光るライトを足す方法は、家具を素通りして棚や机の裏まで照らすのでやめた）。
"""

from __future__ import annotations

import argparse
import math
import os
import re
import subprocess
import sys
import tempfile

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.normpath(os.path.join(HERE, "..", ".."))
PROBE_DIR = os.path.join(REPO, "ConfidentialAssets", "JP_Apartment", "Scenes", "Apartment")
OUT = os.path.join(REPO, "assets", "confidential", "jp_apartment", "room_env.hdr")


def find_mipgen(explicit: str | None) -> str:
    if explicit:
        return explicit
    cache = os.path.join(REPO, "build", "CMakeCache.txt")
    if os.path.exists(cache):
        with open(cache, "r", encoding="utf-8", errors="replace") as fh:
            m = re.search(r"^FILAMENT_ROOT:\w+=(.+)$", fh.read(), re.M)
        if m:
            for name in ("mipgen.exe", "mipgen"):
                path = os.path.join(m.group(1).strip(), "bin", name)
                if os.path.exists(path):
                    return path
    sys.exit("mipgen が見つかりません。--mipgen で Filament の bin/mipgen を指定してください。")


def read_hdr(path: str) -> np.ndarray:
    """Radiance .hdr（RGBE、RLE あり / なし）→ float32 (H, W, 3)。"""
    with open(path, "rb") as fh:
        data = fh.read()
    pos = data.index(b"\n\n") + 2
    end = data.index(b"\n", pos)
    dims = data[pos:end].split()
    pos = end + 1
    h, w = int(dims[1]), int(dims[3])
    out = np.zeros((h, w, 4), np.uint8)
    for y in range(h):
        if data[pos] == 2 and data[pos + 1] == 2 and (data[pos + 2] << 8 | data[pos + 3]) == w:
            pos += 4
            for c in range(4):
                x = 0
                while x < w:
                    n = data[pos]
                    pos += 1
                    if n > 128:
                        n -= 128
                        out[y, x:x + n, c] = data[pos]
                        pos += 1
                    else:
                        out[y, x:x + n, c] = np.frombuffer(data, np.uint8, n, pos)
                        pos += n
                    x += n
        else:
            out[y] = np.frombuffer(data, np.uint8, w * 4, pos).reshape(w, 4)
            pos += w * 4
    e = out[..., 3].astype(np.int32)
    scale = np.where(e > 0, np.ldexp(1.0, e - 136), 0.0).astype(np.float32)
    return out[..., :3].astype(np.float32) * scale[..., None]


def write_hdr(path: str, image: np.ndarray):
    """float (H, W, 3) → Radiance .hdr（RLE なしの RGBE）。"""
    c = np.maximum(image.astype(np.float64), 0.0)
    m = c.max(-1)
    e = np.floor(np.log2(np.maximum(m, 1e-32))) + 1
    sc = np.where(m > 1e-32, 256.0 / np.power(2.0, e), 0.0)
    rgb = np.clip(c * sc[..., None], 0, 255).astype(np.uint8)
    ex = np.where(m > 1e-32, e + 128, 0).astype(np.uint8)
    data = np.concatenate([rgb, ex[..., None]], -1)
    h, w = image.shape[:2]
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as fh:
        fh.write(b"#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n" + f"-Y {h} +X {w}\n".encode())
        fh.write(data.tobytes())


def sample_cube(strip: np.ndarray, d: np.ndarray) -> np.ndarray:
    """帯（+X −X +Y −Y +Z −Z）を、向き d (…, 3)（Unity の座標）で引く。双線形。"""
    n = strip.shape[0]
    x, y, z = d[..., 0], d[..., 1], d[..., 2]
    ax, ay, az = np.abs(x), np.abs(y), np.abs(z)
    face = np.where((ax >= ay) & (ax >= az), np.where(x > 0, 0, 1),
                    np.where(ay >= az, np.where(y > 0, 2, 3), np.where(z > 0, 4, 5)))
    major = np.maximum(np.maximum(ax, ay), az)
    # 面ごとの (u, v)（−1..1、v は下向き）: キューブマップの標準の約束。
    u = np.select([face == 0, face == 1, face == 2, face == 3, face == 4, face == 5],
                  [-z, z, x, x, x, -x]) / major
    v = np.select([face == 0, face == 1, face == 2, face == 3, face == 4, face == 5],
                  [-y, -y, z, -z, -y, -y]) / major
    s = np.clip((u + 1.0) * 0.5 * n - 0.5, 0.0, n - 1.0)
    t = np.clip((v + 1.0) * 0.5 * n - 0.5, 0.0, n - 1.0)
    s0 = np.floor(s).astype(np.int64)
    t0 = np.floor(t).astype(np.int64)
    s1 = np.minimum(s0 + 1, n - 1)
    t1 = np.minimum(t0 + 1, n - 1)
    fs = (s - s0)[..., None]
    ft = (t - t0)[..., None]
    base = face * n
    top = strip[t0, base + s0] * (1 - fs) + strip[t0, base + s1] * fs
    bottom = strip[t1, base + s0] * (1 - fs) + strip[t1, base + s1] * fs
    return top * (1 - ft) + bottom * ft


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--probe", type=int, default=4, help="ReflectionProbe-N.exr の N（リビングは 4）")
    ap.add_argument("--mipgen", help="Filament の bin/mipgen のパス")
    ap.add_argument("--width", type=int, default=1024, help="パノラマの幅（高さはその半分）")
    ap.add_argument("--mirror", action="store_true", help="左右を反転する")
    ap.add_argument("--balance", type=float, default=0.6,
                    help="平均の色を無彩色へ寄せる割合（0 = そのまま、1 = 平均が無彩色）")
    ap.add_argument("--saturation", type=float, default=0.8, help="彩度の倍率（1 = そのまま）")
    ap.add_argument("--floor-gain", type=float, default=1.8,
                    help="下半分（床の側 = 天井を照らす向き）の明るさの倍率")
    ap.add_argument("--floor-saturation", type=float, default=0.5, help="下半分の彩度の倍率")
    ap.add_argument("--out", default=OUT)
    args = ap.parse_args()

    source = os.path.join(PROBE_DIR, f"ReflectionProbe-{args.probe}.exr")
    if not os.path.exists(source):
        sys.exit(f"{source} がありません")
    mipgen = find_mipgen(args.mipgen)
    with tempfile.TemporaryDirectory() as tmp:
        # 出力は「相対の書式」でないと書かれない（絶対パスの % を mipgen が取り違える）。
        subprocess.run([mipgen, "-q", "-l", "--kernel=box", "-m", "2", "-f", "hdr", source, "p_%d.hdr"],
                       cwd=tmp, check=True)
        strip = read_hdr(os.path.join(tmp, "p_1.hdr"))
    if strip.shape[1] != strip.shape[0] * 6:
        sys.exit(f"6 面の帯ではありません: {strip.shape[1]}x{strip.shape[0]}")

    w, h = args.width, args.width // 2
    lon = ((np.arange(w) + 0.5) / w - 0.5) * 2.0 * math.pi      # 中央の列 = +Z
    lat = (0.5 - (np.arange(h) + 0.5) / h) * math.pi            # 上の行 = +Y
    lon, lat = np.meshgrid(lon, lat)
    side = 1.0 if args.mirror else -1.0
    engine = np.stack([side * np.sin(lon) * np.cos(lat), np.sin(lat), np.cos(lon) * np.cos(lat)], -1)
    unity = engine * np.array([-1.0, 1.0, 1.0])
    image = sample_cube(strip, unity).astype(np.float64)

    luma = np.array([0.2126, 0.7152, 0.0722])
    weight = np.cos(lat)
    mean = (image * weight[..., None]).sum(axis=(0, 1)) / weight.sum()
    gain = np.power(float(mean @ luma) / np.maximum(mean, 1e-6), args.balance)
    image = image * gain
    lum = image @ luma
    # 下半分への移り変わりは水平線の少し下でなめらかに（水平線に線が出ないように）。
    below = np.clip(-np.sin(lat) / 0.3, 0.0, 1.0)
    below = (below * below * (3.0 - 2.0 * below))[..., None]
    saturation = args.saturation * (1.0 + (args.floor_saturation - 1.0) * below)
    image = np.maximum(lum[..., None] + (image - lum[..., None]) * saturation, 0.0)
    image = image * (1.0 + (args.floor_gain - 1.0) * below)
    write_hdr(args.out, image)

    lum = image @ luma
    mean = (image * weight[..., None]).sum(axis=(0, 1)) / weight.sum()
    print(f"wrote {os.path.relpath(args.out, REPO)} ({w}x{h}) from ReflectionProbe-{args.probe}")
    print(f"  mean rgb {np.round(mean, 3)}, luminance mean {float((lum * weight).sum() / weight.sum()):.3f}, "
          f"max {float(lum.max()):.2f}")


if __name__ == "__main__":
    main()
