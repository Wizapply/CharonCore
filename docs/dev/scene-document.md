# シーン文書（MuJoCo 風の XML）

**シーンの中身は XML が正**。エディタが保存するのも、起動時に読むのも、
`/scene.xml` が返すのも同じ文書で、経路は 1 本しかない:

```
Scene（Chrono / Filament の実体） <-> SceneDocument <-> XML テキスト
```

- **書式は MJCF（MuJoCo）に寄せてある**（`src/document/SceneDocument.h` の先頭に全体像）。

  ```xml
  <wizengine model="sample_joints" version="4">
    <option gravity="0 -9.81 0" rate="60" substeps="2" iterations="60" .../>
    <visual>
      <quality shadowMap="2048" cascades="3" shadow="pcss" msaa="4" .../>
      <postprocess ssao="true" bloom="0.08" ssr="true" vignette="0.25" .../>
      <exposure aperture="16" shutter="125" sensitivity="100"/>
      <grading tonemap="aces" contrast="1.05" saturation="1.02" .../>
      <marks jointLines="false" centers="true"/>  <!-- 画面の目印。既定と違う項目だけ（gizmo.md） -->
    </visual>
    <asset>
      <mesh name="apple" file="apple2.glb" scale="1"/>
      <event name="pickup">
        <node id="1" type="onGrab" pos="40 40" target="-1"/>
        <node id="2" type="grabPull" pos="300 40" target="-1" value="1"/>
        <wire from="1" to="2"/>
      </event>
    </asset>
    <worldbody>
      <environment hdr="studio.hdr" intensity="30000" skybox="true"/>
      <ground size="10" visual="8" texture="textures/ground.png" tile="2"
              roughness="0.9"/>
      <light name="key" type="spot" pos="1.5 4 -2" euler="35 -20 0" .../>
      <camera name="cam0" target="0 1 0" azimuth="37.8" elevation="19.5" radius="12"/>
      <body name="post" pos="0 1 0" euler="0 0 0" fixed="true">
        <geom type="box" size="0.1 1 0.1" mass="20" rgba="0.42 0.45 0.5 1"
              roughness="0.3" metallic="1"/>
      </body>
      <body name="a1" pos="1 2 0">
        <geom type="mesh" mesh="apple" size="0.1" mass="0.2"/>
        <event name="blink"/>
      </body>
    </worldbody>
    <equality>
      <joint name="hinge" type="hinge" body1="arm" body2="post" anchor="0 1.9 0" axis="0 0 1"/>
    </equality>
    <events>
      <event name="pickup"/>
    </events>
  </wizengine>
  ```

- **MuJoCo に合わせた点**: `<geom size>` は**半分の寸法**（box は各辺の半分、
  sphere / mesh は半径。`BodyDesc` は辺の長さで持つのでここで 1/2 する）、色は
  `rgba="r g b a"`（リニア値）、角度は全部**度**、`body1` / `body2` は名前でも
  番号でも書けて `world` と -1 が地面。`<option timestep>` で書かれていたら
  Hz に直して読む。glTF モデルは MJCF と同じく **`<asset>` の `<mesh>` に
  宣言して `<geom type="mesh" mesh="名前">` で参照**する。`file` は assets/
  からの**相対パスのみ**（`..` と絶対パスは警告して弾く）。`scale` はモデル
  単位 → m の素の倍率で**見た目だけ**を決め、当たり判定は geom の
  size / collision（既定はモデルの凸包、読めなければ球）。宣言の無い名前は
  警告して球で描く。**凸包の質量は `mass` そのもの**（`PhysicsWorld::
  addConvexHull` は密度ではなく質量を受ける。凸包の体積はモデルの大きさ
  次第で size とは無関係なので、密度から出すと 1 m のモデルに size 0.05 を
  書いた「りんご」が 100 kg 超になり、触れた物を弾き飛ばした）。Chrono は
  凸包を**体積重心へ寄せる**（ボディの原点 = 重心）ので、寄せた量を
  `GameObject::hullCenter` に持ち、RENDER スレッドが glTF の原点を同じだけ
  逆にずらして重ねる（原点が底にあるモデルが当たり判定から浮かない）。**地面と環境光も文書が持つ**: worldbody 直下の単一要素
  `<ground size visual texture tile rgba>`（size = 物理の床の半寸法、visual =
  見える地面の半寸法。texture は assets/ 相対、空 = 市松模様）と
  `<environment hdr intensity>`（hdr は assets/ 相対、空 = 環境マップ無し）。
  節を書かない文書は既定値（`GroundDesc` / `EnvironmentDesc`）で開く。
  **違う点**はイベント（`<asset>` の `<event>` = 中身、`<body>` の
  `<event name/>` とルートの `<events>` = 付け先）と `<ground>` /
  `<environment>` が WizEngine の拡張であることと、`<worldbody>` の直下しか
  見ないこと（MJCF の入れ子 body は親からの相対姿勢なので、姿勢を合成せずに
  平らに落とすと物が別の場所に出る）。
