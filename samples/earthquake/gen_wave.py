"""仮の地震波形（加速度、3 成分）と、揺れの音を作る。

    py -3.14 samples/earthquake/gen_wave.py                  # 計測震度 6.2（震度 6 強）
    py -3.14 samples/earthquake/gen_wave.py --intensity 5.2  # 震度 5 強

出力:
    assets/data/quake_sample.csv     … 気象庁の強震波形 CSV と同じ書式（前置き + NS,EW,UD、
                                        単位 gal = cm/s²、100 Hz）。本物の記録と差し替えられる
    assets/audio/quake_rumble.wav    … 揺れの音（地鳴り + 物のがたつき、継ぎ目の無いループ）
    assets/audio/quake_crash.wav     … ガシャン（物が倒れる・落ちて割れる音。イベント crash が鳴らす）

**これは観測記録ではない**。乱数から作った合成波で、形だけ本物に似せてある:
  * 初期微動（P 波）: 3 秒から。細かい揺れ（2〜12 Hz）、上下動が大きめ
  * 主要動（S 波）: 9 秒から。地盤のフィルタ（金井・田治見、卓越 2.5 Hz）を通した揺れ
  * 後続の波: 周期 1.5〜5 秒のゆっくりした揺れが長く続く
最後に、3 成分から気象庁の方法で計測震度を計算し、指定の値になるよう全体を定数倍する。
乱数の種は固定（同じ引数なら同じ波形）。
"""

from __future__ import annotations

import argparse
import math
import os
import wave

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.normpath(os.path.join(HERE, "..", ".."))

FS = 100.0


def band_noise(rng, n, shape):
    """白色雑音に周波数の形（振幅の倍率の関数）を掛ける。"""
    spec = np.fft.rfft(rng.standard_normal(n))
    f = np.fft.rfftfreq(n, 1.0 / FS)
    out = np.fft.irfft(spec * shape(f), n)
    return out / (np.std(out) + 1e-12)


def band(f, lo, hi, order=4):
    f = np.maximum(f, 1e-6)
    return 1.0 / np.sqrt(1.0 + (lo / f) ** (2 * order)) / np.sqrt(1.0 + (f / hi) ** (2 * order))


def kanai_tajimi(f, fg=2.5, zeta=0.6):
    r = f / fg
    return np.sqrt((1.0 + 4.0 * zeta * zeta * r * r) / ((1.0 - r * r) ** 2 + 4.0 * zeta * zeta * r * r))


def envelope(t, start, rise, hold, decay):
    """立ち上がり（2 乗）→ 一定 → 指数で減る。"""
    x = t - start
    out = np.zeros_like(t)
    up = (x >= 0) & (x < rise)
    out[up] = (x[up] / rise) ** 2
    flat = (x >= rise) & (x < rise + hold)
    out[flat] = 1.0
    down = x >= rise + hold
    out[down] = np.exp(-(x[down] - rise - hold) / decay)
    return out


def jma_intensity(ns, ew, ud):
    """計測震度（気象庁の方法: 周波数のフィルタ → 3 成分のベクトル和 → 0.3 秒を超える値）。"""
    n = len(ns)
    f = np.fft.rfftfreq(n, 1.0 / FS)
    fs = np.maximum(f, 1e-9)
    y = fs / 10.0
    period = np.sqrt(1.0 / fs)
    high = 1.0 / np.sqrt(1.0 + 0.694 * y**2 + 0.241 * y**4 + 0.0557 * y**6 + 0.009664 * y**8
                         + 0.00134 * y**10 + 0.000155 * y**12)
    low = np.sqrt(1.0 - np.exp(-(fs / 0.5) ** 3))
    w = period * high * low
    w[0] = 0.0
    comps = [np.fft.irfft(np.fft.rfft(c) * w, n) for c in (ns, ew, ud)]
    a = np.sqrt(comps[0] ** 2 + comps[1] ** 2 + comps[2] ** 2)
    srt = np.sort(a)[::-1]
    a0 = srt[int(round(0.3 * FS)) - 1]
    return 2.0 * math.log10(max(a0, 1e-9)) + 0.94


def shindo_label(i: float) -> str:
    for limit, name in ((0.5, "0"), (1.5, "1"), (2.5, "2"), (3.5, "3"), (4.5, "4"), (5.0, "5 弱"),
                        (5.5, "5 強"), (6.0, "6 弱"), (6.5, "6 強")):
        if i < limit:
            return name
    return "7"


