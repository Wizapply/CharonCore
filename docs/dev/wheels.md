# 車輪の部品（`<wheel>` / `<powertrain>`。`src/vehicle/` + `src/components/VehicleComponent.{h,cpp}`）

NWH Vehicle Physics 2 の構成に倣った**グラフ型パワートレイン + 車輪ごとの
WheelController**。**部品に分けてある**（2026-12-20。以前の `<vehicle>` = 「軸 = 左右 2 輪」の
一式から分解した）: `<body>` に `<wheel>`（車輪 1 本 = レイキャスト式のサス + タイヤ。何本でも =
3 輪・6 輪・トレーラー・車輪付きのロボット）・`<antiroll wheels="a b">`（スタビ）・`<steering>`
（舵の速さと速度感応）・`<powertrain>`（エンジン → クラッチ → 変速機 → センターデフ → group の
デフ → driven の車輪。ノード＆ビーム構造の資産の `<powertrain>` と同じ書式・同じ読み手）を
並べる。車輪のあるオブジェクト（`BodyDesc::hasVehicle` = 車輪が 1 本以上、`vehicle` =
`vehicle::VehicleDesc`）はシミュレート中に VehicleComponent がサス力・タイヤ力・空気抵抗を
Chrono の車体へ「点に掛かる力」として積む（`PhysicsWorld::applyForceAtPoint`）。サンプルは
`assets/scenes/vehicle.xml`。**駆動系の無い車輪は転がるだけ**（ブラウザの運転の入力も受けない =
トレーラー・台車。制御器の `vehicle:<名前>.brake / steer` は効く）。

- **`src/vehicle/` は Chrono も Filament も知らない純粋な数値ライブラリ**
  （自前の `Vec3` / `Quat`）。境界の VehicleComponent だけが詰め替える。
  だから `tests/vehicle/`（小さな 6 自由度の剛体積分器つき）で単体で回せる:
  `cmake -S tests/vehicle -B build-vehicle-test && cmake --build build-vehicle-test
  && ./build-vehicle-test/vehicle_test`（静置・0-100 km/h・制動・定常旋回・
  後退・XML の往復を検査。`--csv` で時系列）。**モデルを触ったら必ずこれを回す**。
- **車輪は剛体にしない（レイキャスト式）**。車体の取り付け点から下へレイを
  飛ばして縮み量を決め、ばね・ダンパの力を取り付け点へ、タイヤの縦横力を
  接地点へ掛ける（`WheelController`）。**レイは車輪の面内の扇**（`<tire
  rays>`、既定 9 本、±60°）: 各当たり点に「半径 r の円が触れる」ときの
  中心の高さ c = L cosθ − √(r² − (L sinθ)²) を縮みに直し、一番高い円を採る
  ので、段差の縁に円として乗り上げる（真下 1 本だと中心が縁を越えた瞬間に
  段の高さぶん縮みが飛んで車が跳ねる。`rays="1"` で旧来の 1 本）。法線は
  当たり点 → 円の中心（縁では斜め = 乗り越える向きにタイヤ力が働く）。
  サス力は静止荷重の 8 倍で頭打ち（1 ステップの衝撃にしない安全弁）。
  VehicleComponent は車体（箱）が何かに触れていたら 1 秒に 1 回 LOGI
  （"chassis is in contact with ..."）- 車輪はレイで接触しないので、出たら
  車体が段や壁に当たっている、の切り分け用。地面は物理の床と同じ **y = 0 の平面**
  として見るのに加え、**シーンの剛体（箱・球。ソフトボディと自分自身は
  除く）にも当てる**（VehicleComponent が `GroundQuery` を組む。当たり判定は
  `VehicleMath.h` の `rayHitsOrientedBox` / `rayHitsSphereSurface`、レイの
  始点が箱の中なら無視 = 車体と重なった箱を地面と取り違えない）ので、
  階段や坂の上を走れる。レイキャストなので乗った物に力は返さない（固定の
  段差向き）。**プレハブの collide 部品にも当てる**（下の「プレハブ」の章。
  物理の複合形状と同じ形なので、レイと接触で段の位置が食い違わない。
  一覧は `prefabVersion` が変わったときだけコピー）。**階段は専用の
  オブジェクトでも組み込みでもなく、グローバルのプレハブ `assets/prefabs/stairs.xml`**
  （全段を `collide="true"` の箱の部品として並べたもの。原点は**全体が収まる箱の
  中心**、各段は床から段の高さまでの中実の箱）: アセットパネルの 🧩 stairs の
  タイルを何も選ばずにダブルクリックすると、それを付けた **geom の無い固定ボディ**
  （`ShapeKind::None`、下記）がカメラ正面に置かれる（上の「ローカルとグローバルの
  アセット」の章）。置いたあとは「プレハブを編集」で段を動かせる。
