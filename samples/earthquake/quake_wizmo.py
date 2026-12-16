#!/usr/bin/env python3
"""地震体験シーン（earthquake）の揺れを WIZMO（SIMVR）で再現する。

Charon Core の共有メモリ（config.json の sharedMemory.enabled = true）から、制御器 quake が
毎ステップ書く CSV の値（quake.NS / quake.EW / quake.UD、gal）を同じステップの組で読み、
WIZMO のモーションへ直して送る。

    python samples/earthquake/quake_wizmo.py             # 実機を動かす
    python samples/earthquake/quake_wizmo.py --dry-run   # 装置なし: 送る値を表示するだけ
    python samples/earthquake/quake_wizmo.py --check     # 向きの確認（+roll / +pitch / +heave を順に）
    python quake_wizmo.py --exit-with-engine             # 配布物の start.bat から: エンジンが終わったら
                                                         # 中立へ戻して終わる

変換（値はこのファイルの定数と引数で変えられる）:
  * 揺れ（地面の加速度）を、部屋に載った視点（XR カメラ cam0、ヨー −170° = ダイニングの椅子から）から見た
    左右・前後・上下に直す。シーンの向き: 東西 EW → +X、南北 NS → −Z（北 = −Z）、上下 UD → +Y。
  * 左右・前後の加速度は傾き（ロール・ピッチ）で感じさせる: ±1.0 = ±10° = ±0.5 G。
  * 上下の加速度はヒーブ: ±1.0 = ±0.3 G。
  * どれも ±1.0 で頭打ち。装置が追えない速い成分は 2 次のローパスで落とす。
  * 地震のスイッチが切れているときは 0（中立）。

安全のための流れ（WIZMO の見本 NojimaSIMVR.py と同じ）:
  * 開いたら乗降位置（origin）で待つ。エンジンの共有メモリが読めたら、抑えた速度から
    1.5 秒かけて設定の速度へ上げながら乗降位置を外す（ソフトスタート）。
  * エンジンが居なくなった・シミュレートしていない（エディタ）ときは乗降位置へ戻す。Ctrl+C で中立へ戻してから閉じる。

向きの約束（ROLL_SIGN など）は SDK の見本 wizmoTest_mmap.py に合わせた仮の値で、実機では
未確認。--check で +roll / +pitch / +heave がどちらへ動くかを見て、揺れの感じ方と逆なら
--flip-roll / --flip-pitch / --flip-heave を付ける。正しい向き:
  右へ加速した揺れ → 左側が下がる（体が左へ押される感じ）、前へ加速 → 後ろが下がる、
  上へ加速 → 上がる。
"""
import argparse
import math
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.normpath(os.path.join(HERE, "..", ".."))
sys.path.insert(0, os.path.join(REPO, "samples", "shm"))
sys.path.insert(0, HERE)   # 配布フォルダ（simvr/）では charon_shm.py と wizmo/ がこのファイルの隣
from charon_shm import CharonShm, ShmError  # noqa: E402

G0 = 9.80665

# ---- 変換の約束 -----------------------------------------------------------------------
TILT_FULL_G = 0.5    # ロール / ピッチの ±1.0（= ±10°）に当てる水平加速度 (G)
HEAVE_FULL_G = 0.3   # ヒーブの ±1.0 に当てる上下加速度 (G)
VIEW_YAW_DEG = -170.0  # 視点の向き（earthquake.xml の cam0 の yaw。0 = +Z を向く、正 = 左回り）
ROLL_SIGN = -1.0     # 右へ加速 → roll 負（SDK の wizmoTest_mmap.py と同じ向き。実機で要確認）
PITCH_SIGN = 1.0     # 前へ加速 → pitch 正（同上）
HEAVE_SIGN = 1.0     # 上へ加速 → heave 正（同上）

# ---- 共有メモリのチャンネル（samples/earthquake/quake.txt の末尾が書く）----------------
CH_NAMES = ["quake.NS", "quake.EW", "quake.UD", "quake.playing", "quake.time"]

# ---- 装置 --------------------------------------------------------------------------------
SOFT_START_SEC = 1.5      # 乗降位置を外した直後、この秒数で速度・加速度を設定値まで上げる
SOFT_START_SPEED = 0.2    # 外した直後の速度
SOFT_START_ACCEL = 0.2    # 外した直後の加速度
NEUTRAL_HOLD_SEC = 1.0    # 終わるときに中立へ戻す時間


