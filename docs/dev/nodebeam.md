# ノード＆ビーム構造（汎用のソフトボディ。`src/nodebeam/` + `components/NodeBeamComponent` + `scene/SceneNodeBeam.cpp`）

質点（ノード）を、ばね + ダンパ + 塑性 + 破断を持つビームで結んだ網を独自のソルバで積分する
**汎用のソフトボディ**（BeamNG の jbeam と同じ考え方）。**エンジンは何の形かを知らない**: 網の形・
質量の配り方・剛性は全部**資産**（`<nodebeam>`。プレハブと同じ流儀の名前付きアセット、グローバルなら
`assets/nodebeams/<名前>.xml`）が持ち、`<body>` の `<nodebeam name/>` で付けた物がシミュレート中に
へこみ・ちぎれ・車輪が外れる - どれも作り込んだ壊れ方ではなく網の結果。**ソフトボディ車はこの資産の
1 つ**（下の「ソフトボディ車の雛形」）。以前はエンジンに組み込みの `<softcar>` 節（寸法から網を毎回
作る・Inspector の専用節）だったが、汎用の網 + 編集できる資産に置き換えた（2026-12-20）。

```
資産 <nodebeam>（NodeBeamDesc = ノード・ビーム・車輪・<powertrain>・<steering>・<flexbody>）
  ├ nodebeam/NodeBeamXml   … 文書（シーンの <asset> とライブラリのファイルが同じ書式）
  ├ nodebeam/NodeBeamSolver… 2000 Hz 以上で積分（純粋）
  │     力: 重力・ビーム・空気抵抗・駆動 / 制動トルク
  │     接触: 地面の面・テレイン・シーンの剛体（箱・球・プレハブの collide 部品）
  ├ nodebeam/FlexBody      … glTF の頂点を網に結び付ける見た目（読み込みは FlexMeshFile = cgltf）
  └ nodebeam/NodeBeamEdit  … 構造編集（ノード / ビームの追加・削除と番号の付け替え・役割ごとの倍率）
NodeBeamComponent（PHYSICS）: 積分・剛体へ反力・代理のボディを当てはめた姿勢へ置き直す
NodeBeamComponent（RENDER）: flexbody を変形メッシュで描く・構造編集モードの線と印
Scene（SceneNodeBeam.cpp）: edit.nodebeam.*・ギズモでノードを動かす・/scene の JSON
```

- **`src/nodebeam/` は Chrono も Filament も知らない**（`vehicle::Vec3 / Quat` を使う。flexbody の
  glTF の読み込み `FlexMeshFile.cpp` だけ cgltf = `core/CgltfPrefix.h` の wiz_ 付きの名前で、実装は
  `physics/MeshCollision.cpp` の 1 か所）。`NodeBeamTypes.{h,cpp}`（設計値・`clampNodeBeam`・
  `samePhysics`・`frameNodes`・`restBounds`）、`NodeBeamXml`、`NodeBeamSolver`、`FlexBody`、`NodeBeamEdit`。
- **資産の書式**（`NodeBeamXml.h` の冒頭が正）: `<nodebeam name rate drag frame>` の中に
  `<powertrain>`（任意。**車輪付きの `<body>` と同じ書式・同じ読み手** = `vehicle::powertrainFromXml`、
  `<engine>` `<clutch>` `<gearbox>` `<diff group>` `<center>`。デフの group は車輪の axle の番号の文字列
  "0" "1" …。既定は最大トルク 280・最高 6800 rpm・前 0.4 = `defaultNodeBeamPowertrain`。以前の短い
  書き方 `<powertrain torque maxrpm final center diffs="open lsd">` も読む。vehicle::Powertrain =
  エンジン・自動クラッチ・自動変速・デフを driven の車輪へ）・`<steering speed rate>`・`<node pos mass friction radius
  collide group>`（**並び順が番号**）・`<beam a b k c rest deform strength role kind lo hi steer>`・
  `<wheel hubin hubout tread rows axle driven brake handbrake>`・`<flexbody mesh groups wheels tint>`。
  既定値と同じ属性は書かない。rest = 0 は静止位置の距離（予圧なし）、`kind="bounded"` は [lo, hi] の
  外だけ効く（バンプストップ）、`steer="舵 -1 の長さ 舵 +1 の長さ"` のビームは舵で自然長が変わる
  （hydro）。`role` は body / tire / arm / spring / bump / axle（損傷の数え方・車輪の付け根の判定・
  一括の倍率の単位）。**車輪の部品**（`Node::wheel`、文書には書かない）はハブとトレッドと、そこから
  axle のビームで（何段でも）つながったノード（= ナックル）を `clampNodeBeam` が付け直す。arm の
  ビームのうち車輪の部品につながるものが全部切れたら、その車輪の spring / bump も切る（車輪が外れる）。
  上限 2 万ノード・10 万ビーム・32 輪・flexbody 16。壊れた参照（範囲外・同じノード 2 回）のビーム・
  車輪は落として warnings。シーンの文書では `<asset>` に `<nodebeam name file/>`（グローバル = 参照
  だけ）か中身ごと（ローカル）、`<body>` に `<nodebeam name rgba/>`（rgba = flexbody の tint の色）。
  **旧書式の `<softcar>`** は警告して `<nodebeam name="softcar"/>` に読み替え、宣言が無ければ
  `<nodebeam name="softcar" file="nodebeams/softcar.xml"/>` を足す（寸法などの属性は使わない）。
