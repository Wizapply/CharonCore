#!/usr/bin/env python3
"""ロール・ピッチ・ヒーブ・ヨーが主役の、CSV 再生のサンプルを作る（前後・左右の動きは入れない）。

  python make_csv.py            # ../../assets/data/ へ 2 つ書く
  python make_csv.py --out C:/path/to/folder

  hexapod_axes.csv   1 軸ずつの確認用: ヒーブ → ロール → ピッチ → ヨー → 4 つ同時（62 秒）
  hexapod_ride.csv   乗り物のような動き: 坂の上り下り（ヒーブ + ピッチ）と、曲がる向きへの傾き（ヨー + ロール）（64 秒）

形式は csv_player.py が読むもの（30 fps、DOF_1〜6 = 脚 1〜6 の伸び（インチ、0 = ホームポジション）、Yaw = 回転盤の
角度（度、+ = 上から見て右回り））。ヨーは回転盤だけで回し、台（脚 6 本）はヨー方向に動かさない。
ロール・ピッチ・ヒーブは脚の伸びに直して入る（+ = 右下がり・頭上げ・上）。
どちらもホームから上がり、最後にホームへ戻る。可動域・速さの上限（hexgeom.py）を超えたら書かずに止まる。
"""
import argparse
import math
import os

import numpy as np

import hexgeom as g

FPS = 30
MARGIN = 0.25               # 動いている間、シリンダの端までに残す余裕 (in)


def ease(x):
    """0 → 1 へ、始めと終わりの速さ・加速度が 0 の動き。"""
    x = min(1.0, max(0.0, x))
    return x * x * x * (x * (6 * x - 15) + 10)


def window(t, a, b, ramp):
    """a〜b 秒の間だけ 1（ramp 秒で立ち上がり / 立ち下がる）。"""
    return ease((t - a) / ramp) * ease((b - t) / ramp)


def path(t, keys):
    """(時刻, 値) の並びをなめらかにつなぐ（各点で止まる）。"""
    v = keys[0][1]
    for (t0, v0), (t1, v1) in zip(keys, keys[1:]):
        if t >= t0:
            v = v0 + (v1 - v0) * ease((t - t0) / (t1 - t0))
    return v


# ---- 動き: 時刻 → (ヒーブ m, ロール度, ピッチ度, ヨー度)。中立の高さが基準

AXES_T = 62.0


def axes(t):
    wave = lambda a, b, f: window(t, a, b, 1.5) * math.sin(2 * math.pi * f * (t - a))
    both = window(t, 43, 57, 2.0)
    s = lambda f, p: both * math.sin(2 * math.pi * f * (t - 43) + p)
    heave = 0.10 * wave(5, 13, 0.25) + 0.035 * s(0.30, 0.0)
    roll = 10 * wave(14, 22, 0.25) + 5 * s(0.25, 0.8)
    pitch = 10 * wave(23, 31, 0.25) + 5 * s(0.20, 2.0)
    yaw = path(t, [(32, 0), (35, 90), (39, -90), (42, 0), (44, 0), (56, 360)])
    return heave, roll, pitch, yaw


RIDE_T = 64.0
HEADING = [(5, 0), (11, 100), (15, 100), (22, -60), (26, -60), (36, 220), (40, 220), (47, 130), (50, 130), (58, 360)]


def ride(t):
    on = window(t, 4.5, 59.5, 3.0)
    hill = lambda x: 0.036 * math.sin(2 * math.pi * 0.11 * x) + 0.022 * math.sin(2 * math.pi * 0.27 * x + 0.9)
    d = 0.02
    rate = lambda f: (f(t + d) - f(t - d)) / (2 * d)
    heave = on * hill(t)
    pitch = on * 105 * rate(hill)                       # 上っている間は頭上げ、下っている間は頭下げ
    yaw = path(t, HEADING)
    roll = 0.13 * rate(lambda x: path(x, HEADING)) + on * 0.8 * math.sin(2 * math.pi * 0.7 * t)   # 曲がる向きへ傾く + 小さな揺れ
    return heave, roll, pitch, yaw


