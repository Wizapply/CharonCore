"""配布版の入口（PyInstaller で exe にする）。隣の simulator/ のエンジンを起動し、終わるまで待つ。

package_app.py の設定に launcher（操作の窓の Python）があれば、そちらが入口になり、この中の関数を使う
（例 samples/hexapod/csv_player.py）。設定は exe の中の app.json: title・name・scene・mode。
"""
import ctypes
import json
import os
import socket
import subprocess
import sys

HOME = os.path.dirname(os.path.abspath(sys.executable))
ENGINE = os.path.join(HOME, "simulator")
LOG = os.path.join(ENGINE, "log.txt")


class LaunchError(Exception):
    """起動できない理由（日本語。そのまま画面に出す）。"""


def resource(name):
    return os.path.join(sys._MEIPASS, name)


def settings():
    with open(resource("app.json"), encoding="utf-8") as f:
        return json.load(f)


def first_instance(app):
    """2 つ目の起動なら、知らせて False。"""
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel.CreateMutexW(None, False, "Charon." + app["name"])
    if ctypes.get_last_error() != 183:       # ERROR_ALREADY_EXISTS
        return True
    message(app, "すでに起動しています。")
    return False


def message(app, text, error=False):
    ctypes.windll.user32.MessageBoxW(None, text, app["title"], 0x10 if error else 0x40)


def free_port(first=8080):
    """この PC の中で空いているポート（first から順に）。"""
    for port in range(first, first + 100):
        with socket.socket() as s:
            s.setsockopt(socket.SOL_SOCKET, socket.SO_EXCLUSIVEADDRUSE, 1)
            try:
                s.bind(("127.0.0.1", port))
                return port
            except OSError:
                continue
    raise LaunchError("空いているポートがありません")


def start(app, port):
    """エンジンを起動する（コンソールは出さない。記録は simulator/log.txt）。"""
    gst = os.path.join(ENGINE, "gstreamer")
    env = dict(os.environ, PATH=os.path.join(gst, "bin") + os.pathsep + os.environ.get("PATH", ""),
               GST_PLUGIN_SYSTEM_PATH_1_0=os.path.join(gst, "lib", "gstreamer-1.0"),
               GST_REGISTRY_1_0=os.path.join(gst, "registry.bin"))
    for key in ("GST_PLUGIN_PATH_1_0", "GST_PLUGIN_PATH", "GST_PLUGIN_SYSTEM_PATH", "GST_REGISTRY", "WIZENGINE_LOG"):
        env.pop(key, None)                   # 客先の GStreamer の設定に引かれない
    ctypes.windll.kernel32.SetDllDirectoryW(None)     # PyInstaller が足した DLL の置き場を子に継がせない
    try:
        with open(LOG, "wb") as log:
            return subprocess.Popen([os.path.join(ENGINE, "CharonCore.exe"), app["mode"], app["scene"], "--port", str(port)],
                                    cwd=ENGINE, env=env, stdin=subprocess.DEVNULL, stdout=log, stderr=subprocess.STDOUT,
                                    creationflags=subprocess.CREATE_NO_WINDOW)
    except PermissionError:
        raise LaunchError("このフォルダに書き込めません。フォルダごと「ドキュメント」などへ移してください") from None
    except OSError as e:
        raise LaunchError(f"シミュレータを起動できません: {e}") from None


def failure(code):
    return f"シミュレータが終了しました（{code & 0xFFFFFFFF:#x}）。くわしくは simulator\\log.txt を見てください"


def main():
    app = settings()
    if not first_instance(app):
        return 0
    try:
        code = start(app, free_port()).wait()
    except LaunchError as e:
        message(app, str(e), error=True)
        return 1
    if code:
        message(app, failure(code), error=True)
    return code


if __name__ == "__main__":
    sys.exit(main())
