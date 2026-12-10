# 地震体験の見本（assets/scenes/earthquake.xml）の、窓の外に見える空のパノラマ
# （正距円筒、Radiance .hdr）を手続きで作る。<environment sky> = 背景だけに使う絵で、
# 光には使わない（室内の光は部屋の環境マップ = probe_env.py が受け持つ）。
# 上半分 = 薄く霞んだ晴れの空（天頂は淡い青、地平線は白）、下半分 = 遠くの街並みが
# 霞んだ色（高い階の窓から見下ろした先。細部は描かない = 室内に露出を合わせると
# 窓の外は白く飛ぶので、色の移り変わりだけあればよい）。太陽の円盤は描かない。
#   py -3 samples/earthquake/sky_hdr.py assets/env/haze_sky.hdr
import math, sys
import numpy as np
W, H = 512, 256            # 背景のキューブマップは 256 px なので、これで足りる
out = sys.argv[1]
v = (np.arange(H) + 0.5) / H          # 0 = 真上
u = (np.arange(W) + 0.5) / W
lat = (0.5 - v) * math.pi             # +90 .. -90
lon = (u - 0.5) * 2 * math.pi
LON, LAT = np.meshgrid(lon, lat)
dy = np.sin(LAT)
up = np.clip(dy, 0, 1)
t = np.power(up, 0.5)[..., None]
zenith = np.array([0.30, 0.47, 0.82])
horizon = np.array([0.90, 0.93, 0.96])
sky = horizon * (1 - t) + zenith * t
# 薄い雲: 低い周波数の正弦波を重ねた模様を、空の低い所だけ白く寄せる。
cloud = (np.sin(LON * 3.0 + 0.6) * np.sin(LAT * 9.0 + 1.1) +
         0.6 * np.sin(LON * 7.0 - 1.3) * np.sin(LAT * 17.0 + 0.4) +
         0.4 * np.sin(LON * 13.0 + 2.1) * np.sin(LAT * 29.0 - 0.7))
cloud = np.clip(cloud * 0.5 + 0.1, 0, 1) * np.exp(-((up - 0.22) / 0.2) ** 2)
sky = sky + (np.array([1.0, 1.0, 1.0]) - sky) * (0.55 * cloud[..., None])
down = np.clip(-dy, 0, 1)[..., None]
far = np.array([0.62, 0.66, 0.68])     # 霞んだ遠景
near = np.array([0.40, 0.43, 0.42])    # 真下に近い街並み
below = far * (1 - np.power(down, 0.6)) + near * np.power(down, 0.6)
img = np.where(dy[..., None] >= 0, sky, below)
# 地平線のかすみ（上下にまたがる柔らかい帯）
img = img + np.exp(-(dy / 0.06) ** 2)[..., None] * np.array([0.10, 0.10, 0.10])
def to_rgbe(c):
    m = c.max(-1)
    e = np.floor(np.log2(np.maximum(m, 1e-32))) + 1
    sc = np.where(m > 1e-32, 256.0 / np.power(2.0, e), 0)
    rgb = np.clip(c * sc[..., None], 0, 255).astype(np.uint8)
    ex = np.where(m > 1e-32, e + 128, 0).astype(np.uint8)
    return np.concatenate([rgb, ex[..., None]], -1)
data = to_rgbe(img.astype(np.float64))
with open(out, "wb") as f:
    f.write(b"#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n" + f"-Y {H} +X {W}\n".encode())
    f.write(data.tobytes())
print(out, data.nbytes)
