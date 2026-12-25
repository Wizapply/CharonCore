#!/usr/bin/env python3
"""ヘキサポッドのシーンで、シリンダ 6 本の伸びと回転盤の角度の CSV を再生する窓（標準ライブラリだけ）。

    python csv_player.py                # 窓を開く
    python csv_player.py motion.csv     # CSV を選んだ状態で開く
    （--url  シミュレータの場所。既定 http://127.0.0.1:8080）

CSV の列（順番は自由、ほかの列は読み飛ばす。1 行目が見出し）:
    Time (s)                          増えていく時刻
    DOF_1 Extension (in) 〜 DOF_6 …   シリンダの伸び（インチ、0 = ホームポジション、8.75 = 安全可動域の上限）
    Yaw (deg)                         回転盤の角度（+ = 上から見て右回り。何回転でも）

シミュレータとは HTTP で話す: CSV はシーンの表 motion に読み込ませ（中身の時計で再生するので、送る間隔の揺れは
入らない）、ボタンは制御盤のパラメータ csv_play / csv_reset を変えるだけ。動かしているのは制御器 csv（csv.txt）。

tools/package/package_app.py で作る配布版ではこの窓が入口の exe になる: 隣の simulator/ のエンジンを窓モードで一緒に起動し、
この窓を閉じるとエンジンも終わる。
"""
import argparse
import csv
import io
import json
import math
import os
import queue
import re
import subprocess
import sys
import threading
import time
import urllib.error
import urllib.parse
import urllib.request
import webbrowser

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
PACKAGE = bool(getattr(sys, "frozen", False))     # 配布版（exe）として動いている
if PACKAGE:
    import engine_launcher as launcher             # tools/package/engine_launcher.py
    APP = launcher.settings()
TITLE = APP["title"] if PACKAGE else "ヘキサポッド CSV 再生"
CSV_MODE = 5                         # 「動かし方」の CSV 再生
COLUMNS = ["Time (s)"] + [f"DOF_{i} Extension (in)" for i in range(1, 7)] + ["Yaw (deg)"]
KEYS = ["time"] + [f"dof{i}" for i in range(1, 7)] + ["yaw"]
ORDERS = ["DOF_1〜6 = 脚 1〜6", "DOF_1〜6 = 脚 1, 6, 5, 4, 3, 2"]