- **車輪と車体の飾りの描画はプレハブ**（下の「プレハブ」の章）。**エンジンが自分で描くのは
  プレハブを付けていない車両の車輪（`<tire radius width>` の円柱）だけ**（`vehicleWheelPrefab`）。
  キャビン・フロントガラス・ライト・スポークはグローバルのプレハブ `assets/prefabs/car.xml`
  （寸法 1.4 × 0.5 × 4.2 m・2 軸・タイヤ半径 0.42 m の箱の車に合わせた部品。vehicle / terrain /
  forest の車が付けている）で、以前 C++ の `builtinCarPrefab` が車体の寸法比で組んでいたものを
  資産に出した（寸法の違う車は部品を動かすか写しを作って直す）。
  VehicleComponent は車輪の**車体ローカル**の姿勢（`VehicleModel::
  wheelLocalPoses`: 取り付け点・下がり・舵・回転角）を `visMutex_` 越しに
  渡す（`wheelLocalPoses()`）だけで、PrefabComponent が `Scene::latestPose`
  の車体姿勢に重ねる - 物理スナップショットと同じ姿勢から組むので車体と
  ずれない。エディタ中は設計値から静的な沈み込みを見積もった位置
  （`designWheelPoses`）。タイヤは Renderer の `ShapeMesh::Cylinder`
  （軸 X の単位円柱、車両のために追加）。`<tire width>` は見た目だけ。
- **時計が 2 つ**（NWH と同じ）。接地とサス（`updateContact`）は物理 1 ステップに
  1 回、パワートレインとタイヤ力の更新は `<powertrain ticks>`（既定 10）回の
  反復。エンジン・クラッチの慣性は小さくトルクは大きい硬い系なので、
  物理 60Hz で 1 回積分すると暴れる。`ticks` は SimSettings の substeps とは
  別（前者はパワートレインの硬さ、後者は接触の精度）。
- **クラッチとデフのロックは陰解法**（`Powertrain::tick` / `lockTorque`）:
  2 質点の相対速度に対する粘性要素 `T = k Δω / (1 + k dt (1/J1 + 1/J2))` を
  容量でクランプする。どんな剛性でも安定なので、Locked デフは k = 1e6 で
  「剛結」にできる。角速度は車輪 → エンジンへ戻し（駆動輪の平均 × 総減速比）、
  トルクはエンジン → 車輪へ流す（センターデフは bias、軸デフは半分ずつ +
  ロック）。デフの単位は車輪の `group`（同じ group の駆動輪の間にデフ。空 = その車輪だけ）、
  センターデフの「前」は group の車輪の前向きの距離の平均が大きい方。車輪の ω を積分するのは
  VehicleModel（タイヤの反作用を持つ側）。
- **タイヤは Pacejka の簡易 Magic Formula**（B, C, E。D = μ Fz）＋摩擦楕円＋
  緩和長（力の一次遅れ）。停車付近の振動は「滑りの向きに逆らわず、この
  ティックで滑り速度を反転させない」範囲（`fxLo..fxHi` / `fyLo..fyHi`）で
  消す。範囲は緩和長の前に掛ける（後に掛けると状態に逆向きの力が溜まり、
  停車後に押し戻す）。ブレーキと転がり抵抗は
  クーロン的に「止められるなら止める」クランプ（符号反転でばたつかせない）。
- **滑りにくくする 3 点セット**: タイヤ既定は μ = 1.2・B = 12（ゲーム寄りに
  高め）、**速度感応ステアリング**（`<steering speed>`、その速度で最大舵角が半分。
  キーボードのフル舵で高速に前輪が飽和しないため）、**トラクション
  コントロール**（`<powertrain tcs>`、駆動輪のスリップ比がこれを超えたらスロットルを絞る。
  絞りは速く、戻しはゆっくり）。どちらも 0 で無効。アッカーマンは車輪ごと（`<wheel ackermann>`）
  で、旋回中心は舵を切らない一番後ろの車輪の横の線の上（舵角は車輪の x と前後の距離から）。
