# XR カメラ（一人称のリグ。`src/xr/` + `scene/SceneXr.cpp` + `web/xr.js`、HMD は `src/openxr/`）

OpenXR 対応の第 1 段（Phase 1）。**カメラのスロットを「XR カメラ」にすると、オービット
（注視点のまわりを回る）の代わりに一人称のリグで見る**: 足元の位置 + 体の向き（ヨー）の
**リグ**と、その上の**頭**（見回しのヨー / ピッチ）。360° の見回しと移動（歩く・飛ぶ・
段差を登る・壁で止まる・落ちる）はエンジンの組み込みで、ブラウザ・Window モードの窓・
OpenXR の HMD（`server.mode="xr"`、下の「OpenXR モード」の項）が同じリグを動かす。

- **純粋な計算は `src/xr/`**（Chrono も Filament も知らない。`vehicle::Vec3` を使う）:
  `XrTypes.h` = 設計値 `RigDesc`（eyeHeight・locomotion walk / fly・moveFrame head / body・
  speed・runFactor・turn snap / smooth・snapDeg・turnSpeedDeg・stepHeight・radius）と
  `clampRig`・JSON（キーは height locomotion move speed run turn snap turnSpeed step radius、
  部分更新 = `rigFromJson`）、`XrRig.{h,cpp}` = 実行状態 `RigState`（足元・yaw・頭・落下の
  速さ・段差のならし）と `stepRig`（入力 `RigInput` = moveX 右 + / moveZ 前 + / moveY 上 + /
  turn 右 + / run）・`look`（ピッチ ±85°）・`eyePose`。足場と壁は呼び手が渡す `World`
  （`ground(x, z, topY, maxDrop)` = 真下の一番高い面、`solid(x, z, y0, y1)` = 縦の線分が
  固い物にかかるか）。**角度の約束**: yaw 0 = +Z を向く、正 = 左回り（前 = (sin, 0, cos)）=
  エディタのカメラの「回転 Y」と同じ。snap 回転は入力が 0.6 を超えたら 1 刻み、0.3 を
  切るまで次を刻まない。walk は段差（stepHeight）以内なら登り（目の高さは 0.08 s で
  追いつく）、それより高い・頭までかかる物は壁（X / Z の片方ずつ試して壁に沿って滑る）、
  足場が無ければ重力で落ち、y < -50 で設計の位置へ戻す。fly は上下に動けて床に潜らない。
- **CameraObject が XR の状態を持つ**（`isXr` / `setXr` / `xrDesign` / `setXrDesign` /
  `xrLook` / `xrSetInput` / `xrStep`、`xrMutex_` の下。`eye()` / `target()` は XR なら
  リグの目と 1 m 先）。設計値（`XrDesign`: リグ + 足元 + ヨー + 載る物）と実行状態を
  分け、**シミュレートの開始・停止・Reset（`rigGeneration_`）で設計の位置へ戻す**
  （物の姿勢が desc へ戻るのと同じ原則）。歩くのはエディタ中でもよい（見て回る）。
- **積分は RENDER スレッド**（`Scene::updateXrRigs`、applyToRenderer の中で
  `updateCameraRigs` の直後）: 描画と同じ補間した姿勢（`renderPoses_`）を使う。
  足場 = 地面の面（置き場所の傾き・`groundHalf` の範囲、`<ground enabled>` のときだけ）と
  テレイン（`terrainField(&frame)` の raycast。壁は上空から測った地表が足元より高いとき）
  **だけ**。**物（剛体の箱 / 球・プレハブの collide 部品・メッシュ・ソフトボディ・車）とは
  当たらない**（以前は箱 / 球と部品に載る・壁で止まるようにしていたが、default の箱に
  引っかかる・押し上げられるのがおかしく見えたので外した。手と物の当たり判定は Phase 3
  のコントローラで別に持つ）。**載る物（`body`）があれば**足場を見ずにその物のローカルで動き（親の
  姿勢を掛けて目を出す）、車に載って見回す使い方になる。
- **文書**は `<camera>` の `type="xr"`（`SceneDocument.cpp` の `cameraElement` /
  `cameraFromXml`）: `<camera name="cam2" type="xr" pos="x y z" yaw="度" body="名前"
  height locomotion move speed run turn snap turnspeed step radius/>`。pos は足元（body が
  あればそのローカル）、既定値と同じ属性は書かない。オービットの属性（target / azimuth /
  elevation）の併記・未知の locomotion / move / turn・未知の type は warnings。body の名前を
  引くためにカメラの読込は body の後へ移した。`CameraPose` の `xr` / `xrPos` / `xrYaw` /
  `xrBody` / `rig`（メンバ名と名前空間 xr が重なるので `::wizengine::xr::RigDesc`）、
  保存で物の番号を詰めるときは `xrBody` も付け替え（耳と同じ）、読込は base ぶんずらす。
  物を消したら、その物に載っていた XR カメラはワールドへ降ろす（今の見た目の位置を保つ）。
