# ローカルアセットとグローバルアセット（アセットパネル）

アセットパネル（`renderAssets`）は **左にフォルダの木、右に開いている場所の中身**（Unity の Project
ウィンドウ。`web/assetfolders.js`）。木は **🧱 作成**（組み込み）・**📍 このシーン**（ローカル = 中身が
シーンの XML に入る物）・**独立カテゴリ**（シーン・イベント・計算式・プレハブ・
UI・テレイン）・**📁 assets**（`nodebeams`・`transmissions`・モデル・画像など）。
各カテゴリは `assets` と同じ階層に並び、`assets` を閉じたままサブフォルダを開ける。パンくずも
「イベント ▸ 車両」「assets ▸ models ▸ v6」のように表示する。実際の保存先は従来どおり `assets/events/` などで、
ツリーのツールチップで実パスを確認できる。開いている場所と木の開閉はブラウザが覚える（localStorage）。
- **検索・整理**（`web/assettools.js`）: 検索欄は組み込み・現在のシーンのローカル名・
  ファイルの相対パスを横断し、全角・半角と英字の大小を正規化して部分一致で探す。
  1 ページ 200 件。左のフォルダを開くと検索を解除。タイルと一覧の切り替え、タイル幅は
  ブラウザに記憶する。「＋ フォルダ」は開いた場所（仮想一覧では assets 直下）に
  `edit.asset.mkdir` で作成する。検索中と固定フォルダ内では使えない。
- **お気に入り・最近使用**: タイルを選んで「☆ お気に入り」で登録・解除する。
  「最近使用」はダブルクリック操作の履歴（プレビューも含む、重複なし、最新 30 件）。
  いずれもブラウザの localStorage に識別子を保存し、現存する項目だけ表示する。
  ファイルは相対パス、ローカルはシーン名・種類・名前で識別するため、改名や移動には追従しない。
- **使用箇所**: 選択時に「使用箇所」を押すと `scene.xml` を取得する。未保存の編集を含む
  現在の文書でファイルパスと宣言名を照合し、オブジェクトやコントローラーなどの参照を表示する。
  外部ファイル内部や他のシーンは調べない。
- **更新**: `edit.asset.refresh` は物理スレッドでシーン・テレイン・ライブラリの一覧を
  取り直し、`refreshLibraries()` で木の版を進める。編集中のシーンは再読込しない。
- 右下のつまみで一覧の高さを変えると、左のフォルダツリーも同じ高さになる。左右は独立して
  スクロールでき、フォルダを展開してもパネルは伸びない。高さは余白込みで `assets-height` に保存する。
- 左右の境界をドラッグするとフォルダツリーの幅を変えられる。ブラウザに `--asset-tree-width`
  として保存し、画面が狭いときは右の一覧が残るように表示幅を制限する。
- **フォルダの木はサーバーの `GET <prefix>/assets/tree`**（`scene/AssetFolders` の `listTree` = フォルダと
  ファイルの種類、2 万件まで）。/scene には版 `assetTreeVersion` だけを載せ（`EditorState::bumpAssetTree`、
  一覧の取り直し・取込・フォルダの操作で進む）、ブラウザは変わったときだけ取り直す。web・materials・
  .filamat・ドットで始まる物は見せない。
- **フォルダの作成・名前の変更・移動はサーバーが本当のファイルを動かす**（`edit.asset.mkdir {parent,
  name}` / `edit.asset.rename {path, name}` / `edit.asset.move {paths, to}` → Op → 物理スレッドの
  `Scene::applyAssetFolderOp` = `scene/SceneAssetFolders.cpp`。エディタモードだけ、名前は英数字と _ -、
  ファイルの改名は拡張子を保つ）。ブラウザは右クリック（フォルダ = 開く / 新しいフォルダ / 名前を変更、
  ファイル = 名前を変更、自由なフォルダの何もない所 = 新しいフォルダ）と、タイル・木のフォルダの
  **ドラッグ**（`data-apath` → `data-dropdir` のフォルダのタイル・木の行）。