def washout(acc_gal, f0=0.08, zeta=0.7):
    """シーンの制御器（quake.txt）と同じ 2 次のハイパスで、床の速度と変位を出す。"""
    w0 = 2.0 * math.pi * f0
    dt = 1.0 / FS
    v = x = 0.0
    vs, xs = np.zeros(len(acc_gal)), np.zeros(len(acc_gal))
    for i, a in enumerate(acc_gal * 0.01):
        vs[i], xs[i] = v, x
        v, x = v + (a - 2.0 * zeta * w0 * v - w0 * w0 * x) * dt, x + v * dt
    return vs, xs


def make_wave(args):
    rng = np.random.default_rng(args.seed)
    n = int(round(args.duration * FS))
    t = np.arange(n) / FS
    tp, ts = 3.0, 9.0

    def component(p_amp, s_amp, long_amp):
        p = band_noise(rng, n, lambda f: band(f, 2.0, 12.0)) * envelope(t, tp, 1.5, 3.0, 4.0)
        s = band_noise(rng, n, lambda f: band(f, 0.3, 9.0) * kanai_tajimi(f)) * envelope(t, ts, 3.0, 9.0, 7.0)
        late = band_noise(rng, n, lambda f: band(f, 0.2, 0.7, 3)) * envelope(t, ts + 4.0, 6.0, 14.0, 14.0)
        return p_amp * p + s_amp * s + long_amp * late

    ns = component(6.0, 100.0, 10.0)
    ew = component(6.0, 85.0, 12.0)
    ud = component(12.0, 45.0, 4.0)
    # 0.1 Hz より下を落とす（積分した変位が流れないように）と、始まりと終わりをなめらかに。
    f = np.fft.rfftfreq(n, 1.0 / FS)
    taper = np.ones(n)
    edge = int(2.0 * FS)
    taper[:edge] = 0.5 - 0.5 * np.cos(np.pi * np.arange(edge) / edge)
    taper[-edge:] = taper[:edge][::-1]
    out = []
    for c in (ns, ew, ud):
        c = np.fft.irfft(np.fft.rfft(c) * band(f, 0.1, 30.0, 2), n) * taper
        out.append(c - c.mean())
    ns, ew, ud = out
    scale = 10.0 ** ((args.intensity - jma_intensity(ns, ew, ud)) / 2.0)
    return t, ns * scale, ew * scale, ud * scale


def write_csv(path, ns, ew, ud, intensity):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8", newline="\n") as fh:
        fh.write("# SYNTHETIC sample (not an observed record). samples/earthquake/gen_wave.py\n")
        fh.write(f"# JMA instrumental intensity {intensity:.2f}\n")
        fh.write(" SITE CODE= SAMPLE\n")
        fh.write(" LAT.= 35.0000\n")
        fh.write(" LON.= 139.0000\n")
        fh.write(" SAMPLING RATE= 100Hz\n")
        fh.write(" UNIT  = gal(cm/s/s)\n")
        fh.write(" INITIAL TIME = 2026 01 01 00 00 00\n")
        fh.write(" NS,EW,UD\n")
        for a, b, c in zip(ns, ew, ud):
            fh.write(f"{a:.3f},{b:.3f},{c:.3f}\n")


