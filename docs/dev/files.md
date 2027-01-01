# ファイル

**`src/` は担当ごとのフォルダに分かれ、`src/` が include のルート**
（`#include "core/Log.h"` のようにフォルダ名から書く。同じフォルダでも省略しない）:

```
src/
  main.cpp       起動・引数解析・2 スレッドのループ
  core/          Log, AssetError, Versions, Stats, CpuAffinity, PortScan, FileBytes（ファイルの
                 読み書き）, Trash（ごみ箱へ移す）, Xml（依存の無い XML DOM）, XmlWarnings,
                 Json（型を信じない取り出し）, SafeName / AssetFileRule（名前とパスの関所）,
                 SceneLimits, Clamp, Clock, Ascii, MathConstants（kPi）, Hex / HexColor /
                 ColorText, Guid, Utf8, Vec3d, KeyName / PadState（キーとゲームパッドの名前・状態）, GltfClips（glTF のクリップの長さ・トラック。物理と描画が
                 共用）, NearestName（エンジン非依存の土台。どの層からも
                 使える小さな部品はここに 1 つだけ置く）
  physics/       PhysicsWorld（Chrono の窓口。実装は PhysicsWorld*.cpp と、担当ごとの部品 =
                 PhysicsSystem, BodyFactory, BodyRegistry, BodyMotion, BodyLoads, Joints /
                 JointsManual, Cables, ColliderLines, ContactMaterials, ContactReport, SoftBodies, Sleeping,
                 GravityOverride, VelocityDamping, StaticPairs, TerrainContact, ModalAnalysis,
                 Diagnostics。入れ物は PhysicsParts.h、Chrono の版の差は ChronoCompat.h）,
                 MeshCollision（glTF / スプラットの凸包）, ModelImport（URDF 等の取込）, PhysicsTuning,
                 ShaftNetworks（1D シャフト網 = AT の駆動系）, FluidParticles（Multicore の流体粒子）,
                 ClothSim（布 1 枚を Chrono の FEA のシェルで解く。主の系とは別の系）
  render/        Renderer（Filament）, GltfLoader, GltfPlayback（モーションの再生とつなぎ）, EnvironmentLoader, ImageLoader,
                 SplatRenderer（ガウシアンスプラッティングの描画 = 深度の前パス・重ね描き・合成）
  splat/         ガウシアンスプラッティングの純粋な計算（3DGS の .ply の読み込み = SplatCloud、
                 並べ替えと球面調和の色 = SplatSort。Chrono も Filament も知らない）
  streaming/     HttpServer, WebRtcStreamer（映像 + Opus の音声）, VideoStreamer（GStreamer）,
                 CursorHider（全画面の窓で動かさないマウスカーソルを消す）,
                 X11Window（Linux の Window モードの窓をモニターへ動かす・全画面にする）,
                 AudioDecode（WAV 以外の音のファイルを GStreamer で復号）,
                 AudioPlayer（Window / OpenXR モードの音をこのマシンの音声デバイスへ出す）
  xr/           XR カメラ（一人称のリグ）の設計値と移動の計算（XrTypes / XrRig。純粋）と
                 手の値型（XrHand）
  openxr/        OpenXR モードの係（OpenXrSession: ランタイム・HMD・セッション・目の
                 スワップチェーン・コントローラと、Filament の Vulkan の platform の差し替え。
                 OpenXrRenderModels: ランタイムがくれるコントローラの本物のモデル）
  xrviewer/      XR ビューア（物理なしでシーン文書を描いて HMD へ。Quest / Pico の
                 スタンドアロンの第 1 段。ビルドはリポジトリ直下の xrviewer/CMakeLists.txt、
                 Android の殻は android/）
  audio/         オーディオの純粋な計算（AudioFrame・AudioClip = PCM と WAV・別スレッドの
                 読み込み、AudioMixer = 2D / 3D の混ぜ合わせ、AudioOutput = 音声のスレッド。
                 Chrono も Filament も GStreamer も知らない）
  document/      EditorTypes, SceneDocument, XmlValues, AudioTypes, ClothTypes, FluidTypes / FluidXml
                 （シーン文書。エンジン非依存。XML の DOM そのものは core/Xml）
  scene/         Scene（Scene.cpp / SceneEdit.cpp / SceneEvents.cpp /
                 SceneSerialize.cpp / SceneFluid.cpp / SceneAudio.cpp / SceneXr.cpp / SceneXrHands.cpp /
                 SceneXrUi.cpp（手のレイで UI の板を押す）/ SceneUiPlane.cpp（板の置き方）/
                 SceneSwitch.cpp（イベントでのシーンの切り替え）/
                 SceneAnimation.cpp（イベントでのモーションの切り替えと終わり）/
                 SceneTouch.cpp（触れたトリガーの判定）/ SceneInput.cpp（キー・ゲームパッド・HMD のボタンの受け渡しと、そのトリガー・アプリの操作）/
                 SceneLibrary.cpp / SceneTerrain*.cpp / SceneUi*.cpp + 私的ヘッダ
                 SceneInternal.h）, SceneConfig,
                 EditorState, GameObject, CameraObject, BoxController,
                 SceneComponent, PrefabDefaults, PrefabFrame, SceneMath,
                 MathBridge, RenderBridge, SoftLattice,
                 LibraryFlow / LibraryStatus / SharedAssetFile（グローバルアセットの共用・読込・
                 削除の流れと置き場）, AssetUpload（アセットの取込の振り分け）,
                 TableImport（時系列の表の CSV を確かめて替える）,
                 UiState / UiOps / UiJson / UiFiles / UiLibraryOps（UI の設計値の持ち主と編集）,
                 UiHit（板・overlay のボタンの当たり。マウスと手のレイが共用）
  components/    EditorComponent, GizmoComponent, DebugMarksComponent, PhysicsControlComponent,
                 StreamControlComponent, VehicleComponent, PrefabComponent,
                 AutoGenComponent, ControlComponent, EffectsComponent（パーティクル）,
                 ClothComponent（布をワーカースレッドで解いて描く）,
                 SharedMemoryComponent（共有メモリを作り、物の状態を毎パス公開する）,
                 AtDriveline（AT を Chrono のシャフト網として組む係）,
                 NodeBeamComponent（ノード＆ビーム構造の積分・反力・flexbody と構造編集の描画）,
                 SoftTireComponent（車輪の剛体のソフトタイヤ = 車両のソフトタイヤを剛体の車輪に付けて
                 ワーカースレッドで解いて描く）,
                 FluidComponent（水面の浮力・抗力と、水面・流体粒子の描画）,
                 TerrainComponent（テレインの筆の受け口とカーソル）, ScatterComponent（テレインの
                 散布物の描画）, UiInputComponent / UiPointerInput（UI の選択・編集・ボタン）,
                 UiRenderComponent / UiSelectionFrame（Canvas と選択枠の描画）
  app/           起動設定（config.json の読み込み = AppConfig）、OS のファイル選択ダイアログ（FileDialog）、窓モードのゲームパッド（PadInput）、物理のスレッドのループ（PhysicsLoop）と
                 エンジンの係の登録（EngineComponents。どちらも本体の main と XR ビューアが共用）
  autogen/       AI によるシーン自動構築（LLM の HTTP クライアント・指示文・
                 配置の後始末と、シミュレート中の操作 AI = SceneOperator。Chrono も
                 Filament も知らない）
  vehicle/       車両モデル（純粋な数値ライブラリ。tests/vehicle が使う）
  nodebeam/      ノード＆ビーム構造（汎用のソフトボディの網の型・XML・積分・flexbody・編集。純粋 =
                 flexbody の glTF の読み込みだけ cgltf）
  fluid/         流体の純粋な計算（水面の浮力・抗力・Gerstner 波と海のスペクトル = WaterForces、流体粒子の配置と
                 玉のメッシュ = FluidSeed、粒子をつないだ水の表面 = FluidSurface。
                 Chrono も Filament も知らない）
  transmission/  遊星歯車式 AT の構造・変速制御（TCU）・信号・XML（純粋。動力学は Chrono）
  formula/       計算式（ノード式）の検証・実行（C++ / LuaJIT）・XML・数式テキスト
  control/       制御器の信号名・センサの計算・雛形（純粋。ControlComponent が使う）
  shm/           共有メモリ（Windows / Linux）の並び・OS の窓口・表の読み書き（エンジンの他の
                 部分に依存しない = 外のプログラムも使える。samples/shm/）
  terrain/       テレインの高さ格子（HeightField の生成・問い合わせ・メッシュ化、.terrain の
                 読み書き = TerrainFile、assets/terrains/ の窓口 = TerrainLibrary、筆・散布・
                 取り消し・ハイトマップ。純粋）
  ui/            UI（Canvas）の文書の形・性質の表・矩形の解き方・四角形の組み立て・字のアトラス
                 （UiTypes / UiProps / UiValue / UiKinds / UiLayout / UiMesh / UiText / UiSdf /
                 FontAtlas / UiXml。純粋）
tests/           単体テスト（vehicle / softbody / document / terrain / ui。.gitignore 済みで
                 リポジトリには入っていない。置いてあれば -DWIZ_BUILD_TESTS=ON で本体からも回せる）
cmake/           LuaJIT.cmake（LuaJIT の検出・ビルド）、CharonSources.cmake（ソースの一覧 = 本体と XR
                 ビューアが include する。ファイルを足したらここに 1 行）
samples/         見本シーンの素材を作るもの（エンジンのビルド・実行には使わない）。
                 v6_engine/ = V6 の部品メッシュと環境光を作る Python（manifold3d + trimesh）
                 planetary_gear/ = 遊星歯車のインボリュート歯形の .glb を作る Python
                 double_wishbone/ = ダブルウィッシュボーンの見本シーン（XML）と部品の .glb を作る Python
                 rz34/ = RZ34 相当の走る車のシーン（V6 → AT → デフ → サス → タイヤ）と部品の .glb を作る Python
                 model3/ = Model 3 相当の電気自動車のシーン（電池 → 前後のモーター → サス → タイヤ）と部品の .glb を作る Python
                 hexapod/ = 6 軸モーションベース（スチュワートプラットフォーム）のシーンと部品の .glb を作る Python
                 simvr_massive/ = SIMVR MASSIVE のシーンと、CAD（IGES）から部品の .glb を作る Python、仕様表との照合
                 earthquake/ = 地震体験の見本（Unity のアセットパック → .glb とシーン文書、合成の
                 地震波形と揺れの音、室内の環境マップと窓の外の空を作る Python。モデルとシーンは
                 ライセンス品なので .gitignore）
                 ocean/ = 海の見本の空の環境マップ（assets/env/ocean_sky.hdr）を作る Python
                 audio/ = オーディオの見本クリップ（assets/audio/*.wav）を作る Python
                 xr_gallery/ = XR の見本（xr_gallery.xml）の床のテクスチャを作る Python
                 xr_controller/ = XR の手に描く汎用のコントローラの .glb を作る Python（標準ライブラリだけ）
                 splat/ = ガウシアンスプラッティングの見本の合成データ（assets/models/splat/*.ply）を作る Python
web/             ブラウザ UI（ビルド時に assets/web/ へコピー）
assets/          実行時に読むもの（materials / textures / scenes）
third_parties/   サブモジュール（Chrono, Eigen, Blaze, Thrust, LuaJIT, json, httplib, cgltf, stb,
                 openxr = OpenXR-SDK）と同梱の filament-bluevk（Filament の Vulkan / bluevk のヘッダ）
```

