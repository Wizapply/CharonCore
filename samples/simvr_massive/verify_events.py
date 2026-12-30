#!/usr/bin/env python3
"""Windows / Linux の Release 版で開始イベント・メッセージ・停止を確認する（Python 標準ライブラリ）。"""
import argparse
import json
import os
from pathlib import Path
import re
import secrets
import socket
import struct
import subprocess
import sys
import tempfile
import time
import urllib.request
import xml.etree.ElementTree as ET

from massive_shm import CharonShm, ShmError, event_config
from charon_shm import _pid_alive


def wait_for(check, timeout=5):
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        result = check()
        if result:
            return result
        time.sleep(0.05)
    raise AssertionError(f"timeout at {check.__code__.co_firstlineno}")


def stopped(pid):
    if not _pid_alive(pid):
        return True
    if sys.platform.startswith("linux"):
        # 親の強制終了後、コンテナの PID 1 が回収していない終了済みプロセスもある。
        try:
            stat = Path(f"/proc/{pid}/stat").read_bytes()
            return stat.rsplit(b") ", 1)[1].startswith(b"Z ")
        except FileNotFoundError:
            return True
    return False


def verify_emu(shm, http):
    """実機や SDK を使わず、ループバックで DLL と同じ電文を送る。"""
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as udp:
        udp.bind(("127.0.0.1", 33552))
        udp.settimeout(1)
        http("input", cmd="event.send", name="massive_emu")
        wait_for(lambda: shm.get("ext_on") == 2)
        udp.connect(("127.0.0.1", 33551))
        udp.send(b"SIMVR-PING")
        assert udp.recv(256) == b"SIMVRMASSIVEKV-EMU"

        axes = [4800, 5000, 5200, 5400, 5600, 5800]
        rates = [5000, 7000, 9000, 11000, 13000, 15000]
        packet = struct.pack("!14H", 14, *axes, *rates, 5000)
        for bad in (packet[:-1], packet + b"\0", b"\x0e\0" + packet[2:],
                    packet[:2] + b"\xff\xff" + packet[4:]):
            udp.send(bad)
        udp.send(b"SIMVR-PING")
        assert udp.recv(256) == b"SIMVRMASSIVEKV-EMU" and shm.get("ext_seq") == 0
        udp.send(packet)
        assert udp.recv(256) == b"ACK"
        wait_for(lambda: shm.get("emu_link") == 1)
        assert shm.get("ext_acc") == 0.5
        for i, (axis, speed) in enumerate(zip(axes, rates), 1):
            assert shm.get("ext_axis%d" % i) == axis / 10000
            assert shm.get("ext_speed%d" % i) == speed / 15000

        # 中立の脚長は CAD の取付角で約 681.378 mm。0.5 はストローク中央の 680.8 mm。
        def reached():
            return all(abs(shm.get("stroke%d_mm" % i) - (axis * 0.02 - 100.578)) < 0.1
                       for i, axis in enumerate(axes, 1))

        wait_for(reached)
        time.sleep(1.1)  # 固定指令の再送間隔を超えても保持
        assert reached() and shm.get("emu_link") == 1
        wait_for(lambda: shm.get("emu_link") == 0 and abs(shm.get("stroke6_mm")) < 0.05)
        # 再接続して 6 本を同時に最短・最長へ。位置の端でも速度制限を通して追従する。
        for value in (0, 10000):
            target = value * 0.02 - 100.578
            udp.send(struct.pack("!14H", 14, *([value] * 6), *([15000] * 6), 10000))
            assert udp.recv(256) == b"ACK"
            wait_for(lambda: all(abs(shm.get("stroke%d_mm" % i) - target) < 0.1 for i in range(1, 7)))
        http("input", cmd="event.send", name="massive_home")
        wait_for(lambda: shm.get("ext_on") == 1 and abs(shm.get("stroke6_mm")) < 0.05)
    print("OK: EMU discovery, invalid packets, ACK, six axes, hold, timeout, reconnect, limits, home")


