# XR ビューア（Steam Frame / Quest / Pico のスタンドアロン。`src/xrviewer/` + `xrviewer/` + `android/`）

[Steam Frame のビルドと転送](#steam-frame) / [Android 版の手順](../../android/README.md)

PC 無しで HMD の上で動かすための殻。2 つの版がある:
- **エンジン版**（Android と PC の既定。`src/xrviewer/EngineApp.cpp`）: 本体と同じ **Scene + Chrono（Core）**。
  `addEngineComponents`（`src/app/EngineComponents.{h,cpp}` = 本体の main と共用の係の登録。係を
  足したらここに 1 行）・`runPhysicsLoop`（`src/app/PhysicsLoop.{h,cpp}` = 本体と共用の物理の
  スレッド。壁時計駆動の固定タイムステップ・例外の受け皿）で、物理・制御器・イベント・布・
  パーティクル・流体の水面・プレハブ・車両を本体と同じく回す。`SceneSystemConfig` は
  エディタ無し・シミュレート固定・休止なし・Core。見るカメラは `Scene::ensureHmdCamera`
  （OpenXR でも画面モードでも）。OpenXR のループは main.cpp の xr モードから配信・ブラウザ・
  ミラーの窓・音を除いたもの（頭・コントローラ・手の掴み / テレポート・UI の板の可視 =
  カメラをビュー 0 へ当てて `setXrUiView(0)`）。INPUT のスレッドは無いので、`postCommand` の
  コマンドは描画のループが `dispatchCommand` へ流す。5 秒ごとのログに fps・物理の Hz と実時間比・
  布の振れ。AutoGenComponent（HTTP）・AppConfig（config.json、autogen を引く）・streaming/（PC の
  音の 2 ファイルを除く）は入れない。**音**: 本体と同じ `audio::AudioClipCache` + `AudioOutput`（耳は
  1 つ = スロット 0、耳 = 見ているカメラで HMD なら `setHmdHead` の頭、映像の遅れ 0）を、出口
  `src/xrviewer/AudioDevice.h` へ: Android = **AAudio**（`AudioDeviceAAudio.cpp`。48 kHz・ステレオ・
  int16・共有・低遅延のデータのコールバック。AudioOutput のブロックを 1 本の書き手・1 本の読み手の
  リングバッファで渡し、30 ms 溜めてから鳴らす・150 ms を超えたら 50 ms まで捨てる = デバイスの
  時計とのずれを吸収、外れた（DISCONNECTED）ら次の push で開き直す、一時停止の溜まりはコールバックが
  捨てる = requestPause は非同期）、PC = 本体の `streaming::AudioPlayer`（`AudioDeviceGst.cpp`、
  GStreamer が pkg-config で見つかれば。WAV 以外の読み手 `decodeAudioFileGst` も）、無ければ音なし
  （`AudioDeviceNone.cpp`）。Android の窓が無い間・HMD のセッションが止まっている間は止める
  （`setPaused`）。Android で読める音は WAV だけ。**画面モードは Filament が「飛ばせ」と言ったら
  2 ms 待つ**: すぐ回り直すと applyToRenderer が毎回バッファの更新（線・粒子・UI）をドライバへ積み、
  1 秒に数万回まわってドライバのスレッドが追いつかず、PC で 1〜3 fps になった（待つと 165 fps）。
- **物理なしの版**（`CHARON_XRVIEWER_ENGINE=OFF`、または Chrono が見つからないとき）:
  シーン文書を設計の姿勢のまま Renderer に置き（`ViewerScene`。ボディの形・プレハブの部品・
  地面・ライト・環境光・`<visual>`。テレイン・水・流体・布・ソフトボディ・車両の暗黙の車輪・
  ケーブル・パーティクル・UI・音は描かずログに件数）、OpenXR のループ（`XrViewerApp`）で
  両目を描く。Scene も Chrono も使わないので、`scene/SceneMath.h`（PhysicsWorld.h を引く）の式は
  Filament の行列で書き直してある。どちらの版も入口の口は同じ `xrviewer::run(Options)`
  （`XrViewerApp.h`）= android_main / main_desktop は版を知らない。
- **ビルドは本体と別の CMake**（`xrviewer/CMakeLists.txt`。GStreamer・LuaJIT・OpenSSL 無し。
  エンジン版は本体のソースの一覧 `cmake/CharonSources.cmake` を include して、配信・AI・起動設定を
  除いた一覧をそのまま使う = ファイルを足したら CharonSources.cmake に 1 行で両方に入る。Chrono は
  `CHARON_CHRONO_ROOT`（既定 `third_parties/chrono-android-install`）の include と
  `libChrono_core.a` を直接つなぐ = Chrono の ChronoConfig.cmake はクロスビルドでライブラリの
  場所を返さない。PC は本体と同じ `third_parties/chrono-install` を ChronoConfig.cmake で読み
  （`CHRONO_TARGETS` をつなぎ、DLL を exe の隣へ写す。本体と共用の `cmake/ChronoTargets.cmake`）。
  `CHARON_XRVIEWER_ENGINE` の既定は「Chrono がある」）を PC と Android で共用: PC は `CharonXrViewer.exe [シーン] [--check]`（PC の OpenXR
  ランタイム = Air Link などで同じ描画を確かめる。`--check` = OpenXR 無しでシーンを読むだけ）、
  Android は `libcharonxr.so`（NativeActivity、`android/app/src/main/cpp/android_main.cpp`、
  Gradle は `android/`）。マテリアルは PC 版が `-a all -p all`（PC + モバイル）で作り、
  Android 版は assets/ を APK に入れず PC 版の `build-xrviewer/assets` を adb push で
  アプリの外部ファイル領域へ置く。手順は `android/README.md`。
- **Android のビルドの約束**: Android Gradle Plugin 9.5.0（Android Studio 2026.2 の Gradle 9.6。
  8.x は同期が `Project.exec` の NoSuchMethodError で止まる）・compileSdk 37（Java のコードは
  無いので手元の版）・targetSdk 32（Quest の要件）・**NDK は Filament の Android 版を作った版と
  同じ 30.0.16248370**（Filament のソースの `build/common/versions` の GITHUB_NDK_VERSION。古い
  NDK の libc++ には Filament が呼ぶ `__hash_memory` が無くリンクで止まる。Filament の版を
  上げたら合わせる）。Filament 1.81.2 の Android 版の配布物は `utils/api_level.h` が抜けているので
  `xrviewer/CMakeLists.txt` がビルドフォルダに作る。Filament は RTTI 無しで作られているので、
  `VulkanPlatformAndroid` を継ぐ `OpenXrSession.cpp` だけ Android では `-fno-rtti`。
- **Android 用の Chrono 10.0.0**は `android/build-chrono-android.ps1`（`-Download` でソースのアーカイブを
  取る）が `third_parties/chrono-src-10.0.0/` → `chrono-android-install/` へ作る（どれも .gitignore）。
  静的・Ninja・NDK の toolchain・arm64-v8a・android-29・c++_shared、OpenMP / SIMD / MPI / TBB /
  デモ無し = Core + FEA だけ（Multicore が無い = 流体粒子は作れない）。ソースへの手直し 3 つ:
  空の `data/`（Chrono の CMake が必ず写す）、HACD の `hacdMicroAllocator.h` に `__ANDROID__`、
  **内蔵のプロファイラを切る（`ChProfiler.h` の `CH_NO_PROFILE`）** = `ChProfileManager` は大域の
  状態を持ちスレッドに対して安全でない。布は布ごとの別の `ChSystemSMC` をワーカースレッドで解くので、
  主の系の衝突判定と同時に `Start_Profile` を呼んで落ちた（スマホの earthquake で約 11 秒後に
  SIGSEGV）。**Windows の本体の Chrono（`third_parties/chrono-install`）はプロファイラが入ったまま** =
  同じ競合が潜んでいる（Windows では落ちたことはない）。
- **Android で clang に合わせた手直し**: `CameraObject::setXr` の既定引数 `XrDesign{}` を別の口に
  （clang は既定値付きのメンバを持つ入れ子の型を、外側のクラスの定義の中では使わせない）、
  `core/CpuAffinity.cpp` は bionic に無い `pthread_setaffinity_np` の代わりに `sched_setaffinity(0, …)`、
  `core/Versions.cpp` は GStreamer / httplib のヘッダが無ければその版を出さない（`__has_include`）。
- **共通の手直し**: `core/Log.cpp` は Android で logcat（タグ "Charon"）へ。`OpenXrSession` は
  Android でローダーの初期化（`xrInitializeLoaderKHR`、JavaVM / Activity は
  `Session::setAndroidContext`）・`XR_KHR_android_create_instance`・`VulkanPlatformAndroid` を
  継いだ platform、任意の拡張 `XR_BD_controller_interaction` があれば Pico 4 のコントローラの
  バインディング（本体の xr モードにも効く）。
- **画面モード**（`runScreen`）: OpenXR が使えない（スマホ・HMD の無い PC）か `forceScreen`
  （PC は `--screen`、Android は intent の `-e screen 1`）なら、呼び手の窓（`Options::screen`。
  Android は ANativeWindow、Windows は HWND）へ 1 枚描く。描く口は目と同じ `addXrEye`（既定の
  platform なら窓を渡せる）+ `renderXrEye`（画角を視野の角度にして渡す。`honorSkip = true` で
  Filament の「飛ばせ」に従う = 従わないと FrameInfo の予定表があふれた）。窓が替わる・大きさが
  変わると作り直し、Android の `APP_CMD_TERM_WINDOW` は `Screen::releaseNow` でその場で壊す
  （戻ると窓が消える）。操作はスマホ = 画面に描いた**スティック 2 本**（左下 = 移動、右下 = 回転）に
  触れた指はそのスティック、それ以外の所は**物の上で触れたら掴む**（指を動かした先へ引き、離すと
  放す = イベントアセット `pickup_touch`）・何も無い所に触れても何もしない（見回しは回転のスティック
  だけ。空振りのドラッグで見回すと、掴もうとした指がずれて画面が動いてしまうため外した）、PC の窓 = 左ドラッグ（物の上なら掴む = `pickup`、空振りは何もしない）・右ドラッグ（見回す。窓が
  `ScreenInput::lookDx / lookDy` に入れる）・WASD。
  入力は `ScreenInput::pointers`（押す / 動かす / 離す、窓の px、`touch`）で、エンジン版の
  `ScreenGrab`（EngineApp.cpp）が押した瞬間に `pick` を `dispatchCommand` し、選択が立てばその指を
  掴み（`drag` / `release`）、立たなければ何もしない（掴めるのは同時に 1 本）。座標は画面モードの
  視野（kScreenFovDeg・窓の縦横比）のレイが `Scene::cameraRay`（Renderer の主のビューの視野と
  縦横比）と同じ向きになる値へ直して渡す。物理なしの版は押す / 動かす / 離すを使わない（見回しは回転スティックと右ドラッグだけ）。
  **スティックはテスト UI として画面に描く**: 置き場所は Android の殻の `stickLayout`（台座の半径 =
  短い辺の 12%、中心は下の角から半径の 2 倍、台座の 1.3 倍の内で触れた指がそのスティック = 1 本に
  指 1 本）。値は `ScreenInput` の moveX / moveZ / run（移動。台座の 1.6 倍より遠くへずらすと走る）と
  turnX / turnY（回転。ビューアが速さとして積分する = `ScreenTestUi.h` の `stickLook`、倒しきりで
  yaw 2.2 rad/s・pitch 1.4 rad/s、2 乗で効かせる）。見た目は `ScreenInput::moveStick / turnStick`
  → `ScreenTestUi.h` の `screenStickDiscs`（1 か所）→ `Renderer::setScreenDiscs`（`RendererScreenDiscs.cpp`。
  目のビューの一番上 = 暗転より手前に、窓の px の直交投影で円・輪を重ねる。fade.mat の材質
  インスタンスを円ごとに 1 つ、重なりは blendOrder）: 指が無ければ薄い目印、触れたら台座が濃く
  なり指につまみ（移動 = 白、回転 = 水色）、移動は走る距離の外の輪、越えて走っている間は輪と
  つまみが橙。PC の窓と HMD には描かない。確認（スマホ・default）: 2 本の目印、移動を倒すと前へ
  歩く・越えると橙で走る、回転を右へ倒すと右を向き続ける、離すと目印へ戻る、スティックの外
  （画面の左側の球）を触ると掴める。Android では Renderer が既定の GLES ではなく Vulkan を選ぶ
  （`Renderer.cpp` の `__ANDROID__`）。スマホの窓は全画面でカメラの切り欠きの側まで使う（テーマ
  `CharonFullscreen` = `res/values/styles.xml` の `windowLayoutInDisplayCutoutMode=shortEdges`。既定では
  横向きの窓が切り欠きの外に置かれて片側に黒い帯が出た）、動いている間は画面を消さない
  （`AWINDOW_FLAG_KEEP_SCREEN_ON`）。スマホで HMD より先に Filament の Android 版・Vulkan・
  マテリアル・アセットを確かめるため。
- **方針**: 重いシーンはそのまま遅くなる（エンジンが画質を自動で落とさない = 性能はシーン設計
  の責任）。ただし Android のイベント処理は止めない（`Options::pump` を毎フレーム）。
- **確認**: PC 版のビルド・`--check` で xr_gallery（74 ボディ・形 48・モデル 55）/ default /
  photoreal / splat が読める・HMD 無しで `XR_ERROR_FORM_FACTOR_UNAVAILABLE` → 画面モードの窓に
  xr_gallery が描ける・`--screen` で splat が 145〜164 fps・窓を閉じて正常に終わる。本体の
  CharonCore も同じ変更でビルドが通る。Android 版の APK（libcharonxr.so・libopenxr_loader.so・
  libc++_shared.so、約 10 MB）がコマンドラインの `gradlew assembleDebug` で作れる。スマホ（AQUOS
  A401SH・Android 16・Adreno・Vulkan 1.3）で、OpenXR のランタイムが無い（XrResult -51）→ 画面モードへ
  切り替わる・assets が無いと理由を出して終わる・xr_gallery が 2244 × 1080 で 80〜105 fps で描ける
  （モデル・テクスチャ・影・空の HDR）まで確認。**エンジン版**: APK 約 28 MB。スマホの画面モードで
  earthquake（ボディ 102・接触 約 700・布 8 枚）の部屋が揺れ、家具が滑る・倒れる、カーテンが揺れる
  （振れの最大 0.45 m、布の失敗 0）、数分回して落ちない。物理は実時間の 0.45〜1.0 倍（物理の
  スレッドが 1 コアを使い切る = シーン設計の責任の範囲）、描画 11〜30 fps。共通化の後の Windows の
  本体も Window モードで earthquake が物理 99 Hz・実時間 1.00 倍・60 fps。**タッチ操作の手触り、
  PC 版を HMD で見る確認、Quest / Pico の実機（エンジン版の手・UI の板も）は未**。
- **確認（音と PC のエンジン版）**: PC 版の `--screen` で earthquake が 165 fps・物理 実時間 1.0 倍・
  布の失敗 0、audio の見本で GStreamer の出口が開く。スマホで AAudio が 48 kHz・ステレオ・int16
  （burst 192）で開き、再生中は Android の再生の一覧で started、earthquake を音つきで回して落ちない。
  スマホのスピーカーで audio の見本が鳴ることを耳で確認。**定位・途切れの詳しい確認と、AAudio の
  開き直しは未**。
- **次の段**: Android の WAV 以外の音（NDK の AMediaExtractor / AMediaCodec）、assets の APK への同梱。

## Steam Frame

SteamOS 上で動く Linux ARM64 の実行ファイル `CharonXrViewer` を作る。Android SDK・APK は不要。
`CHARON_STEAM_FRAME=ON` ではエンジン版（Chrono Core + FEA）を必須にする。
描画は Vulkan、両眼と入力は SteamVR の OpenXR。ブラウザ・配信・エディタは含まない。

### ビルド

#### Windows から（クロスビルド）

WSL も Linux も要らない。リポジトリのルートの PowerShell で実行する。

```powershell
git submodule update --init --recursive
.\xrviewer\build-steam-frame.ps1 -Download   # 2 回目からは -Download なしでよい
```

必要なものは Android SDK の NDK 30.0.16248370 と CMake 3.22.1（Ninja）、Python 3、
`third_parties/filament-v1.81.2-windows`（`matc.exe`）。`-Download` は Filament の公式 ARM64 版が
無いときに取ってくる（約 74 MB）。順に次を行い、`build-steam-frame/` に出す。

- `steam_frame_files.py` が Debian 11（Sniper と同じ glibc 2.31）と LLVM 19 の libc++ の `.deb` を
  取り、SHA-256 を確かめて `sysroot/` に組む。版とハッシュはこのファイルの `PACKAGES`。
  Debian の物は配布元から消えても snapshot.debian.org から取る（LLVM の物に予備は無い）。
- NDK の Clang と `steam-frame-toolchain.cmake` で Chrono とビューアをビルドする。
- `package/`（転送するフォルダ）と、実行権限を付けた同じ中身の `steam-frame.tar.gz` を作る。
  Windows のフォルダは実行権限を持てないので、`package/` から移して起動できないときは
  実機で `chmod +x CharonXrViewer` するか `tar.gz` を使う。

GStreamer は入れていないので**音は出ない**。実行ファイルは Windows では動かせず、スクリプトが
確かめるのは ARM64 用にリンクできたことと同梱物まで。

**確認**（2026-12-31、Chrono 10.0.0）: 何も無い状態から 205 秒、変更なしの 2 回目は 21 秒で完了。
必要な共有ライブラリと glibc の版（2.30 以上）は 12/29 の配布物と同じ。**実機での起動は未**。

#### Linux ARM64 で

ビルド用の **Linux ARM64 環境**で、リポジトリのルートから実行する。
実機と互換性のある glibc とシステムライブラリを使うこと。対象は
[Steam Linux Runtime 3.0 ARM64 (Sniper)](https://partner.steamgames.com/doc/steamhardware/steamframe/loadgames)。
`build-steam-frame.sh` を Windows や Linux x86_64 で実行すると、別の CPU 用の成果物を作らずに終了する。

必要なものは Bash、Git、CMake 3.22.1 以上、Ninja、Python 3、binutils、Clang と libc++ /
libc++abi（静的ライブラリを含む、17 以上）、X11 / XCB の開発用ヘッダー。
[Filament の Linux ビルド要件](https://github.com/google/filament/blob/v1.81.2/BUILDING.md)も参照。
音を出す場合は ARM64 の pkg-config 用に `gstreamer-1.0` と `gstreamer-app-1.0` の開発パッケージ、
実行先に対応するライブラリと音声出力プラグインが必要。検出できなければ音なしでビルドする。

```bash
# 初回のみ。Filament の配布済み Linux x86_64 版は使用しない。
git submodule update --init --recursive
git clone --depth 1 --branch v1.81.2 https://github.com/google/filament.git third_parties/filament-1.81.2

bash xrviewer/build-steam-frame.sh
```

`CC=clang-18 CXX=clang++-18` のようにコンパイラを指定できる。並列数は
`CMAKE_BUILD_PARALLEL_LEVEL`（既定 4）。ソースの場所は `FILAMENT_SRC` と `CHRONO_SRC`
（既定は上記の Filament と `third_parties/chrono` の 10.0.0）で変更できる。
スクリプトは `build-steam-frame/` に Filament（Vulkan・matc）、Chrono（静的・
`CH_NO_PROFILE=1`・OpenMP なし）、ビューアと OpenXR ローダーの順に Release でビルドする。
既存の Windows / Android 用のライブラリは使わない。

**Filament の公式 ARM64 版を使う場合**は、上の `git clone` を省略し、
[v1.81.2 のリリース](https://github.com/google/filament/releases/tag/v1.81.2)の
`filament-v1.81.2-arm-linux.tgz` を `third_parties/filament-v1.81.2-arm-linux/` に展開する。
`FILAMENT_ROOT="$PWD/third_parties/filament-v1.81.2-arm-linux/filament" bash xrviewer/build-steam-frame.sh`
で Filament の再構築を省ける。同梱の `matc` がビルド環境で動かない場合は `MATC` に同じ版の
実行可能なものを指定する。公式配布版は WebGPU のライブラリと libX11 もリンクする。
glibc 2.38 未満のヘッダーを使う場合、配布版が参照する C23 の `strto*` 4 種と `sscanf`
は `FilamentGlibcCompat.cpp` で従来の関数に渡す（C23 の `0b` と `%b` は非対応）。

**依存を準備済みの場合**は次のように直接構成できる。

```bash
cmake -S xrviewer -B build-steam-frame/viewer -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCHARON_STEAM_FRAME=ON -DFILAMENT_ROOT="$FILAMENT_ROOT" -DCHARON_CHRONO_ROOT="$CHARON_CHRONO_ROOT" \
  -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_CXX_FLAGS=-stdlib=libc++ \
  -DCMAKE_EXE_LINKER_FLAGS=-static-libstdc++ "-DCMAKE_CXX_STANDARD_LIBRARIES=-l:libc++.a -l:libc++abi.a"
cmake --build build-steam-frame/viewer --target CharonXrViewer
cmake --install build-steam-frame/viewer --prefix dist/steam-frame
```

Filament の `lib/aarch64` または `lib/arm64` と Chrono の `lib/libChrono_core.a` が必要。
C++ 標準ライブラリとリンク設定は依存と揃える（スクリプトの末尾を参照）。クロスビルドでは
Linux ARM64 用の `CMAKE_TOOLCHAIN_FILE` とホストで動く同じ版の `-DMATC=<matc のパス>` を指定する。
GStreamer を使うときは `PKG_CONFIG_LIBDIR` もターゲット用に設定する。

### 転送と確認

1. 最後に `Local Folder:` と表示されたフォルダ（Windows では `build-steam-frame/package/`、Linux では
   `build-steam-frame/package.XXXXXXXX/`、直接構成なら `dist/steam-frame/`）を使う。
   ELF64 AArch64 の実行ファイル、その隣の `assets/`（シーン・モデル・`.filamat` 等）と
   `THIRD_PARTY_NOTICES.md` が入る。`assets/confidential/`、`generated/`、`earthquake.xml`、
   マテリアルのソースは除く。ほかのローカル素材も入るので、転送前に中身を確認する。
2. Steam Frame の Settings → System → Developer Mode を有効にし、
   Settings → Developer → Pair new host から PC の SteamOS Devkit Client とペアリングする。
3. Title Upload で **Local Folder** に上記フォルダ、**Start Command** に `CharonXrViewer`、
   **Runtime** に `Steam Linux Runtime 3.0 ARM64 (Sniper)` を指定し、Upload → Start。
   PC 経由でファイルを移す場合は実行権限を維持する。
4. 既定の `xr_gallery` で両眼・頭と左右のコントローラの追従、左スティック移動と押し込みで走る操作、右スティック旋回、
   握りボタンの掴み、トリガーのテレポートを確認する。
   [Steam Frame の入力](https://partner.steamgames.com/doc/steamhardware/steamframe/input)は
   `XR_VALVE_frame_controller_interaction` があれば `/interaction_profiles/valve/frame_controller_valve`
   を提案する。拡張が無いときにも Oculus Touch 等の既存の割り当てを提案する。

Steam Frame 版では **起動引数なしで左右の実機モデルを優先** する。SteamVR が OpenXR 経由で
渡す GLB を直接読み、スティックやボタンをランタイムが返す部品ごとの姿勢で動かす。
部品の姿勢が無効なら、左右のスティック、右 A/B/X/Y、左の十字キー、トリガー、握りボタン、
バンパー、View/Menu を OpenXR の操作値から動かす。Touch 互換では区別できないボタンがある。
トリガーと握りボタンは押し込み量に追従し、最後のクリックでさらに沈む。連続値を取得できない
場合はクリックのみを反映する。掴み・テレポートの判定は従来どおり。
暗い場所でも見分けやすいように実機モデルだけを明るくする。モデルの取得・
読み込み・追跡ができない手には同梱モデル（`assets/models/xr/generic_controller.glb`）を使う。
Steam ライブラリの **Devkit Game:（タイトル名）→ プロパティ → 起動オプション** で
`--generic-controllers` を指定すると同梱モデルに固定する。空欄または `--runtime-controllers` で既定に戻る。
ログの `controller display (left)` / `(right)` で、`EXT/frame`（実機モデル）、`generic/grip`（汎用・握り）、
`generic/aim`（照準で代用）、`hidden`（非表示）と各姿勢の有無を確認できる。`controller parts` は
表示開始時に GLB のノードと一致した部品の数と、有効な姿勢を受け取った部品の数を出す。
`controller nodes` は実際の部品名、`controller input motion` は姿勢が無効な部品を入力で
初めて動かしたときの名前（左右それぞれスティックとそれ以外で 1 回ずつ）。
`controller analog` はトリガーと握りの中間値を初めて読んだときに手と部品ごとに記録する。
`--check-controllers` は [HMD なしの描画テスト](xr-camera.md) を実行して終了する。

Vulkan の使える Linux ARM64 環境では `./CharonXrViewer xr_gallery --check` で OpenXR を起動せず
読み込みを検査できる。Linux 版に画面モードの窓は無く、通常起動には OpenXR ランタイムと HMD が必要。
シーンだけを更新するときは `cmake --install build-steam-frame/viewer --component SteamFrameAssets
--prefix <転送フォルダ>`。削除したファイルは残るため、配布前には新しいフォルダに作り直す。