- **自動変速は駆動系の回転数で判断**（クラッチが滑っている間のエンジン回転は
  当てにならない）。変速中はトルクを切り、クラッチも切る。停車が 0.3 s
  続いた状態で S を踏み続けるとリバースに入り、その間は W / S の役割が
  入れ替わる（キーボードで自然に運転できるように）。
- **入力は `drive` コマンド**（`{throttle, brake, steer, handbrake}`、どのカメラ
  からでも可 - 運転はシーンの書き換えではない）。ブラウザは W / S / A / D /
  Space を 50ms ごとに送る（シミュレート中のみ。エディタ中は W / E / R が
  ギズモ）。**ゲームパッドも同じティックで読む**（W3C Gamepad API =
  `navigator.getGamepads()` のポーリング。Xbox / PlayStation の標準
  マッピングは RT / LT = アクセル / ブレーキ、左スティック X と十字キー =
  ハンドル、A = ハンドブレーキ。番号は app.js の `GAMEPAD_MAP`）。値は
  0〜1 の実数のまま送る - サーバーの `drive` は最初からアナログ
  （`VehicleModel` が clamp と pedalRate / steerRate のなまし）なので
  **サーバー側の変更は無し**。キーボードと同時に使えて各値は大きい方。
  送信は値が変わったとき（2 桁丸め）+ 保険の 250ms ごと。Chrome はボタンを
  1 回押すまでパッドを一覧に出さない。mapping が空の HID パッドは機種ごと
  に配置が違うので、同じ番号で読んだうえで第 2 軸の前後もペダルとして受ける
  （WebHID で生のレポートを読む口は未）。接続中はオーバーレイの「car」欄
  にパッド名が出る。駆動系のある物が全部同じ入力で走る（駆動系の無い車輪は入力を受けない）。
  計測値は `/stats` の `vehicle`（駆動系のある最初の物の速度・rpm・ギア・クラッチ）でオーバーレイの
  「car」欄に出る。
- **文書**（`vehicle/VehicleXml.{h,cpp}` の冒頭が正）: `<wheel name pos="x y z" steer ackermann
  driven group brake handbrake>`（pos = 取り付け点の車体ローカル、座標は**前 = -Z、右 = +X**、
  steer = 最大舵角の度（負 = 逆相 = 後輪操舵）、brake / handbrake = ペダル 1 のときのトルク N·m）と
  子の `<tire>` / `<suspension>`、`<antiroll wheels="fl fr" stiffness>`、`<steering rate speed>`、
  `<powertrain tcs pedalrate ticks drag>`（`<engine>` `<clutch>` `<gearbox>` `<diff group type
  stiffness lock>` `<center type bias>`）。既定値と同じ属性・節は書かない。車輪の名前は英数字と
  _ -（空・重なりは振り直して warnings）、無い車輪を指すスタビ・無い group の diff・駆動輪の無い
  駆動系は warnings。値の範囲は `clampVehicle` / `clampPowertrain`。**以前の `<vehicle>`** は
  警告 1 件で部品へ読み替える（`vehicleFromLegacyXml`: 軸 a の左右 = `<wheel name="aL">` /
  `"aR"`、group = "a"、brake = `<vehicle brake>` × 軸の brake / handbrake の倍率、スタビは軸ごと
  1 本）= プレハブの古いソケット `wheel:<軸>:<L|R>` は `wheel:aL` として引ける（`parseWheelSocket`）。
  同梱の vehicle / terrain / forest は書き直した（車輪 fl fr rl rr、group front / rear）。
  **Inspector の「車輪」節**（`renderVehicleSection`）は**部品だけを足す・外す**（組み上がった「車」の
  構成は C++ にもブラウザにも持たない。以前の「車輪を付ける」= 既定の 4 輪 + 駆動系を入れる
  `defaultVehicleDesc` と `edit.vehicle.enable` は廃止）。**車輪はコンポーネント**: 節は車輪か駆動系が付いている
  物にだけ出て、最初の 1 本は Inspector の一番下の「＋ コンポーネントを追加」→ 🛞 車輪で付ける（下の
  「Inspector のコンポーネント」の項）。節の中は ＋ 車輪をもう 1 本（`edit.vehicle.wheel.add` = 既定値の
  車輪 1 本を物の下面の中心へ）・車輪ごとのカード（位置・舵角・ブレーキ・ハンド・半径・幅・デフの組・
  駆動輪・ソフトタイヤ・剛性・空気圧 = `edit.vehicle.wheel.set {wheel, …}`、＋ 反対側 = `wheel.add {from}`
  = 左右反対の位置へ写す（真ん中の車輪は 1 m 後ろへ）、🗑 = `wheel.remove`）・駆動系の有無（車輪がある
  ときだけ、`edit.vehicle.powertrain`）・🗑 全部外す（`edit.vehicle.clear`）。4 輪の車は同梱シーンの車を
  写すか、1 本足して反対側に写して組む。サス・エンジン・ギア・デフ・スタビの数値は 📄 XML。設計値を変えたら
  `EditorState::bumpVehicleVersion()`（edit.vehicle.* と読込）で VehicleComponent が車輪の
  モデルを作り直す。`/scene` の selected に `vehicleWheels`（車輪ごとの要点）・
  `vehiclePowertrain`、プレハブ編集の `prefabEdit.wheels`（ソケットに選べる車輪の名前）。
  **確認**: 部品に分けた後の vehicle.xml と、以前の `<vehicle>` のままの写しを 20 秒のバッチ
  実行（加速・旋回・制動・後退）で回し、分ける前のビルドの CSV と一致。
  **タイヤ式・空気圧式をノード式で差し替える仕組みは廃止した**（タイヤは組み込みの Magic
  Formula、空気圧は等温変化だけ）。古い文書の `<tire formula / pressureFormula>` と `<vehicle>`
  内の `<formula>` は警告して読み飛ばす。
