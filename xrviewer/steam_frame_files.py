"""build-steam-frame.ps1 が使うファイルの準備（標準ライブラリだけ）。

  python steam_frame_files.py sysroot <.deb の置き場> <sysroot>
      Linux ARM64 のヘッダーとライブラリ（Debian 11 と LLVM 19 の libc++）を取ってきて組む。
      Windows ではシンボリックリンクを作れないことがあるので、リンク先の中身を写す。
  python steam_frame_files.py archive <転送フォルダ> <出力.tar.gz>
      実行権限を付けた tar.gz を作る（Windows のファイルは実行権限を持てない）。
"""
import hashlib
import io
import os
import posixpath
import shutil
import sys
import tarfile
import urllib.parse
import urllib.request

DEBIAN = "https://deb.debian.org/debian/pool/main/"
SNAPSHOT = "https://snapshot.debian.org/file/"  # SHA-1 で引く恒久の保管庫（上から消えたとき用）
LLVM = "https://apt.llvm.org/bullseye/pool/main/l/llvm-toolchain-19/"
LLVM_VERSION = "_19.1.7~++20250114103043+cd708029e0b2-1~exp1~20250114103143.80_arm64.deb"

# (URL, SHA-256, snapshot.debian.org の SHA-1)。版を変えるときはハッシュも変える。
PACKAGES = [
    (DEBIAN + "g/glibc/libc6_2.31-13+deb11u11_arm64.deb",
     "baaa9aa184e2f21738c5819055e6740cc5b22f198e3f416e33f82b40ff6933d8",
     "6c1252c2a72ea873bcd2835dd51ec2db6c5104de"),
    (DEBIAN + "g/glibc/libc6-dev_2.31-13+deb11u11_arm64.deb",
     "28d478134722dcd4b0bd2045a199301d18713bf95947b9fce66634e7aeacab2e",
     "28cff7ec49eef2b662d4900a78e73d4bae9cb224"),
    (DEBIAN + "l/linux/linux-libc-dev_5.10.223-1_arm64.deb",
     "8b6374a64412d33eac61d74f77b8f932da4b8a707ea8a614791e2a35b8917618",
     "0310350fc4ef4c64af8fae8b1600cf423d0c92ac"),
    (DEBIAN + "g/gcc-10/libgcc-s1_10.2.1-6_arm64.deb",
     "e2fcdb378d3c1ad1bcb64d4fb6b37aab44011152beca12a4944f435a2582df1f",
     "33ff25e141d9f0679355f340ca88ff6ea0c7b0ae"),
    (DEBIAN + "g/gcc-10/libgcc-10-dev_10.2.1-6_arm64.deb",
     "80fc73d339ada2e194175afe83cd89014565242153b6e3c2128849d8817da367",
     "a5934f8d021099350fedccfe0705b1f4af13acfc"),
    (DEBIAN + "libx/libx11/libx11-6_1.7.2-1+deb11u2_arm64.deb",
     "1ddb1a4d3dbdaeac8fd8d0009a27e6453b15d97362fdd1d3efb1d5f577364f30",
     "587ef0d322874c2e071543b6bc37fae03327503d"),
    (DEBIAN + "libx/libx11/libx11-dev_1.7.2-1+deb11u2_arm64.deb",
     "daab6b6a6de5aa8aea8ec61ac89a25b86812e20292aa891bb0d9481c5d3ae310",
     "29d0a166c963792e544fac2a0a98a65890cd1b81"),
    (DEBIAN + "libx/libxcb/libxcb1_1.14-3_arm64.deb",
     "48f82b65c93adb7af7757961fdd2730928316459f008d767b7104a56bc20a8f1",
     "9dae0d6eb2322029faf38398a9e06eaed6c2b135"),
    (DEBIAN + "libx/libxcb/libxcb1-dev_1.14-3_arm64.deb",
     "43ebe78dd7f66933286fe68fd7ccc650ef14464d479fff13e635e95d1f742efa",
     "9bf23f20e2867fd3318211f432800e8be1ed483b"),
    (DEBIAN + "libx/libxau/libxau-dev_1.0.9-1_arm64.deb",
     "21db3761a8f388fc83707c00fac645d4332737a859dd727571e1e6ede003b048",
     "a8a914c76a93fbd385e844c462659f67e8d3cbfd"),
    (DEBIAN + "libx/libxdmcp/libxdmcp-dev_1.1.2-3_arm64.deb",
     "6fd0bc51f3a4e6b7f944f24f15524a4c4ba68a4b0aa136c18bdb96a2d36988f2",
     "2f5774dcbe66cb195911357d8485dde5f9e46fae"),
    (DEBIAN + "x/xorgproto/x11proto-dev_2020.1-1_all.deb",
     "d5568d587d9ad2664c34c14b0ac538ccb3c567e126ee5291085a8de704a565f5",
     "6448b6c36ecde21919cd9b6b7dc29d5cd38f2047"),
    (LLVM + "libc++-19-dev" + LLVM_VERSION,
     "301a1a34183bc4d777498391a5f5c02c782d61104510563fe2957aaa14f227cf", None),
    (LLVM + "libc++abi-19-dev" + LLVM_VERSION,
     "173c62eaafa85879ed30f16d88d652a630db8bff9cb87c7bbb1aad810b89bbfd", None),
    (LLVM + "libunwind-19-dev" + LLVM_VERSION,
     "4646e24e30f3c5ba9c3ae3df4a5628dccbb4ef442f3ec592e7a0a4bd40d7ea9b", None),
]

