#!/usr/bin/env python3
"""SIMVR MASSIVE（assets/scenes/simvr_massive.xml）を Python から共有メモリで動かす見本。

エンジンは config.json の sharedMemory.enabled = true で起動し、シーン simvr_massive を
読み込み・シミュレートする。制御器 motion の「外部（共有メモリ）」モードを使う:

  * shm:ext_on = 1 で制御盤の動かし方を無視して外部指令に切り替わる（0 で戻る）
  * shm:ext_on = 2 は WIZMO の EMU モード。KV の 6 本の脚指令を UDP で受け取る。
  * 指令（中立からの変位）:
      shm:ext_surge_mm / ext_sway_mm / ext_heave_mm     並進・mm（範囲 ±90）
      shm:ext_roll_deg / ext_pitch_deg / ext_yaw_deg    回転・度（範囲 ±20）
    速度・加速度の上限（100 mm/s・5 m/s²・20 度/s）はエンジン側が掛けるので、
    ステップ指令でもなめらかに動く。ストロークが足りない時は姿勢が丸ごと縮小される。
  * 読み取り（エンジンが書く。値が変わったときだけ）:
      shm:pose_surge_mm / ... / pose_yaw_deg            実測の姿勢（中立から）
      shm:stroke1_mm .. shm:stroke6_mm                  シリンダの伸び（脚 1..6 = 実機の番号）
      shm:scale_pct                                     指令の縮小率（100 = そのまま）

開始イベントで自動起動する設定を作る（Windows / Linux、build で実行）:

    python ../samples/simvr_massive/massive_shm.py config simvr_auto.json
    python ../samples/simvr_massive/massive_shm.py config simvr_emu.json --emu  # EMU を自動起動
    .\\Release\\CharonCore.exe --config simvr_auto.json  # Windows
    ./CharonCore --config simvr_auto.json              # Linux

手動での使い方（エンジンを先に起動しておく）:

    python massive_shm.py demo               #  Neutral → 上下正弦 → ロール+ピッチ → 四隅 → 中立
    python massive_shm.py emu                # 同じ PC 上の WIZMO からの接続を待つ
    python massive_shm.py pose 0 0 40 0 0 0  # 上下 +40 mm を保持
    python massive_shm.py sine heave 0.5 40  # 上下・0.5 Hz・振幅 40 mm を 20 秒
    python massive_shm.py status             # 実測の姿勢・シリンダの伸び
    python massive_shm.py watch              # 上記を 0.5 秒ごとに表示
    python massive_shm.py home               # 中立へ（外部モードはそのまま）
    python massive_shm.py release            # 制御盤の動かし方へ戻す（ext_on = 0）

共有メモリの読み書きは samples/shm/charon_shm.py（標準ライブラリだけ）。
"""
import argparse
import ipaddress
import json
import math
import os
import socket
import struct
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "shm"))

from charon_shm import CharonShm, ShmError  # noqa: E402

AXES = ("surge", "sway", "heave", "roll", "pitch", "yaw")
UNIT = {"surge": "mm", "sway": "mm", "heave": "mm", "roll": "deg", "pitch": "deg", "yaw": "deg"}
RANGE = {"surge": 90.0, "sway": 90.0, "heave": 90.0, "roll": 20.0, "pitch": 20.0, "yaw": 20.0}
RATE = 50.0  # 指令を書く間隔（Hz）。エンジン側の motion_limit がなめらかにするので十分


def event_config(emu=False):
    """この Python と見本の絶対パスで、このシーンだけの起動設定を作る。"""
    base = [sys.executable, "-I", os.path.abspath(__file__), "--name", "{shm}"]
    return {
        "server": {"mode": "web", "httpLocalOnly": True},
        "scene": {"startupScene": "simvr_massive", "startMode": "simulate", "idleWhenUnwatched": False},
        "sharedMemory": {"enabled": True, "name": "CharonCore"},
        "eventCommands": {"simvr_massive": {
            # 開始イベントの配線は共通で、専用設定ではロールの代わりに EMU を起動する。
            "massive_roll": base + (["emu"] if emu else ["sine", "roll", "0.3", "10"]),
            "massive_emu": base + ["emu"],
            "massive_demo": base + ["demo"],
            "massive_home": base + ["home"],
            "massive_release": base + ["release"],
        }},
    }