def make(motion, total):
    """(行の一覧, 確認の数値)。"""
    rows, exts, poses = [], [], []
    for n in range(int(round(total * FPS)) + 1):
        t = n / FPS
        up = ease(t / 4) * ease((total - t) / 4)
        heave, roll, pitch, yaw = motion(t)
        c, R = g.pose(heave=heave, roll=math.radians(roll), pitch=math.radians(pitch), y0=g.Y_HOME + (g.Y_MID - g.Y_HOME) * up)
        ext = (g.lengths(c, R) - g.L_HOME) / g.INCH
        exts.append(ext)
        poses.append((heave * 1000, roll, pitch, yaw))
        rows.append(f"{n},{t:.6f}," + ",".join(f"{max(0.0, x):.6f}" for x in ext) + f",{yaw:.4f}")
    exts, poses = np.array(exts), np.array(poses)
    top = (g.L_SAFE - g.L_HOME) / g.INCH
    v = np.abs(np.diff(exts, axis=0)) * FPS * g.INCH
    a = np.abs(np.diff(exts, 2, axis=0)) * FPS ** 2 * g.INCH
    yv = np.abs(np.diff(poses[:, 3])) * FPS
    ya = np.abs(np.diff(poses[:, 3], 2)) * FPS ** 2
    mid = exts[int(4.5 * FPS):int((total - 4.5) * FPS)]
    # (名前, 値, 上限)。上限は余裕を見て 8 割
    checks = [("伸びの最小 (in)", -mid.min(), -MARGIN), ("伸びの最大 (in)", mid.max(), top - MARGIN), ("ホームより下 (in)", -exts.min(), 0.001),
              ("シリンダの速さ (m/s)", v.max(), 0.8 * g.V_MAX), ("シリンダの加速度 (m/s2)", a.max(), 0.8 * g.A_MAX),
              ("回転盤の速さ (度/s)", yv.max(), 0.8 * g.TABLE_RPM * 6), ("回転盤の加速度 (度/s2)", ya.max(), 0.8 * math.degrees(g.TABLE_ACC))]
    return rows, checks, poses


def main():
    ap = argparse.ArgumentParser(description="ロール・ピッチ・ヒーブ・ヨーが主役の CSV を作る")
    ap.add_argument("--out", default=os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "assets", "data"))
    out = ap.parse_args().out
    head = "Frame (@30FPS),Time (s)," + ",".join(f"DOF_{i} Extension (in)" for i in range(1, 7)) + ",Yaw (deg)"
    for name, motion, total in (("hexapod_axes", axes, AXES_T), ("hexapod_ride", ride, RIDE_T)):
        rows, checks, poses = make(motion, total)
        lo, hi = poses.min(axis=0), poses.max(axis=0)
        print(f"{name}: {total:.0f} 秒  " + "  ".join(f"{n} {a:+.1f}〜{b:+.1f}{u}" for n, a, b, u in zip(
            ("ヒーブ", "ロール", "ピッチ", "ヨー"), lo, hi, (" mm", "°", "°", "°"))))
        for n, x, limit in checks:
            print(f"   {n}: {abs(x):.2f}（{'下限' if limit < 0 else '上限'} {abs(limit):.2f}）" + ("" if x <= limit else "  × 超えている"))
        if any(x > limit for _, x, limit in checks):
            raise SystemExit("可動域か速さの上限を超えるので書きません。動きの大きさを下げてください")
        path_ = os.path.normpath(os.path.join(out, name + ".csv"))
        with open(path_, "w", encoding="utf-8-sig", newline="") as f:
            f.write("\r\n".join([head] + rows) + "\r\n")
        print("   →", path_)


if __name__ == "__main__":
    main()