def write_rumble(path, seconds=8.0, rate=48000, seed=7):
    """地鳴り（20〜90 Hz）+ がたつき（短い音の粒）。周波数の側で作るので継ぎ目が無い。"""
    rng = np.random.default_rng(seed)
    n = int(seconds * rate)
    f = np.fft.rfftfreq(n, 1.0 / rate)

    def shaped(lo, hi, order=3):
        spec = np.fft.rfft(rng.standard_normal(n))
        fs = np.maximum(f, 1e-6)
        g = 1.0 / np.sqrt(1.0 + (lo / fs) ** (2 * order)) / np.sqrt(1.0 + (fs / hi) ** (2 * order))
        x = np.fft.irfft(spec * g, n)
        return x / (np.max(np.abs(x)) + 1e-12)

    low = shaped(22.0, 95.0)
    # ゆっくりしたうねり（ループの長さの整数倍の周期 = 継ぎ目で合う）
    tt = np.arange(n) / rate
    swell = 0.75 + 0.25 * np.sin(2 * np.pi * 3 * tt / seconds + 0.7) * np.sin(2 * np.pi * 5 * tt / seconds)
    rattle = shaped(350.0, 2600.0, 2)
    gate = np.zeros(n)
    count = int(seconds * 14)
    for start in rng.integers(0, n, count):
        length = int(rate * rng.uniform(0.015, 0.05))
        idx = (start + np.arange(length)) % n
        gate[idx] = np.maximum(gate[idx], np.exp(-np.arange(length) / (0.3 * length)) * rng.uniform(0.3, 1.0))
    mix = 0.85 * low * swell + 0.22 * rattle * gate
    mix = mix / np.max(np.abs(mix)) * 0.9
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with wave.open(path, "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(rate)
        w.writeframes((mix * 32767.0).astype("<i2").tobytes())


def write_crash(path, seconds=1.2, rate=48000, seed=11):
    """ガシャン（物が倒れる・落ちて割れる音）: 低いドスン + 割れの破裂音 + 破片の高い鳴り。"""
    rng = np.random.default_rng(seed)
    n = int(seconds * rate)
    t = np.arange(n) / rate
    out = np.zeros(n)
    # ドスン: 140 → 60 Hz へ下がる低音（0.12 s で減衰）。
    f = 60.0 + 80.0 * np.exp(-t / 0.05)
    out += 0.9 * np.sin(2 * np.pi * np.cumsum(f) / rate) * np.exp(-t / 0.12)
    # 割れの瞬間: 広い帯域のノイズの破裂（数 ms）と、少し長い中域のざらつき。
    noise = rng.standard_normal(n)
    out += 0.8 * noise * np.exp(-t / 0.006)
    spec = np.fft.rfft(rng.standard_normal(n))
    fr = np.fft.rfftfreq(n, 1.0 / rate)
    mid = np.fft.irfft(spec * ((fr > 900) & (fr < 7000)), n)
    mid /= np.max(np.abs(mid)) + 1e-12
    out += 0.35 * mid * np.exp(-t / 0.09)
    # 破片: 高い音の粒が最初に密に、あとはまばらに（チャリン・ガラガラ）。
    for _ in range(70):
        start = int(rate * min(rng.exponential(0.09), seconds - 0.2))
        freq = rng.uniform(1800.0, 9000.0)
        decay = rng.uniform(0.015, 0.09)
        amp = rng.uniform(0.15, 0.5) * np.exp(-start / rate / 0.25)
        m = n - start
        tt = np.arange(m) / rate
        # 2 つの近い周波数 = 割れた陶器・ガラスの鳴り
        tone = np.sin(2 * np.pi * freq * tt) + 0.6 * np.sin(2 * np.pi * freq * 1.47 * tt + 1.3)
        out[start:] += amp * tone * np.exp(-tt / decay)
    out *= np.minimum(1.0, (n - np.arange(n)) / (0.05 * rate))  # 終わりを 50 ms で絞る
    out = out / np.max(np.abs(out)) * 0.9
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with wave.open(path, "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(rate)
        w.writeframes((out * 32767.0).astype("<i2").tobytes())


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--intensity", type=float, default=6.2, help="計測震度（6.0〜6.4 = 震度 6 強）")
    ap.add_argument("--duration", type=float, default=70.0, help="長さ (s)")
    ap.add_argument("--seed", type=int, default=2026)
    ap.add_argument("--out", default=os.path.join(REPO, "assets", "data", "quake_sample.csv"))
    ap.add_argument("--no-sound", action="store_true")
    args = ap.parse_args()

    t, ns, ew, ud = make_wave(args)
    intensity = jma_intensity(ns, ew, ud)
    write_csv(args.out, ns, ew, ud, intensity)
    print(f"wrote {os.path.relpath(args.out, REPO)}: {len(t)} rows, {t[-1] + 1 / FS:.0f} s at {FS:.0f} Hz")
    print(f"  計測震度 {intensity:.2f}（震度 {shindo_label(intensity)}）")
    for name, c in (("NS", ns), ("EW", ew), ("UD", ud)):
        v, x = washout(c)
        print(f"  {name}: 最大加速度 {np.max(np.abs(c)):6.1f} gal、床の最大速度 {100 * np.max(np.abs(v)):5.1f} cm/s、"
              f"床の最大変位 {100 * np.max(np.abs(x)):5.1f} cm")
    print(f"  3 成分合成の最大加速度 {np.max(np.sqrt(ns**2 + ew**2 + ud**2)):.1f} gal")
    if not args.no_sound:
        path = os.path.join(REPO, "assets", "audio", "quake_rumble.wav")
        write_rumble(path)
        print(f"wrote {os.path.relpath(path, REPO)}")
        path = os.path.join(REPO, "assets", "audio", "quake_crash.wav")
        write_crash(path)
        print(f"wrote {os.path.relpath(path, REPO)}")


if __name__ == "__main__":
    main()
