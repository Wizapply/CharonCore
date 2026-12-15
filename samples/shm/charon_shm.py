#!/usr/bin/env python3
"""Charon の共有メモリ（Windows / Linux）を Python から読み書きする見本（標準ライブラリだけ）。

並びの唯一の定義は src/shm/ShmLayout.h で、ここはそのオフセットを写してある（ずれたら
LAYOUT_VERSION の照合で断る）。エンジン側は config.json の sharedMemory.enabled = true。

    from charon_shm import CharonShm
    with CharonShm("CharonCore") as s:
        s.set("arm_target", 0.8)            # チャンネルに書く（無ければ作る）
        print(s.get("arm_angle"))           # 制御器が shm:arm_angle に書いた値
        g = s.group(["quake.time", "quake.NS"])  # 同じステップの組（時刻と値がずれない）
        print(g["simTime"], g["values"])
        f = s.frame()                       # シーンの物の状態（名前・位置・姿勢・速度）
        print(f["scene"], f["simTime"], [b["name"] for b in f["bodies"]])

コマンドとしても使える:
    python charon_shm.py [--name N] list | get CH | set CH VALUE | snapshot [CH...] | bodies | watch [SEC]

注意:
  * 値の読み書きは 8 バイトをそのまま読む / 書く（x86-64 / ARM64 の整列した 8 バイトの
    読み書きは途中で切れない）。書いた回数（writes）は atomic な加算ではないので、
    同じチャンネルを他と同時に書くと数え落とすことがある = 1 つのチャンネルの書き手は
    1 か所に。
  * チャンネルを作るときのロックは「印を書いて 2 ms 後に確かめる」近似（Python には
    atomic な比較交換が無い）。エンジンが持つ時間は数 µs なので実用上は重ならない。
  * いくつかのチャンネルを同じステップの組として読むなら get を並べず snapshot() / group()
    （get はそのときの値なので、2 つの get の間にエンジンが 1 ステップ進むことがある）。
  * エンジンが閉じた・作り直した（ownerAlive = 0 / epoch が変わった）ら、次の操作で
    自動で開き直して名前を引き直す。
"""
import ctypes
import mmap
import os
import struct
import sys
import time

MAGIC = b"CHARSHM1"
LAYOUT_VERSION = 2
NAME_BYTES = 64
SCENE_BYTES = 128
CHANNEL_SIZE = 128
FRAME_SIZE = 256
SNAPSHOT_SIZE = 64
BODY_SIZE = 176
READY = 2
MODE_SIMULATE = 1
BODY_FIXED = 1
BODY_KINEMATIC = 2

# ShmHeader のオフセット
H_LAYOUT, H_HEADER_SIZE, H_TOTAL = 8, 12, 16
H_CH_OFFSET, H_CH_CAP, H_CH_SIZE = 24, 32, 36
H_FRAME_OFFSET, H_BODY_CAP, H_BODY_SIZE = 40, 48, 52
H_OWNER_PID, H_ALIVE, H_EPOCH, H_CH_COUNT, H_LOCK, H_HEARTBEAT, H_PRODUCER = 56, 64, 68, 72, 76, 80, 88
H_SNAP_OFFSET = 120
# ShmChannel のオフセット
C_STATE, C_BITS, C_WRITES, C_NAME = 0, 8, 16, 32
# ShmSnapshot のオフセット（この後に double × channelCapacity）
S_SEQ, S_STEP, S_TIME, S_GEN, S_COUNT, S_MODE = 0, 8, 16, 24, 32, 36
# ShmFrame のオフセット
F_SEQ, F_FRAME, F_TIME, F_GEN, F_MODE, F_COUNT, F_SCENE = 0, 8, 16, 24, 32, 36, 40


class ShmError(RuntimeError):
    pass


