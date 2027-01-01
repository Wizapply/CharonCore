# プレハブ（`src/components/PrefabComponent.{h,cpp}` + `scene/PrefabDefaults` + `scene/PrefabFrame.h`）

Unity の prefab に相当する**見た目の部品の集合**（変形する網 = ソフトボディの雛形はプレハブでは
なくノード＆ビーム構造の資産。プレハブの部品は剛体の付け先に固定された箱・球・メッシュで、網の
ノードとは別物なので流用しない = 上の「ノード＆ビーム構造」の章）。`EditorTypes.h` の
`PrefabDesc`（名前 + `PartDesc` の配列）で、文書では `<asset>` の
`<prefab name>` と `<body>` の `<prefab name/>`（付け先）。部品は
**物理ボディではない**（質量は元の `<geom>` のまま。当たり判定は既定で無く、
`collide` を立てた箱 / 球だけ付け先の形に足される - 下記）ので、
Multicore の制約にも MJCF の入れ子 body の姿勢合成にも触れない。
**部品だけの物**は geom を持たないボディ（`ShapeKind::None`、文書では
`<geom>` を書かず `<body mass="...">`。MJCF の geom 無し body）に付ける:
自分の見た目も当たり判定も無く、`PhysicsWorld::addFrame`（質量は指定、慣性は
collide 部品の外接箱、当たり判定は collide 部品だけ）が実体で、原点は好きな
場所（階段は全体が収まる箱の中心）に置ける。ソフトにはできない（clampBody
が箱へ倒す）。**ビューのクリック（`Scene::pickBoxAt`）は部品にも当たる**
（車体に固定の箱 / 球 / 円柱。付いていない車両の暗黙の車輪はソケット付きなので当たらない）ので、
段やキャビンをクリックしても持ち主が選べる。

- **部品**は種類（box / sphere / cylinder / mesh）・親ローカルの位置と回転・
  大きさ（Box は各辺、Sphere は直径 x、Cylinder は長さ x と直径 y、Mesh は
  倍率 x）・色・**socket**を持つ。socket は `wheel:<車輪の名前>`（以前の `wheel:<軸>:<L|R>` も
  読める）で、その部品はその `<wheel>` の姿勢（縮み・舵・回転）に付いていく（番号は
  `wheelSocketIndex`）。空 = 車体に固定。
- **描画は PrefabComponent（RENDER）**。付いていない車両は
  `vehicleWheelPrefab()`（各輪のタイヤの円柱だけ = シミュレーションしている車輪
  そのもの。飾りではない）を**暗黙のプレハブ**として描く。車体の飾りは資産
  （`assets/prefabs/car.xml`。上の「車輪の部品」の章）。車輪の姿勢は VehicleComponent の
  `wheelLocalPoses()` スナップショット。glTF の部品はシーンの `<mesh>`
  アセットを名前で使う（`Scene::meshModelId` が遅延読込）。
- **プレハブ編集モード**（Unity のプレハブモード）: オブジェクトを**右クリック
  →「🧩 プレハブを編集」**（階層一覧の行でもビューでも）。プレハブが無ければ
  いま見えている暗黙の見た目（車両なら車輪の円柱、他は空）から作って付ける（`edit.prefab.open`、名前は
  `<オブジェクト名>_prefab`）。状態は `EditorState::prefabEditObject()`
  （-1 = 通常）で、その間は **ビューでそのオブジェクトの部品だけが選べ**
  （GizmoComponent の pick が部品の中心を投影して拾う。外の物は選べない）、
  選択は `SelKind::Part`（index = 部品番号）、ギズモの対象は「部品」
  （Target type 3）。ドラッグは `Scene::movePart / rotatePartWorld / resizePart`
  で、ワールドの姿勢を **`PrefabFrame.h` が親フレーム（車体 / ソケット）の
  ローカルへ直す**。回転は四元数のまま渡す（オイラーで往復すると親の回転で
  崩れる）。Inspector は他の節を隠して部品の一覧と数値（`secPrefab`）に
  なり、映像ヘッダーに「◀ 戻る」（`edit.prefab.close`、Esc でも）。
  シミュレートに入る・持ち主が消える・プレハブが消えると自動で抜ける。
- **見えない部品 `visible="false"`**（文書は `<part visible="false"/>`、Inspector の部品の
  「表示」チェック、`PartDesc::visible`）: 形状スロットを作らず描かない = 見た目のメッシュに
  重ねる当たり判定だけの箱（部屋の壁・床）。collide とクリックの当たり（`pickBoxAt`）は
  今までどおりで、そのオブジェクトのプレハブ編集中だけは見せる（選んで動かせるように）。
