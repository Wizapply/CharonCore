#!/usr/bin/env python3
"""頭の無いバッチ実行で、シーンの動きを仕様表の数値と照らす（1 分以内）。

  python verify.py [build フォルダ]     # 既定は ../../build（assets はビルドで写した後のもの）

  正弦   … 6 軸 × 周波数。片振幅の実測が仕様表の上限どおりか、追従遅れが 50 ms か
  ほか   … 順送り・合成波・手動で全軸を端まで。ストローク・シリンダの速度・推力・指令とのずれ
"""
import csv
import os
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor

import numpy as np

import massgeom as g

BUILD = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "build"))
EXE = os.path.join(BUILD, "Release", "CharonCore.exe")
FREQS = [0.1, 0.2, 0.5, 1, 2, 5, 10]


def run(out, until, **params):
    cmd = [EXE, "batch", "simvr_massive", "--until", str(until), "--out", out]
    for k, v in params.items():
        cmd += ["--set", f"{k}={v}"]
    r = subprocess.run(cmd, cwd=BUILD, capture_output=True, text=True, encoding="utf-8", errors="replace")
    if r.returncode:
        raise RuntimeError(r.stdout[-2000:] + r.stderr[-2000:])
    with open(os.path.join(out, "run_0001", "massive.csv"), encoding="utf-8-sig") as f:
        rows = list(csv.reader(f))
    a = np.array([[float(x or "nan") for x in r] for r in rows[1:]])
    with open(os.path.join(out, "summary.csv"), encoding="utf-8-sig") as f:
        s = list(csv.DictReader(f))[0]
    return {h: a[:, i] for i, h in enumerate(rows[0])}, s


def col(d, name):
    return next(v for k, v in d.items() if k == name or k.endswith("scope:" + name))


def sine(tmp, k, f):
    axis = g.AXES[k]
    until = 3 + max(3 / f, 2)
    d, s = run(os.path.join(tmp, f"s{k}_{f}"), until, mode=2, axis=k, freq=f)
    lin = axis in g.LINEAR
    u = "mm" if lin else "deg"
    t, y, c = d["time"], col(d, f"{axis}_{u}"), col(d, f"cmd_{axis}_{u}")
    m = t > until - max(2 / f, 1.5)                        # 立ち上がりが終わった後の整数周期
    n = np.floor((t[m][-1] - t[m][0]) * f)
    m &= t > t[-1] - n / f
    fit = lambda v: np.linalg.lstsq(np.column_stack([np.sin(2 * np.pi * f * t[m]), np.cos(2 * np.pi * f * t[m]), np.ones(m.sum())]), v[m], rcond=None)[0]
    zy, zc = complex(*fit(y)[:2]), complex(*fit(c)[:2])
    lag = -np.angle(zy / zc) / (2 * np.pi * f) * 1000
    w = 2 * np.pi * f
    limit = min(g.RANGE[axis], g.SPEED[axis] / w, g.ACCEL[axis] / w ** 2) * (1000 if lin else 180 / np.pi)
    return axis, f, u, limit, abs(zy), lag % (1000 / f), col(d, "thrust_pct")[m].max(), s


def other(tmp, name, until, **p):
    d, s = run(os.path.join(tmp, name), until, **p)
    m = d["time"] > 0.2
    return name, d, s, m


def main():
    with tempfile.TemporaryDirectory() as tmp, ThreadPoolExecutor(12) as ex:
        S = [ex.submit(sine, tmp, k, f) for k in range(6) for f in FREQS]
        corner = dict(surge=90, sway=90, heave=90, roll=20, pitch=20, yaw=20)
        O = [ex.submit(other, tmp, n, t, **p) for n, t, p in (
            ("順送り", 62, dict(mode=1)), ("合成波 0.3", 40, dict(mode=3, gain=0.3)),
            ("合成波 0.6", 40, dict(mode=3, gain=0.6)), ("手動で全軸を端", 8, dict(mode=0, **corner)),
            ("手動で逆の端", 8, dict(mode=0, **{k: -v for k, v in corner.items()})))]
        print("正弦: 軸・周波数・仕様表の上限の片振幅・実測・追従遅れ・推力")
        for x in S:
            axis, f, u, lim, amp, lag, th, s = x.result()
            print(f"  {axis:6s} {f:5.1f} Hz  上限 {lim:7.3f} {u:3s}  実測 {amp:7.3f} ({100 * amp / lim:5.1f} %)  遅れ {lag:5.1f} ms  "
                  f"推力 {th:4.1f} %  {s['status']} 検証の失敗 {s['assert_failures']}")
        print("ほかの動かし方（最大値）:")
        for x in O:
            name, d, s, m = x.result()
            st = np.array([col(d, f"stroke{i}_mm")[m] for i in range(1, 7)])
            print(f"  {name}: 伸び {st.min():+.1f}..{st.max():+.1f} mm、シリンダ {col(d, 'cyl_speed_mm_s')[m].max():.1f} mm/s、"
                  f"推力 {col(d, 'thrust_pct')[m].max():.1f} %、縮小 {col(d, 'scale_pct')[m].min():.0f} %、"
                  f"ずれ {col(d, 'err_mm')[m].max():.3f} mm {col(d, 'err_deg')[m].max():.4f} 度、"
                  f"脚の長さのずれ {col(d, 'length_err_mm')[m].max():.3f} mm、{s['status']} 検証の失敗 {s['assert_failures']}")
            print("      " + " ".join(f"{a} {col(d, a + ('_mm' if a in g.LINEAR else '_deg'))[m].min():+.1f}..{col(d, a + ('_mm' if a in g.LINEAR else '_deg'))[m].max():+.1f}" for a in g.AXES))


if __name__ == "__main__":
    main()
