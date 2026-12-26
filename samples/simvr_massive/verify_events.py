#!/usr/bin/env python3
"""Windows の Release 版で開始イベント・メッセージ・停止を確認する（Python 標準ライブラリ）。"""
import json
import os
from pathlib import Path
import re
import socket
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


def verify(build, tmp):
    # 既存の設定・共有メモリ・HTTP ポートには触れない。
    cfg = event_config()
    name = cfg["sharedMemory"]["name"] = f"MassiveTest_{os.getpid()}"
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
        proc = subprocess.Popen([build / "Release/CharonCore.exe", "--config", config],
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
        except Exception:
            print(log.read_text(encoding="utf-8", errors="replace")[-2000:], file=sys.stderr)
            raise
        finally:
            proc.terminate()
            proc.wait(timeout=5)
    pid = int(re.search(rb"started 'massive_demo' \(pid (\d+)\)", log.read_bytes())[1])
    wait_for(lambda: not _pid_alive(pid))
    print("OK: auto-start, XML, roll, duplicate, home, release, reset, editor, scene scope, shutdown")


if __name__ == "__main__":
    root = Path(__file__).resolve().parents[2]
    with tempfile.TemporaryDirectory() as folder:
        verify(Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else root / "build", Path(folder))
