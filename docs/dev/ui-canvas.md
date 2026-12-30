# UI（Canvas。`src/ui/` + `scene/UiState` + `components/UiInputComponent` / `UiRenderComponent`）

Unity の Canvas に相当する UI。**書き方（属性・要素・ノード・エディタの操作）は `docs/ui-xml.md` が正**で、
ここには 3D の空間に出す板まわりの作りだけを書く。見本は `assets/scenes/ui.xml`。

- **表示方法は 3 つ**（`<canvas mode>`、`ui::CanvasMode`）: `overlay`（映像の上に重ねる。後処理を
  切った 2 枚目のビューに描く）・`camera`（カメラの正面 `distance` m 先に付いてくる板）・`world`
  （3D の空間に立つ板。`pos` / `euler` / `size`）。camera と world は**板（Plate）= 主のシーンの
  エンティティ**で、物に隠れ、`<visual>` の後処理が掛かり、どのカメラのビューにも HMD の目にも映る。
  板の姿勢と可視はビューごと（`Renderer::applyUiVisibility(viewIndex)` を各ビューを描く直前に当てる）。
- **Canvas の属性は表 `kCanvasAttrs`（`ui/UiTypes.h`）が唯一の定義**: 1 行足すと XML の読み書き・
  `/scene` の `ui.schema`・Inspector の欄（`web/ui-inspector.js` は schema から組む）が付く。
- **板の置き方の式は `ui/UiPlane.h`（純粋）と `Scene::canvasPlane`（`scene/SceneUiPlane.cpp`）の 1 か所**。
  描画（UiRenderComponent の `placePlates`）・マウスの当たり（UiPointerInput）・選択枠・ギズモ・手の
  レイが全部ここを通る = 見えている板と当たる板が食い違わない。
- **物に付ける（`body="名前"` + `follow="pose|position"`、world だけ）**: 板を名前のある `<body>` に
  付ける。pose = `pos` / `euler` がその物のローカル（一緒に回る）、position = 位置だけ足す（転がる
  球の名札）。変換は `SceneUiPlane.cpp` の `attach` / `detach` が唯一の定義。**付け先は名前で引く**
  （番号ではない = 保存で番号が詰まっても付け替え不要、プレハブやイベントの番号の掃除にも関わら
  ない）: RENDER の `Scene::refreshCanvasAnchors`（applyToRenderer の先頭、`buildRenderFrame` の直後）が
  「付いた板の body 名（`UiState::copyAttachedBodiesIfChanged`、UI の版が変わったときだけ）→ 物の
  番号 → 描くフレームの姿勢（`renderPoses_` = 物と同じ補間）」の表 `canvasAnchors_` を毎フレーム作り、
  他のスレッドは `Scene::canvasAnchor`（`canvasAnchorMutex_` = 末端のロック）で読む。**その名前の物が
  無い板は出さない・当てない**（LOGW を 1 回）。物を消しても body は書き換えない。エディタで body /
  follow を変えたときは、同じ操作で pos / euler を書いていなければ見た目の場所を保つローカルへ書き
  直す（`Scene::keepCanvasPlaceOnRebody`、SceneEdit の UI の操作の後。PHYSICS なので
  `bodyFrameByName` = 最新の姿勢で引く）。ギズモ（対象の種類 6）は `Scene::worldCanvasFrame` で
  ワールドの置き場所を読み、`Scene::placeCanvasWorld` がローカルへ直して書く。
- **カメラの方へ向ける（`billboard="none|yaw|full"`、world だけ）**: yaw = 立てたまま（上 = +Y）表を
  見る人へ回す、full = カメラと同じ向き（`ui::billboardAxes`）。euler と付け先の回転は向きに使わない。
  見る人で板が変わるので、`ui::canvasFollowsCamera`（camera の板と billboard の板）のときだけ
  `Scene::viewBasis(カメラ)` を読み、UiRenderComponent はビューごとに板を置き直す（素の world の板は
  全ビューで 1 回）。
- **ポインタの枠**（`UiState::pointers_`）: カメラのスロットごと + **手ごとに 2 つ**
  （`UiState::handPointerSlot`、`kPointerSlots`）。板のボタンの hover / pressed は、板を映すカメラの
  枠と手の枠のどれかが指していれば付く（板の中身は全カメラで 1 つ）。ボタンの当たりの規則は
  `scene/UiHit.{h,cpp}`（`uihit::buttonOnCanvas` / `pointerOver`）で、マウスと手のレイが共用する。
- **OpenXR の HMD**: 目は `views_` に入らないので、main が目を描く前に
  `Renderer::setXrUiView(HMD のカメラのビュー番号)` を渡し、`renderXrEye` がそのビューの板の姿勢と
  可視を当てる（= 板の `cameras` は HMD で見ている XR カメラの番号で決まる）。**overlay は HMD に出ない**
  （映像の重ね描きなので、ミラーの窓とブラウザだけ）。camera の板と billboard の板は HMD の頭で置く:
  main が毎フレーム `Scene::setHmdHead(カメラ, 頭 = 両目の中点, 向き, floorLevel)` を渡し、`viewBasis` が
  `CameraObject::xrStage` × 頭を基底にする（0.5 s より古い頭は使わずカメラの基底へ戻る）。
- **手のレイで板のボタンを押す**（`scene/SceneXrUi.cpp` の `Scene::updateXrUi`、RENDER。
  `updateXrHands` の先頭から呼ぶ。シミュレート中だけ）: 指す向き（aim、無ければ握り）のレイ（10 m）を
  `Scene::plateUnderRay` で板に当て、ボタンの上なら hover、**トリガー**を引いて pressed、同じボタンの
  上で離すと `UiState::pushClick`（camera = HMD のカメラ。マウスと同じく PHYSICS の `takeClicks` →
  OnUiClick）。**板を指して引いたトリガーは UI が取る**（`XrUiRay::captured` = 離すまでテレポートの
  狙いにしない。板の外で引いたトリガーは従来どおりテレポートで、引いたまま板を横切っても押さない）。
  物を掴んでいる手は UI を指さない。印は手のレイ（板まで）と当たった点の輪（pressed = 黄、ボタンの
  上 = 水色）。手前の物に隠れた板にも当たる（マウスと同じ）。
- **確認**: Windows で Release ビルドと、web モードのブラウザで見本（`ui.xml` の `ball_tag` =
  球の名札・`box_label` = 箱の面の札）: 掴んで運んだ球に名札が付いていく・カメラを回しても
  名札が表を向く・箱の札は箱の向きのまま・付け先 / 付き方を替えると pos / euler が見た目を保つ
  値に書き直る・ギズモの移動がローカルの pos に入る・無い名前の警告・板と overlay のボタンの
  クリック。**HMD での実機確認は未**（目に板が出る・頭に付く板・
  手のレイとトリガー・テレポートとの取り合い）。
- **未**: 板を手で直接触って押す・掴んで動かす、曲面の板、HMD の目に出す overlay、隠れた板の
  当たりの判定、プレハブの部品・車輪・ライト・カメラへ付ける口、ボタン以外の操作部品、アニメの再生。
