# ソフトボディ（`src/scene/SoftLattice.{h,cpp}` + `PhysicsWorld::addSoftBody` + `Renderer::addSoftShape`）

**質点ばね方式**。Chrono の FEA モジュールは使わず、小さな球の剛体
（粒子）を格子状に並べて隣どうしをばねで結ぶ。`<body>` に `<soft .../>`
を書いたオブジェクト（`BodyDesc::hasSoft` / `soft` = `ed::SoftDesc`）が
対象で、形（箱 / 球）と大きさ（size）が格子の外形、mass が全粒子の合計。
サンプルは `assets/scenes/softbody.xml`、UI はアセットパネルの **🫧 Soft
Box / Soft Ball** タイルと Inspector の「🫧 ソフトボディ」節（コンポーネント = 付いている物にだけ出る。
付けるのは「＋ コンポーネントを追加」→ 🫧 ソフトボディ = `edit.set {soft: true}`、外すのは節の
「🗑 ソフトボディを外す」= `{soft: false}`、数値は edit.set の `soft` キー 1 個で部分更新）。

- **四面体のソフトボディ（物理プラグインの約束 v46）**: `<soft type="tetra" young="8e4" poisson="0.15"
  density="1000" [dampingtime="0.033"] vertices="x y z ..." tets="a b c d ...">`。vertices はボディの
  ローカルの頂点（3 個で 1 点）、tets は 4 個で 1 つの四面体の頂点番号（向きはどちらでもよい）。
  格子の欄（res など）は使わず、`SoftDesc::tetVertices / tets / young / poisson / density / dampingTime`
  に入る（JSON も同じ名前、`"type": "tetra"`）。`softlattice::build` は粒子 = 頂点・ばね無し・半径 0 の
  Lattice を返し、描画の表面は外の面（1 つの四面体だけに属する面）を面ごとに頂点を分けた平らな面で張る。
  物理は `SoftBodySpec::tetrahedra` 付きで `addSoftBody` → `PluginWorld::addSoftTetra` →
  `World::addSoftTetra`（有限要素などの解き方はエンジン）。頂点は `World::softNodePositions` で毎刻み
  読み戻し、今の格子と同じ `softParticlePositions` → `latestSoft_` の道で描く。`/cam0/scene` の objects は
  四面体のソフトボディにだけ `nodes`（頂点のワールドの位置、3 個で 1 点）を付ける。
  **組み込みの物理は作れない**（`tetrahedral soft body needs a physics plugin` の警告の後、geom の形の
  剛体に倒れる）。プラグインも作れなければ同じく剛体。

- **格子は `softlattice::build(desc)` の純粋な計算**（Chrono も Filament も
  知らない）。1 軸 `res` 個（2〜8 = 8〜512 粒子）で、箱は各辺を n 等分した
  セルの中心、球は同じ格子を殻ごとに球へ写したもの（spherified cube。殻
  |u|∞ = c が半径 c の球殻へ - 内側の点にそのまま表面用の式を使うと角が
  はみ出る）。当たり半径はセルの半分より少し小さく（0.46 h）、一番外の
  粒子の中心は外形から半径ぶん内側 = **粒子の球の外側がちょうど外形**。
  ばねは構造（隣）・せん断（面と立方体の対角線）・曲げ（1 個おき）の 3 種。
  **硬さは弾性率相当 E (Pa)** で持ち、k = E × 格子間隔にするので解像度を
  変えても材料の硬さが変わらない。減衰は減衰比 ζ（c = 2ζ√(k m/2)）。
  表面は「どれかの添字が端」の粒子を頂点にした 6 面の三角形メッシュ
  （頂点は面をまたいで共有、法線は隣接面の平均 = 角が少し丸い）。