- **代理のボディ**: 付けたオブジェクトは **geom の無い固定のフレーム**（`clampBody` が shape /
  collision = None・fixed = true に揃え、車両・粒子のソフトボディとは併用しない）。係が毎ステップ
  `placeBody` で**構造のノードに当てはめた姿勢**（重心 + Müller らの反復による最小二乗の回転。前の回転
  から温める）へ置き直すので、Chrono 側から見れば普通のオブジェクト: イベントのカメラ追従
  （`follow_car`）・制御器の `body:<名前>.x`・選択（`Scene::pickBoxAt` が資産の静止位置の外接箱で
  当てる = `pickVolumes` の nodeBeamBounds）・ギズモ・階層一覧（🕸）・保存の番号の詰め。当てはめる
  ノードは車輪以外（`frame` の群があればその群 = `frameNodes`）。原点は資産のローカルの原点。
  速度は 0 のまま（固定の物）なのでセンサの vx などは読めない（未）。マウスの掴みも効かない（未）。
- **1 サブステップ**（`NodeBeamSolver.h` の冒頭が正）: 力（重力・ビーム・空気・車輪の
  トルク）→ 速度 → **接触（速度の段階）** → 位置。陽解法（半陰的オイラー）なので刻みは網の硬さで
  決まる: `init` が M⁻¹K と M⁻¹C の最大固有値（べき乗法、80 回）から dt² λk + 2 dt λc ≤ 3 になる
  刻みを見積もり、資産の `rate`（既定 2000 Hz）より細かくする必要があれば自動で上げる（上限 6000 Hz）。
  - **塑性**: ひずみが `deform` を超えたら自然長をその分だけ動かす（`scale` = 自然長の倍率。hydro は
    設計の長さ × scale なので、曲がったアームは舵を切っても曲がったまま）。
  - **破断**: 設計の自然長から `strength` を超えて**伸びた**ビームは切れる（縮みでは切れない = 潰れる）。
  - **接触は速度の段階で解く**: いまの位置でめり込んでいたら外へ戻る法線速度を足し（Baumgarte:
    1 サブステップにめり込みの 20%、上限 2 m/s）、めり込んでいなければこの速度で進んだ先がめり込まない
    分だけ法線の速度を足し、接線の速度を μ dvn まで止める（速度レベルのクーロン摩擦 = 止めた物は坂でも
    滑らない）。動く剛体（`Collider::tag >= 0`）には同じ力積を逆向きに返し、**質量のある動く形とは換算
    質量で分け合う**（無いと 25 kg のノード 1 個が 20 kg の箱を自分より速く押し出した）。
  - **車輪の角速度はトレッドの速度から測る**（ハブ軸まわりの角運動量 ÷ 慣性）。駆動 / 制動トルクは
    トレッドのノードへ接線方向の力として掛け、反トルクは構造のノード全体へ剛体を回す形で返す（付け根の
    arm が全部切れた車輪は返さない、arm の無い車輪 = 構造と一体なら返す）。制動の上限は車輪ごとの
    `brake` × ブレーキ + `handbrake` × ハンドブレーキ、止まりかけたら回転角を覚えて戻すばね（静止摩擦の
    代わり）。車輪の左右（ハブの外側が ±X）は静止位置から決める。
  - 駆動系（`<powertrain>` があるときだけ）: 軸の数 = 車輪の `axle` の最大 + 1、軸の前後の位置 = その
    軸のハブの平均（前 = -Z）、デフは `diffs` の軸ごと。無ければ車輪は転がるだけで、ブレーキは入力を
    そのまま使う。舵は `<steering>`（速度 `speed` で上限が半分、`rate` で動く速さ）。
  - 速度 300 m/s で丸める安全弁、NaN は `failed()` = 係が設計の姿勢から作り直す。
