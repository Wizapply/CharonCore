"""実車の OBD の値を OBDLink MX+（ELM327 互換の Bluetooth アダプタ）から読んで CSV に残す。

  python obd_log.py --ports                    # つながる先の一覧だけ（車には何も送らない）
  python obd_log.py --probe                    # 車が対応する項目と、今の値を 1 回表示
  python obd_log.py --name idle_P --seconds 30 # 30 秒記録（省くと Ctrl+C まで）

車へ送るのは「現在の値の問い合わせ」（OBD のモード 01）だけ。故障コードの消去や設定の書き換え、
車台番号の読み出しはしない（request() がモード 01 以外を断る）。

CSV は制御器の表（<control><table>）でそのまま読める形: 1 列目が time（秒）、列の名前は英数字と _。
ゆっくり変わる項目（温度など）は数回に 1 回だけ読み、間の行には前の値を書く。
出力先の既定は build/obd/（リポジトリに入らない）。

必要なもの: pip install pyserial
"""
import argparse
import csv
import datetime
import os
import re
import sys
import time


def pair(b, scale):
    """左右 2 個のセンサを持つ項目の値（1 バイト目のビット 0 / 1 = 付いているセンサ、続く 2 バイトずつが値）。"""
    return [(b[1 + 2 * i] * 256 + b[2 + 2 * i]) * scale for i in range(2) if b[0] >> i & 1] or [0.0]


# PID: (列の名前, バイト数, 値への変換, 表示用の説明)。式は SAE J1979 のもの。
PIDS = {
    0x0C: ("rpm", 2, lambda b: (b[0] * 256 + b[1]) / 4, "エンジン回転数 rpm"),
    0x0D: ("speed_kmh", 1, lambda b: b[0], "車速 km/h"),
    0x11: ("throttle_abs_pct", 1, lambda b: b[0] * 100 / 255, "絶対スロットル位置 %"),
    0x0B: ("map_kpa", 1, lambda b: b[0], "吸気圧（絶対圧）kPa"),
    0x10: ("maf_gs", 2, lambda b: (b[0] * 256 + b[1]) / 100, "吸入空気量 g/s"),
    0x49: ("pedal_pct", 1, lambda b: b[0] * 100 / 255, "アクセルペダル位置 D %"),
    0x0E: ("timing_deg", 1, lambda b: b[0] / 2 - 64, "点火時期 度（上死点前）"),
    0x62: ("torque_pct", 1, lambda b: b[0] - 125, "実トルク %（基準トルクに対して）"),
    0x44: ("lambda_cmd", 2, lambda b: (b[0] * 256 + b[1]) / 32768, "目標の空気過剰率"),
    0x04: ("load_pct", 1, lambda b: b[0] * 100 / 255, "計算負荷 %"),
    0x0F: ("intake_c", 1, lambda b: b[0] - 40, "吸気温度 ℃"),
    0x05: ("coolant_c", 1, lambda b: b[0] - 40, "冷却水温 ℃"),
    0x5C: ("oil_c", 1, lambda b: b[0] - 40, "油温 ℃"),
    0x33: ("baro_kpa", 1, lambda b: b[0], "大気圧 kPa"),
    0x46: ("ambient_c", 1, lambda b: b[0] - 40, "外気温 ℃"),
    0x63: ("torque_ref_nm", 2, lambda b: b[0] * 256 + b[1], "基準トルク N·m"),
    # RZ34 はこちらの番号で答える（10・0F・62・63 には答えない）。
    0x66: ("maf_gs", 5, lambda b: sum(pair(b, 1 / 32)), "吸入空気量 g/s（左右の合計）"),
    0x68: ("intake_c", 7, lambda b: b[1] - 40, "吸気温度 ℃（センサ 1）"),
    0x74: ("turbo_rpm", 5, lambda b: sum(pair(b, 10)) / len(pair(b, 10)), "ターボ回転数 rpm（左右の平均）"),
    0x9D: ("fuel_gs", 4, lambda b: (b[0] * 256 + b[1]) / 50, "燃料流量 g/s"),
}
SAME = {0x66: 0x10, 0x68: 0x0F}                     # 同じ量の別の番号。右に答える車では左を読まない
FAST = [0x0C, 0x0D, 0x11, 0x0B, 0x10, 0x66, 0x49]   # 毎回読む
MID = [0x0E, 0x74, 0x9D, 0x62, 0x44, 0x04]          # 2 回に 1 回
SLOW = [0x0F, 0x68, 0x05, 0x5C, 0x33, 0x46, 0x63]         # 20 回に 1 回


