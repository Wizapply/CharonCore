# XR ビューア（Quest / Pico のスタンドアロン。`src/xrviewer/` + `xrviewer/` + `android/`）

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
  `libChronoEngine.a` を直接つなぐ = Chrono の chrono-config.cmake はクロスビルドでライブラリの
  場所を返さない。PC は本体と同じ `third_parties/chrono-install` を chrono-config.cmake で読み
  （CHRONO_CXX_FLAGS / LINKER_FLAGS も本体と同じく当て、CHRONO_DLL_NAMES の DLL を exe の隣へ写す）。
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
- **Android 用の Chrono 9.0.0**は `android/build-chrono-android.ps1`（`-Download` でソースのアーカイブを
  取る）が `third_parties/chrono-src-9.0.0/` → `chrono-android-install/` へ作る（どれも .gitignore）。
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