class LowPass2:
    """2 次のバターワース・ローパス（双一次変換。SDK の IIRFilter.LOW_PASS と同じ式）。"""

    def __init__(self, rate_hz, cutoff_hz):
        k = math.tan(math.pi * min(cutoff_hz, 0.45 * rate_hz) / rate_hz)
        r2 = math.sqrt(2.0)
        n = 1.0 + r2 * k + k * k
        self.a = (k * k / n, 2.0 * k * k / n, k * k / n)
        self.b = ((2.0 * k * k - 2.0) / n, (1.0 - r2 * k + k * k) / n)
        self.reset()

    def reset(self, value=0.0):
        self.x1 = self.x2 = self.y1 = self.y2 = value

    def __call__(self, x):
        y = (self.a[0] * x + self.a[1] * self.x1 + self.a[2] * self.x2
             - self.b[0] * self.y1 - self.b[1] * self.y2)
        self.x2, self.x1 = self.x1, x
        self.y2, self.y1 = self.y1, y
        return y


def clamp1(v):
    return max(-1.0, min(1.0, v))


class QuakeToMotion:
    """CSV の値（gal）→ WIZMO の roll / pitch / heave（-1..1）。"""

    def __init__(self, args):
        yaw = math.radians(args.yaw)
        self.fwd = (math.sin(yaw), math.cos(yaw))     # 視点の前（ワールドの X, Z）
        self.right = (-math.cos(yaw), math.sin(yaw))  # 視点の右（yaw 0 で −X）
        self.gain = args.gain
        self.sign = (ROLL_SIGN * (-1 if args.flip_roll else 1),
                     PITCH_SIGN * (-1 if args.flip_pitch else 1),
                     HEAVE_SIGN * (-1 if args.flip_heave else 1))
        self.lp = [LowPass2(args.rate, args.cutoff_tilt), LowPass2(args.rate, args.cutoff_tilt),
                   LowPass2(args.rate, args.cutoff_heave)]

    def reset(self):
        for f in self.lp:
            f.reset()

    def __call__(self, ns_gal, ew_gal, ud_gal):
        ax = 0.01 * ew_gal    # m/s²（東 = +X）
        az = -0.01 * ns_gal   # 北 = −Z
        ay = 0.01 * ud_gal
        a_right = ax * self.right[0] + az * self.right[1]
        a_fwd = ax * self.fwd[0] + az * self.fwd[1]
        a_right, a_fwd, ay = self.lp[0](a_right), self.lp[1](a_fwd), self.lp[2](ay)
        k = self.gain
        roll = clamp1(self.sign[0] * k * a_right / (TILT_FULL_G * G0))
        pitch = clamp1(self.sign[1] * k * a_fwd / (TILT_FULL_G * G0))
        heave = clamp1(self.sign[2] * k * ay / (HEAVE_FULL_G * G0))
        return roll, pitch, heave


# ---- 装置の窓口 ----------------------------------------------------------------------
def import_wizmo(wizmo_dir):
    """wizmo パッケージ（pip で入れた物、無ければ wizmo_python/）を読む。"""
    try:
        import wizmo  # noqa: F401
        return wizmo
    except ImportError:
        pass
    sys.path.insert(0, wizmo_dir)
    import wizmo
    return wizmo