class ObdError(RuntimeError):
    pass


def bluetooth_name(address):
    """Bluetooth のアドレス（12 桁の 16 進）から Windows が覚えている名前を引く。"""
    try:
        import winreg
        path = r"SYSTEM\CurrentControlSet\Services\BTHPORT\Parameters\Devices" + "\\" + address.lower()
        with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, path) as key:
            return bytes(winreg.QueryValueEx(key, "Name")[0]).split(b"\0")[0].decode("utf-8", "replace")
    except (ImportError, OSError):
        return ""


def list_ports():
    """[(ポート, 名前)]。Bluetooth は相手の機器の名前、それ以外はドライバの説明。"""
    from serial.tools import list_ports as lp
    out = []
    for p in lp.comports():
        m = re.search(r"&([0-9A-F]{12})_", p.hwid or "", re.I)
        if m and m.group(1).strip("0"):
            name = bluetooth_name(m.group(1)) or p.description
        elif m:
            name = "（Bluetooth の着信用ポート）"
        else:
            name = p.description
        out.append((p.device, name))
    return out


class Adapter:
    """ELM327 互換アダプタ。port は read(n) / write(bytes) / reset_input_buffer() を持つ物。"""

    def __init__(self, port):
        self.port = port
        self.multi = False      # 1 回の問い合わせで複数の PID を読めるか

    def command(self, text, timeout=5.0):
        """1 行送り、プロンプト '>' までの応答を行のリストで返す。"""
        self.port.reset_input_buffer()
        self.port.write(text.encode("ascii") + b"\r")
        buf, end = b"", time.monotonic() + timeout
        while b">" not in buf:
            got = self.port.read(max(1, getattr(self.port, "in_waiting", 0) or 1))
            buf += got
            if not got and time.monotonic() > end:
                raise ObdError(f"アダプタの応答がありません（送った文字: {text}）")
        body = buf.split(b">")[0].decode("ascii", "replace").replace("\0", "")
        return [s.strip() for s in body.splitlines() if s.strip()]

    def start(self):
        """初期化して、(アダプタの名前, 通信方式) を返す。"""
        self.command("ATZ")
        for c in ("ATE0", "ATL0", "ATS0", "ATH0", "ATCAF1", "ATSP0"):
            self.command(c)
        name = " ".join(self.command("ATI"))
        # 最初の問い合わせで通信方式を探すので待ち時間を長くとる。
        if self.request([0x00], timeout=20.0) is None:
            raise ObdError("車が応答しません。車の電源が ON（エンジン始動か、IG-ON）か確かめてください。")
        proto = "".join(self.command("ATDPN"))
        if proto.lstrip("A") in ("6", "8"):     # 11 bit の CAN: エンジンの ECU だけに聞く
            self.command("ATSH7E0")
            if self.request([0x00]) is None:    # 個別の問い合わせに答えない車は全体への問い合わせへ戻す
                self.command("ATSH7DF")
        self.command("ATAT2")
        return name, " ".join(self.command("ATDP"))

    def request(self, pids, timeout=5.0):
        """モード 01 の問い合わせ。{pid: bytes}、応答が無ければ None。"""
        if not pids or len(pids) > 6 or any(not 0 <= p <= 0xFF for p in pids):
            raise ValueError("PID は 1〜6 個")
        lines = self.command("01" + "".join(f"{p:02X}" for p in pids), timeout)
        return parse_reply(lines, pids)

    def supported(self):
        """車が対応している PID の集合。"""
        found, base = set(), 0x00
        while base <= 0xE0:
            r = None
            for _ in range(3):                  # 読み落としで以降の項目を失わないように聞き直す
                r = r or self.request([base])
            if not r:
                raise ObdError(f"対応している項目の一覧を読めません（PID {base:02X}）。もう一度試してください。")
            bits = int.from_bytes(r[base], "big")
            found |= {base + 1 + i for i in range(32) if bits >> (31 - i) & 1}
            if base + 32 not in found:
                break
            base += 32
        return found

    def read(self, pids):
        """値を読む。まとめて読めない車では 1 個ずつ。{pid: 値}"""
        out = {}
        groups = [pids[i:i + 6] for i in range(0, len(pids), 6)] if self.multi else [[p] for p in pids]
        for g in groups:
            got = self.request(g) or {}
            for pid in g:                       # まとめ読みで抜けた項目は 1 個ずつ聞き直す
                if pid not in got and len(g) > 1:
                    got.update(self.request([pid]) or {})
            for pid, raw in got.items():
                out[pid] = PIDS[pid][2](raw)
        return out


