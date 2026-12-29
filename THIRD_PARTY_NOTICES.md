# Third-party notices

Charon（旧コードネーム WizEngine）が使っている外部ソフトウェアとそのライセンスの
一覧です。Charon 自身は [MIT License](LICENSE) です。

版は `CMakeLists.txt` と `.gitmodules` で固定しているものを書いています。
環境によって差し替えた場合（`-DFILAMENT_VERSION=...`、システムの GStreamer
など）は、そちらの版の条文が適用されます。各ライセンスの全文は、それぞれの
配布物に同梱されているものを参照してください（サブモジュールは
`third_parties/<名前>/` の `LICENSE` / `COPYING`）。

## 一覧

| ソフトウェア | 版 | ライセンス | 使い方 |
|---|---|---|---|
| [WIZMO-TOOLS](https://wizapply.com/) | 5.03（Python モジュール） | Python パッケージは MIT（`wizmo_python/setup.py` の記載） | `wizmo_python/` に送信側の見本と DLL・共有ライブラリを同梱。SIMVR MASSIVE の EMU 受信側は Python 標準ライブラリのみで動作する |
| [Project Chrono](https://projectchrono.org/) | 9.0.0 | BSD-3-Clause | 物理エンジン。静的 / 動的リンク（Core、任意で Multicore・Parsers・Modal・Pardiso / MUMPS モジュール） |
| [Eigen](https://eigen.tuxfamily.org/) | 3.4.0 | MPL-2.0（一部のファイルは BSD / LGPL - 既定の設定では MPL-2.0 の範囲のみ） | ヘッダのみ。Chrono の線形代数と `Versions.cpp` の版表示 |
| [Blaze](https://bitbucket.org/blaze-lib/blaze) | 3.8.2 | BSD-3-Clause | ヘッダのみ。Chrono::Multicore のビルドにだけ要る |
| [Thrust](https://github.com/NVIDIA/thrust)（CUB を同梱） | 1.17.2 | Apache-2.0（CUB は BSD-3-Clause） | ヘッダのみ。Chrono::Multicore の OpenMP バックエンド |
| [LuaJIT](https://luajit.org/) | 2.1 | MIT（Lua 5.1 を同梱、MIT） | ノード式の実行エンジン。静的リンク（`-DWIZ_WITH_LUAJIT=OFF` で外せる） |
| [nlohmann/json](https://github.com/nlohmann/json) | 3.11.3 | MIT | ヘッダのみ。ブラウザ API と設定の JSON |
| [cpp-httplib](https://github.com/yhirose/cpp-httplib) | 0.15.3 | MIT | ヘッダのみ。操作ページ・WHEP・`/input` の HTTP サーバ |
| [cgltf](https://github.com/jkuhlmann/cgltf) | 1.14 | MIT | ヘッダのみ。glTF の当たり判定用メッシュ読み込み |
| [stb](https://github.com/nothings/stb)（`stb_image.h` / `stb_perlin.h`） | master | MIT または Public Domain（Unlicense）の選択 | ヘッダのみ。テクスチャと HDR 環境マップの読み込み、テレインの高さのノイズ（Perlin の fbm） |
| [stb](https://github.com/nothings/stb)（`stb_truetype.h` / `stb_rect_pack.h`） | v1.26 / v1.01 | MIT または Public Domain（Unlicense）の選択 | ヘッダのみ。UI の字の SDF と字の置き場（アトラス）の詰め込み |
| [Noto Sans JP](https://github.com/notofonts/noto-cjk)（`assets/fonts/NotoSansJP-Regular.otf`） | noto-cjk main（Sans/SubsetOTF/JP） | SIL Open Font License 1.1（`assets/fonts/OFL.txt`） | 同梱のフォント。UI の文字の既定のフォント |
| [Google Filament](https://github.com/google/filament) | 1.81.2 | Apache-2.0 | 描画エンジン。公式プレビルドまたはソースから作ったライブラリ（`filament` / `gltfio` / `ibl` など）をリンク |
| [LLVM libc++ / libc++abi](https://llvm.org/) | 17 以降（ツールチェーンの版） | Apache-2.0 WITH LLVM-exception | Steam Frame 版の C++ 標準ライブラリを静的リンク |
| [libX11](https://www.x.org/) | システムの版 | MIT / X11 | Steam Frame 版で Filament の WebGPU 対応プレビルドを使うときに動的リンク |
| Filament の bluevk と Vulkan のヘッダ（`third_parties/filament-bluevk`） | 1.81.2（`libs/bluevk/include`） | Apache-2.0（Vulkan のヘッダは Apache-2.0 または MIT） | ヘッダのみ。OpenXR モードが Filament の Vulkan の platform を差し替えるため（Filament の配布物に入っていない） |
| [OpenXR SDK](https://github.com/KhronosGroup/OpenXR-SDK)（ローダー） | 1.1.65 | Apache-2.0（同梱の jsoncpp は MIT / Public Domain） | OpenXR モード（HMD）。ローダーをソースからビルドして静的リンク（`-DWIZ_WITH_OPENXR=OFF` で外せる） |
| [OpenSSL](https://www.openssl.org/) | 3.x 以降（4.x も可。システムの版。任意） | Apache-2.0 | AI のシーン生成が HTTPS の API（OpenAI 互換 / Meshy 互換）を呼ぶため。見つかったときだけ動的リンク（`-DWIZ_WITH_OPENSSL=OFF` で外せる） |
| [GStreamer](https://gstreamer.freedesktop.org/) | 1.x（システムの版） | LGPL-2.1-or-later | 映像のエンコードと配信。動的リンク（core / base / app / webrtc / sdp / video） |
| [Python](https://www.python.org/) / [Tcl/Tk](https://www.tcl-lang.org/) / [PyInstaller](https://pyinstaller.org/) | 3.12 / 8.6 / 6.x | PSF License / Tcl/Tk License（BSD 系）/ GPL-2.0-or-later（作った exe には例外があり、条件が及ばない） | `tools/package/` で作る配布物の入口の exe だけ。エンジン本体には入らない |
| [manifold3d](https://github.com/elalish/manifold) / [trimesh](https://github.com/mikedh/trimesh)（+ NumPy / SciPy / NetworkX） | 3.x / 4.x 以降 | Apache-2.0 / MIT（NumPy・SciPy・NetworkX は BSD-3-Clause） | `samples/v6_engine/` の Python スクリプトが V6 の部品メッシュ（`assets/models/v6/*.glb`）を作るときと、`samples/meshgen/`（手元の Text to 3D）が .glb を作るときだけ使う。実行ファイルには入らない |
| [Matplotlib](https://matplotlib.org/) | 3.x（任意） | Matplotlib License（PSF 系、BSD 互換） | `samples/meshgen/` が確認用の PNG を描くときだけ使う（無ければ PNG を出さない）。実行ファイルには入らない |

## 実行時に読み込まれる GStreamer プラグイン

Charon は GStreamer のプラグインを**実行時に**名前で探して使います。リンクは
していないので、どれが入っているかは実行環境で決まります。同梱して配布する
ときは、そのプラグインと下位ライブラリのライセンスにも従ってください。

| プラグイン | 下位ライブラリ | ライセンス | 備考 |
|---|---|---|---|
| `webrtcbin` / `nice` | [libnice](https://libnice.freedesktop.org/) | LGPL-2.1 / MPL-1.1 の選択 | WebRTC（ICE / DTLS / SRTP）。`gst-plugins-bad` |
| `vp8enc` / `vp9enc` | [libvpx](https://chromium.googlesource.com/webm/libvpx) | BSD-3-Clause | 既定コーデック（`SceneConfig.h` の `kVideoCodec`） |
| `x264enc` | [x264](https://www.videolan.org/developers/x264.html) | **GPL-2.0-or-later** | H.264 のソフトウェアエンコード。**GPL なので、これを同梱して配布する場合は配布物全体が GPL の条件に従う**。避けたい場合は `openh264enc` かハードウェアエンコーダを使う |
| `openh264enc` | [OpenH264](https://www.openh264.org/)（Cisco） | BSD-2-Clause | Cisco のバイナリを使う場合は同社の特許ライセンス条件（BINARY_LICENSE）に注意 |
| `amfh264enc` | AMD AMF SDK | MIT | AMD GPU のハードウェアエンコード |
| `mfh264enc` | Windows Media Foundation | OS の構成要素 | Windows のハードウェア / ソフトウェアエンコード |
| `rtph264pay` / `rtpvp8pay` / `h264parse` など | GStreamer 本体 | LGPL-2.1-or-later | `gst-plugins-good` / `-bad` |

## Chrono と Filament が同梱しているもの

上の 2 つは自分の配布物の中にさらに外部コードを含みます。代表的なもの:

- **Project Chrono**: Bullet Physics（zlib）、tinyobjloader（MIT）、その他
  `chrono_thirdparty/` 以下（各ディレクトリの LICENSE を参照）。
- **Google Filament**: Draco（Apache-2.0）、meshoptimizer（MIT）、KTX-Software
  （Apache-2.0）、basis_universal（Apache-2.0）、stb（MIT / Public Domain）、
  SPIRV-Cross / glslang（Apache-2.0）ほか。Filament の `third_party/` と
  各リリースの `LICENSE` を参照。

## ライセンス条文（要約ではなく参照先）

- MIT: <https://opensource.org/license/mit>
- BSD-2-Clause: <https://opensource.org/license/bsd-2-clause>
- BSD-3-Clause: <https://opensource.org/license/bsd-3-clause>
- Apache-2.0: <https://www.apache.org/licenses/LICENSE-2.0>
- MPL-2.0: <https://www.mozilla.org/MPL/2.0/>
- LGPL-2.1: <https://www.gnu.org/licenses/old-licenses/lgpl-2.1.html>
- GPL-2.0: <https://www.gnu.org/licenses/old-licenses/gpl-2.0.html>
- zlib: <https://opensource.org/license/zlib>
- Unlicense: <https://unlicense.org/>

この一覧は依存を足したり版を上げたりしたときに更新してください
（`CMakeLists.txt` の `wiz_download_header` / `FILAMENT_VERSION` /
`find_package`、`.gitmodules`、`WebRtcStreamer.cpp` のエンコーダ候補が
出どころです）。

## 外部サービス

AI のシーン生成（`src/autogen/`）は、設定した場合に限り外部の API へ依頼文と
シーンの XML を送ります（OpenAI 互換の Chat Completions、Meshy 互換の Text to
3D）。ライブラリではないのでリンクはしていませんが、送った内容と生成物の扱いは
それぞれの提供元の利用規約に従います。Meshy で生成したモデルの商用利用の可否は
契約プランによって異なります。