- **作り直しの合図**: シミュレートの開始・Reset（`runGeneration`）・**網に効く**資産の変更
  （`samePhysics` = ノード・ビーム・車輪・駆動系・舵・刻み。flexbody は比べない）・積分の失敗。係は
  資産の写しを `EditorState::nodeBeamVersion()` が変わったときだけ取り直す。エディタに戻ると実行状態を
  捨てる。描画へ渡す写しには世代と作り直しの番号を付け、今の世代でない写しは描かない・番号が違う
  写しどうしは補間しない。
- **当たる相手**（物理 1 ステップに 1 回、外接球 + 進む距離 + 1 m の内側だけ集める）: 地面の面
  （置き場所の面と広さ、`groundEnabled` のときだけ）・テレイン（当たり判定があるときだけ）・シーンの
  剛体（箱 = 向き付きの箱、球、凸包と三角メッシュ = `Scene::meshHalfExtents` の外接箱、プレハブの
  collide 部品）。動く剛体には質量を渡してサブステップの間も受けた力積で速度を上げ、反力は力 + 力の対で
  `applyForceAtPoint`。**見ないもの（未）**: 粒子のソフトボディ・他のノード＆ビームの物・自己衝突・
  ケーブル・水面 / 流体。
- **見た目は flexbody**（`FlexBody.h` の冒頭が正。BeamNG の flexbody）: 網は粗いので、見た目は glTF の
  メッシュにして各頂点を網に結び付ける。既定は**近くのノード 3 つの斜交座標**（p = n0 + a e1 + b e2 +
  c ê3、候補は `groups` の群 = 空なら車輪以外の全ノード、組の最小の間隔 = 候補の最近接距離の中央値の
  3 割、一直線に近い組は避ける）、`wheels="true"` は**一番近い車輪**のハブの軸の点とトレッドの隣り合う
  列の弦の点を半径の倍率で結ぶ（半径はトレッドの節点の半径を補間 = 丸いまま回る。行は hubIn → hubOut を
  rows − 1 等分）。結び付けは静止位置で解く = 網を剛体のまま動かせば頂点もそのまま付いてくる（誤差 1 µm
  未満）。**描画**（RENDER の onRender、オブジェクト一覧のロックの中）: プリミティブごとに
  `Renderer::addSoftShape`（滑らかな法線）、色と材質は glTF の材質（baseColorFactor・metallic・
  roughness・emissiveFactor × KHR_materials_emissive_strength）、**`tint` の名前の材質は置いた物の
  色・材質**（Inspector の色・イベントの SetColor が効く）。ノードの静止位置・群・車輪・flexbody が
  変わったら結び付け直す（ビームだけの変更では結び付け直さない。構造編集で見た目を隠している間は
  結び付けを遅らせる）。読めない glTF は LOGW を 1 回で描かない。シミュレート中は物理パスの間を
  補間したノード、エディタは設計の網を代理の姿勢へ置いたもの。
- **構造編集モード**（プレハブ編集モードと同じ作り。プレハブ編集とは排他）: オブジェクトの右クリック
  →「🕸 構造を編集」（Inspector のオブジェクトの「🕸 構造を編集」も）= `edit.nodebeam.open`。状態は
  `EditorState::nodeBeamEditObject()`、映像ヘッダーに「◀ 戻る」（Esc でも）。その間は見た目を隠し
  （`edit.nodebeam.skin` で出せる）、**ビームの線（青）・選んだノードのビーム（水色）・ノードの印（橙の
  十字）・選んだノード（黄）**を細線セットでエディタカメラのビューに重ねる。**ビューのクリックは
  ノードだけを選ぶ**（GizmoComponent の `pickNode` = 投影した距離、選択は `SelKind::Node`）、ギズモの
  対象の種類 7 = ノード（移動だけ。回転・拡縮は移動に丸める）で、ドラッグは `Scene::moveNodeBeamNode` が
  設計の姿勢で資産のローカルへ直す。Inspector（`secNodeBeam`、`web/nodebeam.js`）: 資産の情報・
  「＋ ノード」（選んだノードの写しを隣に）・「⧉ 複製して改造」（このシーン専用の写しを作って付け
  替える = 雛形を壊さない）・選んだノードの位置 / 質量 / 摩擦 / 当たりの半径 / 当たる / 群・
  「⟷ ビームを張る…」（次に選んだノードとの間に張る。硬さは隣のビームから写し、ばね定数は長さに反比例）・
  つながったビームの k / c / へこみ / 破断 / 役割（相手のノードをクリックで選び直す）・役割ごとの倍率
  （k / c / へこみやすさ / ちぎれにくさ）・駆動系と舵の数値・車輪ごとの駆動 / ブレーキ / ハンドブレーキ・
  刻みと空気抵抗。Delete で選んだノードを消す（つながったビーム、ハブ・トレッドなら車輪ごと消えて番号が
  詰まる）。flexbody・群の残りは 📄 XML。シミュレートに入る・物が消える・資産が消えると抜ける。