class Device:
    """WIZMO の起動・送信・停止（実機）。dry-run では None を使う。"""

    def __init__(self, args):
        self.wizmo = import_wizmo(args.wizmo_dir)
        self.args = args
        self.wm = self.wizmo.wizmo(True)
        self.origin = True
        self.released_at = None
        self.ready = False   # 一度でも動ける状態になったか（終わりに中立へ戻すのはその台だけ）

    def open(self):
        if self.wm.starter(self.args.app_code, assign=self.args.serial) < 0:
            print("WIZMO open error")
            return False
        if not self.wm.wait_ready(self.args.ready_timeout):
            print("WIZMO is not ready: %s" % getattr(self.wm.get_status(), "name", self.wm.get_status()))
            self.wm.get_backlog(True)
            return False
        print("WIZMO ready: %s (serial %s, library %s)"
              % (self.wm.get_device_name(), self.wm.get_serial_number(), self.wm.get_version()))
        self.ready = True
        self.wm.origin_mode(True)   # 開いた直後に勝手に動き出さないように、まず乗降位置
        self.wm.speed_gain_mode(self.wizmo.wizmoSpeedGain.Normal)  # 全軸固定の速度（--speed / --accel）
        self.write(0.0, 0.0, 0.0, SOFT_START_SPEED, SOFT_START_ACCEL)
        return True

    def running(self):
        return self.wm.is_running()

    def write(self, roll, pitch, heave, speed, accel):
        """速度・加速度と姿勢を 1 つのパケットで送る（別々に送ると 1 回目に古い姿勢が乗る）。"""
        p = self.wm.simplePacket
        p.accel = accel
        p.speed1_all = p.speed2 = p.speed3 = p.speed4 = p.speed5 = p.speed6 = speed
        p.roll, p.pitch, p.yaw = roll, pitch, 0.0
        p.heave, p.sway, p.surge = heave, 0.0, 0.0
        p.rotationMotionRatio = 1.0   # roll / pitch をそのまま傾きにする
        p.gravityMotionRatio = 0.0    # sway / surge を傾きへ回す機能は使わない（自分で傾けている）
        self.wm.packet_update(p)

    def standby(self):
        """乗降位置で待つ。"""
        if not self.origin:
            print("WIZMO: origin (standby)")
        self.write(0.0, 0.0, 0.0, SOFT_START_SPEED, SOFT_START_ACCEL)
        self.wm.origin_mode(True)
        self.origin = True
        self.released_at = None

    def motion(self, roll, pitch, heave):
        speed, accel = self.args.speed, self.args.accel
        if self.origin:
            self.released_at = time.monotonic()
        if self.released_at is not None:   # ソフトスタート
            k = (time.monotonic() - self.released_at) / SOFT_START_SEC
            if k >= 1.0:
                self.released_at = None
            else:
                s0, a0 = min(SOFT_START_SPEED, speed), min(SOFT_START_ACCEL, accel)
                speed, accel = s0 + (speed - s0) * k, a0 + (accel - a0) * k
        self.write(roll, pitch, heave, speed, accel)
        if self.origin:
            print("WIZMO: start motion (soft start %.1f s)" % SOFT_START_SEC)
            self.wm.origin_mode(False)
            self.origin = False

    def close(self):
        if not self.wm.is_open():
            return
        try:
            if self.ready and self.wm.is_running():
                self.write(0.0, 0.0, 0.0, SOFT_START_SPEED, SOFT_START_ACCEL)
                self.wm.origin_mode(False)
                time.sleep(NEUTRAL_HOLD_SEC)   # 中立へ戻る時間は必ず待つ
        finally:
            self.wm.close()
            self.wm.get_backlog(True)
            print("WIZMO closed")


# ---- ループ --------------------------------------------------------------------------
def open_shm(name):
    try:
        return CharonShm(name)
    except ShmError:
        return None


def run(args, dev):
    conv = QuakeToMotion(args)
    period = 1.0 / args.rate
    shm = None
    last_print = 0.0
    last_try = last_wait_msg = -1e9
    next_t = time.perf_counter()
    state = "wait"
    seen = False   # エンジンの共有メモリを一度でも読めたか（--exit-with-engine）
    while dev is None or dev.running():
        # ---- 共有メモリ（無ければ乗降位置で待ち、1 秒おきに開き直す）----
        sample = None
        now = time.monotonic()
        if shm is None and now - last_try >= 1.0:
            last_try = now
            shm = open_shm(args.name)
            if shm is None and now - last_wait_msg >= 5.0:
                last_wait_msg = now
                print('waiting for Charon Core (shared memory "%s") ...' % args.name)
        if shm is not None:
            try:
                sample = shm.group(CH_NAMES)
                seen = True
            except ShmError as e:
                print("shared memory lost: %s" % e)
                shm.close()
                shm = None
                if args.exit_with_engine and seen:
                    print("Charon Core has exited: stopping")
                    return

        if sample is None or sample["mode"] != "simulate":
            # エンジンが居ない・シミュレートしていない（エディタ）= 乗降位置（origin）で待つ
            if state != "wait":
                conv.reset()
                if dev:
                    dev.standby()
                state = "wait"
                if sample is not None:
                    print("not simulating: origin")
        else:
            ns, ew, ud, playing, qtime = (v if v is not None else 0.0 for v in sample["values"])
            if not playing:
                ns = ew = ud = 0.0   # 地震のスイッチが切れている = 中立（フィルタは続けて滑らかに戻す）
            roll, pitch, heave = conv(ns, ew, ud)
            if dev:
                dev.motion(roll, pitch, heave)   # 乗降位置からならソフトスタートで外す
            state = "run"
            now = time.monotonic()
            if now - last_print >= args.print_interval:
                last_print = now
                print("t=%6.2f s  NS %8.1f  EW %8.1f  UD %8.1f gal  ->  roll %+.3f  pitch %+.3f  heave %+.3f%s"
                      % (qtime, ns, ew, ud, roll, pitch, heave, "" if playing else "  (stopped)"))
        if dev:
            dev.wm.get_backlog(True)

        next_t += period
        delay = next_t - time.perf_counter()
        if delay > 0:
            time.sleep(delay)
        else:
            next_t = time.perf_counter()   # 遅れたぶんは取り戻さない