class Motion:
    """CSV を読んで点検したもの。だめなら ValueError（理由は日本語）。"""

    def __init__(self, path):
        self.path, self.name = path, os.path.basename(path)
        with open(path, "rb") as f:
            raw = f.read()
        try:
            text = raw.decode("utf-8-sig")
        except UnicodeDecodeError:
            text = raw.decode("cp932", "replace")
        lines = csv.reader(io.StringIO(text))
        head = next(lines, None)
        if not head:
            raise ValueError("ファイルが空です")
        clean = [re.sub(r"[^a-z0-9]", "", h.lower()) for h in head]
        at = []
        for key, name in zip(KEYS, COLUMNS):
            hit = [i for i, h in enumerate(clean) if h.startswith(key)]
            if len(hit) != 1:
                raise ValueError(f"列「{name}」が" + ("ありません" if not hit else "2 つ以上あります"))
            at.append(hit[0])
        self.rows = []
        for cells in lines:
            if not any(c.strip() for c in cells):
                continue
            try:
                row = [float(cells[i]) for i in at]
            except (ValueError, IndexError):
                raise ValueError(f"{lines.line_num} 行目に数値でない欄があります") from None
            if not all(map(math.isfinite, row)):
                raise ValueError(f"{lines.line_num} 行目に数値でない欄があります")
            if self.rows and row[0] <= self.rows[-1][0]:
                raise ValueError(f"{lines.line_num} 行目で時刻が増えていません")
            self.rows.append(row)
        if len(self.rows) < 2:
            raise ValueError("データが 2 行以上必要です")
        # 359 → 1 度のような折り返しは、続きの角度に直す
        turn = 0.0
        self.unwrapped = False
        for a, b in zip(self.rows, self.rows[1:]):
            jump = b[7] + turn - a[7]
            if abs(jump) > 180:
                turn -= 360 * round(jump / 360)
                self.unwrapped = True
            b[7] += turn
        self.duration = self.rows[-1][0] - self.rows[0][0]
        ext = [x for r in self.rows for x in r[1:7]]
        self.low, self.high = min(ext), max(ext)
        steps = [(b[0] - a[0], a, b) for a, b in zip(self.rows, self.rows[1:])]
        self.speed = max(abs(b[i] - a[i]) / dt for dt, a, b in steps for i in range(1, 7))
        self.turn_speed = max(abs(b[7] - a[7]) / dt for dt, a, b in steps)

    def body(self):
        out = io.StringIO()
        w = csv.writer(out, lineterminator="\n")
        w.writerow(COLUMNS)
        w.writerows(self.rows)
        return out.getvalue().encode("utf-8")

    def summary(self):
        yaw = [r[7] for r in self.rows]
        return (f"{len(self.rows)} 行・{self.duration:.2f} 秒　伸び {self.low:.3f}〜{self.high:.3f} in　"
                f"回転盤 {min(yaw):.1f}〜{max(yaw):.1f}°")

    def warnings(self, var):
        """シーンの上限（制御器 csv の var:lim_*）を超えるところ。"""
        out = []
        top = var.get("lim_stroke_in")
        if top and (self.low < -0.001 or self.high > top + 0.001):
            out.append(f"伸びが可動域 0〜{top:.2f} in を外れています（外れたぶんは端で止まります）")
        if var.get("lim_speed_in") and self.speed > var["lim_speed_in"]:
            out.append(f"シリンダの速さ {self.speed:.1f} in/s が上限 {var['lim_speed_in']:.1f} in/s を超えます（遅れて付いていきます）")
        if var.get("lim_table_dps") and self.turn_speed > var["lim_table_dps"]:
            out.append(f"回転盤の速さ {self.turn_speed:.0f}°/s が上限 {var['lim_table_dps']:.0f}°/s を超えます（遅れて付いていきます）")
        return out


class SimError(Exception):
    pass


class Simulator:
    """シミュレータとの HTTP のやり取り。"""

    def __init__(self, url):
        self.url = url.rstrip("/")

    def call(self, path, body=None, timeout=3.0):
        req = urllib.request.Request(self.url + "/cam0" + path, data=body,
                                     headers={"Content-Type": "application/octet-stream"} if body else {})
        try:
            with urllib.request.urlopen(req, timeout=timeout) as r:
                return r.read()
        except urllib.error.HTTPError as e:
            try:
                why = json.loads(e.read()).get("error", "")
            except ValueError:
                why = ""
            raise SimError(why or f"シミュレータが受け付けませんでした（HTTP {e.code}）") from None
        except OSError:
            raise ConnectionError("シミュレータにつながりません") from None

    def command(self, cmd, **values):
        self.call("/input", json.dumps(dict(values, cmd=cmd)).encode())

    def param(self, name, value):
        self.command("edit.param.set", name=name, value=value)

    def state(self):
        scene = json.loads(self.call("/scene"))
        stats = json.loads(self.call("/stats"))
        params = {p["name"]: p["value"] for p in scene.get("formulas", {}).get("params", [])}
        var = (scene.get("control") or {}).get("vars") or {}
        if isinstance(var, list):
            var = {v["name"]: v["value"] for v in var}
        return dict(ready="csv_play" in params, scene=scene.get("sceneFile", ""), params=params, var=var,
                    simulate=scene.get("mode") == "simulate", paused=bool(stats.get("paused")), clock=stats.get("simTime", 0.0))

    def load(self, motion):
        q = urllib.parse.urlencode({"name": "motion", "file": motion.name})
        self.call("/table?" + q, motion.body(), timeout=30.0)
        self.param("mode", CSV_MODE)
        self.param("csv_reset", 1)

    def play(self):
        s = self.state()
        if not s["simulate"]:
            self.command("mode", mode="simulate")
        if s["paused"]:
            self.command("pause", paused=False)
        self.param("mode", CSV_MODE)
        self.param("csv_play", 1)

    def stop(self):
        self.param("csv_play", 0)

    def reset(self):
        self.param("mode", CSV_MODE)
        self.param("csv_reset", 1)