- **実行状態はエディタに戻ると捨てる**（`onEditorStep`）。次のシミュレート
  開始で設計値から作り直すので、XML を適用すればそのまま効く。
- **ソフトタイヤ**（`src/vehicle/SoftTire.{h,cpp}`、`<tire soft="true"
  stiffness damping segments rows iterations>`）: 車輪は剛体ではない
  （レイキャスト）ので、シーンのソフトボディ（Chrono の粒子）は車輪に
  使えない。代わりに **タイヤの見た目（円柱の部品）を質点ばねの変形
  メッシュにする**: ハブ（半径 35%、皿状にへこむ）・リムのフランジ
  （60%）・中心のキャップは運動学的（車輪の姿勢そのもの）で、トレッドの
  粒子は空気圧（**ハブへの**径方向。フランジへ張ると内側へ押し込まれた
  とき鏡像の位置で釣り合ってへこんだままになる = 双安定）・周方向・幅方向・
  対角線・曲げのばねで結ばれ、接地点の平面に押し戻される（摩擦なし =
  トレッドは地面の上を滑る。潰れだけが要る）。**リムは硬い境界**（トレッドは
  フランジの半径より内側へ入れない）で、物理側の潰れの上限も半径の 25%
  （接地面がリムより内側に来ない）。だから離せば必ず丸に戻る。
  境界と接地面が食い違ったら接地面が勝つ（順序: リム → 地面）。
  **空気圧**（`<tire pressure="320000">`、基準の絶対圧 Pa、0 で切る）: 閉じた
  メッシュが囲む体積 V を毎ステップ発散定理で出し、静止体積 V0 との比から
  圧力の増分 p = p0 (V0/V − 1)（等温変化、下限 −p0）を求める。これを
  **粒子ごとの径方向の陰解法ばね**として同じガウス・ザイデル反復に入れる:
  剛性 k_i = p_abs A_tot / V × |A_i|（一様に膨らむモードの線形化、A_i は
  粒子の面積ベクトル = 隣接三角形の面積 × 法線 / 3 の和）、自然長 = 静止
  半径 + p V / (p_abs A_tot)（圧力ぶんの膨らみ）。力として陽に足すと
  結合剛性の分母で釣り合いが縮んで膨らみがほぼ消えるので、この形にした。
  潰すほど急に硬くなり、離せば張り戻る（ゴムの復元）。**メッシュは閉じた面**（帯 + 両側の扇）にして
  ある - 穴が開いていると向こう側の内面が背面カリングで透けて見える。
  ソフト形状のマテリアルは両面描画（`setCullingMode(NONE)`）で、フラスタム
  カリングも切ってある（`addSoftShape`）。ばねは PhysicsWorld の
  ソフトボディと同じ陰解法（1 本ずつ implicit Euler をガウス・ザイデル）
  なので発散せず、静止位置から半径の 50% を超えるずれは引き戻す（安全弁）。
  **メッシュは車体に力を返さない**（見た目）。物理への影響は
  WheelController の**径方向ばね**だけ: サスと直列に縮み（同じ力を分け
  合うので縮みは剛性の逆比、`deflection()`。上限は半径の 25%）、接地点は
  車輪中心から `radius − deflection` の距離になる = 車体がそのぶん低く座る。
  VehicleModel が step の末尾で各輪の `SoftTire::step`（中心・回転 =
  `wheelRotation`・接地面）を回し、`WheelLocalPose::softMesh`（粒子の
  ワールド位置、shared_ptr）と `deflection` で描画側へ渡す。**描画は
  PrefabComponent**: 円柱 + 車輪ソケットの部品は、その車輪の `<tire soft>`
  なら `Renderer::addSoftShape` の変形メッシュになり（部品の寸法・位置は
  使わず、タイヤの半径・幅・分割と車輪の姿勢で描く。色は部品の色）、毎
  フレーム `softlattice::buildSurfaceMesh`（任意の位相版）で頂点と法線を
  組む。走らせていないとき（softMesh が null）は `SoftTire::restParticles`
  の静止形状を車輪の姿勢に置く。Inspector の「車輪」節の車輪ごとのカードに
  「ソフトタイヤ」「剛性」「空気圧」があり、`edit.vehicle.wheel.set` の
  `soft` / `stiffness` / `pressure` キー（送られたキーだけ変える）。
  サンプルの `assets/scenes/vehicle.xml` は 4 輪とも soft。テストは
  `vehicle_test` の 8（接地で底が地面に揃う・浮くと丸に戻る・直列ばねで
  潰れのぶん低く座る・XML 往復）。
