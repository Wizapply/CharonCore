#!/usr/bin/env python3
"""共有メモリでヘキサポッドのシーン（assets/scenes/hexapod.xml）に姿勢を送る見本（標準ライブラリだけ）。

エンジンの config.json で sharedMemory.enabled = true にして hexapod を開き、制御盤の「動かし方」を
「外部入力（共有メモリ）」にする。

    python hexapod_shm.py wave                     # 上下・ロール・ピッチをゆっくり揺らす
    python hexapod_shm.py set roll=5 heave=30      # 姿勢を保つ（mm・度。書かない軸は 0）
    python hexapod_shm.py set table=10             # 回転盤を 10 rpm で回し続ける
    python hexapod_shm.py set heading=90           # 回転盤を右 90 度の向きへ（近い方へ回る）
    python hexapod_shm.py set table_deg=720        # 回転盤を通算 2 回転の角度まで回す
    python hexapod_shm.py csv motion.csv           # 見出し time と、送る軸の名前（秒・mm・度・rpm）
    python hexapod_shm.py watch                    # 送らずに、いまの姿勢とストロークを表示する
    （共通: --rate 送る周波数 Hz、--seconds 送る時間、--name 共有メモリの名前）

自分のプログラムから:
    from hexapod_shm import HexapodLink
    link = HexapodLink()
    link.send(heave=20, roll=3)     # 50〜200 Hz くらいで呼び続ける。0.5 秒途絶えると中立へ戻る
    print(link.state())

回転盤（何回転でも回る。+ = 上から見て右回り）は、次のどれか 1 つで動かす:
  table      速さ (rpm)
  heading    向き (度、0 = 開始の向き)。今の向きから近い方へ回る。359 → 1 のような折り返しもそのまま送れる
  table_deg  通算の角度 (度)。state() の table_deg と同じ数え方で、何回転目かも含めてそこまで回る
送る単位はここでは mm・度・rpm、共有メモリの中では m・rad・rad/s。向きは + が 前・右・上・右下がり・頭上げ・右回り。
"""
import argparse
import csv
import math
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "shm"))
from charon_shm import CharonShm, ShmError  # noqa: E402

AXES = ("surge", "sway", "heave", "roll", "pitch", "yaw")
UNIT = dict(surge=0.001, sway=0.001, heave=0.001,
            roll=math.pi / 180, pitch=math.pi / 180, yaw=math.pi / 180, table=math.pi / 30)
TABLE = {"table": 0, "heading": 1, "table_deg": 2}      # 回転盤の指令 → hexapod.table_mode
COMMANDS = AXES + tuple(TABLE)


class HexapodLink:
    def __init__(self, name="CharonCore"):
        self.shm = CharonShm(name)
        self.count = self.shm.get("hexapod.count")

    def send(self, **pose):
        """中立からの姿勢（mm・度）と回転盤の指令（table / heading / table_deg の 1 つ）を送る。
        書かない軸は 0、回転盤を書かなければ止める。"""
        for k in pose:
            if k not in COMMANDS:
                raise ValueError(f"unknown axis {k!r} (use {', '.join(COMMANDS)})")
        turn = [k for k in TABLE if k in pose]
        if len(turn) > 1:
            raise ValueError("use only one of " + ", ".join(TABLE))
        for k in AXES + ("table",):
            self.shm.set("hexapod.cmd_" + k, float(pose.get(k, 0.0)) * UNIT[k])
        mode = TABLE[turn[0]] if turn else 0
        if mode:
            self.shm.set("hexapod.cmd_table_angle", math.radians(float(pose[turn[0]])))
        self.shm.set("hexapod.table_mode", mode)
        self.count += 1                      # 6 軸を書いた後に数える = 揃った印
        self.shm.set("hexapod.count", self.count)

    def state(self):
        """同じステップの組: 姿勢（mm・度）、ストローク（mm）、link / active / scale、
        回転盤の角度 table_deg（折り返さない）と速さ table_rpm。"""
        names = (["hexapod.pos_" + k for k in AXES] + [f"hexapod.stroke{i}" for i in range(1, 7)] +
                 ["hexapod.link", "hexapod.active", "hexapod.scale",
                  "hexapod.pos_table", "hexapod.vel_table"])
        g = self.shm.group(names)
        v = g["values"]
        if None in v or g["mode"] != "simulate":
            raise ShmError("the hexapod scene is not simulating")
        return dict(simTime=g["simTime"], pose={k: v[i] / UNIT[k] for i, k in enumerate(AXES)},
                    stroke=[1000 * x for x in v[6:12]], link=v[12] > 0.5, active=v[13] > 0.5,
                    scale=v[14], table_deg=math.degrees(v[15]), table_rpm=v[16] / UNIT["table"])

    def close(self):
        self.shm.close()