- **PhysicsWorld は粒子を普通のボディとして持ち、代表番号 1 個で操作を
  受ける**（`addSoftBody` の戻り値 = 最初の粒子の physId）。`bodyTransform`
  は粒子群に当てはめた剛体姿勢（重心 + 相関行列の SVD による最小二乗の
  回転）、`placeBody` / `setBodyPose` は静止形状のまま置き直し、
  `setBodyFixed` / `disableBody` は全粒子、`applyForce` は合計質量で速度変化
  を出して全粒子へ等しく、`bodyMass` は合計、`bodyVelocity` は平均、
  `activeContactPairs` は粒子の接触を代表番号で報告。**Scene 側は剛体と同じ
  physId 1 個で扱う**（掴む・イベントの力・固定・衝突トリガー・ギズモ・
  選択の当たり判定がそのまま効く）。ジョイントは代表粒子に付く（限界）。
  `GameObject::lattice`（shared_ptr<const Lattice>）が「ソフトである」印で、
  `snapshot()` が `latestSoft_` に粒子位置を積む。
- **ばねは `step()` の先頭で速度に織り込む**（`SoftBodies::solveSprings`。車両の
  「点に掛かる力」と同じく DoStepDynamics の前に速度を直接書く）。1 本ずつ
  implicit Euler で解く: v' = (v − dt k x / m) / (1 + dt (c + dt k) / m)、
  m は換算質量。これをガウス・ザイデルで `iterations` 回。1 本ずつが無条件
  安定なので**どんな硬さでも発散しない**（硬さが dt に対して大きいときは
  「自然長へ射影する拘束」に近づき、反復不足で形が崩れることはある =
  硬くするなら rate / substeps / iterations を上げる）。Chrono の ChLinkTSDA
  を使わないのは、BB / APGD の反復ソルバは剛性行列を持たず結局陽解法に
  なるのと、Core / Multicore で同じ結果にするため。
- **同じソフトボディの粒子どうしは衝突しない**（衝突ファミリ 8〜15 を順に
  割り当て（0〜7 は剛体の衝突レイヤ）、`SetFamily` + `DisallowCollisionsWith`。旧 API 名にも SFINAE で
  落ち、無ければ粒子どうしも当たるが半径を小さくしてあるので静止では
  触れない）。**粒子は眠らせない**（一部だけ眠るとばねの相手が動いても
  起きず形が固まる。`setSleepingEnabled` が粒子を飛ばす）。
- **描画は形状スロットの 1 つ**（`Renderer::addSoftShape` = 自前の頂点 /
  インデックスバッファを持つ ShapeSlot。色・ハイライト・削除は
  `setShapeColor` / `setBoxHighlighted` / `removeShape` の同じ口）。
  `applyToRenderer` が毎フレーム `softlattice::buildSurface`（粒子中心 +
  法線 × 半径）で頂点と法線を組み、ワールド座標のまま
  `setSoftShapeVertices` へ（姿勢行列は使わない。AABB も頂点から毎回）。
- **作り直しのタイミング**: Inspector の変更（soft の切替・数値・寸法・
  質量）はその場で `rebuildBody`（見た目も粒子から組むので、遅らせると
  大きさが変わらない）。ギズモの拡縮ドラッグ（`resizeObject`）は
  `softRebuildTimer`（0.35 s）で落ち着いてから `stepEditor` が作り直す
  （ドラッグごとに粒子を捨てると退場ボディが溜まる）。
- **文書**: `<soft res stiffness damping shear bend iterations/>`（全部既定値
  付き、`<soft/>` だけでも有効）。メッシュ形状に書くと箱として読む（警告）。
  ブラウザ API は objects[] の `soft: true` と selected の `soft {enabled,
  res, ...}` + `softParticles` / `softSprings`。
- **テストは `tests/softbody/`**（Chrono / Filament 不要。`cmake -S
  tests/softbody -B build-softbody-test && cmake --build build-softbody-test
  && ./build-softbody-test/softbody_test`）: 格子の整合性と法線の向き、
  `<soft>` の XML / JSON 往復、陰解法ばねの安定性。**格子や式を触ったら
  必ず回す**（車両の `vehicle_test` と同じ扱い）。
- **未**: 部分的な固定（上面だけ留める等）、粒子以外の当たり形状、
  破断・塑性、他のソフトボディへのジョイント、四面体メッシュ。