def check(args, dev):
    """+roll / +pitch / +heave を順に少しだけ動かし、向きを見る。"""
    steps = [("roll", (args.check_amount, 0, 0)), ("pitch", (0, args.check_amount, 0)),
             ("heave", (0, 0, args.check_amount))]
    for name, (r, p, h) in steps:
        print("+%s %.2f for 3 s ..." % (name, args.check_amount))
        end = time.monotonic() + 3.0
        while time.monotonic() < end and dev.running():
            dev.motion(r, p, h)
            time.sleep(0.02)
        end = time.monotonic() + 2.0
        while time.monotonic() < end and dev.running():
            dev.motion(0.0, 0.0, 0.0)
            time.sleep(0.02)
    print("right-ward shaking should lower the LEFT side, forward-ward the REAR, up-ward should raise.")
    print("use --flip-roll / --flip-pitch / --flip-heave where the device moves the other way.")


def main(argv):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--name", default="CharonCore", help="共有メモリの名前（config.json の sharedMemory.name）")
    ap.add_argument("--yaw", type=float, default=VIEW_YAW_DEG, help="視点の向き（度）")
    ap.add_argument("--gain", type=float, default=1.0, help="揺れの倍率（まず 0.3 などで試す）")
    ap.add_argument("--rate", type=float, default=100.0, help="送る周期 (Hz)")
    ap.add_argument("--cutoff-tilt", type=float, default=2.0, help="ロール / ピッチのローパス (Hz)")
    ap.add_argument("--cutoff-heave", type=float, default=3.0, help="ヒーブのローパス (Hz)")
    ap.add_argument("--speed", type=float, default=0.5, help="WIZMO の速度 0..1")
    ap.add_argument("--accel", type=float, default=0.1, help="WIZMO の加速度 0..1")
    ap.add_argument("--flip-roll", action="store_true")
    ap.add_argument("--flip-pitch", action="store_true")
    ap.add_argument("--flip-heave", action="store_true")
    ap.add_argument("--app-code", default="", help="WIZMO のアプリケーションコード")
    ap.add_argument("--serial", default="", help="WIZMO のシリアル番号（空 = 自動）")
    ap.add_argument("--ready-timeout", type=float, default=30.0, help="キャリブレーションを待つ秒数")
    ap.add_argument("--exit-with-engine", action="store_true",
                    help="エンジンが終わったら（共有メモリが消えたら）中立へ戻して終わる")
    ap.add_argument("--wizmo-dir",
                    default=HERE if os.path.isdir(os.path.join(HERE, "wizmo"))
                    else os.path.join(REPO, "wizmo_python"),
                    help="wizmo パッケージのあるフォルダ（pip で入れていなければ）")
    ap.add_argument("--dry-run", action="store_true", help="装置を使わず、送る値を表示するだけ")
    ap.add_argument("--check", action="store_true", help="向きの確認（共有メモリは読まない）")
    ap.add_argument("--check-amount", type=float, default=0.3)
    ap.add_argument("--print-interval", type=float, default=0.5, help="表示の間隔 (s)")
    args = ap.parse_args(argv)
    args.rate = max(10.0, min(1000.0, args.rate))
    args.speed = max(0.0, min(1.0, args.speed))
    args.accel = max(0.0, min(1.0, args.accel))

    if args.dry_run:
        if args.check:
            print("--check needs the device")
            return 2
        try:
            run(args, None)
        except KeyboardInterrupt:
            pass
        return 0

    dev = Device(args)
    try:
        if not dev.open():
            return 1
        if args.check:
            check(args, dev)
        else:
            run(args, dev)
    except KeyboardInterrupt:
        print("stopping ...")
    finally:
        dev.close()
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