def chan(axis):
    return "ext_%s_%s" % (axis, UNIT[axis])


def write_pose(s, **kw):
    """6 軸の指令を書く（書かなかった軸は 0 に戻す = 保持したい時は全部書く）。"""
    for a in AXES:
        s.set(chan(a), float(kw.get(a, 0.0)))


def clamp_warn(axis, v):
    r = RANGE[axis]
    if abs(v) > r:
        print("warning: %s %+.1f %s is beyond the +/- %.0f %s range (engine will shrink it)"
              % (axis, v, UNIT[axis], r, UNIT[axis]))
    return max(-r, min(r, v))


def take_over(s):
    s.set("ext_on", 1)
    print("external control on (ext_on = 1)")


# ---- WIZMO ControllerLAN::SendUpdateKV ----------------------------------------------
KV_PACKET = struct.Struct("!14H")
DEVICE_PORT, CLIENT_PORT = 33551, 33552


def decode_kv(data):
    """語数、位置 6、速度 6、加速度。範囲外のパケットは一式捨てる。"""
    if len(data) != KV_PACKET.size:
        return None
    words = KV_PACKET.unpack(data)
    if (words[0] != 14 or max(words[1:7]) > 10000 or
            max(words[7:13]) > 15000 or words[13] > 10000):
        return None
    return ([v / 10000 for v in words[1:7]], [v / 15000 for v in words[7:13]], words[13] / 10000)


def local_ip(ip):
    # 探索は各 NIC のブロードキャスト宛て。自機のアドレスから来たものだけを受ける。
    try:
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as probe:
            probe.bind((ip, 0))
        return True
    except OSError:
        return False


def cmd_emu(s, a):
    """シミュレータを MASSIVE KV（200 mm ストローク）の LAN 機体として公開する。"""
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as udp:
        udp.bind(("", DEVICE_PORT))
        udp.settimeout(0.05)
        peer = None
        last_packet = 0
        seq = 0
        s.set("ext_seq", 0)
        s.set("ext_on", 2)
        print("SIMVRMASSIVEKV-EMU: UDP %d, client: %s" % (DEVICE_PORT, a.peer or "local PC"), flush=True)
        try:
            while not s.stale() and s.get("ext_on") == 2:
                if peer and time.monotonic() - last_packet >= 3:
                    s.set("ext_seq", 0)
                    peer = None
                    print("EMU timeout: returning to neutral", flush=True)
                try:
                    data, addr = udp.recvfrom(65535)
                except (socket.timeout, ConnectionResetError):
                    # Windows では相手が先に閉じると直前の ACK に対する ICMP が届く。
                    continue
                ip, port = addr
                if port != CLIENT_PORT or (peer and ip != peer):
                    continue
                if not peer:
                    allowed = ip == a.peer if a.peer else local_ip(ip)
                    if not allowed:
                        continue
                frame = s.frame()
                if (frame["scene"] != "simvr_massive" or frame["mode"] != "simulate"
                        or s.channel("emu_link", create=False) < 0):
                    continue
                if data == b"SIMVR-PING":
                    udp.sendto(b"SIMVRMASSIVEKV-EMU", addr)
                    continue
                packet = decode_kv(data)
                if packet is None:
                    continue
                if not peer:
                    peer = ip
                    print("EMU connected:", ip, flush=True)
                last_packet = time.monotonic()
                axes, speeds, accel = packet
                for i, (axis, speed) in enumerate(zip(axes, speeds), 1):
                    s.set("ext_axis%d" % i, axis)
                    s.set("ext_speed%d" % i, speed)
                s.set("ext_acc", accel)
                seq += 1
                s.set("ext_seq", seq)
                udp.sendto(b"ACK", addr)
        except (KeyboardInterrupt, OSError) as e:
            if not s.stale() and s.get("ext_on") == 2:
                s.set("ext_seq", 0)
                cmd_home(s, None)
            if isinstance(e, OSError):
                raise


