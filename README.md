<p align="center">
  <img src="web/logo.svg" alt="Charon Core" width="260">
</p>

# Charon Core

**Charon Core** は、サーバー側で物理シミュレーション（Project Chrono）と描画
（Google Filament）をヘッドレスに実行し、映像を WebRTC でブラウザへ配信する
リアルタイム 3D エンジンです。ブラウザからシーンを組み立て、走らせ、保存
できます。専用クライアントは要りません。手元の窓（Window モード）や
OpenXR の HMD でも見られます。

Headless real-time 3D engine: Chrono physics + Filament rendering on the
server, streamed to browsers over WebRTC with an interactive web editor.
Also runs in local windows and on OpenXR headsets. Internal codename
"WizEngine". (Docs below are in Japanese.)

現在の版: **Charon Core 1.0.0**（内部コードネームは **WizEngine**。
名前空間 `wizengine`・シーン文書のルート要素 `<wizengine>` もこの名前です。
製品名と版は `src/core/Versions.h` が唯一の定義）。

## Charon プロジェクトについて

Charon プロジェクトでは、技術基盤からユーザーが作る最終成果物までを、
天体の中心から表層へと広がる 5 つの層にたとえています。

**Core → Rocky → Mantle → Crust → Surface**

| 名称 | 意味 | 概要 |
|---|---|---|
| **Charon Core** | 核 | 仮想空間システムを支える技術基盤およびLLMを用いたシーン設計 |
| Charon Rocky | 岩石層 | 仮想空間で実験を行うためのアセットの生成・設計・配置を行うツールやプラグイン |
| Charon Mantle | マントル | 仮想空間の実行に必要な装置およびクラウドサービスの計算資源 |
| Charon Crust | 地殻 | 専門分野に特化した実験・学習・最適化を行うツールおよびアプリケーション |
| Charon Surface | 表層 | Charonを用いて制作されたアプリケーションやサービス |

このリポジトリの **Charon Core** は、物理シミュレーション、3D 描画、映像の
リアルタイム配信を担います。Charon 全体を支える技術基盤としてプロジェクトの
中心に位置することから、Core（核）と名付けました。
これらは全てを通す必要はなく、CoreからSurfaceだけも可能です。

## スクリーンショット

<table>
  <tr>
    <td width="50%"><img src="docs/images/screenshot_v6_editor.webp" alt="V6 エンジンのダイナモ試験をエディタで組む"></td>
    <td width="50%"><img src="docs/images/screenshot_control_panel.webp" alt="制御盤でエンジンの計測値とグラフを見る"></td>
  </tr>
  <tr>
    <td align="center">エディタ: V6 エンジン（<code>v6_engine.xml</code>）をギズモで編集</td>
    <td align="center">制御盤: ダイナモ試験の計測値とグラフ</td>
  </tr>
  <tr>
    <td width="50%"><img src="docs/images/screenshot_photoreal.webp" alt="PBR 材質と HDR 環境マップのフォトリアル描画"></td>
    <td width="50%"><img src="docs/images/screenshot_fluid.webp" alt="流体粒子で水槽のダム崩壊をシミュレート"></td>
  </tr>
  <tr>
    <td align="center">フォトリアル描画: PBR 材質 + HDR 環境マップ（<code>photoreal.xml</code>）</td>
    <td align="center">流体: 水槽のダム崩壊（<code>fluid.xml</code>）</td>
  </tr>
</table>

## 目次