- **XML の実装は自前**（`src/core/Xml.{h,cpp}`、名前空間 `wizengine::xml`、依存なし）。要素・属性・入れ子と
  コメント・実体参照だけの部分集合で、テキストノードは持たない（値は全部属性）。
  属性は書いた順に出て、長い要素は要素名の下へ揃えて折り返す＝保存ファイルの
  差分が読める。**読み取りは失敗しない**（欠けた属性・型違いは既定値）。壊れた
  XML だけが行番号付きのエラーになる（入れ子が 256 段を超える文書も壊れた
  文書として弾く = 子要素は再帰で読むので、`<a><a>…` を並べただけでスタックを
  使い切るため）。ただし「黙って別の意味になる」内容
  （未知の節・種類名の打ち間違い・見つからない body 参照・入れ子 body・
  零ベクトルの軸・不正なワイヤーなど）は **warnings に文で集まる**
  （`fromXml` / `parseXml` の第 4 引数）。シーン読込はこれを LOGW に全件、
  ステータスに件数で出す。ノード id は省略可（読み込みが空き番号を採番）。
- **節・属性の増やし方は `SceneDocument.h` 冒頭の「拡張の手順」が正**。要点:
  読み込みは必ず既定値付きで書く（＝属性を足しても古い文書はそのまま読める、
  新しい文書を古い版が読んでも壊れない）。`kSceneDocVersion` を上げるのは
  **読めなくなる変更をしたときだけ**。節を足したら fromXml の「知っている節の
  一覧」（未知の節を警告する箇所）にも名前を足す。
- **値の型は EditorTypes.h のまま**。`SceneDocument`（`src/document/SceneDocument.{h,cpp}`）は
  その入れ物で、XML と 1 対 1。「節が無い」と「空の節」を区別するために
  `hasSim` / `hasLights` / `hasCameras` / `hasEvents` を持つ（ライトを書かない
  文書は初期構成の 2 灯で開く＝手書きの最小 XML が真っ暗にならない。イベントを
  書かない文書は既定の pickup で開く＝掴んでも動かないシーンにならない）。
- **旧 JSON（version 1〜3）は読み込みだけ**（`fromLegacyJson`）。同じ名前の
  `.xml` が無いときだけ `.json` を探す。保存は常に `.xml` なので、一度保存すれば
  そのシーンは XML に移る（`.json` は上書きしない）。一覧（`sceneFiles()`）は
  拡張子を落とした名前で、新旧が両方あってもタイルは 1 個。保存名の正規化は
  `EditorState::sanitizeSceneName` の 1 か所（ファイル名・文書の model・
  sceneFile 表示が同じ文字列になる - 別々に正規化するとタイルの選択表示が
  外れる）。
- **`/scene.xml` でいまの中身が読める**（保存しなくてよい）。`Scene::document()`
  はオブジェクト一覧のロックを自分で取るので、物理スレッド（保存）と HTTP
  スレッド（この口）の両方から呼べる。ロック順は他と同じ **objects → editor**。
- **ブラウザから XML を直接編集して適用できる**。アセットパネルの「📄 XML」が
  モーダルエディタ（`#xmlEd`、ノードエディタと同じ .ndBack/.ndWin の流儀）を
  開き、「✓ 適用」が `edit.xml`（`{text}`）として送る。**検証は INPUT
  スレッド**（EditorComponent が parseXml。壊れた XML はキューに積まず理由を
  ステータスへ）、**適用は物理スレッド**（テキストをそのまま Op で運び、
  もう一度パースして loadDocument。警告は読込と同じくログ + 件数）。上限
  1MB。適用はファイルに書かない（保存は従来どおり 💾）。エディタカメラの
  ページ限定（他の edit.* と同じガード）。
- **起動時に読むシーンは config.json の `scene.startupScene`**（既定
  "default" = 同梱の `assets/scenes/default.xml`）。シーンの中身（配置・
  モデル・ジョイント・イベント）はコードではなく文書が持つ - 以前
  Scene.cpp にあった**格子の自動生成は廃止**した。読めなければ警告を出して
  空のシーン（地面のみ）で起動する（止めない）。空文字列 = 常に空で起動。