# ---- 読み取り -----------------------------------------------------------------------
def read_state(s):
    """{名前: 値} の組（同じステップの値）。"""
    names = (["pose_%s_mm" % a for a in ("surge", "sway", "heave")]
             + ["pose_%s_deg" % a for a in ("roll", "pitch", "yaw")]
             + ["scale_pct"] + ["stroke%d_mm" % i for i in range(1, 7)])
    g = s.group(names)
    return g, dict(zip(names, g["values"]))


def print_state(s):
    g, v = read_state(s)
    if None in v.values():
        raise ShmError("SIMVR MASSIVE measurements are not available; start simulation first")
    print("t = %6.2f s (step %d, %s)" % (g["simTime"], g["step"], g["mode"]))
    if s.get("ext_on") == 2:
        print("  EMU    " + ("connected" if s.get("emu_link") else "waiting"))
    print("  pose   surge %+7.1f mm   sway %+7.1f mm   heave %+7.1f mm   scale %.0f %%"
          % (v["pose_surge_mm"], v["pose_sway_mm"], v["pose_heave_mm"], v["scale_pct"]))
    print("         roll  %+7.2f deg  pitch %+7.2f deg  yaw   %+7.2f deg"
          % (v["pose_roll_deg"], v["pose_pitch_deg"], v["pose_yaw_deg"]))
    print("  stroke " + "  ".join("cyl%d %+7.1f mm" % (i, v["stroke%d_mm" % i]) for i in range(1, 7)))
    f = s.frame()
    plat = next((b for b in f["bodies"] if b["name"] == "platform"), None)
    if plat:
        print("  frame  scene \"%s\"  platform y = %.3f m" % (f["scene"], plat["p"][1]))


# ---- 動かし方 -----------------------------------------------------------------------
def cmd_pose(s, a):
    take_over(s)
    kw = {k: clamp_warn(k, x) for k, x in zip(AXES, a.axes)}
    write_pose(s, **kw)
    print("command (mm / deg, hold): " + "  ".join("%s %+.1f" % (k, v) for k, v in kw.items()))


def cmd_home(s, _a):
    write_pose(s)
    take_over(s)
    print("command: neutral (hold)")


def cmd_sine(s, a):
    axis = a.axis
    if axis not in UNIT:
        raise SystemExit("axis must be one of %s" % ", ".join(AXES))
    amp = clamp_warn(axis, a.amp)
    write_pose(s)
    take_over(s)
    print("sine: %s %.2f Hz, amplitude %.1f %s, for %s s (write at %.0f Hz)"
          % (axis, a.freq, amp, UNIT[axis], a.seconds or "forever (Ctrl+C)", RATE))
    t0 = time.monotonic()
    n = 0
    try:
        while True:
            t = time.monotonic() - t0
            if a.seconds and t >= a.seconds:
                break
            s.set(chan(axis), amp * math.sin(2 * math.pi * a.freq * t))
            n += 1
            time.sleep(max(0.0, n / RATE - t))
    except KeyboardInterrupt:
        pass
    write_pose(s)
    print("back to neutral")


def cmd_demo(s, a):
    """中立 → 上下の正弦 → ロール + ピッチ → 四隅の姿勢 → 中立。"""
    t_end = time.monotonic() + a.seconds
    take_over(s)

    def run(desc, fn, secs):
        print("--- %s (%.0f s)" % (desc, secs))
        t0 = time.monotonic()
        n = 0
        while time.monotonic() - t0 < secs and time.monotonic() < t_end:
            fn(time.monotonic() - t0)
            n += 1
            time.sleep(max(0.0, n / RATE - (time.monotonic() - t0)))

    write_pose(s)
    print("--- neutral (3 s)")
    time.sleep(3)

    def heave(t):
        write_pose(s, heave=40 * math.sin(2 * math.pi * 0.5 * t))

    run("heave sine 0.5 Hz, +/-40 mm", heave, 8)

    def roll_pitch(t):
        write_pose(s, roll=8 * math.sin(2 * math.pi * 0.15 * t),
                   pitch=8 * math.sin(2 * math.pi * 0.17 * t + 1.9))

    run("roll + pitch (0.15 / 0.17 Hz, 8 deg)", roll_pitch, 10)

    def corner(t):
        k = min(1.0, t / 2)  # 2 秒かけて四隅へ（エンジン側もなめらかにするが、指令も寄せる）
        write_pose(s, surge=50 * k, sway=30 * k, heave=40 * k,
                   roll=8 * k, pitch=8 * k, yaw=8 * k)

    run("corner pose (surge 50, sway 30, heave 40 mm, 8 deg)", corner, 6)

    write_pose(s)
    print("--- back to neutral (3 s)")
    time.sleep(3)
    print("demo done (external control stays on; 'release' to hand back to the control panel)")