def _pid_alive(pid):
    """プロセスが生きているか（強制終了したエンジンは ownerAlive を下ろせないため）。"""
    if pid == 0:
        return False
    if os.name == "nt":
        k32 = ctypes.WinDLL("kernel32", use_last_error=True)
        k32.OpenProcess.restype = ctypes.c_void_p
        k32.OpenProcess.argtypes = [ctypes.c_uint32, ctypes.c_int, ctypes.c_uint32]
        k32.GetExitCodeProcess.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_uint32)]
        k32.CloseHandle.argtypes = [ctypes.c_void_p]
        h = k32.OpenProcess(0x1000, 0, pid)  # PROCESS_QUERY_LIMITED_INFORMATION
        if not h:
            return ctypes.get_last_error() == 5  # ERROR_ACCESS_DENIED = 見えないが居る
        code = ctypes.c_uint32()
        ok = k32.GetExitCodeProcess(h, ctypes.byref(code))
        k32.CloseHandle(h)
        return bool(ok) and code.value == 259  # STILL_ACTIVE
    try:
        os.kill(pid, 0)
        return True
    except PermissionError:
        return True
    except OSError:
        return False


def _cstr(raw):
    return raw.split(b"\0", 1)[0].decode("utf-8", "replace")


class _Mapping:
    """名前付きの領域を写す（Windows: OpenFileMappingW / Linux: /dev/shm/<名前>）。"""

    def __init__(self, name):
        self.name = name
        if os.name == "nt":
            k32 = ctypes.WinDLL("kernel32", use_last_error=True)
            k32.OpenFileMappingW.restype = ctypes.c_void_p
            k32.OpenFileMappingW.argtypes = [ctypes.c_uint32, ctypes.c_int, ctypes.c_wchar_p]
            k32.MapViewOfFile.restype = ctypes.c_void_p
            k32.MapViewOfFile.argtypes = [ctypes.c_void_p, ctypes.c_uint32, ctypes.c_uint32,
                                          ctypes.c_uint32, ctypes.c_size_t]
            k32.UnmapViewOfFile.argtypes = [ctypes.c_void_p]
            k32.CloseHandle.argtypes = [ctypes.c_void_p]

            class MBI(ctypes.Structure):
                _fields_ = [("BaseAddress", ctypes.c_void_p), ("AllocationBase", ctypes.c_void_p),
                            ("AllocationProtect", ctypes.c_uint32), ("PartitionId", ctypes.c_uint16),
                            ("RegionSize", ctypes.c_size_t), ("State", ctypes.c_uint32),
                            ("Protect", ctypes.c_uint32), ("Type", ctypes.c_uint32)]

            k32.VirtualQuery.restype = ctypes.c_size_t
            k32.VirtualQuery.argtypes = [ctypes.c_void_p, ctypes.POINTER(MBI), ctypes.c_size_t]
            FILE_MAP_ALL_ACCESS = 0xF001F
            h = k32.OpenFileMappingW(FILE_MAP_ALL_ACCESS, 0, name)
            if not h:
                raise ShmError('shared memory "%s" does not exist (is the engine running?)' % name)
            base = k32.MapViewOfFile(h, FILE_MAP_ALL_ACCESS, 0, 0, 0)
            if not base:
                k32.CloseHandle(h)
                raise ShmError("MapViewOfFile failed (error %d)" % ctypes.get_last_error())
            info = MBI()
            k32.VirtualQuery(base, ctypes.byref(info), ctypes.sizeof(info))
            self._k32, self._handle = k32, h
            self.base, self.size = base, info.RegionSize
        else:
            path = "/dev/shm/" + name
            try:
                fd = os.open(path, os.O_RDWR)
            except FileNotFoundError:
                raise ShmError('shared memory "%s" does not exist (is the engine running?)' % name)
            try:
                self.size = os.fstat(fd).st_size
                self._mm = mmap.mmap(fd, self.size)
            finally:
                os.close(fd)
            self._anchor = ctypes.c_char.from_buffer(self._mm)
            self.base = ctypes.addressof(self._anchor)

    def close(self):
        if os.name == "nt":
            if self.base:
                self._k32.UnmapViewOfFile(self.base)
                self._k32.CloseHandle(self._handle)
        else:
            del self._anchor
            self._mm.close()
        self.base = 0