- **移したら参照を書き換える**（`assetfolders::rewriteReferences`）: assets/ の下の .xml / .json の
  引用符で囲んだ値が、動かしたパス（フォルダならその下も、`assets/` を前に付けた書き方も）と一致する
  ところを新しいパスへ（シーン・プレハブ・UI・AI の目録など）、.terrain は読み直して層の画像と
  散布物のモデルのパスを書き直す。**開いているシーン**がそのパスを使っていれば、今の中身（保存して
  いない編集も込み = `documentXml`）を同じく書き換えて `loadDocument` で読み直す。読み直すと消える物
  （保存していないテレインの編集・グローバルの資産の編集 = `Scene::libraryEditsPending`）があるときは、
  ファイルを動かす前に断る（ステータスで「保存してから」）。ステータスに書き換えたファイルの一覧。
- **名前で引くフォルダ**（🗂 scenes / events / formulas / prefabs / nodebeams / ui / terrains / transmissions）:
  中のファイルは「名前 = 語幹」で引く約束で、**エンジンはサブフォルダまで名前で探す**（唯一の規則は
  `core/AssetFind.h` の `listAssetsByStem` / `findAssetByStem` / `resolveAssetByStem`。名前はその種類の
  中で一つだけ、同じ語幹が 2 つあればパスの順で先の物、まだ無い名前の置き場は種類のフォルダの直下）。
  だから中にサブフォルダを作って整理できる。名前 → パスを作っていた所は全部これを通す: ライブラリ
  （`sharedasset::libraryFile` / `listLibrary` = イベント・計算式・プレハブ・ノード＆ビーム構造・UI の
  一覧・共通化・読み込み・削除）、シーン（`EditorState::scenePath` / `legacyScenePath` / `refreshSceneFiles` =
  読込・保存（サブフォルダのシーンはその場所へ書き戻す）・起動シーン・イベントの LoadScene・バッチ実行、
  XR ビューアの `ViewerScene`）、テレイン（`TerrainLibrary` が再帰で一覧を作り `TerrainEntry::path` を持つ。
  `pathFor` は一覧の場所、改名・複製は元と同じフォルダ、ハイトマップの .raw / .png も同じフォルダ）、
  AT のプリセット（`atPresetPath`）、取込（`assetupload::store` の上書きの確かめと置き場）。
  ただし（`scene/AssetFolders` の `isFixed` / `isSealed`、一覧の `fixed` / `sealed`）:
  * 種類のフォルダ自体（assets/events など）は動かせない・名前を変えられない（エンジンが決まった場所を読む）。
  * 中の物は同じ種類のフォルダの中でだけ動かせる（events の物を prefabs へ・外の物を events へは移さない）。
  * 中のファイルの名前は変えない（名前 = 資産の名前 = シーンが名前で参照している。テレインの改名は
    そのタイルの右クリックの「名前を変更」）。整理用のサブフォルダの名前は変えてよい（参照のパスを書き換える）。
  * **formulas/lib（計算式の関数ファイル）とその中は固定**（🔒）: `use "lib/名前"` で引く = パスが式の
    テキストの中にあり、引用符の値の書き換えでは直せないため。
  * 名前で引くフォルダの何もない所の右クリックは「新しいフォルダ」とその種類の新しい資産。
    計算式・プレハブ・ノード＆ビームはローカルで作る。イベントはローカルとグローバルを選べる。
    カテゴリから作ったものはその直下で選択し、「このシーン」で作ったローカルはその場で選択する。
    応答待ちに別の場所へ移った場合は移動しない。
  * イベント・計算式・プレハブ・UI・`assets/nodebeams` の直下には、ローカル（緑）と
    グローバル（青）をラベル付きで並べる。ローカルは「このシーン」と同じタイルを使い、
    実ファイルの移動対象に含めない。サブフォルダはその場所のファイルだけを表示する。
    保存先を変えるときはタイルを右クリックして「グローバルにする」「ローカルにする」を選ぶ。
  * ブラウザは名前で引くフォルダ（とサブフォルダ）にあるファイルを、その種類のタイル（`pieces.kinds` の
    「名前 → タイル」= イベント・計算式・プレハブ・ノード＆ビーム構造（nodebeam.js の `byName`）・UI（ui.js の
    `byName`）・テレイン（terrain-files.js の `terrainTileMap`）・シーン）にドラッグの印を足して並べる。
    種類のフォルダの直下には、ファイルがまだ無い資産（保存していない新しいテレイン）も出す。
  * 確認（Windows 実機の web モード・build/assets の試し用のファイル）: events / prefabs / scenes / terrains に
    サブフォルダを作って移すと、一覧に名前のまま出て、シーンの `file=` が書き換わり、開いているシーンも
    読み直される。サブフォルダのシーンを名前で読込・保存（その場所へ書き戻す）、サブフォルダのテレインを
    開く・複製（同じフォルダに作る）、種類をまたぐ移動・資産のファイルの改名・種類のフォルダの移動・
    formulas/lib の中への作成を断る、サブフォルダの名前の変更で参照が書き換わる。AT のプリセットを
    サブフォルダに置いた確認は未（`atPresetPath` は同じ規則を通すだけ）。
