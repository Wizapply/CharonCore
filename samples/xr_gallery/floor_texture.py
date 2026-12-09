# XR の見本（assets/scenes/xr_gallery.xml）の床のテクスチャ（磨いたコンクリートの
# 大判タイル）を手続きで作る。1 枚 = 4 × 4 m（<ground tile="4">）に 1 m 角のタイルが
# 4 × 4 枚、目地は 6 mm。タイルごとに明るさと色味を少し変え、まだら（多段のノイズ）と
# 細かい骨材の粒を重ねる。縁は上下左右でつながる（繰り返しの継ぎ目が出ない）。
# 色は sRGB で、<ground rgba> の色が掛かる前の明るさ（白に近いほど rgba の色そのもの）。
#   python samples/xr_gallery/floor_texture.py assets/textures/stone_tiles.png
import struct, sys, zlib
import numpy as np

N = 1024                 # 4 m を 1024 px = 256 px/m
TILES = 4
rng = np.random.default_rng(7)

def tileable_noise(n, cells, rng):
    # 周期的な値ノイズ（格子の値をコサインで補間。端が反対側とつながる）。
    g = rng.random((cells, cells))
    x = np.arange(n) * cells / n
    i0 = np.floor(x).astype(int) % cells
    i1 = (i0 + 1) % cells
    t = x - np.floor(x)
    t = (1 - np.cos(t * np.pi)) / 2
    a = g[i0][:, i0] * (1 - t)[None, :] + g[i0][:, i1] * t[None, :]
    b = g[i1][:, i0] * (1 - t)[None, :] + g[i1][:, i1] * t[None, :]
    return a * (1 - t)[:, None] + b * t[:, None]

mott = sum(tileable_noise(N, c, rng) * w for c, w in ((4, 0.4), (12, 0.3), (40, 0.2), (128, 0.1)))
mott = (mott - mott.mean()) / mott.std()
grain = rng.normal(0, 1, (N, N))

px = N // TILES
yy, xx = np.mgrid[0:N, 0:N]
ty, tx = yy // px, xx // px
tone = rng.normal(0, 0.035, (TILES, TILES))[ty, tx]          # タイルごとの明るさ
warm = rng.normal(0, 0.006, (TILES, TILES))[ty, tx]          # タイルごとの色味

base = 0.72 + tone + 0.04 * mott + 0.02 * grain
img = np.stack([base + warm, base, base - warm * 0.8], -1)

# 目地（6 mm = 約 1.5 px）: 端からの距離で滑らかに暗くする。
gx = np.minimum(xx % px, px - 1 - xx % px) + 0.5
gy = np.minimum(yy % px, px - 1 - yy % px) + 0.5
d = np.minimum(gx, gy)
joint = np.clip((d - 0.75) / 1.2, 0, 1)
img = img * (0.55 + 0.45 * joint[..., None])
# 目地のすぐ脇は角が少し欠けて明るい（面取りのハイライト）。
img += (np.exp(-((d - 2.2) / 0.9) ** 2) * 0.03)[..., None]

rgb = (np.clip(img, 0, 1) * 255 + 0.5).astype(np.uint8)

def png(path, a):
    h, w, _ = a.shape
    raw = b''.join(b'\x00' + a[y].tobytes() for y in range(h))
    def chunk(t, d):
        return struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d) & 0xffffffff)
    with open(path, 'wb') as f:
        f.write(b'\x89PNG\r\n\x1a\n')
        f.write(chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)))
        f.write(chunk(b'IDAT', zlib.compress(raw, 9)))
        f.write(chunk(b'IEND', b''))

png(sys.argv[1], rgb)
print(sys.argv[1], rgb.shape)