class CharonShm:
    def __init__(self, name="CharonCore"):
        self.name = name
        self._m = None
        self._cache = {}
        self._open()

    # ---- 開く / 閉じる ---------------------------------------------------------------
    def _open(self):
        m = _Mapping(self.name)
        try:
            raw = ctypes.string_at(m.base, 256)
            if raw[:8] != MAGIC:
                raise ShmError('shared memory "%s" is not a Charon table' % self.name)
            layout, hsize, total = struct.unpack_from("<IIQ", raw, H_LAYOUT)
            (csize,) = struct.unpack_from("<I", raw, H_CH_SIZE)
            (bsize,) = struct.unpack_from("<I", raw, H_BODY_SIZE)
            if (layout, hsize, csize, bsize) != (LAYOUT_VERSION, 256, CHANNEL_SIZE, BODY_SIZE):
                raise ShmError("layout version %d is not supported (this script: %d)"
                               % (layout, LAYOUT_VERSION))
            if total > m.size:
                raise ShmError("inconsistent header")
            self._ch_off, self._ch_cap = struct.unpack_from("<QI", raw, H_CH_OFFSET)
            self._fr_off, self._body_cap = struct.unpack_from("<QI", raw, H_FRAME_OFFSET)
            (self._sn_off,) = struct.unpack_from("<Q", raw, H_SNAP_OFFSET)
            self._epoch = self._u32(H_EPOCH, m.base)
        except Exception:
            m.close()
            raise
        self._m = m
        self._cache = {}

    def close(self):
        if self._m:
            self._m.close()
            self._m = None

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()

    # ---- 低い層 -----------------------------------------------------------------------
    def _u32(self, off, base=None):
        return ctypes.c_uint32.from_address((base or self._m.base) + off).value

    def _u64(self, off):
        return ctypes.c_uint64.from_address(self._m.base + off).value

    def _set_u32(self, off, v):
        ctypes.c_uint32.from_address(self._m.base + off).value = v

    def _set_u64(self, off, v):
        ctypes.c_uint64.from_address(self._m.base + off).value = v

    def _slot(self, i):
        return self._ch_off + i * CHANNEL_SIZE

    @property
    def owner_alive(self):
        """エンジンが開いている（印が立っていて、そのプロセスが生きている）。"""
        return self._u32(H_ALIVE) != 0 and _pid_alive(self._u64(H_OWNER_PID))

    @property
    def heartbeat(self):
        return self._u64(H_HEARTBEAT)

    def stale(self):
        return not self.owner_alive or self._u32(H_EPOCH) != self._epoch

    def _ensure(self):
        """エンジンが閉じた・作り直したら開き直す（無ければ ShmError）。"""
        if self._m is None or self.stale():
            self.close()
            self._open()

    # ---- チャンネル -------------------------------------------------------------------
    def _find(self, name):
        key = name.encode("ascii")
        count = min(self._u32(H_CH_COUNT), self._ch_cap)
        for i in range(count):
            off = self._slot(i)
            if self._u32(off + C_STATE) != READY:
                continue
            if _cstr(ctypes.string_at(self._m.base + off + C_NAME, NAME_BYTES)).encode() == key:
                return i
        return -1

    def _lock(self):
        token = 0x80000000 | (os.getpid() & 0x7FFFFFFF)
        deadline = time.monotonic() + 0.2
        while True:
            if self._u32(H_LOCK) == 0 or time.monotonic() > deadline:
                self._set_u32(H_LOCK, token)
                time.sleep(0.002)  # 同時に取りに来た相手が書き終えるのを待ってから確かめる
                if self._u32(H_LOCK) == token:
                    return token
            time.sleep(0.0005)

    def _unlock(self, token):
        if self._u32(H_LOCK) == token:
            self._set_u32(H_LOCK, 0)

    def channel(self, name, create=True):
        """チャンネルの番号（無ければ create なら作る、作らないなら -1）。"""
        self._ensure()
        if name in self._cache:
            return self._cache[name]
        raw = name.encode("ascii")
        if not raw or len(raw) >= NAME_BYTES:
            raise ShmError("channel name must be 1-%d bytes" % (NAME_BYTES - 1))
        i = self._find(name)
        if i < 0 and create:
            token = self._lock()
            try:
                i = self._find(name)
                count = min(self._u32(H_CH_COUNT), self._ch_cap)
                if i < 0:
                    if count >= self._ch_cap:
                        raise ShmError("shared memory channels are full (%d)" % self._ch_cap)
                    off = self._slot(count)
                    ctypes.memmove(self._m.base + off + C_NAME, raw + b"\0" * (NAME_BYTES - len(raw)),
                                   NAME_BYTES)
                    self._set_u64(off + C_BITS, 0)
                    self._set_u64(off + C_WRITES, 0)
                    self._set_u32(off + C_STATE, READY)
                    self._set_u32(H_CH_COUNT, count + 1)
                    i = count
            finally:
                self._unlock(token)
        if i >= 0:
            self._cache[name] = i
        return i

    def get(self, name, default=0.0):
        i = self.channel(name, create=False)
        if i < 0:
            return default
        bits = self._u64(self._slot(i) + C_BITS)
        return struct.unpack("<d", struct.pack("<Q", bits))[0]

    def set(self, name, value):
        i = self.channel(name, create=True)
        off = self._slot(i)
        self._set_u64(off + C_BITS, struct.unpack("<Q", struct.pack("<d", float(value)))[0])
        self._set_u64(off + C_WRITES, self._u64(off + C_WRITES) + 1)

    def channels(self):
        """{名前: (値, 書いた回数)}"""
        self._ensure()
        out = {}
        for i in range(min(self._u32(H_CH_COUNT), self._ch_cap)):
            off = self._slot(i)
            if self._u32(off + C_STATE) != READY:
                continue
            name = _cstr(ctypes.string_at(self._m.base + off + C_NAME, NAME_BYTES))
            value = struct.unpack("<d", struct.pack("<Q", self._u64(off + C_BITS)))[0]
            out[name] = (value, self._u64(off + C_WRITES))
        return out

    # ---- スナップショット（同じステップの組）--------------------------------------------
    def snapshot(self, retries=1000):
        """エンジンが最後のステップで写した全チャンネルの値の組。
        {"step", "simTime", "generation", "mode", "values": {名前: 値}}"""
        self._ensure()
        sn = self._sn_off
        for _ in range(retries):
            s1 = self._u64(sn + S_SEQ)
            if s1 & 1:
                time.sleep(0)
                continue
            head = ctypes.string_at(self._m.base + sn, SNAPSHOT_SIZE)
            step, sim_time, gen, count, mode = struct.unpack_from("<QdQII", head, S_STEP)
            count = min(count, self._ch_cap)
            raw = ctypes.string_at(self._m.base + sn + SNAPSHOT_SIZE, count * 8)
            if self._u64(sn + S_SEQ) != s1:
                continue
            vals = struct.unpack("<%dd" % count, raw)
            values = {}
            for i in range(count):  # 席の名前は作られたら変わらないので、組の外で引いてよい
                off = self._slot(i)
                if self._u32(off + C_STATE) == READY:
                    values[_cstr(ctypes.string_at(self._m.base + off + C_NAME, NAME_BYTES))] = vals[i]
            return {"step": step, "simTime": sim_time, "generation": gen,
                    "mode": "simulate" if mode == MODE_SIMULATE else "editor", "values": values}
        raise ShmError("could not get a consistent snapshot")

    def group(self, names, retries=1000):
        """names のチャンネルを同じステップの組で。無い名前は None。
        {"step", "simTime", ..., "values": [値...]}"""
        snap = self.snapshot(retries)
        snap["values"] = [snap["values"].get(n) for n in names]
        return snap

    # ---- フレーム -----------------------------------------------------------------------
    def frame(self, retries=1000):
        """エンジンが最後に書いたフレーム（一貫した写し）。書いている途中なら読み直す。"""
        self._ensure()
        fr = self._fr_off
        for _ in range(retries):
            s1 = self._u64(fr + F_SEQ)
            if s1 & 1:
                time.sleep(0)
                continue
            head = ctypes.string_at(self._m.base + fr, FRAME_SIZE)
            (count,) = struct.unpack_from("<I", head, F_COUNT)
            count = min(count, self._body_cap)
            raw = ctypes.string_at(self._m.base + fr + FRAME_SIZE, count * BODY_SIZE)
            if self._u64(fr + F_SEQ) != s1:
                continue
            frame, sim_time, gen, mode = struct.unpack_from("<QdQI", head, F_FRAME)
            bodies = []
            for k in range(count):
                b = raw[k * BODY_SIZE:(k + 1) * BODY_SIZE]
                index, flags = struct.unpack_from("<iI", b, 64)
                vals = struct.unpack_from("<13d", b, 72)
                bodies.append({"name": _cstr(b[:NAME_BYTES]), "index": index,
                               "fixed": bool(flags & BODY_FIXED),
                               "kinematic": bool(flags & BODY_KINEMATIC),
                               "p": vals[0:3], "q": vals[3:7], "v": vals[7:10], "w": vals[10:13]})
            return {"frame": frame, "simTime": sim_time, "generation": gen,
                    "mode": "simulate" if mode == MODE_SIMULATE else "editor",
                    "scene": _cstr(head[F_SCENE:F_SCENE + SCENE_BYTES]), "bodies": bodies}
        raise ShmError("could not get a consistent frame")