def start_engine():
    """このリポジトリでビルドしたシミュレータを、別の窓（コンソール）で起動する。"""
    for exe in ("Release/CharonCore.exe", "CharonCore"):
        path = os.path.join(ROOT, "build", exe)
        if os.path.exists(path):
            flags = getattr(subprocess, "CREATE_NEW_CONSOLE", 0)
            subprocess.Popen([path, "web", "--scene", "hexapod"], cwd=os.path.join(ROOT, "build"), creationflags=flags)
            return
    raise SimError("build フォルダに CharonCore が見つかりません（先にビルドしてください）")


class App:
    engine = None                        # 配布版で起動したエンジン

    def __init__(self, root, sim, path=None):
        import tkinter as tk
        from tkinter import filedialog, ttk
        self.root, self.sim, self.dialog = root, sim, filedialog
        self.motion = None               # 選んだ CSV
        self.sent = self.loaded = None   # シミュレータへ送った CSV / 読み込めた CSV
        self.live = None                 # 最後に読めた状態（None = つながっていない）
        self.clock_moved = time.monotonic()
        self.jobs, self.results = queue.Queue(), queue.Queue()

        root.title(TITLE)
        root.minsize(560, 0)
        style = ttk.Style(root)
        style.configure("Big.TButton", font=("Yu Gothic UI", 14, "bold"), padding=12)
        box = ttk.Frame(root, padding=16)
        box.pack(fill="both", expand=True)
        box.columnconfigure(1, weight=1)

        self.link = tk.StringVar(value="シミュレータを探しています…")
        ttk.Label(box, text="シミュレータ").grid(row=0, column=0, sticky="w", padx=(0, 12))
        ttk.Label(box, textvariable=self.link, wraplength=330).grid(row=0, column=1, sticky="w")
        self.open_button = ttk.Button(box, text="起動する", command=self.open_simulator)
        self.open_button.grid(row=0, column=2, sticky="e")

        self.file, self.info, self.warn = (tk.StringVar(value=v) for v in ("選ばれていません", "", ""))
        ttk.Label(box, text="CSV").grid(row=1, column=0, sticky="w", pady=(14, 0))
        ttk.Label(box, textvariable=self.file, wraplength=330).grid(row=1, column=1, sticky="w", pady=(14, 0))
        self.pick_button = ttk.Button(box, text="CSV を選ぶ…", command=self.pick)
        self.pick_button.grid(row=1, column=2, sticky="e", pady=(14, 0))
        ttk.Label(box, textvariable=self.info, wraplength=520).grid(row=2, column=0, columnspan=3, sticky="w")
        ttk.Label(box, textvariable=self.warn, wraplength=520, foreground="#b45309").grid(row=3, column=0, columnspan=3, sticky="w")

        ttk.Label(box, text="番号の対応").grid(row=4, column=0, sticky="w", pady=(10, 0), padx=(0, 12))
        self.order = ttk.Combobox(box, values=ORDERS, state="readonly", width=34)
        self.order.current(0)
        self.order.grid(row=4, column=1, sticky="w", pady=(10, 0))
        self.order.bind("<<ComboboxSelected>>", lambda e: self.send(self.send_order, self.order.current()))

        row = ttk.Frame(box)
        row.grid(row=5, column=0, columnspan=3, sticky="ew", pady=(18, 8))
        self.buttons = {}
        for i, (key, text, run) in enumerate((("play", "▶ スタート", self.start), ("stop", "■ ストップ", lambda: self.send(self.sim.stop)),
                                              ("reset", "⟲ リセット", lambda: self.send(self.sim.reset)))):
            row.columnconfigure(i, weight=1, uniform="b")
            self.buttons[key] = ttk.Button(row, text=text, style="Big.TButton", command=run)
            self.buttons[key].grid(row=0, column=i, sticky="ew", padx=4)
        self.bar = ttk.Progressbar(box, maximum=1.0)
        self.bar.grid(row=6, column=0, columnspan=3, sticky="ew")
        self.status = tk.StringVar(value="CSV を選んでください")
        ttk.Label(box, textvariable=self.status, wraplength=520).grid(row=7, column=0, columnspan=3, sticky="w", pady=(6, 0))

        threading.Thread(target=self.work, daemon=True).start()
        self.show()
        if path:
            self.use(path)
        root.after(50, self.tick)

    # ---- 通信は別のスレッドで（窓を固まらせない）。結果は results で受け取る
    def work(self):
        while True:
            try:
                job = self.jobs.get(timeout=0.25)
            except queue.Empty:
                job = None
            try:
                if job:
                    run, args = job
                    run(*args)
                self.results.put(("live", self.sim.state()))
            except ConnectionError:
                self.results.put(("live", None))
                if job:
                    self.results.put(("error", "シミュレータにつながりません"))
            except (SimError, ValueError, KeyError) as e:
                self.results.put(("error", str(e)))

    def send(self, run, *args):
        self.message = ""
        self.jobs.put((run, args))

    def send_order(self, index):
        self.sim.param("csv_order", index)
        self.sim.param("csv_reset", 1)   # 途中で入れ替えると姿勢が飛ぶので、先頭からやり直す

    def send_file(self, motion, order):
        self.sim.param("csv_order", order)
        self.sim.load(motion)
        self.results.put(("loaded", motion))

    # ---- 操作
    def pick(self):
        where = {}
        if PACKAGE and not self.motion:  # 初めは同梱の見本のフォルダから
            where["initialdir"] = os.path.join(launcher.HOME, "samples")
        path = self.dialog.askopenfilename(parent=self.root, title="動きの CSV を選ぶ",
                                           filetypes=[("CSV", "*.csv"), ("すべて", "*.*")], **where)
        if path:
            self.use(path)

    def use(self, path):
        try:
            motion = Motion(path)
        except (OSError, ValueError) as e:
            from tkinter import messagebox
            messagebox.showerror("CSV を読めません", f"{os.path.basename(path)}\n\n{e}", parent=self.root)
            return
        self.motion, self.sent, self.loaded = motion, None, None
        self.file.set(motion.name)
        self.info.set(motion.summary() + ("　（角度の折り返しを続きに直しました）" if motion.unwrapped else ""))
        self.offer()

    def offer(self):
        """選んだ CSV を、つながっていれば読み込ませる（つながっていなければ、つながったとき）。"""
        if self.motion and self.sent is not self.motion and self.live and self.live["ready"]:
            self.sent = self.motion
            self.send(self.send_file, self.motion, self.order.current())

    def start(self):
        self.send(self.sim.play)

    def open_simulator(self):
        if self.live is None:
            try:
                if PACKAGE:
                    port = launcher.free_port()
                    self.sim.url = f"http://127.0.0.1:{port}"
                    self.engine = launcher.start(APP, port)
                    self.message = ""
                else:
                    start_engine()
            except (OSError, SimError, launcher.LaunchError if PACKAGE else SimError) as e:
                self.message = str(e)
                return
            self.link.set("起動しています…")
            self.open_when_up = True
        else:
            webbrowser.open(self.sim.url + "/cam0/")

    def close(self):
        if self.engine and self.engine.poll() is None:
            self.engine.terminate()
        self.root.destroy()

    def watch_engine(self):
        """配布版: エンジンが終わったら（窓を閉じた・起動できなかった）表示を戻す。"""
        if not self.engine or self.engine.poll() is None:
            return
        code, self.engine, self.live = self.engine.returncode, None, None
        self.sent = self.loaded = None
        if self.open_when_up or code:
            self.message = launcher.failure(code)
        self.open_when_up = False

    message = ""
    open_when_up = False

    # ---- 表示
    def tick(self):
        while not self.results.empty():
            kind, value = self.results.get()
            if kind == "live":
                if value and (not self.live or value["clock"] != self.live["clock"]):
                    self.clock_moved = time.monotonic()
                fresh = value and not self.live
                self.live = value
                if value is None:
                    self.sent = self.loaded = None       # 起動し直したら読み込ませ直す
                elif fresh and self.open_when_up:
                    self.open_when_up = False
                    if not PACKAGE:
                        webbrowser.open(self.sim.url + "/cam0/")
                self.offer()
            elif kind == "loaded":
                self.loaded = value
            elif kind == "error":
                self.message = value
        self.watch_engine()
        self.show()
        self.root.after(50, self.tick)

    def show(self):
        live, motion = self.live, self.motion
        self.open_button["text"] = ("制御盤を開く" if PACKAGE else "画面を開く") if live else "起動する"
        self.open_button.state(["disabled" if self.open_when_up else "!disabled"])
        ok = bool(live and live["ready"])
        usable = ok and motion is not None and self.loaded is motion
        if live is None:
            if not self.open_when_up:
                self.link.set("動いていません")
        elif not ok:
            self.link.set(f"別のシーン「{live['scene']}」が開いています。hexapod を開いてください")
        else:
            self.link.set("つながっています")
        var = live["var"] if ok else {}
        state = round(var.get("csv_state", 0)) if usable else 0
        playing = usable and live["params"].get("csv_play", 0) > 0.5
        for key, on in (("play", usable and not playing), ("stop", playing), ("reset", usable)):
            self.buttons[key].state(["!disabled" if on else "disabled"])
        self.order.state(["!disabled"])
        self.warn.set("\n".join("⚠ " + w for w in motion.warnings(var)) if motion else "")
        t = var.get("csv_time", 0.0) if state else 0.0
        self.bar["value"] = t / motion.duration if motion else 0.0
        if self.message:
            text = "⚠ " + self.message
        elif motion is None:
            text = "CSV を選んでください"
        elif not usable:
            text = "CSV を読み込ませています…" if ok else "シミュレータを起動すると、この CSV を読み込みます"
        elif live["simulate"] and not live["paused"] and time.monotonic() - self.clock_moved > 2:
            text = "シミュレータが休んでいます。「画面を開く」でブラウザに表示すると動きます"
        else:
            text = {0: "準備しています…", 1: "先頭の姿勢へ移動中" + ("（着いたら再生します）" if playing else ""),
                    2: "停止中" if t > 0 else "先頭で待機中。スタートで動きます",
                    3: "再生中", 4: "最後まで再生しました。スタートで先頭からもう一度"}[state]
            text += f"　{t:.2f} / {motion.duration:.2f} 秒"
        self.status.set(text)


def main():
    ap = argparse.ArgumentParser(description="ヘキサポッドのシーンで CSV の動きを再生する窓")
    ap.add_argument("file", nargs="?", help="CSV（省くと窓で選ぶ）")
    ap.add_argument("--url", default="http://127.0.0.1:8080")
    a = ap.parse_args()
    import tkinter as tk
    if sys.platform == "win32":          # 拡大率 125% / 150% でもぼやけないように
        import ctypes
        ctypes.windll.shcore.SetProcessDpiAwareness(1)
        if PACKAGE and not launcher.first_instance(APP):
            return 0
    root = tk.Tk()
    app = App(root, Simulator(a.url), a.file)
    if PACKAGE:
        root.iconbitmap(default=launcher.resource("app.ico"))
        root.protocol("WM_DELETE_WINDOW", app.close)
        app.open_simulator()
    root.mainloop()
    return 0


if __name__ == "__main__":
    sys.exit(main())
