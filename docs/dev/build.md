# ビルドと実行

```bash
cmake -S . -B build \
  -DChrono_DIR=/path/to/chrono-install/lib/cmake/Chrono
cmake --build build -j
cd build && ./CharonCore window     # ローカル表示。配信は: ./CharonCore stream 127.0.0.1 5000
```

Filament は `CMakeLists.txt` の FetchContent が OS 別プレビルド `.tgz` を自動
ダウンロードして `FILAMENT_ROOT` を設定する（ソースビルドはしない）。ローカル版を
使うなら `-DFILAMENT_ROOT=...`、版を変えるなら `-DFILAMENT_VERSION=...`。

**Filament の版はいま 1.81.2**（2026-12 に 1.74.0 から上げた。`CMakeLists.txt` の
`FILAMENT_VERSION`、`CMakePresets.json` の `third_parties/filament-v1.81.2-windows`、
`third_parties/filament-bluevk`）。版を上げるときに見るもの:
- リリースノートの **[⚠️ Recompile Materials] / [New Material Version]**: `.filamat` は
  同じ版の matc で作り直す（`materials` の custom command は `${MATC}` も依存に入れてあるので、
  `FILAMENT_ROOT` を替えれば次のビルドで全部作り直される）。古い `.filamat` は新しい engine が
  読まない。
- **[API Change]**: 1.75〜1.81.2 で効くのは `TransformManager::Instance` を
  フレームをまたいで持たない（1.78。このエンジンは毎回 `getInstance()` で引くので該当なし）、
  `IBLPrefilterContext` のフィルタが非 const の `Texture*` を取る（1.78。const 版は非推奨なだけ）、
  バックエンドの非同期の完了コールバックが `AsyncCallStatus` を取る（1.76。使っていない）。
- **材質のパラメータの型**: Filament は型の合わない `setParameter` を前提条件の違反として止める
  （プロセスごと終わる）。1.81.2 の gltfio の ubershader では `emissiveFactor` が float3 で、
  掴んだ glTF の物を光らせる `GltfLoader::setInstanceTint` が float4 を入れていたため、スマホと
  PC 版ビューアで glTF の物（xr_gallery のティーポット）を掴んだ瞬間に落ちた。いまは材質の
  パラメータの一覧から型を見て float3 / float4 を選ぶ（`setColorParameter`）。
- `lib/x86_64/md` のライブラリ名（1.81.2 は 1.74 と同じ名前で、`assimp` と `filamentapp` が
  増えただけ = `FILAMENT_LIBS` と gltfio の一覧はそのまま）、matc のオプション（`-a all -p desktop`
  は 1.81.2 でもそのまま）、`VulkanPlatform.h`（OpenXR の項）、`VulkanReadPixels.cpp`（下の
  「既知の詰まりどころ」の 10）。
- **1.81.2 で確認したこと**（Windows・VS 2026・Release、AMD Radeon 8060S）: ビルドが警告も
  エラーも無く通る（Filament のヘッダを含む全 TU とマテリアル 12 個を作り直し）。web モードで
  `default`（エディタのグリッドとアイコン、シミュレート 60 fps）・`photoreal`・`splat`（スプラットの
  色見本と球、柱の後ろで隠れる、IBL = `env/engine_studio.hdr` の映り込み）・`ui`（overlay・SDF の
  漢字・物に付いた板・ボタンのクリック）・`xr_gallery`（glTF のモデルとテクスチャ・プレハブ）が
  描け、Filament の警告がログに出ない。OpenXR モードは HMD の無い状態（ランタイム = SteamVR）で
  `CharonCore xr xr_gallery` を起動し、`XR_ERROR_FORM_FACTOR_UNAVAILABLE` → Window モードへ
  落ちて、2 つの窓（Camera 0 と XR カメラの Camera 1）に絵が出る・60 fps・物理は実時間の 1 倍、
  まで確認。読み戻しの負荷試験（カメラ 2 台・トーンマップの切替 2910 回・シーンの読み直し
  242 回を 30 分）も通ったので、10 の対策（`settleReadbacks`）は外した。**確認していないこと**:
  HMD での OpenXR モード（差し替えた bluevk と platform で Vulkan のインスタンス / デバイスを
  作る所から先）、stream / rtsp モード、Linux / mac のプレビルド、残りの見本シーン。

Chrono は `-DCHRONO_ROOT=<インストール先>`（`ChronoConfig.cmake` を自動探索）か、
`-DChrono_DIR=<ChronoConfig.cmake のあるフォルダ>` を指定する。

**Chrono は 10.0.0**（2026-12 に 9.0.0 から上げた）。手順は README の「Chrono のビルド」。要点:

- パッケージは変数（`CHRONO_INCLUDE_DIRS` など）ではなくターゲットを返す。`CHRONO_TARGETS` を
  つなぐと include・`/arch:AVX2`・`/EHsc` などが付いてくる。Chrono の `/W4` だけは
  `cmake/ChronoTargets.cmake`（XR ビューアと共用）が外す。DLL は `Chrono_core.dll` /
  `Chrono_multicore.dll` / `ChronoModels_robot.dll` に改名され、ビルドのたびに exe の隣へ写る。