def _print_state(s):
    for name, (value, writes) in s.channels().items():
        print("  %-32s % .6g  (writes %d)" % (name, value, writes))
    f = s.frame()
    print("frame %d  scene \"%s\"  %s  t = %.3f s  heartbeat %d"
          % (f["frame"], f["scene"], f["mode"], f["simTime"], s.heartbeat))
    for b in f["bodies"]:
        print("  #%-3d %-20s p (% .3f % .3f % .3f)" % ((b["index"], b["name"] or "-") + tuple(b["p"])))


def main(argv):
    name = "CharonCore"
    if len(argv) >= 2 and argv[0] == "--name":
        name, argv = argv[1], argv[2:]
    if not argv:
        print(__doc__)
        return 2
    cmd = argv[0]
    try:
        with CharonShm(name) as s:
            if cmd == "list":
                for n, (v, w) in s.channels().items():
                    print("%-32s % .6g  (writes %d)" % (n, v, w))
            elif cmd == "get" and len(argv) == 2:
                if s.channel(argv[1], create=False) < 0:
                    print('no channel "%s"' % argv[1], file=sys.stderr)
                    return 1
                print(repr(s.get(argv[1])))
            elif cmd == "set" and len(argv) == 3:
                s.set(argv[1], float(argv[2]))
            elif cmd == "snapshot":
                g = s.snapshot()
                print("step %d  t = %.4f s  %s" % (g["step"], g["simTime"], g["mode"]))
                names = argv[1:] or list(g["values"])
                for n in names:
                    print("  %-32s %s" % (n, g["values"].get(n)))
            elif cmd == "bodies":
                _print_state(s)
            elif cmd == "watch":
                end = time.monotonic() + (float(argv[1]) if len(argv) > 1 else 10.0)
                while time.monotonic() < end:
                    _print_state(s)
                    print()
                    time.sleep(0.5)
            else:
                print(__doc__)
                return 2
    except ShmError as e:
        print("error: %s" % e, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