- **アニメーション `anim`**（文書は `<part type="mesh" mesh="robot" anim="Idle"/>`、Inspector の部品の
  「アニメーション」欄、`PartDesc::anim`、最大 128 バイト）: glTF に入っているクリップ（骨・ノード・
  モーフ）を名前で選び、長さで繰り返し流す。見た目だけで、物理・当たり判定・クリックの当たりは静止の
  形のまま。
  - 空・無し = 静止。大文字小文字（ASCII）だけの違いは一致とみなす。クリップが無い・長さが 0・
    `.ply` は警告を 1 回出して静止で描く。`type="mesh"` 以外に書くと読み込みの warnings に出して無視する。
  - 時刻は `Scene::renderSimTime()`（描く姿勢と同じ）= 一時停止で止まり、スローモーションに揃い、
    エディタでは進まない（クリップの時刻 0 の姿勢で描く）。開始時刻は持たないので、全部が同じ位相で動く。
  - 実行中の切り替えは、イベントの PlayAnim（`events.md`）が `GameObject::motions` に積む。PrefabComponent は
    `start <= renderSimTime()` になったものから順に `Renderer::playModelInstance` へ渡し、毎フレーム
    `setModelInstanceTransform` → `updateModelInstance` を呼ぶ（描画は物理より最大 1 パス遅れるので、始まる前は
    それまでの動きを続ける）。部品を作り直したら、つなぎを省いて続きから流す。
  - **つなぎ**（`render/GltfPlayback`。inertialization）: 2 つのクリップを流して混ぜるのではなく、切り替えの時刻での
    「それまでの姿勢 − 新しい動きの姿勢」を測り、新しい動きにその差を足して `fade` 秒で 0 へ消す（5 次式）。
    - 新しい動きは最初から本来の時刻で流れる = もたつかない。位置と回転は姿勢だけでなく速さもつなぐ = 動きの途中で
      切り替えても止まって見えない。前の動きの勢いは、行き過ぎが姿勢の差の半分・0.2 rad に収まる分まで残す
      （着地して終わるジャンプの勢いで床に沈まない = 差が無ければそこで止まる）。
    - つなぎの途中で切り替えたときは、残っている差も含めた「画面に出ている姿勢」から測り直す。
    - 差はフレームではなく切り替えの時刻で測るので、描画の fps が違っても同じ形になる。
    - 大きさとモーフ（表情）は差だけを消す。新しいクリップが動かさない成分の行き先は静止の形。
  - モーフを流す実体はファイルの読み直しが要るので、イベントから届き得るクリップを部品を作るときに調べて先に用意する
    （`refreshClips`）= 切り替えた瞬間に引っかからない。
  - 未: 複数のモーションの重ね合わせ、再生の速さ、逆再生。物理なしの簡易ビューア（`ViewerScene`）は
    静止で描き、「描いていない物」に数える。
- **当たり判定 `collide`**（文書は `<part collide="true"/>`、Inspector の部品
  の「当たり判定」チェック。箱 / 球 / 円柱で socket が空の部品だけ -
  `clampPart` が他を false に落とし、読み込みは警告する）。`Scene::collisionShapes` が
  `PhysicsWorld::ExtraShape` に直す。**固定の持ち主なら部品ごとに別の固定
  ボディ**（`addBox / addSphere` を普通に呼ぶ = 「固定の箱を並べた階段」と
  同じ物理で、Core / Multicore とも実績のある経路。番号は
  `GameObject::childPhysIds`、接触ペアは `PhysicsWorld::setAlias` で持ち主の
  番号に寄せる。持ち主を動かしたら `rebuildChildren` が physDirty で作り
  直す）、**動く持ち主なら `addBox / addSphere / addConvexHull / addFrame` の
  複合形状**（`ChBody::AddCollisionShape` + `ChCollisionShapeBox / Sphere`。
  ヘッダの無い版は `__has_include` で見た目だけに落として警告）として本体の
  形に足す。質量・慣性は本体の geom のまま（動く物に付けるなら本体の geom を
  重心に置く）。Chrono は形を
  後から変えられないので、collide 部品の追加 / 変更 / 削除と付け外し・
  プレハブの削除は持ち主を `physDirty`（`markPrefabUsersDirty`。エディタ中は
  シミュレート開始でまとめて、シミュレート中は即 `rebuildBody`）。車輪の
  レイ（VehicleComponent）も同じ部品に当たる。`prefab.add` は `parts` 付きで
  中身ごと作れる。
- コマンド: edit.prefab.open / close / attach / detach / add / remove、
  edit.part.add / set / remove（prefab 省略時は編集中のもの）、select.part。
  すべて EditorComponent → Op → 物理スレッド（イベントと同じ配管）。
  アセットパネルの **🧩 タイル**は右クリックで「カメラ正面に置く / 選択オブジェクトに付ける /
  付けて編集 / 削除」、ダブルクリックは選択があれば付ける・無ければ置く。
  **用途の決まった見た目は C++ に持たない**（以前の `builtinCarPrefab` / `builtinStairsPrefab` は
  `assets/prefabs/car.xml` / `stairs.xml` に出した。`PrefabDefaults` に残るのは暗黙の車輪と、
  部品の範囲 `prefabLocalBounds`）。
- **円柱の部品も当たる**（`ChCollisionShapeCylinder`。軸は部品のローカル X =
  `size.x` が長さ・`size.y` が直径で、Chrono の形は Z 軸が軸なので
  `attachExtraShapes` が「Z を X へ」の回転を重ねる。ヘッダの無い Chrono は
  見た目だけに落として警告）。**円柱だけのボディ**は geom を書かない
  `<body mass>` に円柱 1 個のプレハブを付ける（`addFrame` + 複合形状。
  Core の慣性は collide 部品の外接箱ぶんで、本物の円柱より大きい）。
- **未**: メッシュ / ソケット付き部品の当たり判定、ビュー上のドラッグ
  以外の複数選択、部品の複製。