- **9 のインストール先に上書きしない**。設定ファイル名が `chrono-config.cmake` →
  `ChronoConfig.cmake` に変わり、古い方が残る。
- **パスは `/` 区切りで渡す**。`EIGEN3_INCLUDE_DIR` などがそのまま `ChronoConfig.cmake` に
  書かれるので、`C:\Users...` だと使う側の configure が `Invalid character escape '\U'` で止まる。
- 日本語の Windows では `CXXFLAGS=/utf-8` を付けて configure する（無いと C4819 が出る）。
- **AVX2 のある CPU が要る**（9.0.0 のビルドは AVX まで）。AVX2 で MSVC 14.52 のコード生成の
  不具合を踏む（[pitfalls.md](pitfalls.md) の `std::array` の項）。
- 確認: 見本 26 シーンのバッチを 9.0.0 と 10.0.0 で比べ、全部が正常終了・ステップ数が同じ。時系列の
  差は、値がほぼ 0 の列（丸めの範囲）を除いて振れ幅の 5 % 以内。

**MSVC は `/MP`（.cpp の並列コンパイル）付き**（CMakeLists.txt の `/utf-8` の隣）。Visual Studio の
ジェネレータは無いと 1 プロジェクトの .cpp を 1 本ずつ順に回す。28 スレッドの機械で全部の作り直しが
444 秒 → 60 秒。

**CRT は全体で /MD（動的）に統一**すること。Filament は CRT ごとに別ライブラリ
（`lib/x86_64/{md,mdd,mt,mtd}`）を同梱し、GStreamer 公式ビルドも /MD 前提。Chrono 側の
`CH_USE_MSVC_STATIC_RUNTIME` は **必ずOFF**。ここが食い違うと `std::ios_base::good` の重複定義
（LNK2005）や `type_info::vftable` の未解決になる。WizEngine 側は
`-DWIZ_MSVC_STATIC_RUNTIME=ON/OFF` で明示指定でき、Filament の参照先も自動で追従する。
CRT を変えたときは build フォルダを削除してから再 configure。

物理バックエンドの選択は2段構え。
1. CMake `-DWIZ_USE_MULTICORE=ON`（既定 OFF）… Multicore モジュールを**リンクして使える
   状態にする**だけ。`find_package(Chrono COMPONENTS Multicore)` になる。
2. config.json の `physics.backend`（`core` / `multicore`、既定 core）…
   **シーンが何も要求しないときの系**。実際には Scene が文書の中身で選ぶ
   （Core 専用機能 → Core、ソフトボディ / `physics.multicoreMinBodies` 以上 → Multicore。
   上の「Chrono の B 群」の章）。
CMake が OFF なら Multicore を選ぶ条件でも Core のまま（起動時にメッセージ）。Multicore は `ChSystemMulticoreNSC`＋APGD で設定は
`GetSettings()` 経由。**スリープ非対応**なので `asleep` は 0 のまま。起動ログとブラウザの
計測表示に `engine core|multicore` が出る。

Chrono::Multicore（大量剛体の並列化）を使う場合の Chrono 側設定:
`CH_ENABLE_MODULE_MULTICORE=ON` ＋ `blaze_INCLUDE_DIR` ＋ `Thrust_ROOT`。Thrust は OpenMP
バックエンドで使うので GPU 不要。Chrono 本体（`third_parties/chrono` = 10.0.0）・
Eigen（`third_parties/eigen` = 3.4.0）・Blaze（`third_parties/blaze` = v3.8.2）・
Thrust（`third_parties/thrust` = 1.17.2）はサブモジュールで取得できる
（Thrust は入れ子の cub を含むので `git submodule update --init --recursive`）。
`EIGEN3_INCLUDE_DIR` / `blaze_INCLUDE_DIR` / `Thrust_ROOT` は各サブモジュールの
ルートを指す（Chrono 9 までの `Blaze_ROOT_DIR` / `Thrust_DIR` は効かない）。

LuaJIT（ノード式の実行エンジン、上の「ノード式」の章）も `third_parties/luajit`
のサブモジュール。cpp-httplib / nlohmann/json / cgltf / stb は **`third_parties/` の git サブモジュール**
（`git clone --recursive` または `git submodule update --init` で取得。
`.gitmodules` は shallow 指定＝nlohmann/json の巨大な履歴を引かない）。
サブモジュール未取得のクローンでもビルドが止まらないよう、無いものは従来どおり
**単一ヘッダを configure 時にダウンロード**して `build/_deps/single-include/` に置く
フォールバックが残る。オフライン環境ではサブモジュールを取得しておくか、
ヘッダを手動配置すればよい。

受信側:
```bash
gst-launch-1.0 udpsrc port=5000 \
  caps="application/x-rtp, media=video, encoding-name=H264, payload=96" ! \
  rtph264depay ! avdec_h264 ! videoconvert ! autovideosink sync=false
```

配管だけの検証: サーバー役を `videotestsrc ! videoconvert ! x264enc
tune=zerolatency ! rtph264pay ! udpsink host=127.0.0.1 port=5000` に置き換える。