- **コマンド**（EditorComponent が Op へ積み、`Scene::applyNodeBeamOp` が物理スレッドで実行。編集は
  `EditorState::replaceNodeBeamAsset` で資産ごと差し替える）: `edit.nodebeam.open {index} / close /
  skin {on}`、`add {name, from}`（from = 複製元、無ければ空の資産）・`remove {name}`・`attach {index, name}`・
  `detach {index}`、`set {asset, rate, drag, frame, powertrain{enabled torque maxrpm final center},
  steering{speed rate}, wheel{index driven brake handbrake axle}}`、`node.add {asset, index, pos}`・
  `node.set {asset, index, pos mass friction radius collide group}`・`node.remove`、`beam.add {asset, a, b}`・
  `beam.set {asset, index, k c rest deform strength role bounded lo hi}`・`beam.remove`、`role {asset, role,
  k c deform strength}`（asset を省くと編集中の資産）と `select.node {index}`。`edit.add {shape:"none",
  nodebeam:"名前"}` がカメラ正面の地面に置く。グローバル / ローカルはライブラリの共通の口
  `edit.lib.share / unshare / import / delete {kind:"nodebeam"}`（`Scene::nodeBeamLibraryKind`、保存は
  変わったものだけ書く）。`/scene` の `nodebeams`（資産の一覧）・`library.nodebeams`・`nodebeamEdit`
  （構造編集の中身 = 役割ごとの本数・車輪・flexbody・選んだノードとつながったビーム 64 本まで）・
  objects / selected の `nodebeam`（名前）。
- **UI**: アセットパネルの 🕸 タイル（ローカル / グローバル。ダブルクリック = カメラ正面に置く、薄い
  グローバルのタイルはこのシーンで使ってから置く。右クリック = 置く・選択オブジェクトに付ける・複製・
  グローバル / ローカル・削除）、何もない所の右クリックに「🕸 新しい（空の）ノード＆ビーム構造…」、
  オブジェクトの右クリックに「🕸 構造を編集 / ノード＆ビーム構造を外す」、Inspector のオブジェクトに
  付いている構造の名前と案内（剛体の車両・粒子のソフトボディの欄は隠す）。
- **入力は剛体の車両と同じ `drive` コマンド**（W / S / A / D・Space・ゲームパッド）。係は `drive` を
  **消費しない**ので、剛体の車両とノード＆ビームの物が同じ入力で走る。計測値は `/stats` の `nodebeam`
  （速度・rpm・ギア・損傷・へこんだ / 切れたビームの数・付いている車輪 / 車輪の数・駆動系の有無・
  ノード / ビーム数・刻み・計算時間）で、駆動系があって剛体の車両が無ければ `vehicle` にも同じ値を
  入れる（オーバーレイの「car」欄に damage が出る）。
- **確認（2026-12-20、Windows・Release）**: スクラッチの単体テスト（雛形の XML の往復が文字列まで一致、
  静置で 1.07 cm 沈んで釣り合う・全開で 0→93 km/h 10.1 s・105 km/h から 41 m で止まる = 組み込みだった
  頃の数字と同じ、flexbody を網と一緒に剛体のまま動かして頂点のずれ 1 µm 未満）。web モード（softcar.xml）:
  警告 0 件で読める・flexbody の見た目で描ける・8 秒の全開で 82 km/h（実時間 1.00 倍・1 ステップ
  1.3 ms）・箱の山に当たってへこむ・地面の外で落ちる、構造編集モード（右クリックで入る・網とノードの
  線・ノードのクリックで選んでギズモの Y で 0.32 m 動かす・Inspector・Esc で抜ける）、複製して改造
  （このシーン専用の写しに付け替わり、/scene.xml に中身ごと入る）、ノードの追加 / 削除・ビームを張る /
  変える / 消す・役割ごとの倍率・駆動系の数値を変えて走らせる、旧書式の `<softcar>` を警告 1 件で
  読み替える。**未確認**: グローバルにする / ローカルにする / ライブラリから使うの往復（共通の口なので
  プレハブと同じ）、XR ビューア（エンジン版）のビルド。