1. [できること](#できること)
2. [仕組み](#仕組み)
3. [ビルド](#ビルド)
4. [実行](#実行)
5. [ブラウザでの使い方](#ブラウザでの使い方)
6. [シーン文書（XML）](#シーン文書xml)
7. [同梱のシーン](#同梱のシーン)
8. [設定の場所](#設定の場所)
9. [AI によるシーン構築（エンジン内蔵）](#ai-によるシーン構築エンジン内蔵)
10. [AI コーディングエージェントでの開発（Claude Code / Qwen Code / Codex）](#ai-コーディングエージェントでの開発claude-code--qwen-code--codex)
11. [トラブルシューティング](#トラブルシューティング)
12. [ライセンス](#ライセンス)

## できること

| 領域 | 内容 |
|---|---|
| エディタ | ブラウザ上で箱・球・glTF モデル・ガウシアンスプラッティング（3DGS の .ply）・ライト・カメラ・地面・テレインを置き、Unity 風のギズモで移動 / 回転 / 拡縮。物理を止めた「エディタ」と走らせる「シミュレート」を切り替え、止めれば配置は元に戻る |
| 物理 | Project Chrono 10。15 種のジョイント（可動範囲・モータ・ばね・破断・遊び・柔らかさ）、ボディごとの材質・衝突レイヤ・初速・定常荷重、FEA ケーブル、ソフトボディ（質点ばね）、BeamNG 風のノード＆ビーム構造（汎用の資産。へこむ・ちぎれる、エディタで節点・ビームを編集）、布（FEA シェル）、URDF / OpenSim / ADAMS の取込。Core / Multicore をシーンの中身で自動選択、外部物理プラグイン（DLL / .so）にも差し替え可 |
| 車両 | 車輪の部品（`<wheel>` を何本でも + `<powertrain>` / `<antiroll>` / `<steering>`。レイキャスト式のサス・グラフ型パワートレイン・ソフトタイヤ）、ソフトボディ車（ノード＆ビーム構造の雛形資産 `assets/nodebeams/softcar.xml`）、遊星歯車式 AT（JATCO JR913E 相当、Chrono の 1D シャフト） |
| 流体 | 水面（浮力・抗力・Gerstner 波の海）と流体粒子（Chrono::Multicore） |
| 制御 | ノード式 / 数式テキストの計算式（LuaJIT で実行）をブロック線図として回す制御器、PID などの制御ブロック、スコープ・CSV、制御盤（パラメータのスライダーとグラフ）、CSV の時系列（地震波形など） |
| イベント | Node-RED 風のノードエディタで「衝突したら音を鳴らす」「ボタンを押したらシーンを切り替える」などを設計。名前付きアセットとしてオブジェクトに付け回せる |
| 描画 | Filament（Vulkan、ヘッドレス）。PBR 材質、PCSS 影、SSAO、SSR、ブルーム、被写界深度、物理カメラの露出、トーンマップ、HDR 環境マップ、パーティクル、3DGS（球面調和の視点依存色つき） |
| 音 | Unity の AudioSource / AudioListener 相当（2D / 3D・距離減衰・ドップラー）。サーバーで混ぜて映像と同じ WebRTC で同期配信 |
| UI | Unity の Canvas 相当（overlay / カメラに付く板 / 3D 空間の板）。書き方は [docs/ui-xml.md](docs/ui-xml.md) |
| XR | 一人称の XR カメラ（歩く・飛ぶ・見回す）と OpenXR モード（HMD・コントローラで掴む / テレポート） |
| AI | 依頼文から LLM がシーン文書を書く（エディタ。3D モデルや部品は Charon Rocky で作る）。シミュレート中は LLM がパラメータ・運転・メッセージを操作 |
| 配信 | GStreamer + WebRTC。H.264（GPU エンコード対応）/ H.265 / AV1 / VP9。カメラごとに独立したページと視聴セッション。Window / RTP / RTSP 出力も |
| 保存形式 | MuJoCo（MJCF）風の XML 1 ファイル。テキストエディタで読め、ブラウザからも直接編集できる |

各機能の詳しい仕様と設計の理由は [CLAUDE.md](CLAUDE.md)（章ごとに 1 機能）に
あります。README は使い方の入口、CLAUDE.md が正の資料です。

## 仕組み

```
[入力スレッド]   ブラウザ / 窓からの JSON コマンド → Scene::dispatchCommand
[物理スレッド]   編集キューの適用 → シミュレートなら Chrono を固定ステップで実行
                                   → エディタなら掴んだ物の置き直しだけ
[描画スレッド]   物理の 2 フレームを補間 → Filament で描画 → 非同期 readPixels
                 → GStreamer → WebRTC（映像 + Opus の音声）
[HTTP スレッド]  UI 配信・WebRTC シグナリング・/scene・/stats・/control
```

- Chrono を触るのは物理スレッド、Filament を触るのは描画スレッドだけです。
  ブラウザの操作はキューに積まれ、物理スレッドが剛体を作り、描画スレッドが
  次のフレームで見た目を作ります。
- シーンの中身は**シーン文書（XML）が正**です。保存・起動時の読込・`/scene.xml`・
  AI の生成は全部同じ文書を通ります。

主なディレクトリ（`src/` が include のルート。`#include "core/Log.h"` のように書く）:

```
src/
  main.cpp       起動・引数・スレッドのループ
  core/          ログ・版・XML DOM・JSON の取り出し・CPU 固定など（エンジン非依存の土台）
  app/           config.json の読み込み
  physics/       PhysicsWorld（Chrono の窓口）とその部品、AT のシャフト網、流体粒子、布
  render/        Renderer（Filament）、glTF・HDR・画像・3DGS の描画
  streaming/     HTTP サーバ、WebRTC、GStreamer、Window モードの窓と音
  document/      シーン文書の型と XML の読み書き（エンジン非依存）
  scene/         Scene（実体管理）、EditorState、SceneConfig.h（エンジンの既定値）
  components/    エディタ・ギズモ・車両・制御器・プレハブ・流体・音・UI などの係
  vehicle/ nodebeam/ fluid/ transmission/ formula/ control/ terrain/ ui/ splat/ audio/ xr/
                 純粋な計算（Chrono も Filament も知らない）
  openxr/        OpenXR モード（HMD）
  autogen/       AI によるシーン構築と操作 AI
web/             ブラウザ UI（ビルドが assets/web/ へコピー。リロードで反映、再ビルド不要）
assets/          実行時に読むもの（scenes / events / materials / models / textures / audio ...）
samples/         見本シーンの素材を作る Python（エンジンのビルドには使わない）
docs/            補足資料（UI の書き方・流体の調査）と画像
third_parties/   依存ライブラリのサブモジュール
```

## ビルド

Steam Frame 単体で動く XR ビューアは別ターゲットです。
[Linux ARM64 版のビルドと実機への転送](docs/dev/xr-viewer.md#steam-frame)を参照してください。

### 必要なもの

| 依存 | 入手 |
|---|---|
| C++17 コンパイラ、CMake 3.21 以上 | Windows は Visual Studio 2022 / 2026（x64）、Linux は GCC / Clang + Ninja |
| Project Chrono 10.0 | ソースからビルドしてインストール（下記）。ソースは `third_parties/chrono` |
| Eigen 3.4 / Blaze / Thrust | `third_parties/` のサブモジュール（Blaze と Thrust は Multicore を使うときだけ） |
| Google Filament 1.81 | CMake が公式プレビルドを自動ダウンロード（`-DFILAMENT_ROOT=` でローカル品） |
| GStreamer 1.x（1.22 以上推奨） | Windows: 公式 MSVC 64-bit の runtime と development の両方。Linux: `libgstreamer1.0-dev libgstreamer-plugins-base1.0-dev` と plugins-base / good / bad / ugly、`gstreamer1.0-nice` |
| LuaJIT、nlohmann/json、cpp-httplib、cgltf、stb、OpenXR-SDK | `third_parties/` のサブモジュール |
| OpenSSL 3 / 4（任意） | AI の接続先が https のとき。Windows は Win64 OpenSSL の**完全版**（Light 版はヘッダが無い） |

サブモジュールは最初に取得しておきます:

```powershell
git clone --recursive <このリポジトリ>
# 既存のクローンなら
git submodule update --init --recursive
```

### Chrono のビルド（Windows の例・PowerShell）

リポジトリのルートで実行します。ジェネレータは入っている Visual Studio に
合わせます（2022 = `"Visual Studio 17 2022"`、2026 = `"Visual Studio 18 2026"`）。

最初に、同梱の Chrono 10.0.0 へ `third_parties/patches/` の直しを当てます（下の
「Chrono への直し」）。

```powershell
git -C third_parties/chrono apply ../patches/chrono-10.0.0-nsc-rolling-contacts.patch
$env:CXXFLAGS = "/utf-8"   # 日本語の Windows で Chrono のソースを正しく読ませる
$root = "$PWD".Replace('\', '/')   # \ のままだと Chrono の設定ファイルが読めなくなる
cmake -S third_parties/chrono -B build-chrono -G "Visual Studio 17 2022" -A x64 `
  -DEIGEN3_INCLUDE_DIR="$root/third_parties/eigen" `
  -DBUILD_DEMOS=OFF `
  -DCH_ENABLE_MODULE_MULTICORE=ON `
  -Dblaze_INCLUDE_DIR="$root/third_parties/blaze" `
  -DThrust_ROOT="$root/third_parties/thrust" `
  -DCMAKE_INSTALL_PREFIX="$root/third_parties/chrono-install"
$env:CXXFLAGS = ""
cmake --build build-chrono --config Release -j
cmake --install build-chrono --config Release
```

**Chrono 9 から上げるとき**は、先に古い `third_parties/chrono-install` と Chrono の
ビルドフォルダを消してください（ライブラリ名と CMake の設定ファイル名が変わったので、
上書きすると古い設定が残ります）。Charon Core は Chrono 10 以降が必要です。

Multicore（大量の剛体・ソフトボディ・流体粒子の並列化）が要らなければ
`MULTICORE` / `blaze` / `Thrust` の 3 行を外します。Chrono 側の
`CH_USE_MSVC_STATIC_RUNTIME` は **OFF（/MD）** のままにしてください。Filament と
GStreamer が /MD 前提なので、食い違うとリンクエラーになります。

### Chrono への直し（`third_parties/patches/`）

| パッチ | 中身 |
|---|---|
| `chrono-10.0.0-nsc-rolling-contacts.patch` | 上流の 2c29ee4a23（11.0.0-beta に入った直し）を 10.0.0 に当てる物。`ChContactContainerNSC::InsertContact` が転がり摩擦のある接触を使い回すとき、転がりの一覧ではなく転がりなしの一覧の位置を進めていたため、転がり摩擦のある接触が 1 刻みおきに消えていた（#117）。10.0.x の修正版は出ていない |

当たっているかは `git -C third_parties/chrono apply --reverse --check ../patches/<パッチ>`
が通るかで分かります（通れば当たっている）。サブモジュールを更新し直すと外れるので、
`git submodule update` の後は当て直します。CMake は Chrono のソースに直しが無いと警告を出します
（見るのはソースだけで、入れてあるライブラリが直しを含むかは分かりません）。

**入れてある Chrono に後から当てるとき**は、パッチを当ててから上の `cmake --build` と
`cmake --install` をもう一度実行し（変わるのは `Chrono_core` の .cpp 1 つだけ）、Charon Core を
ビルドし直します（ヘッダは変わらないので、ビルドし直しは新しい DLL を exe の隣へ写すためです）。

### Charon Core のビルド

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64 `
  -DCHRONO_ROOT="$PWD/third_parties/chrono-install" `
  -DWIZ_USE_MULTICORE=ON
cmake --build build --config Release -j
```

Linux:

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DChrono_DIR=/opt/chrono/lib/cmake/Chrono -DWIZ_USE_MULTICORE=ON
cmake --build build -j
```

Visual Studio 2022 では「フォルダーを開く」で `CMakePresets.json`
（`windows-vs2022` / `linux-default`）が読まれます。VS 2026 はプリセットの
ジェネレータ名が違うので、上のコマンドで configure してください。
Chrono の DLL（`Chrono_core.dll` など）は、ビルドのたびに exe の隣へ自動でコピーされます。

CMake オプション:

| オプション | 既定 | 内容 |
|---|---|---|
| `WIZ_USE_MULTICORE` | OFF | Chrono::Multicore をリンクする（Chrono 側も MULTICORE 付きが必要） |
| `WIZ_WITH_LUAJIT` | ON | 計算式を LuaJIT で実行（OFF なら C++ のインタプリタ。Windows で ON にするには VS の開発者環境が要る） |
| `WIZ_WITH_OPENSSL` | ON | AI の https 接続（OpenSSL が見つかったときだけ有効） |
| `WIZ_WITH_OPENXR` | 自動 | OpenXR モード（`third_parties/openxr` があれば ON） |
| `WIZ_WITH_CHRONO_PARSERS` | OFF | URDF / OpenSim / ADAMS の取込 |
| `WIZ_WITH_CHRONO_MODAL` | OFF | モーダル解析 |
| `WIZ_WITH_PARDISO` / `WIZ_WITH_MUMPS` | OFF | 直接法ソルバ |
| `WIZ_WITH_X11` | ON（Linux） | Window モードの窓をモニターへ置く・全画面 |
| `WIZ_BUILD_TESTS` | OFF | `tests/` の単体テストも一緒にビルド（`tests/` は .gitignore 済みで、手元にあるときだけ） |

> **重要**: Chrono を Release でインストールしたら、Charon Core も **Release** で
> ビルド・実行してください。Debug / Release が混ざると「リンクは通るが物理
> だけ動かない」状態になります。実行ファイルは `build/Release/CharonCore.exe`
> （Linux は `build/CharonCore`）です。

## 実行

実行フォルダ（`assets/` と `config.json` がある場所）で起動します。

```powershell
cd build
./Release/CharonCore.exe                     # web モード（既定）: http://127.0.0.1:8080/cam0/
./Release/CharonCore.exe web 9000            # HTTP ポートを指定
./Release/CharonCore.exe --scene vehicle     # 起動シーンを指定（どのモードでも）
./Release/CharonCore.exe window v6_engine    # このマシンの窓で見る（エディタ無し）
./Release/CharonCore.exe xr xr_gallery       # OpenXR の HMD（使えなければ Window モード）
./Release/CharonCore.exe stream 192.168.1.10 5000   # RTP/UDP 配信
./Release/CharonCore.exe rtsp rtsp://...     # RTSP 配信
./Release/CharonCore.exe --help              # オプション一覧
```

| モード | 内容 |
|---|---|
| `web` | ブラウザのエディタ。`/cam0/`、`/cam1/`、… がカメラごとのページ（`/` は `/cam0/`）。1 ページを同時に見られるのは 1 ブラウザで、誰も見ていない間は物理も描画も止まる |
| `window` | 有効なカメラごとに窓を開く。エディタは無く起動からシミュレート。`http://127.0.0.1:<port>/` は制御盤だけ。左ドラッグで掴む、Ctrl + ドラッグでカメラ、W/A/S/D で運転、F11 = 全画面。ほかのキー（一時停止・Reset・ミュートなど）はシーンのイベントで決める（見本は共通イベント `app_keys`） |
| `xr` | Window モード + HMD。XR カメラの一人称で見る。握りボタンで掴み、トリガーでテレポート |
| `stream` / `rtsp` | GStreamer で RTP/UDP・RTSP へ映像を送る |

次のオプションは config.json より優先されます（その回の起動だけ）:

| オプション | 内容 |
|---|---|
| `--config <path>` | 別の config.json |
| `--scene NAME` | 起動シーン（`assets/scenes/NAME.xml`） |
| `--fullscreen` / `--windowed` | Window モードの窓の始め方 |
| `--codec h264\|h265\|av1\|vp9` / `--encoder <要素名>` | 配信コーデックとエンコーダ |
| `--max-cameras N` | カメラのスロット数（1〜16、既定 5） |
| `--physics-cores "0-11"` / `--render-cores "12-15"` / `--physics-threads N` | CPU コアの固定とソルバのスレッド数 |

ログのレベルは config.json の `log.level`（環境変数 `WIZENGINE_LOG=debug|info|warn|error` が優先）。

## ブラウザでの使い方

### 基本操作

| 操作 | マウス | タッチ |
|---|---|---|
| オブジェクトを掴む | 物体の上で左ドラッグ | 物体の上で 1 本指 |
| オービット | Ctrl + 左ドラッグ | 空間を 1 本指 |
| パン | Ctrl + 右 / 中ドラッグ | 2 本指ドラッグ |
| ズーム | Ctrl + ホイール | ピンチ |
| サイドバー / 全画面 | Tab または映像ヘッダーの ☰ / Alt+F | ☰ ボタン |
| 運転（車両のあるシーン） | W / A / S / D・Space、ゲームパッド | — |
| シーンで決めた操作 | キーボード、ゲームパッド（イベントの「キーを押したら」「パッドを押したら」。計算式へは「計算式へ送る」で渡す） | — |
| 削除 | Delete / Backspace、右クリック → 🗑 | — |

エディタモードでは、まだ選んでいない物を押すと選ぶだけで、選んでいる物を
もう一度ドラッグすると動かせます。シミュレート中の掴みは既定のイベントアセット
`pickup` が動かしているので、ノードエディタで差し替え・取り外しができます。

マウスでのカメラ操作は、エディタモードの全カメラと、シミュレート中の Editor Camera
には標準で入っています。シミュレート中に Camera 1 などもマウスで動かしたいシーンでは、
共通イベント `camera_control` をシーン全体に付けてください（最初は付いていません）。

### 2 つのモード

映像ヘッダーのトグル（エディタ ⇄ シミュレート）で切り替えます。

- **エディタ**: 物理が止まります。置く・大きさを決める・ジョイントを設計する時間です。
- **シミュレート**: いまの配置から Chrono が走ります。エディタに戻すと全部が
  置いた場所へ戻るので、何度でも試せます（⟲ Reset も同じ意味）。⏱ で時間の速さ
  （1〜0.01 倍のスロー）を変えられます。

**シーンを書き換える操作（配置・ギズモ・ジョイント・保存）は Editor Camera
（既定 `/cam0/`）のページ専用**です。他のカメラのページは見る・運転する・
制御盤を触る・モードを切り替えるだけです（判定はサーバーが持ちます）。

### 画面の構成

| 場所 | 内容 |
|---|---|
| 映像ヘッダー | サイドバーの開閉・シーン名・カメラ名・モードの切替・🔊 ミュート・🤖 AI |
| 映像左上のツールバー | ギズモの ✥ 移動 / ⟳ 回転 / ⤢ 拡縮（W / E / R）、World ⇄ Local、⚡ ノードエディタ、⚙ スナップとグリッド |
| Scene タブ | 再生 / Reset / 速さ、Cameras・Lights・Objects の一覧（Editor Camera のページではクリック = 選択、右クリック = メニュー）、🎛 制御盤 |
| Inspector タブ | 選択している物の内容だけ（Transform・質量・材質・物性・ジョイント・ケーブル・ソフトボディ・車輪・プレハブ・イベント・音源…） |
| World タブ | シーン全体: 重力・ソルバ・レート・空気・環境光・描画（`<visual>`）・流体・オーディオ・配信設定・About |
| Assets パネル（ビューの下） | 🧱 作成（Box / 球 / Soft / ライト / Ground / Terrain / Water / Fluid …）、📍 ローカル（このシーンの物）、🌐 グローバル（assets/ の共用の物）。**タイルの操作はダブルクリック**、右クリックでメニュー |
| Assets の操作列 | ✨ 新規シーン・💾 保存・📄 XML（いまのシーンをその場で編集して適用）・📥 アセットを取込（ドラッグ & ドロップも可） |
| 右サイドバー（🤖 AI） | AI アシスタント（下の「AI によるシーン構築」） |

## シーン文書（XML）

シーンの中身（配置・モデル・ジョイント・イベント・ライト・カメラ・描画設定・
制御器…）は `assets/scenes/<名前>.xml` の 1 ファイルです。💾 で書き、タイルの
ダブルクリックで読み、起動時は config.json の `scene.startupScene`（既定
`default`）を読みます。書式は MuJoCo（MJCF）に寄せてあります。

```xml
<wizengine model="sample" version="4">
  <option gravity="0 -9.81 0" rate="60" substeps="2" iterations="60"/>
  <asset>
    <mesh name="apple" file="models/apple.glb" scale="1"/>
  </asset>
  <worldbody>
    <environment hdr="studio.hdr" intensity="30000" skybox="true"/>
    <ground size="10" visual="8" texture="textures/ground.png" tile="2"/>
    <light name="key" type="spot" pos="1.5 4 -2" euler="35 -20 0"/>
    <camera name="cam0" target="0 1 0" azimuth="37.8" elevation="19.5" radius="12"/>
    <body name="post" pos="0 1 0" fixed="true">
      <geom type="box" size="0.1 1 0.1" mass="20" rgba="0.42 0.45 0.5 1"/>
    </body>
    <body name="arm" pos="1 2 0">
      <geom type="mesh" mesh="apple" size="0.1" mass="0.2"/>
    </body>
  </worldbody>
  <equality>
    <joint name="hinge" type="hinge" body1="arm" body2="post"
           anchor="0 1.9 0" axis="0 0 1"/>
  </equality>
</wizengine>
```

- `<geom size>` は MuJoCo と同じ**半分の寸法**（box は各辺の半分、sphere と
  mesh は半径）。角度は**度**、色は `rgba`（リニア値）。
- `body1` / `body2` は名前でも番号でも書け、`world`（-1）が地面。
- ファイルのパスは `assets/` からの相対だけ（`..` と絶対パスは弾きます）。
- 打ち間違いは読み飛ばして警告になります（コンソールに内容、ステータスに件数）。
  手書きの XML はそこで答え合わせできます。
- いまの中身は `http://127.0.0.1:8080/cam0/scene.xml` で読めます（保存不要）。
- 節・属性の全体像と増やし方は `src/document/SceneDocument.h` の冒頭と
  CLAUDE.md の「シーン文書」の章が正です。

## 同梱のシーン

| ファイル | 内容 |
|---|---|
| `default.xml` | 起動時のシーン（箱の山と球） |
| `sample_joints.xml` / `mechanisms.xml` | ジョイント・モータ・可動範囲・ばね・歯車・破断・材質・衝突レイヤ |
| `flexible.xml` | FEA ケーブル・ブッシュ・定常荷重（Core 専用機能） |
| `softbody.xml` / `cloth.xml` | ソフトボディ / 布 |
| `vehicle.xml` / `softcar.xml` / `terrain.xml` / `forest.xml` | 車両 / ソフトボディ車（ノード＆ビーム構造）/ テレインを走る |
| `v6_engine.xml` / `at_jr913e.xml` | V6 エンジンのダイナモ試験 / 9 速 AT と車両 |
| `planetary_gear.xml` / `double_wishbone.xml` / `control_arm.xml` | 遊星歯車 / サスペンションの加振試験 / PID の腕 |
| `hexapod.xml` | 6 軸モーションベース（スチュワートプラットフォーム） |
| `simvr_massive.xml` | 6 軸モーションプラットフォーム SIMVR MASSIVE（CAD の形・仕様表の性能） |
| `water.xml` / `ocean.xml` / `fluid.xml` | 水面の浮力 / 風浪の海 / 流体粒子のダム崩壊 |
| `photoreal.xml` / `splat.xml` | 材質と描画設定の見本 / ガウシアンスプラッティング |
| `audio.xml` / `ui.xml` | 2D / 3D の音 / Canvas の UI |
| `switch_title.xml`（→ `switch_stage1/2`） | イベントでのシーン切り替え（フェード付き） |
| `xr_gallery.xml` | XR カメラと HMD の見本 |

`earthquake.xml`（地震体験）は購入アセットを使うのでリポジトリに入っていません
（`samples/earthquake/` のスクリプトが作ります）。環境マップ（`assets/*.hdr`）も
入っていないので、<https://polyhaven.com/hdris> などから 2k の .hdr を置くと
金属が映り込みます（無くても起動します）。

## 設定の場所

| 変えたいもの | 場所 |
|---|---|
| シーンの中身 | `assets/scenes/*.xml`（エディタで保存、または手で編集） |
| 起動モード・ポート・解像度・コーデック・CPU コア・カメラ数・起動シーン・物理バックエンド・音声デバイス・AI の接続先 | 実行フォルダの `config.json`（コメント付き JSON。ビルドがリポジトリ直下の見本を `build/config.json` へ**無いときだけ**コピーするので、ビルド先のほうを編集） |
| 物理の手触り（摩擦・減衰・反復回数・スリープ）、ライトの初期構成 | `src/scene/SceneConfig.h`（コンパイル時） |
| 製品名・版・コードネーム | `src/core/Versions.h` |
| ブラウザ UI | `web/`（リロードで反映） |
| 共用のイベント・計算式・プレハブ | `assets/events/`・`assets/formulas/`・`assets/prefabs/` |

## AI によるシーン構築（エンジン内蔵）

エンジン自身が **OpenAI 互換の Chat Completions API** を呼んでシーン文書を書く
機能です（後の章の「AI コーディングエージェントでの開発」とは別物）。

- **エディタ**: 映像ヘッダーの 🤖 AI → 依頼文（日本語可）。新規 / 編集 / 追加を
  選べ、`@名前` で物を名指しでき、選択中の物は「これ」として渡ります。適用後の
  画面を撮って LLM に見直させます。
- **3D モデルや部品は作りません**。形が要る物は仮の箱で置き、Charon Rocky で作るよう
  案内します（会話の「⚙ 3D設計で作る」。できた部品は仮の箱と入れ替わります。接続先は
  config.json の `rocky.url`）。
- **シミュレート**: 同じサイドバーが「操作 AI」になり、制御盤のパラメータ・運転・
  メッセージ・UI のボタンを操作します（シーンは書き換えません）。

設定は config.json の `ai` 節です:

```jsonc
"ai": {
  "llm": {
    "url": "https://api.openai.com/v1",   // Ollama なら http://127.0.0.1:11434/v1
    "model": "gpt-...",                    // 空 = 機能オフ
    "apiKey": ""                           // 空 = 環境変数 WIZ_LLM_API_KEY / OPENAI_API_KEY
  }
}
```

ローカルの LLM（Ollama・LM Studio・vLLM など OpenAI 互換のもの）も `url` を
向けるだけで使えます。https の接続先は OpenSSL 付きのビルドが要ります。
LLM との往復は `assets/generated/last_chat.txt` に残るので、「なぜこのシーンに
なったか」はまずそれを見てください。**API キーを書いた config.json は
コミットしないでください。**

## AI コーディングエージェントでの開発（Claude Code / Qwen Code / Codex）

このリポジトリは AI コーディングエージェントと一緒に開発する前提で作られて
います。**[CLAUDE.md](CLAUDE.md) がプロジェクトの前提メモ**（言語の約束・
スレッドの約束・機能ごとの設計と確認済みの範囲・既知の詰まりどころ）で、
エージェントはまずこれを読みます。どのツールを使っても約束は同じです。

### 共通の約束（どのエージェントにも守らせる）

- 応答・説明・**コードのコメント・コミットメッセージは日本語**。識別子・
  ファイル名は英語。コミットに `Co-Authored-By:` などの共著者の行を付けない。
- **コンソールのログ（`LOG*` マクロ）と診断の文字列は英語**、ブラウザに出す
  ステータスは日本語。
- Chrono を触るのは物理スレッド、Filament を触るのは描画スレッドだけ。編集は
  `EditorState` のキュー経由。
- シーン文書に節・属性を足したら、既定値付きで読み、`SceneDocument.h` 冒頭の
  「拡張の手順」に従う。
- 機能を足した・挙動を変えたら CLAUDE.md の該当の章も直す（何を確認したか /
  していないかも書く）。
- ビルドは **Release**。単体テスト（`tests/vehicle` `tests/softbody`
  `tests/document` …）は Chrono / Filament 無しで回せるので、
  該当の計算を触ったら回す（`tests/` はリポジトリに入っていない手元の物）。
- **購入アセットを外部へ送らない**: `ConfidentialAssets/`・`assets/confidential/`・
  `assets/scenes/earthquake.xml` はライセンス品です。エージェントが読むと中身が
  LLM の提供元へ送られるので、下の各ツールの設定で読ませないようにします。
  API キー入りの `config.json` も同じです。

> **CLAUDE.md は大きい（約 450 KB）**ので、エージェントによっては全部を一度に
> 読み込めません。Claude Code 以外は「必要な章だけ読む」形にするのが確実です
> （章の見出しは `## `。`grep -n "^## " CLAUDE.md` で目次が取れます）。

### Claude Code

[Claude Code](https://claude.com/claude-code)（CLI・デスクトップアプリ・
VS Code / JetBrains の拡張）は、リポジトリのルートの **CLAUDE.md を自動で
読み込みます**。追加の設定は要りません。

```powershell
cd C:\path\to\CharonCore
claude
```

購入アセットを読ませないように、プロジェクトの `.claude/settings.json` で
読み取りを拒否しておくのがおすすめです:

```json
{
  "permissions": {
    "deny": [
      "Read(./ConfidentialAssets/**)",
      "Read(./assets/confidential/**)",
      "Read(./assets/scenes/earthquake.xml)",
      "Read(./build/config.json)"
    ]
  }
}
```

頼み方の例:

- 「`softcar.xml` で車が壁に当たったときの潰れ方を見直して。雛形の網を作り直すなら
  samples/softcar の gen_softcar で」
- 「ビルドして web モードを別ポート（`web 8090 --scene audio`）で起動し、
  ブラウザで音源の Inspector が動くか確かめて。確かめたら止めて」
- 「この変更を CLAUDE.md の該当の章に反映して、日本語でコミットして」

ビルド中にユーザーが `CharonCore.exe` を起動したままだとリンクが失敗します
（LNK1104）。エージェントには「起動中のプロセスは止めず、確認用は別ポートで」と
伝えておくと安全です。

### Codex（OpenAI Codex CLI）

Codex はリポジトリの **`AGENTS.md`** を読みます。CLAUDE.md をそのまま読ませる
方法は 2 通りです。

**A. AGENTS.md を入口にする（おすすめ）** — リポジトリのルートに短い
`AGENTS.md` を置き、詳細は CLAUDE.md の必要な章を読ませます:

```markdown
# AGENTS.md
このリポジトリの前提は CLAUDE.md にある（約 450 KB）。作業の前に
`grep -n "^## " CLAUDE.md` で章の一覧を取り、「言語」「これは何か」
「データの流れ」「規約」と、触る機能の章を必ず読むこと。
- 応答・コメント・コミットメッセージは日本語。Co-Authored-By 行は付けない。
- ログ（LOG* マクロ）は英語。
- ConfidentialAssets/ と assets/confidential/ と assets/scenes/earthquake.xml は読まない。
```

**B. CLAUDE.md を直接読ませる** — `~/.codex/config.toml` で予備のファイル名と
読み込みの上限を広げます。Codex の既定の上限は 32 KiB で、そのままだと
CLAUDE.md の先頭しか入りません:

```toml
project_doc_fallback_filenames = ["CLAUDE.md"]
project_doc_max_bytes = 524288   # CLAUDE.md 全体が入る大きさ（毎回のコンテキストを大きく使う）
```

起動:

```powershell
cd C:\path\to\CharonCore
codex
```

ローカルの LLM で回すなら `codex --oss`（Ollama などのローカルの提供元）を
使います。Codex の sandbox はネットワークや作業フォルダ外への書き込みを制限
するので、CMake の configure（Filament のダウンロード）や `build/` 以外への
書き込みが要るときは許可を与えてください。

### Qwen Code

Qwen Code はプロジェクトのコンテキストファイル（`QWEN.md`、`AGENTS.md` など）を
読みます。読むファイル名はプロジェクトの `.qwen/settings.json` の
`context.fileName` で決められるので、Codex と同じく AGENTS.md を入口にするか、
CLAUDE.md を直接指定します:

```json
{
  "context": {
    "fileName": ["AGENTS.md", "CLAUDE.md"]
  }
}
```

CLAUDE.md を直接読ませるとコンテキストの大部分を使うので、コンテキストの
小さいモデルでは AGENTS.md だけにしてください。

モデルは OpenAI 互換の接続先なら何でも使えます（Qwen3-Coder を Ollama /
vLLM / LM Studio で動かす、DashScope などのクラウド）:

```powershell
$env:OPENAI_BASE_URL = "http://127.0.0.1:11434/v1"   # 例: Ollama
$env:OPENAI_API_KEY  = "ollama"                       # ローカルなら任意の文字列
$env:OPENAI_MODEL    = "qwen3-coder"
qwen
```

ファイル探索は既定で `.gitignore` を尊重する（`context.fileFiltering`）ので、
`ConfidentialAssets/` などは探索に出にくくなっていますが、明示的にパスを
渡せば読めてしまいます。購入アセットの中身を頼む作業はさせないでください。

### その他のエージェント（Gemini CLI / Cursor / Cline など）

考え方は同じです: そのツールが読む指示ファイル（`GEMINI.md`、
`.cursor/rules`、`.clinerules` など）に AGENTS.md と同じ短い入口を書き、
「CLAUDE.md の必要な章を読む」「共通の約束を守る」「購入アセットを読まない」を
伝えます。

### エージェントに頼みやすい作業の単位

- **純粋な計算の層**（`src/vehicle/` `src/nodebeam/` `src/fluid/` `src/formula/`
  `src/document/` `src/ui/` など）は Chrono も Filament も知らないので、単体
  テストだけで確かめられます。エージェントに任せやすい部分です。
- **シーン文書・見本シーン**は XML なので、作って `/scene.xml` と起動ログの
  警告 0 件で確かめられます。
- **エンジン本体**（Scene・Renderer・PhysicsWorld）は Windows の Release ビルドと
  実機での確認が要ります。エージェントには「ビルドが通るところまで」と
  「実機で何を見たか」を分けて報告させ、CLAUDE.md にも未確認の範囲を残します。

## トラブルシューティング

| 症状 | 見るところ |
|---|---|
| 起動直後に落ちる / `ERROR: asset '...'` | 実行フォルダに `assets/` 一式と `config.json` があるか。`.hdr` は Radiance 形式のみ |
| `config: ...` の警告 | config.json の打ち間違い・範囲外（警告して既定値で続行。JSON が壊れていると起動しない） |
| 物理だけ動かない | Debug / Release の混在。Chrono と同じ構成でビルドする |
| シミュレート開始で落ちる・エディタへ戻る | コンソールの `LOGE` 行に Chrono の例外理由。3 回続くと物理を止めて描画だけ続ける |
| 黒画面のまま | 起動ログの `webrtc:` 行でエンコーダとペイロード番号を確認。GStreamer の webrtc / nice プラグインが要る |
| 音が出ない | ブラウザは最初のクリックでミュートが外れる（🔊）。opusenc / rtpopuspay が無いと音声トラックを作らない |
| Linux ヘッドレスで GL 初期化に失敗 | `FILAMENT_BACKEND=vulkan` を試す |
| 拘束の付いた物が消える・NaN | 起動時の `diag step` 行とジョイントごとの反力ログ |
| ビルドで LNK1104 | `CharonCore.exe` が起動したまま。止めるか、別名でビルドする |

詳しい詰まりどころ（Filament / Chrono の版依存）は CLAUDE.md の「最初に潰すべき
既知の詰まりどころ」にあります。

## ライセンス

Charon Core は [MIT License](LICENSE) です。依存ライブラリのライセンスは
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) を参照してください。
購入したアセットパック（`ConfidentialAssets/` から作るもの）はこのリポジトリの
ライセンスの対象外で、リポジトリには含めません。