# 共有版の libc++ は実体を取っていない。リンカが .so を先に選ぶので、置かずに .a を使わせる。
SKIP_NAMES = {"libc++.so"}
SKIP_DIRS = ("usr/share/",)


def fetch(cache, url, sha256, sha1):
    """検証済みの .deb の中身を返す（cache にあれば通信しない）。"""
    name = posixpath.basename(url)
    path = os.path.join(cache, name)
    if os.path.exists(path):
        with open(path, "rb") as f:
            data = f.read()
        if hashlib.sha256(data).hexdigest() == sha256:
            return data
        print("cached file is damaged, downloading again:", name)
    errors = []
    for source in [urllib.parse.quote(url, safe=":/+~")] + ([SNAPSHOT + sha1] if sha1 else []):
        try:
            request = urllib.request.Request(source, headers={"User-Agent": "curl/8"})
            with urllib.request.urlopen(request, timeout=60) as r:
                data = r.read()
        except OSError as e:
            errors.append("%s: %s" % (source, e))
            continue
        if hashlib.sha256(data).hexdigest() != sha256:
            errors.append("%s: SHA-256 mismatch" % source)
            continue
        with open(path, "wb") as f:
            f.write(data)
        print("downloaded", name)
        return data
    sys.exit("could not get %s\n  %s" % (name, "\n  ".join(errors)))


def deb_data(deb):
    """.deb（ar 形式）の中の data.tar.* を返す。"""
    if deb[:8] != b"!<arch>\n":
        sys.exit("not a .deb file")
    i = 8
    while i + 60 <= len(deb):
        name = deb[i:i + 16].decode("ascii").strip().rstrip("/")
        size = int(deb[i + 48:i + 58])
        if name.startswith("data.tar"):
            return deb[i + 60:i + 60 + size]
        i += 60 + size + (size & 1)
    sys.exit("no data.tar in .deb")


def clean(path):
    path = posixpath.normpath(path).lstrip("/")
    if path.startswith("..") or ":" in path or "\\" in path:
        sys.exit("unsafe path in .deb: " + path)
    return path


def make_sysroot(cache, out):
    os.makedirs(cache, exist_ok=True)
    files, links = {}, {}
    for package in PACKAGES:
        with tarfile.open(fileobj=io.BytesIO(deb_data(fetch(cache, *package))), mode="r:*") as t:
            for m in t:
                name = clean(m.name)
                if name.startswith(SKIP_DIRS) or posixpath.basename(name) in SKIP_NAMES:
                    continue
                if m.isfile():
                    files[name] = t.extractfile(m).read()
                elif m.islnk():
                    files[name] = files[clean(m.linkname)]
                elif m.issym():
                    links[name] = clean(m.linkname if m.linkname.startswith("/")
                                        else posixpath.join(posixpath.dirname(name), m.linkname))

    def resolve(path, depth=0):
        """リンク先の中身を {path からの相対: bytes} で返す（フォルダなら中の全部）。"""
        if depth > 20:
            return {}
        if path in files:
            return {"": files[path]}
        if path in links:
            return resolve(links[path], depth + 1)
        found = {n[len(path):]: b for n, b in files.items() if n.startswith(path + "/")}
        for n in links:
            if n.startswith(path + "/"):
                found.update({n[len(path):] + k: b for k, b in resolve(n, depth + 1).items()})
        return found

    tree = dict(files)
    for name in links:  # 取っていないパッケージの物を指すリンクは何も足さない
        tree.update({name + k: b for k, b in resolve(name).items()})

    # 途中で止まった物を完成品と見なさないよう、別の名前で書いてから置き換える。
    work = out + ".tmp"
    shutil.rmtree(work, ignore_errors=True)
    written = set()
    for name, data in tree.items():
        # Windows で大文字小文字だけ違う名前は片方だけ残す（netfilter のヘッダー。使わない）。
        if name.lower() in written:
            continue
        written.add(name.lower())
        path = os.path.join(work, *name.split("/"))
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "wb") as f:
            f.write(data)
    # 使った一覧を残す = PACKAGES を変えたら作り直す。
    with open(os.path.join(work, "packages.sha256"), "w", newline="\n") as f:
        f.write(package_list())
    shutil.rmtree(out, ignore_errors=True)
    os.rename(work, out)
    print("sysroot: %d files -> %s" % (len(written), out))


def package_list():
    return "".join("%s  %s\n" % (sha, posixpath.basename(url)) for url, sha, _ in PACKAGES)


def is_current(out):
    try:
        with open(os.path.join(out, "packages.sha256")) as f:
            return f.read() == package_list()
    except OSError:
        return False


def make_archive(folder, out):
    def owner_and_mode(info):
        info.uid = info.gid = 0
        info.uname = info.gname = ""
        info.mode = 0o755 if info.isdir() or info.name == "steam-frame/CharonXrViewer" else 0o644
        return info

    with tarfile.open(out, "w:gz") as t:
        t.add(folder, arcname="steam-frame", filter=owner_and_mode)


if __name__ == "__main__":
    if len(sys.argv) != 4 or sys.argv[1] not in ("sysroot", "archive"):
        sys.exit(__doc__)
    first, second = os.path.abspath(sys.argv[2]), os.path.abspath(sys.argv[3])
    if sys.argv[1] == "archive":
        make_archive(first, second)
    elif not is_current(second):
        make_sysroot(first, second)