def read_csv(path):
    with open(path, encoding="utf-8-sig", newline="") as f:
        rows = list(csv.DictReader(f))
    if not rows or "time" not in rows[0]:
        raise ValueError("the first line must be a header with time and axis names")
    axes = [k for k in COMMANDS if k in rows[0]]
    if not axes:
        raise ValueError("no axis column (" + ", ".join(COMMANDS) + ")")
    if sum(k in TABLE for k in axes) > 1:
        raise ValueError("use only one of the columns " + ", ".join(TABLE))
    data = [(float(r["time"]), {k: float(r[k]) for k in axes}) for r in rows]
    if any(b[0] <= a[0] for a, b in zip(data, data[1:])):
        raise ValueError("time must increase")
    return data


def csv_pose(data, t):
    """時刻 t の姿勢（行の間は直線でつなぐ）。最後の行を過ぎたら None。"""
    t += data[0][0]
    if t > data[-1][0]:
        return None
    lo, hi = 0, len(data) - 1
    while hi - lo > 1:
        m = (lo + hi) // 2
        lo, hi = (m, hi) if data[m][0] <= t else (lo, m)
    (t0, a), (t1, b) = data[lo], data[hi]
    u = 0.0 if t1 == t0 else (t - t0) / (t1 - t0)
    out = {k: a[k] + (b[k] - a[k]) * u for k in a}
    if "heading" in a:                          # 向きは近い方の回りでつなぐ
        out["heading"] = a["heading"] + ((b["heading"] - a["heading"] + 180) % 360 - 180) * u
    return out


def show(s):
    p = s["pose"]
    print(f"t {s['simTime']:7.2f}  {'外部入力で動作中' if s['active'] else '待機' if s['link'] else '指令なし'}  "
          + "  ".join(f"{k} {p[k]:7.2f}" for k in AXES)
          + f"  回転盤 {s['table_rpm']:.1f} rpm {s['table_deg']:.0f} deg  縮小 {100 * s['scale']:.0f}%  ストローク " + " ".join(f"{x:5.1f}" for x in s["stroke"]),
          flush=True)


def main():
    ap = argparse.ArgumentParser(description="ヘキサポッドのシーンへ共有メモリで姿勢を送る")
    ap.add_argument("what", choices=["wave", "set", "csv", "watch"])
    ap.add_argument("args", nargs="*", help="set: 軸=値 ... / csv: ファイル")
    ap.add_argument("--rate", type=float, default=100.0)
    ap.add_argument("--seconds", type=float, default=0.0, help="0 = Ctrl+C まで（csv は最後の行まで）")
    ap.add_argument("--name", default="CharonCore")
    a = ap.parse_args()
    if a.rate <= 0:
        ap.error("--rate must be positive")
    try:
        if a.what == "set":
            fixed = {k: float(v) for k, v in (x.split("=", 1) for x in a.args)}
        data = read_csv(a.args[0]) if a.what == "csv" and a.args else None
        if a.what == "csv" and data is None:
            ap.error("csv needs a file")
        link = HexapodLink(a.name)
    except (ShmError, ValueError, OSError) as e:
        print("エラー:", e, file=sys.stderr)
        return 1
    t0 = shown = time.perf_counter()
    started = None                              # 波形は外部入力で動き始めてから流す
    n = 0
    try:
        while True:
            now = time.perf_counter()
            if a.seconds > 0 and now - t0 > a.seconds:
                break
            if a.what != "watch":
                if started is None and link.shm.get("hexapod.active") > 0.5:
                    started = now
                t = 0.0 if started is None else now - started
                if a.what == "set":
                    pose = fixed
                elif a.what == "csv":
                    pose = csv_pose(data, t)
                    if pose is None:
                        break
                else:
                    g = min(1.0, t / 2)
                    pose = dict(heave=40 * g * math.sin(2 * math.pi * 0.3 * t),
                                roll=5 * g * math.sin(2 * math.pi * 0.2 * t),
                                pitch=4 * g * math.sin(2 * math.pi * 0.25 * t))
                link.send(**pose)
            if now - shown >= 0.5:
                shown = now
                show(link.state())
            n += 1
            time.sleep(max(0.0, t0 + n / a.rate - time.perf_counter()))
    except KeyboardInterrupt:
        pass
    except (ShmError, ValueError) as e:
        print("エラー:", e, file=sys.stderr)
        return 1
    finally:
        link.close()                            # 送るのをやめれば、シーンは 0.5 秒後に中立へ戻る
    return 0


if __name__ == "__main__":
    sys.exit(main())