def verify(build, tmp, emu=False):
    # 既存の設定・共有メモリ・HTTP ポートには触れない。
    cfg = event_config()
    name = cfg["sharedMemory"]["name"] = "MassiveTest_" + secrets.token_hex(8)
    exe = build / ("Release/CharonCore.exe" if os.name == "nt" else "CharonCore")
    if not exe.exists() and os.name != "nt":
        exe = build / "Release/CharonCore"  # 複数構成のジェネレータ
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        port = cfg["server"]["httpPort"] = sock.getsockname()[1]
    commands = cfg["eventCommands"]["simvr_massive"]
    cfg["eventCommands"]["other"] = {"other_only": commands["massive_release"]}
    config = tmp / "test config.json"
    config.write_text(json.dumps(cfg), encoding="utf-8")
    log = tmp / "engine.log"

    def http(path, **msg):
        body = json.dumps(msg).encode() if msg else None
        with urllib.request.urlopen(f"http://127.0.0.1:{port}/cam0/{path}", body, timeout=3) as r:
            return r.read()

    def connect():
        if proc.poll() is not None:
            raise RuntimeError("engine exited")
        try:
            return CharonShm(name)
        except ShmError:
            return None

    def starts():
        text = log.read_text(encoding="utf-8", errors="replace")
        return [int(p) for p in re.findall(r"started 'massive_roll' \(pid (\d+)\)", text)]

    with log.open("wb") as out:
        proc = subprocess.Popen([exe, "--config", config],
                                cwd=build, stdout=out, stderr=out)
        try:
            with wait_for(connect, 15) as shm:
                wait_for(lambda: abs(shm.get("pose_roll_deg")) > 4, 15)
                assert shm.get("ext_on") == 1 and len(starts()) == 1
                scene = json.loads(http("scene"))
                assert set(scene["eventCommands"]) == set(commands)
                xml = ET.fromstring(http("scene.xml"))
                event = xml.find("./asset/event[@name='massive_commands']")
                assert event.find("node[@id='3']").get("command") == "massive_roll"
                assert event.find("wire[@from='1'][@to='3']") is not None

                http("input", cmd="event.send", name="massive_roll")
                wait_for(lambda: shm.get("pose_roll_deg") < -7)
                wait_for(lambda: shm.get("pose_roll_deg") > 7)
                assert len(starts()) == 1
                http("input", cmd="event.send", name="massive_home")
                wait_for(lambda: shm.get("ext_roll_deg") == 0 and abs(shm.get("pose_roll_deg")) < 0.05)
                if emu:
                    verify_emu(shm, http)
                http("input", cmd="event.send", name="massive_release")
                wait_for(lambda: shm.get("ext_on") == 0)
                http("input", cmd="reset")
                wait_for(lambda: len(starts()) == 2 and shm.get("ext_on") == 1)
                http("input", cmd="mode", mode="editor")
                wait_for(lambda: not _pid_alive(starts()[-1]))

                # 別のシーンだけの登録名に付け替えても起動しない。
                http("input", cmd="edit.node.set", asset="massive_commands", id=3, element="other_only")
                wait_for(lambda: b'command="other_only"' in http("scene.xml"))
                http("input", cmd="mode", mode="simulate")
                wait_for(lambda: b"'other_only' is not registered" in log.read_bytes())
                assert shm.get("ext_on") == 1
                http("input", cmd="event.send", name="massive_demo")
                wait_for(lambda: b"started 'massive_demo'" in log.read_bytes())
                pid = int(re.search(rb"started 'massive_demo' \(pid (\d+)\)", log.read_bytes())[1])
                if sys.platform.startswith("linux"):
                    guard = os.getpgid(pid)
                    assert guard != pid and guard != os.getpgid(proc.pid)
        except Exception:
            print(log.read_text(encoding="utf-8", errors="replace")[-2000:], file=sys.stderr)
            raise
        finally:
            # 正常終了の後始末が走らない場合も子が止まることを確かめる。
            proc.kill()
            proc.wait(timeout=5)
            if sys.platform.startswith("linux"):
                # SIGKILL では shm_unlink が走らない。試験専用に作った名前だけ消す。
                try:
                    (Path("/dev/shm") / name).unlink()
                except FileNotFoundError:
                    pass
    wait_for(lambda: stopped(pid))
    if sys.platform.startswith("linux"):
        wait_for(lambda: stopped(guard))
    print("OK: auto-start, XML, roll, duplicate, home, release, reset, editor, scene scope, shutdown")


if __name__ == "__main__":
    root = Path(__file__).resolve().parents[2]
    parser = argparse.ArgumentParser()
    parser.add_argument("build", nargs="?", type=Path, default=root / "build")
    parser.add_argument("--emu", action="store_true", help="also test EMU on UDP 33551 and 33552")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as folder:
        verify(args.build.resolve(), Path(folder), args.emu)