- **未**: ノード＆ビームの物どうし・自己衝突、粒子のソフトボディとの接触、ちぎれたパネルの分離
  （三角形は残って伸びる）、タイヤのパンク・空気圧、ABS / TCS、制御器との接続（センサ・
  アクチュエータ）、マウスの掴み、複数スレッドでの積分、構造編集での複数選択・範囲選択・ノードの
  複製の一括・車輪 / flexbody の追加の UI（いまは 📄 XML）、シミュレート中のビームの損傷の表示
  （以前の「ビームを表示」は構造編集モードに置き換えた）。

### ソフトボディ車の雛形（`assets/nodebeams/softcar.xml` + `samples/softcar/`）

見本は `assets/scenes/softcar.xml`（ジャンプ台・箱の山・固定の壁・追従カメラ）。雛形の資産
（256 ノード・1480 ビーム・4 輪・`<powertrain>`・舵で伸縮するタイロッド）と見た目
（`assets/models/softcar/body.glb` = 塗装 `paint`・窓・樹脂・ライト、`wheels.glb` = タイヤと
ホイール）は **`samples/softcar/` の道具 `gen_softcar`** が寸法と硬さから書き出したもの（エンジンの
ビルドには入らない。手順は同じフォルダの README）。中身は以前エンジンに組み込みだった生成器:
- **網の作り**（`SoftCarBuilder.h` の冒頭の図が正）: 車体は前後に `sections` 個（既定 12）の断面を
  並べ、各断面は 8 ノードの輪（フレーム 2・シル 2・ベルトライン 2・屋根 / ボンネット 2）。断面の中は
  全ノードの組、隣の断面とは同じ番号と隣の番号（せん断）、1 つおきとは同じ番号（曲げ）。ばね定数は
  長さに反比例。質量は前 30% を 1.6 倍、断面の中は床ほど重く屋根ほど軽く（重心 約 0.55 m）。
  車輪 = ハブ 2 点 + トレッドの輪 2 列（`treadNodes` 個ずつ）、トレッドは両方のハブへスポーク（空気圧の
  代わりの径方向ばね）、周方向のビームはスポークの 24 倍硬い（`kHoop`）。
  **サスはダブルウィッシュボーン**: ナックル = 車軸の 2 点 + キングピンの上 + ナックルアーム + 前の点の
  固い 5 点（axle のビーム）、下のアーム = 内側のハブ → 床のフレームの前後、上のアーム = キングピンの上
  → サスタワー（下より短い = バンプでネガティブキャンバー）、タイロッド = ナックルアーム → ラック
  （前輪は舵で長さが変わる = キングピンまわりに回したときの距離、アッカーマン付き）。ばねの予圧は設計の
  姿勢が 1G の釣り合いになるように、機構を 1 次で解いたモーション比と仮想仕事から出す。以前の
  スイングアーム・車軸の線上のタイロッドの形で起きた不具合（キャンバー 20〜30°・舵が効かない・トーの
  振れ）は直してある。
- **見た目**（`SoftCarMesh`）: 屋根の線（単調 3 次エルミート補間）・平面の角の丸み・断面 22 点・
  ホイールアーチ・前後の面（バンパー・グリル・前照灯・尾灯）を寸法から作り、静止位置で評価した頂点を
  GLB に書く（約 9100 三角形）。エンジンの flexbody が読むときに網へ結び付け直す。
- **書き出しの約束**: ノードの群は外板 `shell`・サスタワーとラック `body`・ハブとナックル `hub`・
  トレッド `tread`、flexbody は body.glb（`groups="shell" tint="paint"`）と wheels.glb（`wheels="true"`）、
  ブレーキは車輪ごと 1800 N·m・後輪のハンドブレーキ 2700 N·m、デフは前 open・後 lsd。
- 別の寸法の雛形も作れる（`gen_softcar truck --length 6 ...`）。書き出した後の改造はエンジンの中で
  （構造編集モード・📄 XML）= 道具は「最初の形」を作るだけ。