- **コマンド**: `xr.move {x, z, y, turn, run, ttl}`（押している間の値 -1..1。どのモード・
  どのカメラのページからでも = 運転と同じ扱い。そのページのカメラが XR のときだけ効く。
  ttl 秒で 0 に戻る、最大 5 s）、`edit.camera.add {xr: true}`（エディタカメラの注視点の
  真下に、同じ向きで立つ XR カメラを足す）、`edit.camera.set {index, xr: {enabled,
  capture, body, リグのキー…}}`（`Scene::editXrCamera`: enabled = オービット ⇄ XR を今の
  視点を保って切り替え（**エディタカメラは XR にできない** - ギズモ・選択・配置の視点
  なので）、capture = 歩いた今の位置を設計にする、body = 載る物を替える（見た目の位置を
  保つ）、残りはリグの部分更新）。camera.set の position / rotation は XR なら目の位置と
  ヨー（`xrEditPose` / `xrMove` / `xrRotate`。ピッチは設計に持たない = 回転 X は無効）。
  マウスのドラッグ（`mouse {type: drag}`）とタッチの空振りの 1 本指は、XR カメラでは
  **どのモードでも組み込みの見回し**（ボタンによらない。シミュレート中もイベント
  アセットへ流さない）、ホイールは使わない。イベントの CameraRotate をキーやボタンから繋ぐと見回しになる
  （CameraPan / CameraZoom は XR カメラでは何もしない）。
- **ブラウザ**（`web/xr.js`、app.js の後に読む）: XR カメラのページ（物に載っていない）
  では W / S / A / D = 歩く、Q / E = 回る、Space / C = 上下（fly）、Shift = 走るを
  50 ms ごと（変わったとき + 押している間 250 ms ごと、ttl 1 s）に `xr.move` で送り、
  運転（drive）は送らない（載っている XR カメラは運転のまま）。ゲームパッドは左
  スティック = 歩く、右スティック X = 回る、A / B = 上下、L3 = 走る。見回しは Ctrl 無しの
  右ドラッグ（app.js の pointerdown）とタッチの 1 本指。Cameras の見出しの ＋ は
  「カメラ / XR カメラ」のメニュー（`addCameraMenu`）、一覧の XR カメラに 🥽、Inspector の
  選択カメラ節に「🥽 XR カメラにする / 通常に戻す」と XR の欄（`#cmXr`: 目の高さ・
  移動方式・進む向き・速さ・走る倍率・回転・刻み角 / 回転速度・段差・体の半径・載る物・
  「📍 今の位置を設計にする」= `renderXrInspector`）。`/scene` の cameras[] と
  selectedCamera に `xr`（リグ + body、selectedCamera は今の足元 `runtime` も）。
- **Window モードの窓**（main.cpp の navigation の受け手）: 窓のカメラが歩く XR カメラ
  なら W / S / A / D・Q / E・Space / C・Shift を `xr.move`（ttl なし = 離すまで保つ。
  変わったときだけ）、Ctrl 無しの右ドラッグ（GStreamer のボタン 3）= 見回し。
- **確認**: リグの単体テスト（自由移動の速さ・右 = -X・走る・snap の 1 刻みと再刻み・
  smooth の 90°/s・落下して床に立つ・0.3 m の段を登って降りる・0.6 m は登れない・
  壁で止まる・斜めで壁に沿って滑る・床の外で落ちて戻る・fly の上下と床・ピッチの
  頭打ち・head / body の進む向き・clamp と JSON の部分更新）と文書（XML の往復・
  body の名前参照・打ち間違いの警告・JSON の往復・同梱の全シーンが警告 0 件のまま）を
  スクラッチで（`tests/` は .gitignore 済み）。エンジン本体は Windows で Release ビルドが
  通ることまで確認。**ブラウザ・窓で実際に歩く確認は未**。