def parse_reply(lines, pids):
    """応答の行 → {pid: bytes}。長い応答（"00F" と "0:…" "1:…"）はつなぎ直す。"""
    size, parts, singles = None, [], []
    for s in lines:
        s = s.replace(" ", "").upper()
        if re.fullmatch(r"[0-9A-F]:[0-9A-F]*", s):
            parts.append(s[2:])
        elif re.fullmatch(r"[0-9A-F]{3}", s):
            size = int(s, 16)
        elif re.fullmatch(r"(?:[0-9A-F]{2})+", s):
            singles.append(bytes.fromhex(s))
        # SEARCHING... / NO DATA / CAN ERROR などは値ではない
    messages = list(singles)
    if parts:
        joined = "".join(parts)
        if size is None or len(joined) % 2 or len(joined) // 2 < size:
            return None                         # 途中が抜けた応答は使わない
        messages.append(bytes.fromhex(joined)[:size])
    for m in messages:
        if m[:1] != b"\x41":
            continue
        out, i = {}, 1
        while i < len(m):
            pid = m[i]
            n = 4 if pid % 32 == 0 else PIDS[pid][1] if pid in PIDS else 0
            if pid not in pids or not n or i + 1 + n > len(m):
                break
            out[pid] = m[i + 1:i + 1 + n]
            i += 1 + n
        if out:
            return out
    return None


def choose_port(wanted):
    if wanted:
        return wanted
    ports = list_ports()
    hits = [p for p, name in ports if re.search("obd|elm327", name, re.I)]
    if len(hits) == 1:
        return hits[0]
    listing = "\n".join(f"  {p}  {name}" for p, name in ports) or "  （なし）"
    why = "OBDLink のポートが見つかりません" if not hits else "候補が 2 つ以上あります"
    raise ObdError(f"{why}。--port COMx で指定してください。\n今あるポート:\n{listing}")


def connect(wanted):
    import serial
    name = choose_port(wanted)
    try:
        port = serial.Serial(name, 115200, timeout=0.2, write_timeout=5)
    except serial.SerialException as e:
        raise ObdError(f"{name} を開けません: {e}\nMX+ の電源と、スマホ側の接続が切れているかを確かめてください。")
    return name, port


def record(adapter, pids, path, seconds, label):
    """CSV へ書く。書いた行数と経過の秒を返す。"""
    fast, mid, slow = ([p for p in g if p in pids] for g in (FAST, MID, SLOW))
    order = fast + mid + slow
    now = {}                                    # 全部の列に最初の値を入れてから始める
    for _ in range(5):                          # たまたま読み落とした項目は聞き直す
        rest = [p for p in order if p not in now]
        if rest:
            now.update(adapter.read(rest))
    order = [p for p in order if p in now]
    fast, mid, slow = ([p for p in g if p in now] for g in (fast, mid, slow))
    if not order:
        raise ObdError("読める項目がありません")
    rows, missed, count, shown = 0, 0, 0, 0.0
    os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)
    with open(path, "w", newline="", encoding="utf-8") as f:
        f.write(f"# {label} {datetime.datetime.now():%Y-%m-%d %H:%M:%S}\n")
        w = csv.writer(f)
        w.writerow(["time"] + [PIDS[p][0] for p in order])
        t0 = time.monotonic()
        try:
            while not seconds or time.monotonic() - t0 < seconds:
                want = fast + (mid if count % 2 == 0 else []) + (slow if count % 20 == 0 else [])
                count += 1
                if not want:
                    continue
                before = time.monotonic()
                got = adapter.read(want)
                t = (before + time.monotonic()) / 2 - t0    # 問い合わせの真ん中の時刻
                if any(p not in got for p in want):
                    missed += 1                 # 欠けた回は書かない（古い値を新しい時刻で残さない）
                    if missed > 20 and not rows:
                        raise ObdError("値が続けて読めません")
                    continue
                now.update(got)
                w.writerow([f"{t:.3f}"] + [f"{now[p]:.3f}".rstrip("0").rstrip(".") for p in order])
                f.flush()
                rows += 1
                if t - shown > 0.5:
                    shown = t
                    head = "  ".join(f"{PIDS[p][0]}={now[p]:.1f}" for p in order[:6])
                    print(f"\r{t:6.1f} s  {head}   ", end="", flush=True)
        except KeyboardInterrupt:
            pass
        spent = time.monotonic() - t0
    print()
    return rows, spent, missed