- **製品名・版番号・コードネームは `src/core/Versions.h` が唯一の定義**
  （`kProductName` = "Charon"、`kVersionMajor/Minor/Patch` = 1.0.0、
  `kCodename` = "WizEngine"。空にすれば表示されない）。CMake の
  `project(VERSION)` には持たせない（2 か所に書くと必ずずれる）。起動ログの
  1 行目（`Charon 1.0.0 "WizEngine"`）、`/stats` の `versions.Charon`（素の
  semver）と `versions.Codename`、ブラウザのサイド
  バー見出しと About 節（World タブ）がここから出る。ブラウザ側は
  `app.js` の `PRODUCT` が同じ名前を持つ（/stats のキー名を引くため）。
- **CPU コアの固定**（`src/core/CpuAffinity.{h,cpp}`、Windows / Linux 両対応）。設定は **config.json の `cpu`**（`physicsCores` "0-11" / `renderCores` "12-15" /
  `physicsThreads`）で、exe 引数（`--physics-cores` / `--render-cores` /
  `--physics-threads`、`--help` で一覧）でも上書きできる。**SceneConfig.h には置かない**（scene はユーザーが
  触るシーン内容、CPU 割り当ては実行環境の設定という分離）。exe 引数はモードの前後
  どこに書いてもよく、位置引数とは分けて解析される。Windows は `SetThreadAffinityMask` /
  `GetProcessAffinityMask`、Linux は `pthread_setaffinity_np` / `sched_getaffinity`。
  **Chrono::Multicore は OpenMP で解くので、呼び出し元スレッドを固定しても
  ワーカーは固定されない**（Windows では新規スレッドは"プロセスの"アフィニティを継承し、
  MSVC の OpenMP は 2.0 なので OMP_PLACES/OMP_PROC_BIND も使えない）。対策として
  `pinOpenMpWorkers()` が並列領域に入り**各ワーカー自身に 1 コアずつピンさせる**
  （`omp_set_dynamic(0)` で本数を固定）。呼ぶのは物理スレッド内・最初のステップ前。
  `SetNumThreads` はプール確保時に効くので `scene.build()` より前に設定。物理スレッドと
  描画スレッドはそれぞれ自分もピンする。OpenMP 無しビルドではメッセージを出して無効化。既存の外部アフィニティ（taskset /
  start /affinity）は `availableCores()` で尊重。失敗しても続行（性能の問題であって
  正しさの問題ではない）。