- **OpenXR モード（Phase 2。`CharonCore xr [シーン名]` / config.json の `server.mode="xr"`）**:
  **Window モード + HMD**（エディタ無し・シミュレート固定・起動シーンは引数、制御盤の
  ブラウザも同じ）。窓は HMD で見ている XR カメラのミラー 1 つだけ。**OpenXR が使えない
  （ランタイムが無い・HMD が無い = `XR_ERROR_FORM_FACTOR_UNAVAILABLE`・セッションを作れない）
  ときは LOGW を出して Window モードとして走る**。ランタイムが HMD の GPU を Vulkan で選べない（`xrGetVulkanGraphicsDevice2KHR` の失敗 = HMD が別の GPU に挿さっている・その GPU の Vulkan ドライバが古い / 無い）ときも、Renderer を作る前の下見（`Session::Impl::probeVulkanDevice` = 一時的な VkInstance で試して壊す）が見つけて、Vulkan から見える GPU の一覧（名前・種類・LUID）をログに出して Window モードへ落ちる（以前は Filament の中で止まった）。見るカメラは最初の有効な XR カメラ、
  無ければカメラ 0 を XR カメラにする（文書は書き換えない。`editXrCamera` の「エディタ
  カメラは XR にできない」はエディタのある起動だけ）。規則は `Scene::ensureHmdCamera` の
  1 か所で、main が起動時に呼び、イベントでシーンを切り替えたら Scene が呼び直す（main は
  毎フレーム `Scene::hmdCamera()` を読み、ミラーの窓のカメラも付け替える）。
  * **係は `src/openxr/OpenXrSession.{h,cpp}`**（`wizengine::openxr::Session`、pimpl。
    ヘッダは OpenXR / Vulkan / Filament の型を出さない）。流れ: `createInstance`
    （`XR_KHR_vulkan_enable2` の有無・HMD の system・ブレンドモード = OPAQUE 優先・
    Vulkan の要求版）→ `platform()` を `Renderer` のコンストラクタへ（`Engine::Builder().
    backend(VULKAN).platform(...)`）→ `start`（セッション・STAGE 空間（無ければ LOCAL）・
    目ごとのスワップチェーン・コントローラの操作）→ 毎フレーム `beginFrame`（イベント・
    `xrWaitFrame` = HMD のリフレッシュで待つ・`xrBeginFrame`・`xrLocateViews`）→
    `Renderer::renderXrEye` ×2 → `finishXrFrame`（`flushAndWait`）→ `endFrame`（投影
    レイヤ。描けなかったフレームはレイヤ 0 枚）。終わりは `Renderer::releaseXrEyes` →
    `Session::releaseEyes`（スワップチェーン・深度の画像・セッション）→ Renderer の破棄
    （Vulkan のデバイス）→ `Session` の破棄（インスタンス）の順。
  * **Filament の Vulkan を OpenXR に作らせる**（`XrVulkanPlatform` = Filament の
    `VulkanPlatformWindows` / `Linux` の派生）: `createVkInstance` / `selectVkPhysicalDevice` /
    `createVkDevice` を `xrCreateVulkanInstanceKHR` / `xrGetVulkanGraphicsDevice2KHR` /
    `xrCreateVulkanDeviceKHR` に差し替え（= HMD のつながった GPU・ランタイムと同じデバイス）、
    目のスワップチェーンは platform の `createSwapChain` / `getSwapChainBundle` / `acquire`
    （`xrAcquireSwapchainImage` + `xrWaitSwapchainImage`）/ `present`（描き終わりの
    セマフォを待つ空の submit の後 `xrReleaseSwapchainImage`）で渡す。ドライバのスレッドが
    呼ぶ。present 用のレイアウト遷移は切る（`transitionSwapChainImageLayoutForPresent =
    false`）。画像は sRGB の形式 + MUTABLE_FORMAT で作り、Filament には同じ並びの UNORM
    として見せる（ColorGrading はそのまま = sRGB の書き込みは表示側）。深度は目ごとに
    自前の D32_SFLOAT。Filament の配布には Vulkan / bluevk のヘッダが無いので
    `third_parties/filament-bluevk`（Filament v1.81.2 の `libs/bluevk/include`）を同梱。
    **Filament の版を上げたらここも差し替えて platform の仮想関数を照合する**（1.74.0 → 1.81.2
    で照合済み: 上書きしている 12 個の仮想関数と、使う構造体 `Customization` /
    `SwapChainBundle` / `ImageSyncData` の項目は変わっていない。増えたのは
    `isPresentationTimeSupported` / `setPresentationTime`（既定の実装のままでよい）と
    非公開の部分、`ExtensionSet` の型 = `FixedCapacityVector<ImmutableCString>` で、どれも使っていない）。
  * **目のビュー**（`src/render/RendererXr.cpp`）は `views_` に入れない（カメラのページの
    番号をずらさない）。描画設定はカメラのビューと同じ（`applyXrEyeSettings` =
    `applyViewSettings` + TAA・SSR・被写界深度・ビネット・ガードバンドを切る）、映すのは
    シーンのレイヤだけ。投影は OpenXR の非対称の視野から（`setCustomProjection`、near 3 cm）。
  * **空間とリグ**: `CameraObject::xrStage(floorLevel)` = トラッキング空間のワールドでの
    置き場所（原点 = リグの足元、空間の -Z = リグの前 = `RotY(yaw + π)`、載る物があれば
    その姿勢も掛ける。LOCAL 空間は原点が目の高さなので `eyeHeight` を足す）。目の姿勢 =
    空間 × OpenXR の目。**HMD の視線をリグの頭へ**（`xrSetHead`）= 「頭の向きに進む」と
    ミラーの窓が HMD に付いていく。コントローラ（アクションセット `locomotion`: 左スティック
    = 歩く、右スティック X = 回る / Y = 上下（fly）、左スティック押し込み = 走る。
    Oculus Touch・Valve Index・WMR・Vive・Pico 4・Steam Frame のバインディング、デッドゾーン 0.15）は
    触っている間だけ `xrSetInput`（離した瞬間に 0 を 1 回 = 窓のキーを潰さない）。
  * **位置合わせ（シーンが頼んだとき）**: STAGE 空間の原点はプレイエリアの中心なので、座った場所が
    中心から離れているぶん視点がリグの足元からずれる（Quest 3 の実機で地震の椅子の視点が
    ずれた）。**エンジンは自分からは合わせない**（Reset でも合わせない）= いつ合わせるかはシーンが
    決める: イベントのアクション **XrRecenter**（🥽「XR の視点を合わせる」、文書は `<node
    type="xrRecenter"/>`、target は持たない）と制御器のアクチュエータ **`xr:recenter`**（立ち上がりで
    1 回）。どちらも `Scene::requestHmdRecenter` で `Scene::hmdRecenterSerial` を進め、OpenXR のループ（main.cpp・XR ビューアの EngineApp）が
    次に描くフレームで `CameraObject::xrRecenter`（今の頭 = 両目の中点の水平位置と、視線の
    水平の向き）を呼ぶ。`xrStage` は空間の点を RotY(-ヨー)(p - 頭) へ写してからリグに置く =
    頭の真下が足元・頭の向きがリグの前。`xrSetHead` はそのヨーを引く。高さは触らない
    （実際の頭の高さ = 座った人の目線）。値は実行状態でも設計値でもない（Reset・シーンの
    切り替えで消えず、次に合わせるまで保つ。起動では合わせない = 合わせるまではプレイエリアの
    中心が足元）。HMD の無い起動では何もしない。地震の見本は S のときに合わせる（`quake.txt` の
    `xr:recenter = halt`）。確認: Quest 3（Link）の実機で、プレイエリアの中心から離れて座って S を
    押すと椅子の視点・正面の向きに合う（Reset で合わせていた版で。式とイベントから頼む形に作り直した
    後は、窓モードで式が警告 0 件で動くところまで。**作り直した版の HMD での確認は未**）。
  * **HMD のカメラはリグの当たり判定を使わない**（`CameraObject::setXrCollision(false)`、
    main が HMD のカメラにだけ立てる。文書には保存しない）: 足場・段差・壁・重力を見ずに
    自由に動く（`updateXrRigs` が world = null で `xrStep` = 物に載っているときと同じ経路。
    高さは設計の足元のまま、fly なら上下）。HMD は頭が実際に動くので、リグだけが段差を
    登る・壁で止まると体の感覚と食い違っておかしく見えた（実機）。カメラ 0 を自動で XR
    カメラにしたときは足元を地面の高さへ下ろす。手と物は下の「手（Phase 3）」の掴みで
    扱う（体と物の当たり判定は無いまま）。ブラウザ・窓だけで見る XR カメラは地面とテレインには立つ
    （物とはどの XR カメラも当たらない。上の「積分は RENDER スレッド」の項）。
  * ループの間合い: HMD が走っている間は `xrWaitFrame` が待ち、ミラーの窓だけ
    `video.fps` に間引く。**目は Filament の `beginFrame` が false（フレームを飛ばせ）でも
    描く**（`renderXrEye`）: 飛ばす判断の柵は Renderer 全体で 1 組なので、ミラーの窓を
    描いた直後の目が「遅れている」と見なされ、従うとレイヤ 0 枚のフレームが混ざって
    HMD が激しくちらついた（Quest 3 の実機）。ミラーの窓を描いたループは最後に
    `finishXrFrame`（flushAndWait）= 次の xrWaitFrame / xrBeginFrame とキューの提出を
    重ねない（OpenXR の Vulkan はキューの排他をアプリに求める）。セッションが走っていない（HMD を外した等）間は従来の間合い。
  * **見本は `assets/scenes/xr_gallery.xml`**（`CharonCore xr xr_gallery`）: 夕方の中庭の
    ギャラリー。XR カメラ cam1 の正面に掴める素材見本のテーブル、奥に V6 のカットモデル（固定）・
    回り続ける遊星歯車・回転台のホイール。床のテクスチャは `samples/xr_gallery/floor_texture.py`。
    晴天の露出（EV 15）では自己発光（emissive、上限 100）が見えないので光る物は置いていない。
    Meshy で作ったモデル（ティーポット・大理石の胸像・ブロンズの彫刻・鉢植えのオリーブ・木箱・オークのベンチ・
    ウォールナットのテーブル）は
    `assets/models/xr_gallery/`。Meshy は数千〜数万三角形にリメッシュしてから書き出す（そのままだと
    100 万三角形を超える）。PBR マップ無しで書き出された物（金属度 0・粗さ 1）は、glb の材質の
    値だけを直して置いた。4K のテクスチャ（オリーブ・ベンチ）は 2K に縮めて詰め直した。固定の展示は geom の無い
    ボディ + メッシュ部品のプレハブ（原点 = 床）にし、当たり判定はモデルの内側に隠れる collide の箱。太陽は +X+Z から当たるので、XR カメラの立ち位置から見る展示は左側
    （-X）に置く（右側は見る面が逆光で黒く沈む）。
  * CMake: `WIZ_WITH_OPENXR`（`third_parties/openxr` = Khronos の OpenXR-SDK
    release-1.1.65 のサブモジュールと filament-bluevk があれば ON）。ローダーは一緒に
    ビルドして静的リンク（Windows は /MD）、`WIZ_HAVE_OPENXR`。OFF のビルドは
    `createInstance` が理由を返して Window モードへ落ちる。`OpenXrSession.cpp` は Filament の
    backend のヘッダを含むので MSVC では C++20。
  * **確認**: Windows で Release ビルドが通る、HMD の無い SteamVR で起動して
    `XR_ERROR_FORM_FACTOR_UNAVAILABLE` → Window モードで走るところまで。**HMD での実機
    確認は未**（Vulkan のインスタンス / デバイスの作成、目の描画、sRGB、空間の向き、
    コントローラのバインディング）。