- **書くのは実行フォルダの assets/**（build/assets = リポジトリの assets/ の写し。保存したシーンと同じ =
  リポジトリへは手で写す）。.gltf を単独で移すと、外の .bin への相対パスは切れる（フォルダごと移す）。
- 確認（Windows 実機の web モード・build/assets の試し用のフォルダ）: フォルダの作成・フォルダの移動・
  ファイルの改名で 2 つのシーンの参照と開いているシーンのメッシュが書き換わり、モデルがそのまま描かれる、
  マウスのドラッグでフォルダを木の行へ移せる、右クリックの各メニュー。

以前の **🧱 作成 / 📍 ローカル / 🌐 グローバル** の 3 区分（見出しは `.asSec`）は、この木の
「作成」「このシーン」「各カテゴリと assets」に置き換わった（下の説明の「ローカル」「グローバル」はその意味で読む）。**タイルの操作（置く・使う・開く・読込）は全部ダブルクリック**で、
シングルクリックはタイルを選んで強調するだけ（`.asItem.pick`。パネルの上で何気なく押して
物が増えないように）。作り方は `renderAssets` の `tile()` が呼び手の `onclick=` を
`ondblclick=` に、説明の「クリック」を「ダブルクリック」に直す 1 か所（ui.js の UI の
タイルも同じ `tile()` を通る。テレインとシーンは元からダブルクリック）。**プレハブ（🧩）の
ダブルクリックは選択中のオブジェクトに付ける**（`attachPrefabTile` = 右クリックの
「＋ 選択オブジェクトに付ける」と同じ `edit.prefab.attach`）。**未選択ならプレハブだけの物として
カメラ正面に置く**（`placePrefab` = `edit.add {prefab}`。geom の無い固定のボディ・ローカル +Z を
カメラの前向きへ・一番低い部品が地面に着く高さ = 物理スレッドの add が `prefabLocalBounds` で
持ち上げる。右クリックの「📍 カメラ正面に置く」も同じ）。薄いグローバルのプレハブのタイルは
`edit.lib.import` を送り終えてから同じ動き（`useLibraryPrefab`）。

**中身を見る**（`web/assetpreview.js`）: 未使用の計算式・イベント、関数ファイル（.fml）、
ノード＆ビーム構造はダブルクリックで読み取り専用のプレビューを開く。計算式とイベントは
ノードエディタで箱と配線を表示し、「ソースを見る」で数式や XML を確認できる。ノードがない場合や
関数ファイルはテキストを表示する。取り込みやカメラ正面への配置は右クリックから選ぶ。
グローバルは `GET <prefix>/assets/preview?path=...` で保存済みのファイルを読む（エディタカメラだけ。
`assetfolders::readPreview` が `events`・`formulas`・`nodebeams` 内の XML と `formulas` 内の .fml、
8 MiB 以下に限定）。ローカルの構造は `scene.xml` の該当要素を表示する。
シーンで使用中の計算式とイベントは既存のノードエディタで開く。ノードのダブルクリックで設定・接続を確認、
数式から作ったノードは数式エディタの該当行へ、関数の箱はその中へ移る。

- **🧱 作成** … 組み込み（Box・球・Soft・ライト・Ground・Terrain）。ダブルクリックで置く。
  特定の用途の物は組み込みにせず、グローバルの雛形資産として出す（以前の 🚙 Soft Car = ノード＆
  ビーム構造 `softcar`、以前の 🪜 Stairs = プレハブ `stairs`、以前エンジンが描いていた車の飾り =
  プレハブ `car`）。
- **📍 ローカル** … このシーンだけの物。中身がシーンの XML に入る: 宣言したメッシュ
  （`<asset><mesh>`）・イベント / 計算式 / プレハブ / UI / ノード＆ビーム構造のうち file の無いもの。
- **🌐 グローバル** … 全シーン共通の物。中身が assets/ のファイル:
  イベント（`assets/events/`）・計算式（`assets/formulas/`）・プレハブ（`assets/prefabs/`。同梱 =
  階段 `stairs`・箱の車体の車 `car`）・
  ノード＆ビーム構造（`assets/nodebeams/`。同梱の雛形 = ソフトボディ車 `softcar`）・
  モデル（assets/ 以下の .glb / .gltf と、ガウシアンスプラッティングの .ply = 💠 のタイル。
  web / scenes / events / formulas / prefabs / nodebeams /
  terrains / materials は見ない、2000 件まで）・テレイン・シーン。**このシーンで使って
  いる物は濃く（🌐 の印）、まだ使っていない物は薄く**（右クリック → このシーンで使う =
  `edit.lib.import`。モデルはこのシーンに宣言して置く = `edit.mesh.add` を送り終えて
  から `edit.add`。fetch は並行に飛ぶので続けて送ると逆順に着くことがある）。

**アセットの取込（アップロード。`src/scene/AssetUpload.{h,cpp}` + `HttpServer` の
`POST <prefix>/upload`）**: アセットパネルの操作列の「📥 アセットを取込」（ファイル選択、
複数可）と**パネルへのドラッグ & ドロップ**で、このパソコンのファイルをサーバーの assets/ の
下へ置く（app.js の `uploadAssetFiles`。本文 = ファイルの中身そのもの、名前は
`?name=`、1 ファイルずつ順に送る）。置き場は `assetupload::classify` が唯一の定義:
.glb .gltf と 3DGS の .ply（見出しを見て、ただの点群・メッシュの PLY は断る）→ `models/`、
.png .jpg → `textures/`、.hdr → `env/`、音 → `audio/`、
.ttf .otf → `fonts/`、.urdf .osim .adm（ルートが `<robot>` の .xml も .urdf にして）→
`robots/`、.xml はルート要素で `<wizengine>` → `scenes/`・`<event>` → `events/`・
`<formula>` → `formulas/`・`<prefab>` → `prefabs/`・`<ui>` → `ui/`。中身の印も見る
（glb の "glTF"・PNG・JPEG・Radiance の "#?"・WAV の "RIFF"。外のファイルを参照する
.gltf は断る = .glb で上げてもらう）。語幹は `sanitizeSafeName`（英数字と _ - だけ =
ライブラリの参照名 = 語幹の約束）、英数字が残らない名前は種類の名前から採番
（`audio_2` …）。同じ名前があれば 409 で、ブラウザが上書きを聞いて `overwrite=1` で
送り直す（読み込み済みのモデル・画像は再起動まで前の中身）。上限 256 MB
（`kMaxUploadBytes`、`HttpListener` の受け付けの上限も同じ）。書くのは HTTP の
スレッド（一時ファイル → 置き換え = `writeFileBytes`）で、受けるのは**エディタ
カメラのページだけ**（main の受け手が見る。Window モードには口が無い）。書いたら
一覧を取り直し（シーンは `refreshSceneFiles`、他は `refreshLibraries`）、その後は
ブラウザが種類ごとに既存の edit.* で頼む: モデルはこのシーンに置く（グローバルの
タイルのダブルクリックと同じ `placeLibraryMesh`）、ロボットは `edit.import` で今の
シーンに足す、他は一覧に出るだけ（シーン = タイルのダブルクリックで読込、ライブラリ =
薄いタイルの右クリックから使う、テクスチャ・環境光・音・フォントは Inspector /
World タブの欄にパスを書く）。Chrono::Parsers の無いビルドではロボットを書く前に
断る（使い道の無いファイルを残さない）。確認: 振り分け・印・上書き・採番・パスの外しは
スクラッチの単体テスト、実機（Windows・web モード）で curl の各応答（200 / 409 /
上書き / 他のカメラ 403 / 種類違い 400 / Parsers 無しの URDF 400）、ブラウザで .glb を
上げて置かれる・同名で上書きを聞く・パネルへのドロップ。

**グローバルの計算式・プレハブ・ノード＆ビーム構造はイベントの共通化と同じ流儀**（`src/scene/SceneLibrary.cpp`。
ノード＆ビーム構造は `<nodebeam name file="nodebeams/x.xml"/>`・`readLibraryNodeBeam` /
`resolveNodeBeamAssets`・`nodeBeamLibraryKind`）:
シーンの XML は `<formula name file="formulas/x.xml"/>` / `<prefab name
file="prefabs/x.xml"/>` の参照だけを書き（`FormulaGraphDesc::file` / `PrefabDesc::file`。
子要素を書いても警告して読まない）、ファイルはルートがその要素の同じ書式
（`formulaToLibraryXmlText` / `parsePrefabLibraryXml` など。**プレハブのファイルには
メッシュの部品が使う `<mesh>` の宣言も入る** = どのシーンで読んでも同じ見た目、読む
側に同じ名前の宣言が無ければ足す）。`loadDocument` / `appendDocument` が
`resolveLibraryAssets` で中身を入れ（読めなければ空のまま参照を残し、ステータスに
件数）、**保存は変わったものだけ書く**: 読んだとき / 書いたときの中身の XML を
`Scene::libBaseline_` に覚え、保存で今の中身から作ったテキストと違うものだけ書く
（触っていないものは書き戻さない = 他のシーンの編集を巻き戻さない。読めなかった
ものは覚えが無いので書かない = 空で上書きしない）。数式で書き直しても file は残る
（`EditorState::replaceFormulaAsset`）。操作は `edit.lib.share / unshare / import /
delete / refresh {kind: event|formula|prefab|nodebeam|ui, name, overwrite}`（event は従来の
`edit.event.*` へ回す）と `edit.mesh.add {file, name, scale}`（同じファイルの宣言が
あれば何もしない。名前はファイル名、重なれば `_2` …）。一覧は
`EditorState::refreshLibraries`（起動・共通化・削除・保存・ブラウザのタブに戻ったとき）、
`/scene` の `library {events, formulas, prefabs, nodebeams, meshes, ui}`、計算式とプレハブの JSON に
`file`。UI はタイルの右クリックに「🌐 グローバルにする / 📍 ローカルにする」、薄い
タイルに「このシーンで使う / グローバルから削除（ごみ箱。今のシーンが使っているものは
断る）」。**注意**: XML の適用（📄 XML）とシーンの読込はグローバルのものをファイル
から読み直すので、保存していない編集はそこで消える（イベントと同じ）。