- `src/physics/PhysicsWorld.{h,cpp}` — 物理エンジン（Chrono）。重力・接触・材質の設定のみ。
  `addBox(...)` で剛体追加、`step` / `bodyTransform(id)` / `setBodyPose(id,...)`。
  エディタ用に `placeBody`（起こすための落下速度を与えない置き直し）、
  `setBodyFixed`、`disableBody`（削除相当。当たり判定を切って地面の下へ退避し、
  番号は残す。**Multicore では当たり判定のフラグを触らない** - その衝突系の
  `Remove()` は未実装で、Chrono 9 は "not yet implemented" を出して例外を
  投げるため。固定 + 退避だけで無効化する）、`setGravityY`、そして `addJoint` / `removeAllJoints` を持つ。
  **固定ボディには力を掛けない**（`applyForce` / `applyForceAtPoint` が
  `IsFixed` で弾き、`setBodyFixed(true)` は `ForceToRest` で速度も捨てる）:
  固定の物は位置を積分しないが足した速度は残り、**Multicore の接触拘束は
  固定ボディの速度も右辺に入れる**（= 動く床）ので、固定の台を掴んで毎
  ステップ速度を積むと、台は動かないまま上の物が全部押し出されて発散した。
  Core は非アクティブな変数を無視するので出ない（Chrono 9.0.0 の
  `ChConstraintTuple.h`）。掴み（GrabPull）は `bodyFixed` を見て引っぱり線
  ごと諦める。
  **ボディの追加は必ず `BodyRegistry::add` を通す**: Chrono 9 は衝突モデルを
  最初のステップ（`Initialize` → `BindAll`）でまとめて登録し、**それ以降に
  `AddBody` したボディは Core / Multicore とも衝突系へ渡さない**。
  `bindCollision` が衝突系の初期化済みを見て `BindItem` を呼ぶ
  （エディタで足した箱が床を抜ける・シーン読込で作り直した床に何も乗らない、
  の正体だった）。
  ジョイントの `Initialize` は Chrono 9 で `ChCoordsys` → `ChFrame` に変わった
  ので、この版から既にあるスリープ/速度と同じ SFINAE の書き方で両対応にしてある。
  NSC・Bullet・`make_shared` 整列。シーンの中身は持たない。
  スリープ（`setSleepingEnabled`）は Chrono 9 名（`SetSleepingAllowed` /
  `SetSleepTime` / `SetSleepMinLinVel` / `SetSleepMinAngVel`）を使用。旧名
  （`SetUseSleeping` / `SetSleepMinSpeed` / `SetSleepMinWvel`）にも自動で
  フォールバックする。眠ったボディは接触でしか起きないため、しきい値は既定より
  厳しめ（1.0s / 0.02 m/s / 0.02 rad/s）。リセット時は `wakeAll()`。
  **眠りの計時は起こすたびにやり直す**（`Sleeping::resetTimer`: 置き直し・固定
  解除・新規ボディ・`wakeAll`）。Chrono の `sleep_starttime`（protected）は
  「最後に速度がしきい値を超えた時刻」で `TrySleeping()` の中でしか更新され
  ず、`SetSleeping(false)` では戻らない。置き直して静止させた物（新規は 0）は
  これが前回の走行のままなので、最初のステップの `ManageSleepingBodies`
  （積分の前に走る）で `(now − starttime) > sleep_time` が成り立ち、宙に浮いた
  まま眠る（Core の実機で確認: シミュレート開始で一部の物がその場で止まる。
  Multicore は眠らないので出なかった）。直し方はしきい値を超える速度を一瞬
  与えて `TrySleeping()` を呼び、時刻を今にしてから速度を戻す（項目の時計
  `SetChTime` も系の時刻に合わせる: `Update()` でしか進まないため）。