def main():
    for s in (sys.stdout, sys.stderr):
        s.reconfigure(encoding="utf-8", errors="replace")
    here = os.path.dirname(os.path.abspath(__file__))
    ap = argparse.ArgumentParser(description="OBDLink MX+ から実車の値を読んで CSV に残す（読むだけ）")
    ap.add_argument("--ports", action="store_true", help="シリアルポートの一覧だけ出す")
    ap.add_argument("--probe", action="store_true", help="対応する項目と今の値を 1 回表示する")
    ap.add_argument("--port", help="COM7 など（省くと名前に OBD が入る Bluetooth の機器）")
    ap.add_argument("--name", default="log", help="ファイル名の頭（idle_P など）")
    ap.add_argument("--seconds", type=float, default=0, help="記録する秒数（0 = Ctrl+C まで）")
    ap.add_argument("--out", default=os.path.join(here, "..", "..", "build", "obd"), help="出力フォルダ")
    a = ap.parse_args()
    if a.ports:
        for p, name in list_ports():
            print(f"{p}  {name}")
        return 0
    if not re.fullmatch(r"[A-Za-z0-9_-]+", a.name):
        raise ObdError("--name は英数字と _ - だけです")

    port_name, port = connect(a.port)
    try:
        adapter = Adapter(port)
        name, proto = adapter.start()
        print(f"{port_name}: {name} / {proto}")
        have = adapter.supported()
        pids = [p for p in FAST + MID + SLOW if p in have and SAME.get(p) not in have]
        # まとめて読めるかを、対応している項目で 1 回試す。
        test = pids[:6]
        adapter.multi = len(test) > 1 and set(adapter.request(test) or {}) == set(test)
        print(f"対応している項目 {len(pids)}、まとめ読み: {'できる' if adapter.multi else 'できない'}")
        names = {PIDS[p][0] for p in pids}
        lacking = [PIDS[p][3] for p in PIDS if PIDS[p][0] not in names and p not in SAME]
        if lacking:
            print("この車に無い項目: " + "、".join(lacking))
        if a.probe:
            values = adapter.read(pids)
            for p in pids:
                print(f"  {p:02X}  {PIDS[p][3]}: " + (f"{values[p]:.2f}" if p in values else "読めない"))
            return 0
        stamp = datetime.datetime.now().strftime("%Y%m%d_%H%M%S")
        path = os.path.normpath(os.path.join(a.out, f"{a.name}_{stamp}.csv"))
        print("記録中（Ctrl+C で終わる）")
        rows, spent, missed = record(adapter, pids, path, a.seconds, a.name)
        print(f"{path}\n{rows} 行 / {spent:.1f} 秒（{rows / max(spent, 1e-6):.1f} 回/秒、読めなかった回 {missed}）")
        return 0
    finally:
        port.close()


if __name__ == "__main__":
    try:
        sys.exit(main())
    except KeyboardInterrupt:
        sys.exit(1)
    except Exception as e:
        if isinstance(e, (ObdError, ImportError)) or type(e).__name__.startswith("Serial"):
            print(f"エラー: {e}", file=sys.stderr)
            sys.exit(1)
        raise