def cmd_status(s, _a):
    print_state(s)


def cmd_watch(s, a):
    end = time.monotonic() + (a.seconds if a.seconds else 1e9)
    try:
        while time.monotonic() < end:
            print_state(s)
            print()
            time.sleep(0.5)
    except KeyboardInterrupt:
        pass


def cmd_release(s, _a):
    s.set("ext_on", 0)
    print("external control off (the control panel mode takes over again)")


def main():
    p = argparse.ArgumentParser(description=__doc__.split("\n")[0],
                                formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--name", default="CharonCore", help="shared memory name (config.json sharedMemory.name)")
    sub = p.add_subparsers(dest="cmd", required=True)

    q = sub.add_parser("config", help="write a new Windows/Linux startup config for scene events")
    q.add_argument("path", help="new JSON file, e.g. simvr_auto.json")
    q.add_argument("--emu", action="store_true", help="start the WIZMO emulator on simulation start")

    q = sub.add_parser("emu", help="emulate SIMVR MASSIVE KV for WIZMO (UDP 33551)")
    q.add_argument("--peer", type=lambda ip: str(ipaddress.IPv4Address(ip)),
                   help="accept only this WIZMO client IPv4 address (default: local PC only)")
    q.set_defaults(fn=cmd_emu)

    q = sub.add_parser("pose", help="hold a pose target (mm, mm, mm, deg, deg, deg)")
    q.add_argument("axes", nargs=6, type=float, metavar="SURGE SWAY HEAVE ROLL PITCH YAW")
    q.set_defaults(fn=cmd_pose)

    q = sub.add_parser("home", help="go back to neutral (external mode stays on)")
    q.set_defaults(fn=cmd_home)

    q = sub.add_parser("sine", help="sine one axis")
    q.add_argument("axis", help="surge | sway | heave | roll | pitch | yaw")
    q.add_argument("freq", type=float, help="frequency (Hz)")
    q.add_argument("amp", type=float, help="amplitude (mm or deg)")
    q.add_argument("--seconds", type=float, default=20.0, help="duration (default 20, 0 = forever)")
    q.set_defaults(fn=cmd_sine)

    q = sub.add_parser("demo", help="the built-in sequence")
    q.add_argument("--seconds", type=float, default=60.0, help="overall time limit (default 60)")
    q.set_defaults(fn=cmd_demo)

    q = sub.add_parser("status", help="print the measured pose and cylinder strokes")
    q.set_defaults(fn=cmd_status)

    q = sub.add_parser("watch", help="print status repeatedly")
    q.add_argument("--seconds", type=float, default=0, help="stop after this many seconds (0 = forever)")
    q.set_defaults(fn=cmd_watch)

    q = sub.add_parser("release", help="hand control back to the scene's control panel")
    q.set_defaults(fn=cmd_release)

    a = p.parse_args()
    if a.cmd == "config":
        cfg = event_config(emu=a.emu)
        cfg["sharedMemory"]["name"] = a.name
        try:
            with open(a.path, "x", encoding="utf-8") as out:
                json.dump(cfg, out, indent=2, ensure_ascii=False)
                out.write("\n")
        except OSError as e:
            p.error(str(e))
        print("wrote", a.path)
        return 0
    try:
        with CharonShm(a.name) as s:
            a.fn(s, a)
    except ShmError as e:
        print("error: %s" % e, file=sys.stderr)
        print("hint: start CharonCore with sharedMemory.enabled = true and load the simvr_massive scene",
              file=sys.stderr)
        return 1
    except OSError as e:
        print("error: %s" % e, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