- **フレーム読み戻しは非同期**（`Renderer::renderFrame`）。以前は `readPixels` の直後に
  `flushAndWait()` で完了を待っており、これが描画スレッドのストールになっていた。現在は
  ビューごとに**キャプチャバッファ 2 枚**を持ち、GPU が片方を埋めている間にもう片方を
  エンコーダへ渡す。完了フラグは `shared_ptr<atomic<bool>>` でコールバックと共有（遅延
  完了が解放済みメモリに触れないため）。未配信のバッファは `std::deque` で保持し**投入順に
  配信**（1 枚しか覚えないと 2 枚目以降が失われてストリームが止まる）。両方使用中の
  フレームは**待たずにスキップ**（CPU を止めるよりフレームを落とす方が良い）。
  代償は 1〜2 フレームの遅延。終了時は `finishPendingReadbacks()` で完了を待つ
  （main の join 後、HTTP 停止前）。
  なお GPU→CPU→GPU の往復自体は残っている（真のゼロコピーには Vulkan Video か AMF の
  インターop が必要）。
- **環境光（IBL）は実行時変換**。`assets/*.hdr` を `stbi_loadf` で読み、
  `IBLPrefilterContext`（`filament-iblprefilter` + `filament-generatePrefilterMipmap` を
  リンク）で equirect → キューブマップ → ラフネス mip 列を **GPU 上で生成**。cmgen と
  ビルド時変換は廃止したので、**HDR を差し替えても再ビルド不要**（再起動のみ）。
  irradiance は指定せず、Filament が反射マップの最下位 mip から導出する。**指定は
  シーン文書の `<environment hdr intensity>`**（worldbody 直下の単一要素。節を
  書かない文書は既定 = studio.hdr。`hdr=""` は環境マップ無し = 一様アンビエント、
  `Renderer::clearEnvironment`）。差し替えは重い（デコード + GPU プリフィルタ）ので
  Scene が desc + dirty で持ち、**applyToRenderer がロックの外で適用**する。
  読み込み失敗は `AssetError` だが、環境光はシーン文書の内容（手で書ける）なので
  **Scene が捕まえて警告に留める**（前の環境のまま続行 - 起動は止めない）。
  ローダは**先頭バイトから実際の形式を判定して報告**する（`.exr` を
  `.hdr` にリネームした場合などが一目で分かる）。幅 2048 超はボックスフィルタで縮小
  （8k は float 400MB になり確保に失敗しうる。平均で縮小＝太陽など小さく明るい光源の
  エネルギーを保つ）。ImageLoader.cpp の `STBI_ONLY_*` は
  **ホワイトリスト**なので `STBI_ONLY_HDR` が必須（無いと HDR デコーダが丸ごと
  コンパイルされず、正常な Radiance ファイルが "unknown image type" で弾かれる）。
  加えて stb は署名を `#?RADIANCE\n` と厳密一致で見るため、BOM・CRLF・CR のみの
  ヘッダはメモリ上で正規化してから再読み込みする（バイナリ開始位置が 1 バイトでも
  ずれると全ピクセルが壊れるので注意）。ミップ列は **`generateMipmaps()` を使わず自前で
  ボックスフィルタ生成してアップロード**する（`generateMipmaps` は
  GEN_MIPMAPPABLE/BLIT の usage を要求し、フラグ名と有無が Filament の版で変わる。
  地面テクスチャも同じ理由で自前生成）。**glTF は metallicFactor の既定が 1.0＝金属**で、金属は拡散反射を
  持たないため映り込む環境が無いと影部分が真っ黒になる。これが「glb によって真っ黒」の正体。
- `src/render/Renderer.{h,cpp}` — 描画エンジン（Filament, headless Vulkan）。下地（デバイス・
  カメラ・ライト2灯＋IBL・共有キューブメッシュ・マテリアル）のみ構築。中身は
  `addShape(ShapeMesh)` / `addGround(halfSize,color)` / `setCamera(eye,target)` で追加。
  箱・床とも lit（`shaded.mat`＝箱用 lit / `ground_lit.mat`＝床用）。箱は影を落とし
  受けもする（以前は unlit＋頂点カラーで焼き込み陰影だったため、転がると陰影が
  向きに追従せず不自然だった）。床の広さ・テクスチャ・タイル・色味は**シーン文書の
  `<ground>` が持ち**（stb_image で読み込み。sRGB、ミップマップは自前生成＝
  `generateMipmaps` はこの版で usage フラグ必須のため不可）、画像が無い・読めない
  ときはコード生成の市松模様に落として警告する。`addGround` は 2 回目以降の
  呼び出しで前の床を壊して作り直す＝シーン読込による実行時の差し替えに対応
  （Scene::syncGround が dirty を見て呼ぶ）。物理の床（`<ground size>` の半寸法）は
  物理スレッドが作り直す（`Scene::rebuildGroundBody`。ジョイントの「ワールド側」
  番号もここで更新）。readPixels で RGBA 取得。
  エディタ用に**実行時に増減できる形状スロット**（`addShape` / `removeShape`、
  箱と UV 球と円柱（車輪用、軸 X）、削除した番号は空きとして再利用）と**オブジェクトごとの色**
  （`setShapeColor` が初回にそのスロット専用のマテリアルインスタンスを作る。
  共有インスタンスを書き換えると全部の色が変わってしまうため）、
  **ジョイント線**（`setJointLineCount` / `setJointLine`、グラブ線と同じ
  「2頂点1本」の作りを使い回し）を持つ。glTF は `loadModel`（原型、同じ
  パスは 1 回だけ）+ `addModelInstance` / `releaseModelInstance`（実体）。
  gltfio は実体を 1 個だけ壊せないので、release は**スケール 0 で隠して
  同じモデルの空き番号として再利用**する。