- **手（Phase 3。OpenXR モードの HMD だけ。`scene/SceneXrHands.cpp` + `xr/XrHand.h`）**:
  コントローラの**握りボタン（squeeze）で掴み**、**トリガーでテレポート**する。
  * **OpenXR の入力**（`OpenXrSession`）: アクションセット `locomotion` に、左右の subaction を
    持つ `grab`（squeeze。Touch / Index は squeeze/value = ランタイムのしきい値、WMR / Vive / Steam Frame は
    squeeze/click）・`teleport`（trigger）・`grip_pose` / `aim_pose`（手の姿勢と指す向き）を
    足した。姿勢は目と同じ表示時刻に `xrLocateSpace`（握りは速度と角速度も）で測る
    （`Session::hands` → `HandPose`、空間の座標）。main がリグの置き場所（`xrStage`）で
    ワールドへ直し（`xr::HandInput`）、目を描く前に `Scene::updateXrHands` へ渡す。
  * **触れる（トリガー OnTouch。`events.md`）**: 握りボタンを押さずに手を近づけるだけで、固定の物にも反応させられる。
    `updateXrHands` は手の位置を積むだけで、判定は PHYSICS の `SceneTouch.cpp`。手の印と掴みの動作は変えない。
    確認は HMD の無い Windows 実機で、台本どおりの手を `updateXrHands` へ流して行った（触れる・離れる・境目で
    繰り返さない・震えで溜まらない・なでる・掴むと離れる・見失う・Reset）。**HMD の実機では未確認**。
  * **計算式とイベントから頭と手を読む**: センサ `view:viewer`（頭。外すと 0.5 秒で XR カメラの目に変わる）・
    `hand:left` / `hand:right`（`control.md`）と、トリガー OnNear（`events.md`）。確認は HMD の無い Windows 実機で、台本
    どおりの頭と手を `setHmdHead` / `updateXrHands` へ流して行った。**HMD の実機では未確認**。
  * **ボタンとスティックをイベントへ渡す**: トリガー OnHand（`events.md`。計算式へはそこから setVar で送る）。
    `OpenXrSession` が `input_*` のアクションを左右の subaction で読み、`HandPose::input` → `xr::HandInput::input`
    （`pad::State`）→ `updateXrHands` → `Scene::postPad`。名前は `pad::handButtons` / `handAxes`。機種ごとにあるボタン
    （`trigger` と `grab` はどれにもある）:

    | 機種（interaction profile） | 左手 | 右手 |
    |---|---|---|
    | Touch / PICO | `x y stick menu` | `a b stick` |
    | Index | `a b stick` | `a b stick` |
    | WMR | `stick menu` | `stick menu` |
    | Vive | `stick`（トラックパッド）`menu` | 同じ |
    | Steam Frame | `up down left right stick menu bumper` | `a b x y stick menu bumper` |

    ランタイムが断った道は後ろから落として提案し直すので、移動・掴み・テレポート・手の姿勢の割り当ては残る。確認は HMD の無い
    Windows 実機で、台本どおりの値を `updateXrHands` へ流して行った。**HMD の実機では未確認**（割り当てが通ること・
    ボタンの位置・メニューボタンをランタイムが取らないこと）。
  * **掴み = 既定のイベントアセット pickup（OnGrab → grabPull）の XR 版**: マウスの掴みと同じ
    配線で、**エンジンには「手で掴んだら動く」を焼き込んでいない**（pickup を外せば手で
    掴んでも動かない）。RENDER（`updateXrHands`）が、握りボタンを押した瞬間に**手の近く**
    （握りの中心から物の表面まで 6 cm 以内、中に入っていれば中心の近い物）、無ければ
    **指す向きのレイの先（10 m まで）**の物を選ぶ（当たりの形は `scene_detail::pickVolumes`
    = マウスのクリック `pickBoxAt` と同じ 1 か所。姿勢は latestPoses_、掴める物 = 生きている・
    設計で固定でない・ノード＆ビーム構造でない）。掴んだときの手との位置関係（手のローカルの
    位置と向き）を覚え、離すまで「手 × その関係」の目標を `xrGrabs_`（`xrGrabMutex_` =
    末端のロック、0.5 s より古い目標は捨てる）へ書く。PHYSICS の `runEventGraph` が
    `collectXrGrabs` で OnGrab の候補に足し、文脈（`GraphContext::hand`）に目標の向きと手の
    速度・角速度を載せる。**grabPull は手から来た掴みを `Scene::pullToHand` で動かす**:
    位置は硬めのサーボ F = m (kp e + kd (v_手 − v))（kp 300・kd 35、刻みが粗いときは 1 ステップで
    詰める量で頭打ち、加速度の上限 250 m/s²）に**重力ぶんを足す**（持った物が垂れない。
    `<geom gravity="false">` の物は足さない）、向きはずれ（軸 × 角）× 18/s + 手の角速度を
    角速度として直接書く（上限 30 rad/s。ソフトボディは位置だけ）。速度の差で減衰させるので
    手に遅れず付いてきて、**離せば手の速さで飛ぶ（投げられる）**。ノードの value（強さの倍率）は
    kp と角速度の利得に掛かる（kd は √倍）。掴んだ物は BoxController の選択で光る。もう片方の手で
    同じ物を掴むと持ち替え。離すのは握りボタンを離した・手を見失った・世代が変わった
    （Reset 等）・物が消えた・エディタに戻ったとき。手の掴みでは引っぱり線を引かない（手のレイで
    見せる）。
  * **テレポート**: トリガーを引いている間、指す向きから放物線（初速 7 m/s・0.04 s 刻み）を
    出して**地面の面（置き場所の広さの中）とテレインだけ**に当て（物には当てない）、法線が
    40° 以内の面なら緑・それ以外は赤で描く。離した瞬間に緑ならそこへ跳ぶ
    （`CameraObject::xrTeleport`: 頭の真下が着地点に来るように足元を置く = ルームスケールで
    足元から離れて立っていても着地点の上に頭が来る。実行状態だけ = Reset で設計へ戻る。
    物に載っているカメラはしない）。
  * **手の印**（シーンのレイヤの太線バッチ = HMD の目にもミラーの窓にも映る。
    `Renderer::addLineBatch` を足した = 太線バッチをレイヤ指定で 1 つずつ作れる。
    ギズモの `configureLineBatches` もこれを通る）: 手 = 握りの前後の柄（灰、手の近くに掴める物が
    あれば水色、掴んでいる間は黄）、レイ = 何も指していない 1.5 m（暗い青）・掴める物まで
    （水色）・離れた物を掴んでいる間は手から物まで（黄）、テレポートの放物線と着地点の輪。
  * **確認**: Windows で Release ビルドが通るところまで。**HMD での実機確認は未**（握り /
    トリガーのバインディング、手の向き = grip / aim の -Z、掴み心地の利得、投げ、テレポート）。