- **タイヤらしい形と路面への食いつき**（`TireDesc::rimRadius / rimWidth / sidewallRows / grip`、
  `<tire rimradius rimwidth sidewall grip>`。既定 = 旧来の形・滑る = 書かない・古い文書の見た目は同じ）:
  rimRadius > 0 で、ハブ・フランジ・皿の形の代わりに**リム（ビード）から立ち上がるサイドウォールと
  肩の丸いトレッドの断面**（下は最大幅まで張り出す 4 分円・上は超楕円の肩、弧長で等間隔）を、
  両ビード（運動学的）とリムの胴で閉じた輪（トーラス、キャップ無し = ホイールは別のモデル）にする。
  粒子の当たり半径は 0（表面 = 粒子）、空気圧ばねは**面の法線の向き**（サイドウォールの粒子は
  0.05 倍 = 空気圧ばねは「静止形状へ戻す」近似なので、そのままだと潰したサイドウォールが外へ
  膨らめない）、断面方向のばねは硬く（6 倍 = カーカスのコードは伸びない）曲げは弱く、ビード →
  反対側の肩へ交差するばね（横の硬さ = サイドウォールの張力の代わり）。接地は速度の段階（この刻みで
  面より下へ進む分を止める）で、grip > 0 なら接地した粒子は**前の姿勢でいたワールドの点に食いつく**
  （ブラシモデル。上限 = 垂直の速度変化 × grip）。`setPatchShift`（接地面のずれを外から与える =
  接地した粒子を「リムに付いた静止位置 + ずれ」へその刻みで引く）があればそちらが勝つ。路面が掛けた
  力の合計 `contactForce / contactFriction`。数値（RZ34 の前輪 255/40R19・1000 Hz、スクラッチの単体
  試験）: 17 mm 潰すと 3150 N（183 kN/m、25 mm で 235 kN/m）・サイドウォールの張り出し 3 mm（25 mm で
  5.5 mm）・100 km/h で回して有限・1 本 1 刻み 約 0.3 ms。メッシュのばねで横の力を受けると、ずらすほど
  柔らかくなった（4000 N で 3.6 cm・6500 N で 6.5 cm。実物はグリップの限界までほぼ線形）ので、力から
  ずれを決めるのは呼び手（下の `<softtire>`）。**陰解法のばねは刻みが粗いと実効的に柔らかくなる**
  （480 Hz では垂直の力が 1/3 になった）= 刻みは 1000 Hz 以上で使う。旧来の形の車両のソフトタイヤ
  （`vehicle.xml`）は無変更。