- `src/render/GltfLoader.{h,cpp}` — glTF/GLB 読み込み（Filament の gltfio）。
  **「原型 + 実体」の 2 段**: `loadModel(path)` がファイルを 1 回だけ読んで
  モデル番号を返し（同じパスはキャッシュ）、`createInstance(model)` が実体を
  何個でも作る（メッシュ・マテリアル・テクスチャは原型と共有 =
  `createInstancedAsset` + `createInstance`）。`releaseInstance` はスケール 0 で
  隠して同じモデルの空きに回す（gltfio に実体を 1 個だけ壊す口が無いため）。
  gltfio は Renderer の外に漏らさない。シーン文書の `<asset><mesh/>` が
  そのままこの語彙で、どのモデルをどの剛体で使うかは XML が決める。CMake が
  gltfio のライブラリ（gltfio_core / uberarchive / dracodec / ktxreader / stb）を検出
  したときだけ有効（`WIZ_HAVE_GLTFIO`）。無いビルドでは loadModel が
  AssetError を投げ、Scene 側が球で描いて警告する。
  Filament 1.74〜1.81 Windows 版のライブラリ名は `uberz` ではなく **`uberzlib`**、また
  `shlwapi` のリンクが必要（`utils::Path`）。
  **アニメーション**は `clip(model, 名前)` → `createInstance(model, clip, モーフも使うか)` →
  `playInstance(実体, 動き, 切り替えの時刻, つなぎの秒数)`、毎フレームは姿勢を入れた後に `updateInstance(実体, 秒)`。
  再生とつなぎの本体は `GltfPlayback`（実体ごとに 1 つ。つなぎの方式は `prefab.md`）、クリップの長さ・トラック・
  モーフの値は自前の cgltf で読む `core/GltfClips`。gltfio 1.81.2 の癖への対処:
  - 空きを使い回すので、`releaseInstance` でノードの local・骨・モーフの重み・視錐台の判定を静止へ戻す。
  - gltfio は位置・回転・大きさを別に覚えていて（`TrsTransformManager`）、外から戻せない。一部だけ動かすクリップを
    流すと前のクリップの値が混ざるので、`applyAnimation` の後に、**クリップが動かさない成分を静止の値へ直す**。
    それには実体のノードと glTF のノード番号の対応が要る（`GltfPlayback::mapNodes`。木の大きさ・名前・静止の変換で
    合わせる）。対応が取れないモデルは、つながずに切り替え、前に動かしたトラックを次のクリップが全部上書きする
    空きだけを使い回す。
  - `applyAnimation` が入れるモーフの重みは最後に当てたクリップの値だけで、混ぜられない。つなぎの間は
    `GltfClips` で値を計算して入れる（gltfio と同じ補間の式）。
  - モーフの形は `loadResources` のときに在る実体にしか渡らないので、モーフを流す 2 個目からは
    **ファイルを読み直して**作る（頂点とテクスチャもその数だけ持つ）。読み直せなければ警告して骨だけ動かす。
  - 視錐台の判定は静止の形の箱なので、流している間は切る。長さ 0 のクリップは時刻が NaN になるので流さない。