- **コントローラの本物のモデル**（`openxr/OpenXrRenderModels.{h,cpp}` + `app/XrControllerModels.{h,cpp}`）:
  **ランタイムが拡張で渡すデバイス本物の glTF（GLB）**を手に描く。
  拡張はランタイムが持つ最初の 1 つだけを有効にする（`RenderModels::chooseExtensions`、起動ログの
  `controller model extensions offered by the runtime:` に出ている物の一覧）:
  ①**XR_EXT_interaction_render_model**（+ XR_EXT_render_model + XR_EXT_uuid。Khronos 共通。SteamVR が
  出しているのを確認）= 最初の xrSyncActions の後とモデルが入れ替わったイベントで ID を数え上げ、ID ごとに
  モデル → 性質（cacheId・動くノードの数）→ 資産（GLB とノード名、cacheId ごとに覚えて読み直さない）。
  置き場所はモデルの空間（原点 = glTF の原点）を目と同じ表示時刻で測り、追えていなければ描かない。
  どの手かは `xrGetRenderModelPoseTopLevelUserPathEXT`（毎フレーム）。ボタン・トリガー・スティックの
  ノードは `xrGetRenderModelStateEXT`（親のノードの座標で glTF のノードの local を置き換える。見えない
  ノードはスケール 0）。[Steam Frame 版](xr-viewer.md#steam-frame)の EXT モデルは本体が消えないよう、
  非表示や姿勢の取得失敗、親から 20 cm を超える位置、不正な回転では `frameMotion` で入力から補う。
  SteamVR の部品名を使い、GLB の初期姿勢に筐体基準の支点まわりの回転と押し込みを重ねる。
  スティックは最大 20°、十字キーは最大 7°、A/B/X/Y は 1.4 mm。入力が無い部品は初期姿勢に戻す。
  スティックは移動の入力、左右のトリガー・握りは `trigger/value`・`squeeze/value` の連続値で
  最大 12.5°・9.5° まで回す。クリック時は 14°・11°。連続値と `FrameButtons` の追加のクリックは
  表示専用で、掴み・テレポートの判定には使わない。割り当てを拒まれたら連続値、追加クリックの順に
  除いて再度提案する。
  実体を作るときに `setModelInstanceTint` で地色を 1.5 倍にして無彩色の発光を 0.016 加える。
  モデルの原点と握りの距離が 20 cm を超えるか
  有限でない場合は、追跡中の握りの位置と回転を使う。glTF の拡張は gltfio が読める物の一覧を渡す（`kGltfExtensions`）。
  ②**XR_FB_render_model**（Meta。PC の Meta のランタイムは出していない = Quest 単体向け。APK の
  マニフェストに `com.oculus.permission.RENDER_MODEL`）= `/model_fb/controller/left|right` の性質を
  60 フレームごとに見て、鍵が出たら `xrLoadRenderModelFB`。動くノードは無い。
  ③**XR_MSFT_controller_model**（WMR、EXT に置き換えられた古い物）= 手ごとの鍵 → GLB・ノード（名前 +
  親の名前）→ 毎フレームのノードの姿勢。
  **FB と MSFT の「モデルの原点 = 握りの姿勢（grip）」は仕様の本文で確かめていない**（実機で向き・位置が
  ずれていたらここ）。glTF とモデルの空間の座標は変換せずそのまま使っている。
  OpenXR の値は `Session::controllerModels`（`ControllerModel` = 鍵・GLB・ノード名・ルートとノードの姿勢。
  OpenXR の型を出さない）で、描画のループ（main の xr モードと XR ビューアの EngineApp）が目を描く前に
  `XrControllerModels::update` へ渡す: GLB が替わったら `Renderer::loadModelFromMemory`（`GltfLoader` に
  メモリから読む口を足した。鍵は "openxr:" + 鍵）で読んで手ごとに実体を 1 つ、ルート = 空間の置き場所
  （`xrStage`）× ランタイムの姿勢、ノードは `Renderer::setModelInstanceNodeTransform`（GltfLoader が
  `NameComponentManager` で glTF のノード名を付けるようにした。実体ごとに名前の表を深さ優先で 1 回作る）。
  モデルを描いた手は `xr::HandInput::modelShown` で Scene がふだんの灰色の柄を描かない（掴める物が
  近い = 水色・掴んでいる = 黄の柄は描く = 材質を書き換えずに知らせる）。モデルはシーンのレイヤ =
  ミラーの窓・他のカメラにも映る。GLB は出てきた瞬間に描画のループで読む（1 フレーム遅れることがある）。
  物理なしの版（XrViewerApp）は未対応。
  **ランタイムがモデルをくれない手は汎用のコントローラ**（`assets/models/xr/generic_controller.glb` =
  `samples/xr_controller/gen_controller.py`。標準ライブラリだけで GLB を書く = 回転体と角の丸い箱の
  組み合わせ。特定の製品は写していない。約 1 万三角形・250 KB）: 座標が OpenXR の握りの姿勢そのもの
  （-Z = 親指の側、+X = 右、+Y = 手の甲の側、トリガーと握りボタンは -Y の側）なので、ルートを握りの姿勢に
  置くだけ。左右で同じモデル。動くノード `trigger`（X 軸まわりに -16°）・`squeeze`（+Y へ 2.5 mm）・
  `thumbstick`（18° まで傾く）を、このエンジンが読んでいる入力（トリガー = テレポート・握りボタン = 掴むの
  真偽、スティック = 左手は歩く・右手は回る / 上下の値）で 0.05 s なまらせて動かす。動かすのは置いた姿勢に
  重ねる形（`setModelInstanceNodeTransform` の relative = GltfLoader が名前の表を作るときに glTF の元の
  local を覚える）。ノード名と動き方を変えたら gen_controller.py の冒頭と XrControllerModels.cpp の両方を
  直す。ランタイムのモデルを読めないときやモデルの空間だけを見失ったときは、その手を汎用に替える。
  握りの姿勢が無ければ照準（aim）の姿勢で表示だけを近似し、掴み・投げの判定は変えない。
  どの姿勢も無効なら隠す。モデルの追跡が戻るとランタイムの実体を再利用する。汎用も読めなければ
  握りの姿勢がある手には線の印を出す。表示が切り替わると `controller display (left/right)` を記録する。
  エンジン版の `CharonXrViewer --check-controllers` で、模擬した左右の姿勢と同梱 GLB を使い、
  汎用・ランタイム・追跡の途切れと復帰・原点のずれ・照準のみ・両手とも無効の描画を確認できる。
  Steam Frame の模擬入力では部品の姿勢による動きと実体ごとの明るさに加え、全部品の姿勢が
  無効でも左右それぞれのスティックと右 A が入力で動き、離すと戻ることを画素の差で検査する。
  左右のトリガー・握りは 0 → 40% → 80% → クリック → 0 の各段階を比較する。
  **確認**: Windows で本体と XR ビューア（PC 版）の Release ビルドが通る、SteamVR のランタイムで 3 つの
  EXT の拡張を有効にしたインスタンスが作れる（HMD が無いので xrGetSystem で窓モードへ）、PC の Meta の
  ランタイムはどれも出さない。Steam Frame 実機では汎用・固有モデルの表示と固有モデルのスティック、
  ボタン、トリガー・握りの半押しを確認。SteamVR 2.19.5 では初回表示時に左 9・右 12 ノードが一致しても
  有効な部品姿勢が左右とも 0 件で、入力から動きを補う経路を使った。FB の Quest 単体・MSFT は未確認。
- **UI**: 3D の板（camera / world の Canvas）は HMD の目に出て、手のレイ + トリガーでボタンを押せる
  （下の「UI（Canvas）」の章。overlay の Canvas は映像の重ね描きなので HMD には出ない）。
- **未（次の段）**: HMD の目に出す overlay の UI、
  Phase 4 = 全天球（360°）の配信。しゃがみ、XR カメラのギズモのアイコンの区別、手の
  モデル（コントローラではなく手そのもの = ハンドトラッキング）、手と物の当たり（押す・叩く）、両手で持つ、掴んだ物をスティックで
  近づける / 遠ざける も未。