- `src/render/ImageLoader.{h,cpp}` — stb_image で画像を RGBA8 として読む（PNG/JPEG/TGA/BMP）。
- `src/scene/Scene.h` + `src/scene/Scene*.cpp` — **シーンの実体管理**。実装は担当ごとに
  `Scene.cpp`（構築・ステップ・組み込みコンポーネント・描画への反映）・
  `SceneEdit.cpp`（エディタ操作）・`SceneEvents.cpp`（掴みとイベントグラフ）・
  `SceneSerialize.cpp`（文書との変換と `/scene` の JSON）に分かれ、共通の
  下準備（インクルード・小さな変換関数）は私的ヘッダ `SceneInternal.h`。オブジェクト
  （GameObject: 設計値 + 物理ID + 描画ID）・ライト・カメラ・メッシュアセット
  （`MeshAsset`: 文書の宣言 + Renderer のモデル番号 + 凸包のキャッシュ）を
  持ち、文書（SceneDocument）との相互変換・編集操作の適用・スレッド間の
  同期を行う。**マウスの掴み**（`pointerGrab` = 対象とカーソルの指す点、
  掴んだ時点の奥行きを覚える）と**引っぱり線**もここ: エディタの置き直しと
  イベントの引き寄せで同じ答えが要るため（動かすかどうかはイベントアセット
  次第）。**シーンの中身は持たない**（配置・モデル・ジョイントは
  assets/scenes/*.xml。`build()` は地面・ライト・カメラの初期化と
  config.json の `scene.startupScene` の読み込みだけ）。エンジン側の既定値は
  `SceneConfig.h`、実行環境の設定は `SceneSystemConfig`（config.json）。
- `src/streaming/VideoStreamer.{h,cpp}` — GStreamer パイプライン。`OutputMode` で
  web/None（GStreamer出力なし。ブラウザへは WebRtcStreamer が担当）/ window / stream
  （RTP/UDP）/ rtsp（rtspclientsink）を切替。
- `src/streaming/WebRtcStreamer.{h,cpp}` — GStreamer `webrtcbin` でブラウザへ WebRTC 配信。
  コーデック・ビットレート・解像度・fps・エンコーダ要素は config.json の `video`
  （`codec` = h264 / h265 / av1 / vp9、`bitrate`、`encoder`。exe 引数 `--codec` /
  `--encoder` でも上書き可）。
  VP9 は同画質で VP8 の約半分の帯域だがエンコードが重い（`cpu-used=8` で速度優先）。
  H264 は GPU エンコード（amfh264enc → mfh264enc → x264enc → openh264enc の順で自動選択、
  起動時に `h264 encoder: ...` と表示）。`h264parse config-interval=-1` で SPS/PPS を
  キーフレーム毎に送出（無いと真っ黒になる定番）。**RTP の payload 番号はブラウザの offer
  から動的に取得**（VP8=96 は偶然一致していただけで、VP9/H264 は別番号。固定すると
  ネゴシエーション成立・エラー無しのまま真っ黒になる）。H264 は加えて packetization-mode=1
  の PT を選び、offer の profile-level-id を answer にそのまま返す。
  ブラウザ側は `/stats` のコーデックだけを `setCodecPreferences` で提示。外部メディアサーバ不要。`handleOffer(offerSdp)` で WHEP 風シグナリング
  （SDP offer→answer、非トリクル ICE）。GLib メインループを別スレッドで実行。
  交渉の状態（`OfferCtx`）は shared_ptr で持つ: webrtcbin のコールバックは 5 秒の
  時間切れで `handleOffer` が戻った後にも来るので、スタックには置かない（約束の
  user_data は強い参照、ICE の通知は弱い参照 = webrtc ⇄ 状態の輪を作らない。
  状態は webrtcbin の参照を 1 つ持つ = 交渉の間に pipeline が畳まれても生きている）。
  要 GStreamer webrtc/nice プラグイン。**未実機検証**（要調整の可能性）。
- `src/core/Stats.h` — スレッド間で共有する性能カウンタ（atomic）。物理スレッドが Hz と
  1更新の所要 ms、描画スレッドが fps と renderFrame の ms を書き、`/stats` が JSON で
  返してブラウザ下部のオーバーレイに表示。
- `src/streaming/HttpServer.{h,cpp}` — cpp-httplib（別スレッド）。`/` 操作ページ、`/whep` で
  WebRTC シグナリング（`setOfferHandler`）、`/input` で入力受信（`drainCommands`）。
  入力は JSON（`{"cmd":...}`、main で nlohmann/json パース）。既定ポート8080。
  `/favicon.ico` は `web/favicon.ico` をビルド時に実行フォルダへコピーして配信（起動時に
  読み込み、無ければ 404）。拡張子から MIME を判定するので png/svg でも可。
  **視聴は同時1ブラウザのみ**: 最初の `/whep` がトークン（ヘッダ `X-Viewer-Token`）で
  セッションを取得し、`/viewer/ping`（2秒毎、本文=トークン）で維持。2つ目以降は 409 を
  返しブラウザ側でエラー表示＋自動リトライ。`/viewer/leave`（sendBeacon）または6秒
  無応答で解放し、`setViewerGoneHandler` → `WebRtcStreamer::stopSession()` で
  パイプラインを破棄。
- `web/` — ブラウザ用フロント（`index.html` / `style.css` / `app.js`）。ビルドが
  `assets/web/` にコピーし、HttpServer がそこから配信する（リロードで反映、
  再ビルド不要）。`<video>`＋WHEP クライアント（`/whep` に SDP offer を POST）、
  操作は `/input` に JSON POST。フロントはブラウザのみ。
  **ダイアログはブラウザ標準の alert / confirm / prompt を使わない**: `web/dialog.js`
  （index.html と panel.html が app.js / panel-host.js より先に読む）の `uiAlert(文)` /
  `uiConfirm(文)` / `uiPrompt(文, 既定値)` がページの中央に自前の窓を出す。答えは Promise
  （confirm = true / false、prompt = 文字列 / キャンセルで null = 標準と同じ形）なので、呼び手は
  async にして await する（標準のものと違い処理は止まらない。戻り値で答えを返していた
  `fEditAllowed` / テレインの `confirmReplaceTerrain` も Promise を返す）。opts は `title`・
  `ok`（ボタンの文字）・`danger`（赤いボタン = 取り消せない操作）・`win`（制御盤の別窓の中に
  出す = `panel.win`。スタイルはその窓の文書へ入れる）。同時に 2 つは出さず順に出す、開いて
  いる間のキー・マウスは窓の根で止めて下（運転・Delete・Esc で閉じる窓）へ流さない、Enter =
  OK・Esc = キャンセル、外側のクリックでは閉じない。
- `src/scene/MathBridge.h` — Chrono → Filament の姿勢変換（四元数から回転行列を手計算）。
- `src/scene/RenderBridge.h` — 文書の値 → レンダラの語彙（材質 `MaterialDesc`
  → `ShapeMaterial`、描画設定 `RenderDesc` → `RenderSettings`）。Scene と
  PrefabComponent の両方が使うので Scene の私的ヘッダには置かない
  （同じ変換を 2 か所に書くと、値を足したとき片方だけ直して黙って食い違う）。
- **視聴者がいない間は完全に休む**（web モードのみ、config.json の `scene.idleWhenUnwatched`）。
  `HttpServer::hasViewer()`（トークン＋ハートビート）で判定し、描画スレッドは 100ms 間隔の
  ポーリングのみ、物理スレッドも停止（アキュムレータもクリアするので復帰時に一気に進まない）。
  WebRTC のパイプラインは視聴者離脱時に破棄済みなのでエンコードも止まる。window/stream/rtsp
  モードは常時動作。
  **1 つも描かなかった周は `Renderer::skipFrame` を呼ぶ**（main.cpp）: `applyToRenderer` は毎周
  バッファの更新（ソフト形状・線・粒子・UI）を Filament の命令バッファ（3 MB）へ積み、それを
  ドライバのスレッドへ渡すのは renderFrame なので、`idleWhenUnwatched = false` で視聴者がいない
  まま回すと溢れて 10〜20 秒で落ちた（RZ34 / Model 3 = ソフトタイヤの更新が大きい）。
- 物理スレッドは**壁時計駆動の固定タイムステップ**（アキュムレータ方式）。経過した実時間
  ぶんだけ dt 単位で進め、遅れは次のパスで取り戻す。取り戻せる上限は `kMaxCatchUp`（4）で、
  超えたぶんは捨てる＝その間はスローモーションになる。実時間との比は `/stats` の
  `realtime` に出し、ブラウザに `speed 1.00x` として表示（0.95 未満で警告色）。
- **時間の速さ（スローモーション）**: Scene タブの Pause / Reset の下の
  「⏱ 時間の速さ」（`#speedRow`、シミュレート中だけ出る。1x〜0.01x、
  app.js の `TIME_SCALES`）が `timescale {scale}` を送り、
  `PhysicsTuning::timeScale`（0.01〜1 にクランプ）に入る。物理ループは
  経過した実時間にこれを掛けてアキュムレータへ積むだけで、**dt は変えない**
  = 結果は速さによらず同じ（制御器・スコープ・パーティクルの時計は物理の
  時計なので、そのままスローになる）。どのカメラのページからでも変えられ
  （Pause と同じ扱い）、シーン文書には入れない。ループは毎パス
  `Scene::setTimeScale` へも写し、**描画の補間**（1 パスを「パスの
  シミュレーション時間 ÷ 速さ」の実時間で描く。`PoseFrame::timeScale`）と
  **カメラの注文の保持時間**（`kCameraHoldSeconds ÷ 速さ`）を伸ばす -
  でないと 0.01x の 30 Hz（3.3 秒に 1 ステップ）でコマ送りになり、追従
  カメラが注文の合間に外れる。`/stats` の `realtime` は
  「速さを掛けた実時間 − 追いつけずに捨てた時間」÷ 窓の実時間（進んだ
  ステップを数えると 0.01x では 0 と 0.02 の間でばたつくため）、`timeScale`
  が設定値で、警告は realtime < 0.95 × timeScale のとき。
  **速送り・1 ステップ実行・指定時刻まで（2026-12-18）**: `timescale {scale}` は 64 まで（1 より大きい =
  実時間より速く。追いつく上限 `kMaxCatchUp` も倍率ぶん広げ、間に合わなければ間に合うぶんだけ）、
  `timescale {max: true}` = **最速**（`PhysicsTuning::turbo`。実時間を見ずに 1 パス 30 ms ずつ回せるだけ
  回し、眠らずに yield。control_arm で約 120 倍・14000 Hz）。`step {count}` = 一時停止して物理を count
  ステップだけ進める（`stepRequests`。1 パス 30 ms を超えるぶんは次のパスへ）、`runto {time}` = 今の走行の
  始めからの時刻まで最速で回して一時停止（`runUntil`、届いたらステータスへ。エディタなら
  シミュレートを始める、一時停止で取り消し）。どれも物理の刻み（dt）は同じ = 結果は普通に回したときと
  同じ。**`simTotal`（/stats の simTime = 画面の t）は走行（`runGeneration`）が替わると 0 から数え直す**
  = 表示の t・制御器の time・runto の時刻が同じ物差し。速送り中の描画の補間は前のパスで測った
  「シミュレーション秒 / 実時間の秒」を `setTimeScale` に渡す（カメラの注文の保持は 1 倍より短くしない）。
  `/stats` に `turbo` / `runUntil`。ブラウザは Scene タブの「⏱ 時間の速さ」に 最速・16x・4x・2x を足し、その下に
  「⏭ 1 ステップ / ×10 / ⏩ 時刻まで」（`#stepRow`、シミュレート中だけ）。制御盤の窓の速さも同じ選択肢。
  確認（実機・web モード）: 4x で 4.03 倍、最速で約 120 倍、1 / 10 ステップがちょうど dt / 10 dt、
  runto がその時刻で一時停止。
- **描画は物理の 2 フレームの間を補間する**（`Scene::buildRenderFrame`）。物理
  （既定 30 Hz）と描画（60 fps）は別の時計なので、最新の姿勢をそのまま描くと
  1 フレームに 0 / 1 / 2 ステップ進むフレームが不規則に混ざり、動く物と
  それを追うカメラがガタつく。物理スレッドは 1 パス（サブステップと取り
  戻しの全部）を回し終えるたびに `endPhysicsPass()`（main が呼ぶ）で
  最新の姿勢を「今回」のフレームとして公開し（前の今回は「前回」へ）、
  描画は **1 パスぶん遅れて** その間を補間する（α = 公開からの経過 / パスの
  シミュレーション時間、0〜1 に抑えて外挿しない。位置は線形、回転は最短
  経路の nlerp、ソフトボディの粒子・ケーブルの節点は点ごと）。**補間しない
  のは「つながっていない」更新の後**: `snapshot(cut = true)`（ステップ以外
  からの呼び出し = 置き直し・読込・モード切替・Reset・エディタ）が
  `poseCut_` を進め、2 つのフレームか最後のフレーム以降で番号が違えば最新の
  姿勢をそのまま描く（置いた物が前の場所からすっと動いて見えない）。
  エディタ中も補間しない。applyToRenderer は**先頭で**この組（`renderPoses_` /
  `renderSoft_` / `renderCables_`、RENDER 専用）を 1 回だけ作り、onRender
  （プレハブの飾り = `latestPose`）・ケーブル・カメラ追従の全部がそれを読む
  = 部品ごとに別の物理ステップを描いてずれない。車輪の姿勢は
  VehicleComponent が `onPhysicsPassEnd`（SceneComponent の新しいフック）で
  同じ区切りの前回 / 今回を持ち、`Scene::renderAlpha()` の同じ α で補間する
  （`wheelLocalPoses(i, out, alpha)`）。**当たり判定・選択・`/scene` は
  補間しない最新の姿勢**（`latestPoses_`）のまま。代償は見た目の遅れ
  1 パス（30 Hz で約 33 ms）。
- **実行時に読むファイルはすべて `assets/`**（exe と同じ場所）。ビルドが
  `build/<config>/../assets/` ではなく `build/assets/` に出力（CMake の `ASSET_DIR`）し、
  中身は `shaded/ground_lit/line.filamat`・`ground.png`・`web/`（index.html, favicon.ico）。
  コード側は `wizengine::assetPath()` を通して解決する（絶対パスと `assets/` 始まりは
  そのまま）。シーン文書の `<mesh file>` は **`assets/` からの相対名のみ**
  （`..` と絶対パスは読み込みで弾く - 文書は手で書けるため）。
- **アセット読み込み失敗は例外で強制停止**（`src/core/AssetError.{h,cpp}`）。重要なのは
  **チェックリストを持たない**こと: `GltfLoader::loadModel`、マテリアル読み込み、
  テクスチャ読み込みという**読む側そのものが `AssetError` を投げる**ので、シーン文書に
  新しいファイルを足しても検証漏れが起きない（変数名を列挙する方式は、追加時に
  すり抜けるため廃止）。戻り値でのエラー報告とフォールバックも廃止（呼び出し側が
  無視できてしまうため）。main の起動時チェックに残すのは
  **どの読み込み側も検査しないもの＝`assets/web/index.html` のみ**（HTTP はリクエスト毎に
  読むので、欠けても白紙ページとして後から表面化するため）。.filamat は Renderer 側で
  `requireFile()`＋`AssetError` により検査されるので、起動時リストには載せない
  （二重管理＝同期漏れの再発を避ける）。main が `AssetError` を専用に捕捉し、
  ファイル名・探索ディレクトリ・対処を表示して終了。
- **起動時に実行時ファイルを検証**（main.cpp 冒頭）。`shaded.filamat` /
  `ground_lit.filamat` / `web/index.html` が無ければ**カレントディレクトリを表示して
  終了**（`line.filamat` と `ground.png` は警告のみ）。exe を別の場所から起動したときに
  Filament の奥で無言終了していた問題への対処。あわせて main 全体を try/catch で包み、
  例外を表示してから Enter 待ち（Explorer 起動でコンソールが消えるため）。
- `src/document/EditorTypes.h` — エディタ文書の型だけを集めたヘッダ（`AppMode` /
  `ShapeKind` / `JointKind` / `BodyDesc` / `JointDesc` / `NodeDesc` /
  `EventAssetDesc` / `SimSettings` と、その JSON 変換・範囲クランプ）。Chrono も Filament も出てこないので、どのスレッド
  からでもコピーできる。保存フォーマットとブラウザ API のキーはここが唯一の定義。
- `src/core/Xml.{h,cpp}` — 依存の無い最小 XML DOM（読み書き。以前は
  `src/document/SceneXml`）。シーン文書・UI の文書・車両・計算式が共用する部分集合で、要素・属性・入れ子とコメント・実体参照まで。整形出力は
  属性の順を保ち、長い要素を折り返す。
- `src/document/SceneDocument.{h,cpp}` — シーン文書の値型（`SceneDocument`）と、その
  **MuJoCo 風 XML** への変換。保存フォーマットの定義はここ 1 か所（旧 JSON の
  取り込み `fromLegacyJson` も同居）。上の「シーン文書（XML）」の章を参照。
- `src/scene/EditorState.{h,cpp}` — モード（atomic）、編集操作のキュー、ジョイント一覧、
  **イベントアセット**（名前 + ノード + ワイヤー。付け先はシーン全体ぶんだけ
  ここが持ち、オブジェクトに付いたぶんは `BodyDesc::events`）、
  シミュレート設定、`assets/scenes` の読み書き（`.xml` が正、`.json` は
  読み込みのみ）と一覧キャッシュ。オブジェクト
  そのものは持たない（実体と並べて Scene が持つ。番号がずれると黙って別の物を
  動かしてしまうため）。
- `src/components/EditorComponent.{h,cpp}` — ブラウザの `mode` / `edit.*` コマンドを受ける
  SceneComponent。やるのは値の正規化と検証だけで、実体の操作は EditorState の
  キューに積む。ただし物理レート系（Hz・サブステップ・反復・エンベロープ・
  リカバリ）だけは `PhysicsTuning` の atomic に直接書く（System タブと同じ口）。
- `src/main.cpp` — 起動・出力モード選択・**2スレッド**（物理＝`scene.stepPhysics`、
  描画＝main：入力・カメラ・`scene.applyToRenderer`・`renderFrame`）。共有は Scene の
  ポーズ・スナップショット（`poseMutex_`）とオブジェクト一覧（`objectsMutex_`）。
  reset/pause は atomic で物理へ。物理スレッドは毎パス `scene.applyPendingEdits()`
  を呼んでから**モードで分岐**し、エディタなら積分せず `scene.stepEditor()` だけ
  回す。カメラは方位角・仰角オービット（マウスか、シーンのイベントで回す）。
- `assets/materials/*.mat` — matc でビルド時に `unlit.filamat` へコンパイル。
- `CMakeLists.txt` — Filament / Chrono / GStreamer のリンク。
