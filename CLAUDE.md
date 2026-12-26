# CLAUDE.md

Claude Code 向けのプロジェクト前提メモ。作業開始時にまず読むこと。

## 言語

- 応答・説明・コミットメッセージはすべて日本語で行う。
- コミットメッセージに `Co-Authored-By: Claude ...` などの共著者の行は付けない
  （本文だけを書く）。
- コード内のコメントも日本語で書く。
- ファイル名・ディレクトリ名・識別子・APIは英語のまま（従来どおり）。
- **コンソールに出るログは英語**（LOG* マクロの本文と、そこへ流れる診断
  文字列 - XML のパースエラー・シーン文書の warnings・ファイル I/O の
  reason）。ブラウザに出す操作結果のステータス（`setStatus` の
  「保存しました」等）は日本語のまま。

（より確実に固定したい場合は `.claude/settings.json` に `"language": "japanese"` を併用する。）

## これは何か

**Charon Core**（システムの名称。内部コードネームが **WizEngine** で、名前空間
`wizengine`・シーン文書のルート要素 `<wizengine>`
もそれ。README と CLAUDE.md ではシステムを Charon Core と呼ぶ。起動ログ・ブラウザの
見出しと About・`/stats` のキーに出る名前は `src/core/Versions.h` の `kProductName`
（いまは "Charon"）。CMake のプロジェクト（VS のソリューション）と
実行ファイルは **CharonCore**（`CharonCore.sln`、VS 2026 では `CharonCore.slnx` /
`CharonCore.exe`）。ロゴは `web/logo.png` で README の
先頭とサイドバーの見出しが同じファイルを使う。依存ライブラリのライセンス
一覧は `THIRD_PARTY_NOTICES.md` - 依存を足したら 1 行足す）は、サーバー側で **Chrono**（物理）＋ **Filament**（描画）を回し、オフスクリーンで
描いたフレームを **GStreamer** で H.264 にして RTP/UDP で配信するプロトタイプ。
クライアントは `gst-launch-1.0` のワンライナーで受ける（専用クライアントは未作成）。

言語は C++17 / CMake。Windows（VS2022 / Vulkan バックエンド）でビルド・動作確認済み。

## データの流れ

```
PhysicsWorld.step(dt)
  -> 箱の姿勢 (BodyTransform)
  -> toFilament()  [MathBridge.h]  四元数/位置 -> mat4f
  -> Renderer.setCubeTransform()
  -> Renderer.renderFrame()  Filamentで描画 + readPixels でRGBA取得
  -> VideoStreamer.pushFrame()  appsrc -> x264enc -> rtph264pay -> udpsink
```

## 2つのモード（エディタ / シミュレート）

**エディタ** は物理を止めて、置く・大きさを決める・ジョイントを設計する時間。
**シミュレート** は今までどおり Chrono を回す時間。切り替えはブラウザ上部の
2 ボタン、既定は config.json の `scene.startMode`（初期値 simulate＝従来の挙動）。

- **設計値と実体を分ける**。オブジェクトは `GameObject::desc`（`editor::BodyDesc`＝
  形・大きさ・置いた姿勢・質量・色）と、実体（`physId` = Chrono、`renderId` =
  Filament）を両方持つ。シミュレートを止めると desc の姿勢へ全部戻るので、
  何度走らせても設計は壊れない。`reset()` も同じ意味になった（以前は
  `gridPos()+jitter()` で置き直していたが、いまは「置いた場所へ戻す」）。
- **編集は必ずキュー経由**（`src/scene/EditorState.{h,cpp}`）。ブラウザ → INPUT スレッドが
  `EditorState::Op`（種類 + JSON）を積み、**物理スレッドが drain して実行**する。
  Chrono を触ってよいのは物理スレッドだけ、という約束をエディタでも崩さないため。
  Op を増やしても配管（キュー・構造体・分岐）は触らなくてよい。
- **生成は2スレッドにまたがる**。物理スレッドが剛体を作って `boxes_` に足し
  （`renderId` は未確定）、描画スレッドが次のフレームで `syncRenderables()` から
  レンダラブルを作る。削除はその逆順。つまり「置いた次のフレームから見える」。
- **削除は Inspector の 🗑・オブジェクトの右クリック（ビュー / 階層一覧の「🗑 削除」。
  ライトの行・Cameras 一覧の行も右クリックで消せる）・
  Delete / Backspace キー**（app.js の `deleteSelection`。エディタモード×エディタカメラの
  ページで、入力欄にフォーカスが無くモーダルが閉じているときだけ。選択の種類で
  対象が変わる = プレハブ編集中は部品、ライト / カメラ / 地面 / テレイン、無ければ
  オブジェクト。送るのは既存の `edit.remove {index}` などでサーバーは無変更）。
- **エディタのクリックは「1 回目 = 選択、次のクリックドラッグ = 移動」**: エディタ
  モード×エディタカメラで、まだ選んでいない物を押したら選ぶだけで、そのドラッグでは
  動かさない（CameraControlComponent の pick が `BoxController::setDragLocked` を立て、
  BoxControlComponent の drag はロック中にカーソルを渡さない。release で下ろす）。
  既に選んでいる物を押したときだけ掴んで置き直す。置き直しは掴んだ瞬間の「物の中心 −
  カーソルの指す点」を保つ（以前は中心をカーソルへ合わせたので、端を押しただけで物が
  ずれた）。シミュレート中（pickup）と他のカメラは従来どおり押した物をそのまま掴む。
  **ライト / カメラのアイコンも同じ**（GizmoComponent の pick）: 他のアイコンを押したら
  選び替えるだけ、選択中のアイコンを押したら掴んで画面に平行な面の上で動かす（ハンドル
  `kFree`、ギズモのモードによらず移動）。選択中のアイコンの見えている範囲（`kIconDrag` =
  `kIconPick`）はギズモのハンドルより先に見る（軸の根元・平面ハンドルがアイコンに重なる
  ため。軸の棒そのものは今までどおり掴める）。
- **削除しても番号は詰めない**（`GameObject::alive = false`）。詰めるとブラウザの
  選択とジョイントの参照が別の物を指す。Chrono 側も本当には消さず
  `PhysicsWorld::disableBody()`（当たり判定を切って地面の下へ）。Multicore
  バックエンドはボディ削除でデータマネージャの配列が壊れることがあるため。Core は系から
  外す（`RemoveBody`）が、Multicore は退避したボディが系に残り、衝突系とソルバが毎ステップ
  見続ける。そこで**シミュレートの開始（`Scene::beginSimulationRun`）で、Multicore の系に
  退場したボディが残っていれば（`PhysicsWorld::retiredBodiesInSystem`）系ごと作り直して
  捨てる** - イベントでシーンを切り替える・やり直すたびに前のシーンのぶんが溜まっていた
  （softbody.xml のやり直し 1 回でボディ 381 → 761、物理の時間が約 2 割増え、繰り返すほど
  重くなった）。
  **ただしシーンを丸ごと置き換えるとき（読込・📄 XML の適用・イベントの切り替え / 戻し・
  全消し）は席も外す**（`Scene::compactObjects` / `compactLights`）: 全部消えた後なら指す相手は
  残っていないので、`boxes_` と `lights_` を空にし（番号は 0 から振り直し）、物理の名簿も系の
  作り直し（`rebuildPhysicsWorld(..., restartRun = false)` = ジョイント・ケーブル・流体は張らない。
  張るのは読込の後半）で空にする。以前は席を残したまま後ろへ足していたので、読み直すたびに
  一覧と名簿が伸び、`/stats` の bodies が 200 回で 8606、物理 1 パスが 0.13 → 2.1 ms、描画ループが
  2.7 → 5.0 ms と比例して重くなった（いまはボディ 7・0.3 ms・3.2 ms のまま）。描画の実体は
  物理スレッドから消せないので `retiredShapes_` / `retiredLights_` に預け、RENDER の
  `syncRenderables` / `syncLights` が片付ける。**番号をキーに実行状態を持つ係**は、物理スレッドの
  `SceneComponent::onObjectsCleared`（車両・ノード＆ビーム構造の実行状態と車輪 / 網の写し）と、
  RENDER での `Scene::objectsEpoch()` の変化（プレハブの部品・ノード＆ビーム構造の描画の実体）で
  全部捨てる - 残すと同じ番号の新しい物が前の物の続きになる。番号で物を覚える係を足したら
  ここに入れる。シミュレート中の読込は流体粒子も作り直す（前のシーンの粒子は系と一緒に消える）。
- **形・大きさ・質量の変更は剛体の作り直しが要る**（Chrono は形を後から変えられ
  ない）。エディタ中は `physDirty` を立てるだけで、**シミュレート開始時に
  まとめて作り直す**。スライダーを動かすたびに剛体を捨てないための遅延。
- **ジョイントはシミュレート開始のたびに作り直す**（`Scene::buildJoints`）。
  エディタで物を動かしたあとも、拘束が今の位置に合った状態で張られる。
  **シミュレート中の Reset もジョイントとケーブルを張り直す**（`Scene::reset`。以前は
  物を置き直すだけで、イベントが書き換えたモータの目標値・切れたジョイント・速度モータの
  積分した角度が残り、Core で mechanisms.xml の腕が Reset の直後に飛んだ）。
  停止時は `removeAllJoints()`。種類は `PhysicsWorld::JointType` の 14 種（ブッシュは B 群の章）
  （下の「Chrono の拘束・物性」の章）。基本 5 種は Chrono の
  `ChLinkLockLock` / `...Revolute` / `...Spherical` / `...Prismatic` /
  `ChLinkDistance`。**Revolute と Prismatic はリンク座標系の Z 軸が基準**なので、
  ユーザー指定のワールド軸を Z に合わせる四元数を作って渡している
  （PointLine だけは X 軸基準 = `quatFromXAxis`。直動モータ
  `ChLinkMotorLinear*` は **Chrono 8 まで X 軸、9.0 から Z 軸**なので `CH_VERSION`
  で分けている - 以前は 9 でも X を渡していて、slide のモータは軸方向がガイドで
  固まって横へ押していた = 動かなかった。V6 のバルブで見つけた）。文書のジョイント → `JointSpec` の変換（度 → rad）は
  `SceneInternal.h` の `toJointSpec` 1 か所。
- **`objectsMutex_` は「一覧の構造」だけを守る**。書くのは物理スレッドだけなので
  そのスレッドは読むときにロック不要。他のスレッド（HTTP の階層 JSON、INPUT の
  選択、RENDER の反映）は `Scene::lockObjects()` を取る。`applyToRenderer()` は
  丸ごとロックを持つので、その中から呼ばれる `onRender` はロックを取らない
  （取ると自分自身で詰まる）。ロック順は **objects → editor → poses** の一方向。
- **保存/読込は `assets/scenes/*.xml`**（`Scene::document()` / `loadDocument()`）。
  中身は **MuJoCo(MJCF) 風の XML** で、下の「シーン文書（XML）」の章が唯一の
  定義。保存時にオブジェクト番号を詰め、ジョイント・イベントノードの参照も
  付け替える。名前は英数字と `_ -` だけに正規化（保存先を assets/scenes に
  固定するため）。旧 `*.json`（version 1〜3）は**読み込みだけ**できる。
- **シーンを書き換えるエディタ操作はエディタカメラ（config.json の `scene.editorCamera`、既定 0）
  のページ専用**。edit.*（sim を除く）は EditorComponent が、ギズモの pick /
  drag / hover は GizmoComponent が、他のカメラからのぶんを弾く。UI 側もその
  ページ以外では Inspector タブを隠すが、**判定はサーバーが持つ**（リクエスト
  は誰でも作れるため）。例外は 2 つ。`mode`（エディタ⇄シミュレート）は
  **どのカメラからでも切り替え可** - シーンの中身を書き換える操作ではなく、
  Camera 1/2 で観察しながら回す・止めるのは普通の使い方のため（エディタ
  カメラは「編集できる」カメラなだけで、モードを握ってはいない）。
  `edit.sim`（シミュレート設定）も全カメラ可: World タブは全ページにあり、
  隣に並ぶ Solver / Rate は誰でも触れるので、これだけ弾くと分かりにくい。
- **ライトとカメラもエディタで編集できる**（追加・削除・位置・向き。
  **エディタモード×エディタカメラ限定** - edit.light.* / edit.camera.* と
  select.light / select.camera は EditorComponent が両方の条件で弾く）。
  ライトは GameObject と同じ「設計値 + 実体番号」（`Scene::LightItem`、
  `ed::LightDesc`）で Scene が持ち、実体（Filament のライト）の生成・破棄・
  反映は RENDER スレッドの `syncLights()`。**向きはオイラー角で「ゼロ = 真下
  (0,-1,0)」**（`scenemath::lightDirection`）。種類・影・減衰・円錐角は
  Filament のライト実体を決めるので、変更 = 実体の作り直し（`rebuild`）。
  初期 2 灯は `lightConfigs()`（方向ベクトル表記）を取り込んで編集可能に
  している。カメラは **config.json の `scene.maxCameras`（既定 5、1〜16。exe 引数
  `--max-cameras N` で上書き可 - スロット数は実行環境の割り当てなので CPU コア
  指定と同じく起動設定。main が `SceneSystemConfig` で Scene へ渡す）個の固定スロット**。
  ページと
  WebRTC の受け口は起動時に全部できているが、**動画ビュー（スワップチェーン +
  読み戻しバッファ）は予備スロットぶんを作り置きせず、「カメラを追加」
  （またはページ初訪問）の時点で描画スレッドがフレーム境界で生成**する
  （main.cpp の「動画ビューの遅延生成」。Filament を触れるのはそのスレッド
  だけなので、生成場所もそこに固定）。一度作ったビューは返さない。
  「追加 / 削除」は active フラグの上げ下げ（削除したページの URL は
  生きたまま、一覧から消える）。位置・向きの編集はオービット表現との変換
  （位置 = 視点ごと平行移動、回転 = pitch/yaw ⇄ elevation/azimuth。
  `Scene::cameraEditPose` が唯一の定義で、UI の数字・ギズモ・camera.set が
  揃う。ロールは無い）。**寄れるのは注視点から 10 cm まで**（`CameraObject::Config::
  minRadius`、以前の 2 m ではエンジンの部品に寄れなかった）。**ホイールは
  前進（`CameraObject::dolly`）**: 距離 1 m（`dollyStepRadius`）までは従来の倍率
  （1 刻み = 距離 × e^0.12）、それより近くても 1 m のときと同じ歩幅（約 11 cm）で進み、
  10 cm を切るぶんは注視点ごと視線の向きへ押す = 寄るほど鈍くならず、止まらずに
  前へ進む。パンの速さも同じ 1 m を下限に見る。シミュレートのイベントの CameraZoom も
  同じ `dolly`（以前は倍率だけの `zoom` で、寄るほど鈍くなって注視点の手前で止まり、エディタと
  動きが違った）。near クリップは
  `Renderer::setCamera` が注視点までの距離の 1/10（0.5 cm〜10 cm）に縮める =
  寄っても手前が切れない（深度は逆 Z の float なので near を小さくしても精度は
  落ちない）。**選択は EditorState の editorSel（atomic）**で、
  オブジェクト選択（BoxController）とは排他 - 立てる側が必ず反対を消す。
  エディタカメラのビューには**ライト（黄）/ カメラ（水色）の線画アイコン**
  （GizmoComponent がバッチ 5/6 に毎フレーム構築、エディタ専用レイヤ）が
  出て、クリックで選択、ギズモで移動 / 回転できる（拡縮は移動に丸める。
  エディタカメラ自身は選べない）。文書では `<worldbody>` の `<light>` /
  `<camera>`（旧 JSON の version 2 で加わった節）。ライトを 1 つも書かない
  文書は読み込み時に初期構成へリセットする。
- **System タブで変えた値も保存に映る**。PhysicsControlComponent は
  rate / substeps / solver / envelope / recovery を PhysicsTuning に書くとき、
  同じ値を EditorState の SimSettings にもミラーする。シーン保存はそちらを
  書き出すので、怠ると「見ている物理」と「保存される物理」が食い違う。
  **物理ループが毎パス読むレートとサブステップも SimSettings**（main.cpp が
  `scene.physicsHz()` / `scene.substeps()` を読んで tuning に写す）。以前は
  起動時に 1 回だけ tuning へ写していたので、`<option rate="120">` のシーンを
  読んでも 30 Hz のまま回り、FEA のケーブルが暴れた。
- **映像エリアの上にヘッダー**（`#viewHead`）: サイドバーの表示/非表示（☰、
  Tab キーと同じ）・シーンタイトル（sceneFile、無題は "(無題のシーン)"）・
  カメラ名・エディタ⇄シミュレートの**トグルスイッチ**・右端の **🤖 AI**（右サイドバー =
  AI アシスタントの開閉。下の「AI によるシーン自動構築」の章）。狭いときは
  折り返す（`flex-wrap`。左右のサイドバーを開くと右端のボタンがはみ出して
  隠れたため）。**モードの切替はここの
  1 個だけ**: `#vhMode`（`.modeSwitch`、role="switch"）は押すたびに反対の
  モードへ（app.js の `toggleMode` → `setMode`）、つまみ（`::before`）が今の
  モードの側へ滑る（エディタ = 左・青、シミュレート = 右・緑。`renderEditor()` が
  `.sim` と aria-checked を付け替える）。以前の 2 ボタン（#vhModeEdit / #vhModeSim）は
  1 個にまとめた（サイドバー上部にあったものも廃止。以前の浮きボタン #sbOpen も
  このヘッダーに置き換えた）。**サイドバーを畳む口もここの ☰ だけ**
  （サイドバー内にあった ‹ ＝ #sbClose は廃止。畳んだ瞬間に一緒に消える
  ボタンなので、開く側は結局 ☰ が受け持っていた）。サイドバーのヘッダは
  「ロゴ / Charon / Version 1.0.0 (WizEngine)」の表記のみで、カメラ名は映像ヘッダーが
  受け持つ。
- ブラウザ側のタブは **Scene / Inspector / World**（`web/index.html` +
  `app.js` の `renderEditor()`。Inspector の内部 id は `tabEditor` /
  `paneEditor`、World は `tabPhysics` / `panePhysics` のまま）。
  **シミュレート → エディタに戻ったら、ブラウザは必ず Editor Camera の
  ページへ移る**（app.js の `followEditorCamera`。ポーリングで見た前回の
  モードとの差分で判定するので、どのページ・どの経路で戻しても同じ。開いた
  直後の 1 回目は移らない = エディタ中に Camera 1 を開いて観察するのは可。
  `?popup=1` のプレビュー窓は移らない）。編集操作はそのページでしか
  できないため。**カメラの入口は Scene タブの Cameras 一覧**で、
  **行クリックの意味はモードで変わる**（Unity のヒエラルキーと同じ感覚）:
  エディタモード×エディタカメラのページでは**クリック = エディタ選択**
  （ビューにギズモが出て移動 / 回転。もう一度で解除。数値・削除は選択で
  出る Inspector の「選択カメラ」節）、追加は見出しの ＋、ページ移動は
  ダブルクリック、映像の確認は行の目アイコン、**削除は行の右クリック**
  （選択 / ページへ移動 / 映像 / 🗑 削除のメニュー。エディタカメラ自身は
  消せないので灰色）。それ以外では従来どおり
  クリック = ページ移動。**Inspector に常設のカメラ一覧は置かない** -
  Inspector は「選択しているものの内容」だけ、という整理（一覧と選択の
  二重表示になるため一度置いて廃止した）。行の目アイコン（👁 の絵文字は
  フォントによって出ないため **インライン SVG**、app.js の `EYE_SVG`）は
  そのカメラの映像を小窓で開く（`openCamPopup`）。**Chrome / Edge 116+ は
  Document Picture-in-Picture** - アドレスバーの無い常時前面の小窓に、
  このページが張った 2 本目の WHEP 接続の video だけを入れる（`openCamPip` /
  `pipConnect`。トークンは別で、視聴セッションはカメラごとに独立。PiP は
  ブラウザ全体で 1 窓なので保持も 1 台ぶん）。非対応ブラウザは従来の
  ポップアップ（`openCamWindow`、URL は `?popup=1` でサイドバー・アセット
  パネル・モード切替を CSS で隠す。**window.open のアドレスバーは仕様上
  消せない** - なりすまし対策で URL 表示が強制されるため、消したい環境では
  PiP 対応ブラウザを使う）。視聴はカメラごとに 1 ブラウザなので、既に誰かが
  見ているカメラは「視聴中」表示で再試行する。**シミュレートへ切り替えると
  窓は閉じる**（`closeCamPopups`、元のページを離れるときも）- 編集のための
  窓なので、走らせる段になったら残さない。**シーン全体の設定は Physics
  タブ**: World 節（`secWorld`。環境光 = HDR・強さ・背景 = `edit.environment`
  と、シーン全体のイベントの付け外し）と描画節（`secRender`、`<visual>` =
  `edit.render`）は、以前 Inspector に常設していたが World タブへ移した
  （Inspector は選択しているものの内容だけ、という整理）。どちらも
  エディタカメラのページ専用の edit.* を送るので、`renderEditor()` が
  そのページでだけ表示する（edit.sim と違ってサーバーは他のページからの
  ぶんを弾く）。**地面とテレイン（と水面・流体粒子 = 下の「流体」の章）は World 節の設定ではなく、シーンに
  1 つずつの「オブジェクト」**: Scene タブの Objects 一覧の先頭（ライトの後）に
  「▭ Ground」「⛰ Terrain <名前>」の行が出て、エディタモード×エディタカメラの
  ページではクリックでエディタ選択（`EditorState::SelKind::Ground / Terrain`、
  `select.ground` / `select.terrain`、オブジェクト選択とは排他）、右クリックで
  削除。選ぶと Inspector に `secGround` / `secTerrain` 節が出る（床の広さ・
  見える広さ・テクスチャ・タイル・色・材質 = `edit.ground`、テレインの欄 =
  `edit.terrain`。部分更新で物理スレッドが `setGroundAndEnvironment` /
  `applyTerrainOp` を呼ぶ。パスは `assetFileAllowed` の関所を通り、不正なら
  現状維持）。**ギズモで移動 / 回転できる**（拡縮は移動に丸める。大きさは
  欄で決める）: GizmoComponent の対象の種類 4 = 地面（原点 = 床の面の中心）、
  5 = テレイン（原点 = 中心の地表 `Scene::terrainHandlePoint` - 文書の pos =
  中心の最低点は丘に埋もれて見えないため。`moveTerrain` / `rotateTerrain` が
  この点を基準に pos へ換算する）。置き場所は文書の `<ground pos euler>` /
  `<terrain euler>`（既定値なら書かない）、JSON は `pos` / `rot`。**動かしても
  作り直さない**: 地面は物理の床を `placeBody` で置き直し（床は厚さ 1 m の箱で
  上面が面）、見た目は `Renderer::setGroundTransform`（エンティティの変換）。
  **テレインの格子は原点基準**（中心 0・最低点 0。.terrain の decode と同じ）で、
  pos + euler は「テレインのフレーム」（`terrain/TerrainFrame.h`）として境界で
  掛ける: 接触は `PhysicsWorld::setTerrainFrame`（`TerrainContact::collectContacts` が
  ボディの姿勢と速度をローカルへ直し、接触点と法線をワールドへ戻す）、車輪の
  レイは VehicleComponent が `Scene::terrainField(&pose)` で格子と組で取って
  ローカルで当てる（埋まり判定の「上」もテレインの上）、描画は
  `Renderer::setTerrainTransform`（チャンクのエンティティの変換。UV もローカル
  なのでテクスチャは一緒に動く）。だから位置・回転の変更は格子・メッシュ・
  当たり判定を作り直さず（`reshapeTerrain` が作り直すのは size / resolution /
  height だけ）、ブラウザも pos / rot をすぐ送る。車輪のレイは地面も置き場所の
  面で当てる（`veh::planeQuery`）。**地面は削除できる**（`edit.ground
  {enabled:false}`、文書は `<ground enabled="false">`）: 見える地面
  （`Renderer::removeGround`）も物理の床も無くなり、車輪のレイも y = 0 の
  平面に当てない。物理側は当たり判定の無い固定フレーム（`addFrame`）を
  `groundPhysId_` に残す = ジョイントの「ワールド側」はそのまま張れる。
  追加はアセットパネルの **Ground タイル**（削除していれば戻す・あれば選ぶ）と
  **Terrain タイル**（新しい平らなテレイン = `edit.terrain {new}`）で、追加・
  開いたものはサーバーが選択にする（`Scene::selectSceneItem`）。テレインの
  削除は「シーンから外す」（`edit.terrain {enabled:false}`、.terrain は残る）。
  消えた物を選んでいたら選択は外れる（`setGroundAndEnvironment` /
  `publishTerrainField`、/scene も無い物は none で返す）。Inspector の選択オブジェクトは **Unity 風の
  Transform 行**（`.trRow`、位置 / 回転 / スケールに X/Y/Z の色タグ。id は
  edPX〜edSZ のまま、スケールは倍率ではなく実寸 m）。**ギズモのモード切替
  （✥/⟳/⤢ と World⇄Local）と設定の ⚙ は映像左上のツールバー**（`#gizmoBar`、
  Unity のシーンビュー左上相当）に重ねて出す: `#hit`(z=1) より上の z=2 に
  置いてクリックを受け、エディタモード×Editor Camera のページでだけ
  `renderEditor()` が表示する。**Inspector は「選択しているオブジェクトの
  内容」だけ**: Transform・質量・固定・色（メッシュ = glTF / スプラットには「当たり判定」=
  凸包 / 三角メッシュ / 球 / なし）に加え、**付いているイベント
  アセットの一覧**（付ける / 外す。シーン全体ぶんは World タブの World 節）。**Inspector のコンポーネント**（Unity の Add Component
  と同じ）: 車輪・ソフトボディ・オーディオソース・ジョイント・ケーブルの節は、その部品が付いている物にだけ出る（何も付いて
  いない物に「車輪」の節や「車輪を足す」を出さない = 車輪は物に付ける部品の 1 つでしかない）。付けるのは
  コンポーネントの節の下の「＋ コンポーネントを追加」（`secAddComp`、app.js の `addComponentMenu`）の
  メニュー = 🛞 車輪（`edit.vehicle.wheel.add`）・🫧 ソフトボディ（`edit.set {soft: true}`、箱 / 球だけ）・
  🔊 オーディオソース（`edit.audio.add`、何個でも）・🔗 ジョイント（節を開くだけ = `openJointComponent`。
  関わるジョイントが無い物でも、開いた物を選んでいる間は節が出る。節の先頭が選択が関わるジョイントの一覧
  （どのジョイントにも地面でない体が必ずあるので、どれかを選べば必ず一覧に届く）、その下が新しい
  ジョイントの設定と「＋ 選択中と B を繋ぐ」）・🧵 ケーブル（ジョイントと同じ扱い = `openCableComponent`、
  節の先頭が一覧、その下が新しいケーブルの設定と「＋ 選択中と B を繋ぐ / ＋ 垂らす」）・🧩 プレハブ（`edit.prefab.open` = 空のプレハブを作って
  編集）。**相手 B は選択肢**（`edJointBSel`、地面 + 選んでいる物以外の物。ケーブルの節の `cbPartnerSel` と
  同じ値 = `jointPartner` を共有）: 以前の「選択中を B に」（B を選んでから A を選び直す）は、選び直すと
  ジョイントの節が消えるので廃止した。「＋ コンポーネントを追加」はコンポーネントの節の一番下（ケーブルの節の下）。付いている物・付けられない組み合わせ（ノード＆ビーム構造の物に車輪 / ソフトボディ）は灰色。
  外すのは各節の 🗑。サーバーは変えていない（既存の edit.* を送るだけ）。ギズモの数値設定（スナップ・
  刻み・グリッド）は普段隠れた `secGizmo` 節で、ツールバー右端の ⚙
  （`gzSettings` → `toggleGizmoSettings()`）が開閉する。ブラウザ内の表示
  状態だけの話なのでサーバーには送らない。
  ビューの下には**アセットパネル**（`#assets`、
  `renderAssets()`）: プリミティブ（Box/球）と文書の `<asset>` にある
  メッシュはダブルクリックで配置、**イベントアセット（⚡）はダブルクリックで
  ノードエディタに開く**（「✨ 新しいイベント」で作成）、保存済み
  シーンはダブルクリックで読込（confirm 付き。読込は現在の配置を置き換える
  ため）。見出し下の操作列（`.asBar`）に、✨ 新規シーン・💾保存・📄 XML・📥 アセットを取込
  （旧 Inspector の配置・シーン節の移設先。読込ボタンと保存済み select は廃止＝
  タイルが受け持つ）。**シーンの名前は「新規シーン」で決める**（`edit.new {name}` =
  空のシーンにして sceneFile をその名前にする。ファイルはまだ書かない。既にある
  名前なら上書きの確認）。💾 保存は今の名前（新規・読込で決まる。映像ヘッダーの
  シーンタイトル）へ書き、無題なら押したときに名前を聞く。以前の「シーン名の
  欄」とタイルのクリックで名前を入れる動きは廃止。🗑 全消しのボタンも廃止した
  （サーバーの `edit.clear` は残っている）。
  新しく置く物の大きさ・色の欄は持たない（置いた後に Inspector で
  決める。edit.add はサーバーの既定 = 0.5 m・BodyDesc の色で置く）。エディタモード中の Editor Camera ページにだけ出る。見た目と見出しはサイド
  バーの流儀（見出しクリックで折りたたみ）。高さは textarea と同じ右下の
  つまみ（CSS の `resize: vertical`。ドラッグ結果はブラウザが inline style に
  書くだけなので、ResizeObserver で拾って localStorage に記憶・復元する）。
  入りきらないタイルは縦スクロール（**ホイールが効くのはクリックしてアクティブに
  した間だけ**。載せただけの間は一覧を `overflow: hidden` にしてホイールを
  ブラウザにページへ流させる - 一覧の `overscroll-behavior: contain` が溢れて
  いなくてもホイールを食うため。contain はアクティブ中だけ付ける: hidden も
  スクロールコンテナなので、付けたままだと実機でホイールが止まる。JS の
  scrollBy で動かすとなめらかスクロールが効かないので CSS の切替だけで
  済ませる）。シミュレート設定（重力・摩擦・反発・減衰・スリープ）・
  World（環境光とシーン全体のイベント）・描画（`<visual>`）といった
  シーン全体の設定は World タブに置く。入力欄は 500ms ポーリングで上書きされるが、
  **フォーカス中の欄だけは触らない**（打っている途中の数字が消えるため）。

## XR カメラ（一人称のリグ。`src/xr/` + `scene/SceneXr.cpp` + `web/xr.js`、HMD は `src/openxr/`）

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
  アセットへ流さない）、ホイールは使わない。矢印キー（`camera`）も見回し。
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
    Oculus Touch・Valve Index・WMR・Vive のバインディング、デッドゾーン 0.15）は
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
    持つ `grab`（squeeze。Touch / Index は squeeze/value = ランタイムのしきい値、WMR / Vive は
    squeeze/click）・`teleport`（trigger）・`grip_pose` / `aim_pose`（手の姿勢と指す向き）を
    足した。姿勢は目と同じ表示時刻に `xrLocateSpace`（握りは速度と角速度も）で測る
    （`Session::hands` → `HandPose`、空間の座標）。main がリグの置き場所（`xrStage`）で
    ワールドへ直し（`xr::HandInput`）、目を描く前に `Scene::updateXrHands` へ渡す。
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
  3D を作らず、**ランタイムが拡張で渡すデバイス本物の glTF（GLB）**を手に描く。拡張はランタイムが
  持つ最初の 1 つだけを有効にする（`RenderModels::chooseExtensions`、起動ログの
  `controller model extensions offered by the runtime:` に出ている物の一覧）:
  ①**XR_EXT_interaction_render_model**（+ XR_EXT_render_model + XR_EXT_uuid。Khronos 共通。SteamVR が
  出しているのを確認）= 最初の xrSyncActions の後とモデルが入れ替わったイベントで ID を数え上げ、ID ごとに
  モデル → 性質（cacheId・動くノードの数）→ 資産（GLB とノード名、cacheId ごとに覚えて読み直さない）。
  置き場所はモデルの空間（原点 = glTF の原点）を目と同じ表示時刻で測り、追えていなければ描かない。
  どの手かは `xrGetRenderModelPoseTopLevelUserPathEXT`（毎フレーム）。ボタン・トリガー・スティックの
  ノードは `xrGetRenderModelStateEXT`（親のノードの座標で glTF のノードの local を置き換える。見えない
  ノードはスケール 0）。glTF の拡張は gltfio が読める物の一覧を渡す（`kGltfExtensions`）。
  ②**XR_FB_render_model**（Meta。PC の Meta のランタイムは出していない = Quest 単体向け。APK の
  マニフェストに `com.oculus.permission.RENDER_MODEL`）= `/model_fb/controller/left|right` の性質を
  60 フレームごとに見て、鍵が出たら `xrLoadRenderModelFB`。動くノードは無い。
  ③**XR_MSFT_controller_model**（WMR、EXT に置き換えられた古い物）= 手ごとの鍵 → GLB・ノード（名前 +
  親の名前）→ 毎フレームのノードの姿勢。
  **FB と MSFT の「モデルの原点 = 握りの姿勢（grip）」は仕様の本文で確かめていない**（実機で向き・位置が
  ずれていたらここ）。glTF とモデルの空間の座標は変換せずそのまま使っている（EXT も実機で確認していない）。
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
  直す。ランタイムのモデルを読めなかった手も汎用に替わる、汎用も読めなければ線の印のまま。本物のモデルは
  あるがそのフレームは追えていない手は何も描かない（汎用に替えない）。
  **確認**: Windows で本体と XR ビューア（PC 版）の Release ビルドが通る、SteamVR のランタイムで 3 つの
  EXT の拡張を有効にしたインスタンスが作れる（HMD が無いので xrGetSystem で窓モードへ）、PC の Meta の
  ランタイムはどれも出さない。汎用のモデルは一時シーンに置いて形をブラウザで確かめた。**HMD での実機確認は
  未**（モデルが出るか・向きと位置・ボタンの動き・FB の Quest 単体・MSFT、汎用のモデルの握りの姿勢への
  合い方とノードの動き）。
- **UI**: 3D の板（camera / world の Canvas）は HMD の目に出て、手のレイ + トリガーでボタンを押せる
  （下の「UI（Canvas）」の章。overlay の Canvas は映像の重ね描きなので HMD には出ない）。
- **未（次の段）**: HMD の目に出す overlay の UI、
  Phase 4 = 全天球（360°）の配信。しゃがみ、XR カメラのギズモのアイコンの区別、手の
  モデル（コントローラではなく手そのもの = ハンドトラッキング）、手と物の当たり（押す・叩く）、両手で持つ、掴んだ物をスティックで
  近づける / 遠ざける も未。

## XR ビューア（Quest / Pico のスタンドアロン。`src/xrviewer/` + `xrviewer/` + `android/`）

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

## ローカルアセットとグローバルアセット（アセットパネル）

アセットパネル（`renderAssets`）は **左にフォルダの木、右に開いている場所の中身**（Unity の Project
ウィンドウ。`web/assetfolders.js`）。木は **🧱 作成**（組み込み）・**📍 このシーン**（ローカル = 中身が
シーンの XML に入る物）・**📁 assets**（assets/ の**本物のフォルダ**。グローバル = 中身が assets/ の
ファイル）。フォルダを開くとパンくず（assets ▸ models ▸ v6）・サブフォルダのタイル・ファイルのタイル
（モデルは置ける・URDF などは取込・他は情報だけ）、名前で引くフォルダ（とそのサブフォルダ）は種類ごとのタイル（events =
イベント、scenes = シーン…）。開いている場所と木の開閉はこのブラウザが覚える（localStorage）。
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
  * 名前で引くフォルダの何もない所の右クリックは「新しいフォルダ」とその種類の新しい資産（置き場は直下）。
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
「作成」「このシーン」「assets」に置き換わった（下の説明の「ローカル」「グローバル」はその意味で読む）。**タイルの操作（置く・使う・開く・読込）は全部ダブルクリック**で、
シングルクリックはタイルを選んで強調するだけ（`.asItem.pick`。パネルの上で何気なく押して
物が増えないように）。作り方は `renderAssets` の `tile()` が呼び手の `onclick=` を
`ondblclick=` に、説明の「クリック」を「ダブルクリック」に直す 1 か所（ui.js の UI の
タイルも同じ `tile()` を通る。テレインとシーンは元からダブルクリック）。**プレハブ（🧩）の
ダブルクリックは選択中のオブジェクトに付ける**（`attachPrefabTile` = 右クリックの
「＋ 選択オブジェクトに付ける」と同じ `edit.prefab.attach`）。**未選択ならプレハブだけの物として
カメラ正面に置く**（`placePrefab` = `edit.add {prefab}`。geom の無い固定のボディ・ローカル +Z を
カメラの前向きへ・一番低い部品が地面に着く高さ = 物理スレッドの add が `prefabLocalBounds` で
持ち上げる。右クリックの「📍 カメラ正面に置く」も同じ）。薄いグローバルのプレハブのタイルは
`edit.lib.import` を送り終えてから同じ動き（`useLibraryPrefab`）。**ノード＆ビーム構造（🕸）のダブルクリックはカメラ正面に置く**
（`edit.add {nodebeam}`。薄いグローバルのタイルは `edit.lib.import` を送り終えてから置く。
下の「ノード＆ビーム構造」の章）。

- **🧱 作成** … 組み込み（Box・球・Soft・ライト・Ground・Terrain）。ダブルクリックで置く。
  特定の用途の物は組み込みにせず、グローバルの雛形資産として出す（以前の 🚙 Soft Car = ノード＆
  ビーム構造 `softcar`、以前の 🪜 Stairs = プレハブ `stairs`、以前エンジンが描いていた車の飾り =
  プレハブ `car`）。
- **📍 ローカル** … このシーンだけの物。中身がシーンの XML に入る: 宣言したメッシュ
  （`<asset><mesh>`）・イベント / 計算式 / プレハブ / ノード＆ビーム構造のうち file の無いもの。
- **🌐 グローバル** … 全シーン共通の物。中身が assets/ のファイル:
  イベント（`assets/events/`）・計算式（`assets/formulas/`）・プレハブ（`assets/prefabs/`。同梱 =
  階段 `stairs`・箱の車体の車 `car`）・
  ノード＆ビーム構造（`assets/nodebeams/`。同梱の雛形 = ソフトボディ車 `softcar`）・
  モデル（assets/ 以下の .glb / .gltf と、ガウシアンスプラッティングの .ply = 💠 のタイル。
  web / scenes / events / formulas / prefabs / nodebeams /
  terrains / materials は見ない、2000 件まで）・テレイン・シーン。**このシーンで使って
  いる物は濃く（🌐 の印）、まだ使っていない物は薄く**（ダブルクリック = このシーンで使う =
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
薄いタイルのダブルクリックで使う、テクスチャ・環境光・音・フォントは Inspector /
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

## シーン文書（MuJoCo 風の XML）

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

## フォトリアル描画（`<visual>` と材質）

**Filament は物理ベース（PBR）のレンダラなので、写実的な絵は出せる。**
出るかどうかを決めるのは engine ではなく、渡す 3 つ: **材質**（表面が光を
どう返すか）・**光**（実単位の強さと環境マップ）・**フィルム**（露出と
トーンマップ）。以前はこの 3 つが全部固定値だった（roughness 0.75 の誘電体・
背景は無地・後処理なし）ので、絵が「CG っぽい」のは当然だった。いまはどれも
**シーン文書の値**になっている。詳しい答えと限界は `docs/photorealism.md`。

```
シーン文書 <visual> / <geom> の材質
  -> editor::RenderDesc / MaterialDesc      （document/EditorTypes.h）
  -> wizengine::RenderSettings / ShapeMaterial（scene/RenderBridge.h が変換）
  -> Filament の View / Camera / ColorGrading / LightManager / MaterialInstance
```

- **`<visual>` は「どう撮るか」**（MuJoCo の `<visual>` と同じ置き場、中身は
  Filament の語彙）。小節は 4 つ: `<quality>`（影の種類 pcf / dpcf / pcss /
  vsm・解像度・カスケード・接地影・msaa・taa・fxaa）、`<postprocess>`
  （ssao・bloom・ssr・dof・vignette、enabled=false で後処理ごと切る）、
  `<exposure>`（aperture / shutter / sensitivity = 写真と同じ 3 つ）、
  `<grading>`（tonemap・contrast・saturation・temperature・tint）。
  **節を書かない文書は既定値 = 従来の絵**（後処理は全部オフ、露出も
  Filament の既定と同じ f/16・1/125・ISO100、トーンマップは ACES legacy）。
- **プリセットの定義は C++ に 1 か所**（`editor::renderPreset` の draft /
  standard / photo）。ブラウザの World タブ「描画」のボタンは名前だけを送り
  （`edit.render` の `preset`）、続けて個別の値を上書きできる（部分更新）。
  UI 側に数値を持たせない = 画面とサーバーの食い違いが起きない。
- **材質は `<geom>` / `<part>` の属性**（`rgba` の隣）: `roughness`
  `metallic` `reflectance` `clearcoat` `clearcoatRoughness` `emissive`。
  **既定値と同じ値は保存時に書かない** - 全部書くと、材質を触っていない
  シーンのファイルまで 6 属性ぶん太って差分が読めなくなる。読む側は必ず
  既定値付き（＝古い文書はそのまま従来の見た目で開く）。
- **色と材質は別の口**（`setShapeColor` / `setShapeMaterial`）。イベントの
  SetColor や掴んだときのハイライトは**色だけ**を差し替えるので、材質が
  巻き込まれない。スロットごとのマテリアルインスタンスは色と材質の両方を
  覚えていて（`ShapeSlot::color` / `material`）、作り直すときに入れ直す
  （`.mat` にパラメータの既定値は書けないので、入れ忘れ = 真っ黒な鏡）。
- **露出は実単位で効く**。ライトが lux（平行光）/ lumen（点・スポット）
  なので、F 値を半分にすれば 2 段明るくなる。「暗いから intensity を上げる」
  ではなく「露出を開ける」で合わせられる＝写真と同じ勘が使える。
- **`<environment skybox="true">` で環境マップを背景にも出す**。背景と
  映り込みが同じキューブマップになる（プリフィルタ済みの mip 0 を使う）＝
  一致するので、金属や光沢のある物が「そこにある」ように見える。写真らしさが
  いちばん安く上がるスイッチ。HDR を読み直さずに切り替えられる
  （`Renderer::setSkyboxEnabled`）。
- **背景だけ別のパノラマ（`<environment sky="env/x.hdr" skyintensity>`）**: 室内のシーン向け。
  屋外の空の環境マップをそのまま光に使うと、IBL は壁に遮られないので部屋の中まで空の色で
  照らしてしまう（天井まで青い）。光と映り込みは室内の環境マップ（`hdr`）、窓の外に見えるのは
  空（`sky`）と分ける。`skybox="true"` のときだけ使い、空 = 従来どおり hdr を背景に出す。
  `skyintensity` は背景の明るさ（intensity と同じ単位、0 = intensity と同じ）。Filament の
  スカイボックスは IndirectLight があるとその intensity で描かれるので、**明るさは画素の倍率で
  持つ**（`loadSkyCubemap` が 背景の明るさ ÷ 環境光の強さ を掛けて上げる = どちらかを変えると
  読み直す）。キューブマップは環境光と同じ変換（`EquirectangularToCubemap`、256 px）= 向きの
  約束が同じ。`Renderer::loadSky`（同じ名前と倍率なら読み直さない）、読めなければ警告して
  環境マップの背景へ戻す。JSON は `sky` / `skyIntensity`、World タブの「背景の HDR」
  「背景の明るさ」。**正距円筒の向きの約束**: 中央の列が +Z、上の行が +Y、右へ行くほど −X
  （+Z を向いて内側から見た絵がそのまま）。確認: Windows 実機の web モードで地震の見本
  （下の章）、無いファイル・不正なパス・sky の付け外し・skybox の切り替え・hdr 無し + sky。
- **地面も材質を持つ**（`<ground roughness metallic>`）。既定は従来どおりの
  艶消し（0.9）。0.2 くらいにすると濡れた路面のようになり、SSR と組み合わせ
  ると物が映り込む。
- **適用は RENDER スレッド**。設計値を持つのは Scene（`render_` + dirty、
  地面・環境光とまったく同じ流儀）で、Filament を触るのは
  `applyToRenderer` の末尾、**オブジェクト一覧のロックを外してから**
  （トーンマップの LUT を焼くことがあるため）。
- **ビューは遅延生成される**（カメラの追加・初訪問）ので、`addView` も
  同じ設定を当てる - でないとページを開いた順で絵が変わる。
- **色作り（ColorGrading）は LUT を焼く**ので、関係する 5 つの値が変わった
  ときだけ作り直す。差し替えは「全ビューへ新しい方を渡してから古い方を
  壊す」順（使用中の LUT を消さない）。
- **影の設定はライト側**（Filament の `LightManager::ShadowOptions`）。
  `addLight` の生成時に入れるほか、`setRenderSettings` が
  `setShadowOptions` で既にあるライトへも流し込む＝シーンを読み直さずに
  影の解像度や種類を変えられる。カスケードは平行光だけの概念なので、点・
  スポットには 1 を渡す。
- **重さの目安**（1080p・GPU 依存）: MSAA 4x > PCSS 影 > SSR > SSAO >
  ブルーム > FXAA。TAA は安いが**速く動く剛体に残像**が出るので Photo
  プリセットでも既定オフ（静止した絵を撮るときだけ on）。後処理を全部
  切りたければ `<postprocess enabled="false">`。
- **テストは `tests/document/`**（Chrono / Filament 不要。`cmake -S
  tests/document -B build-document-test && cmake --build build-document-test
  && ./build-document-test/document_test`）: `<visual>` と材質の XML 往復、
  既定値どおりに開くこと、打ち間違いが警告になること、ブラウザ API の
  部分更新とクランプ、同梱シーンが警告 0 件で読めること。**文書に節や属性を
  足したらここにも 1 行足す**（車両の `vehicle_test` と同じ扱い）。
- **見本シーンは `assets/scenes/photoreal.xml`**（金属の粗さ違い・誘電体の
  粗さ違い・クリアコートの塗装・自己発光 + Photo プリセット）。環境マップ
  （`assets/studio.hdr`）はリポジトリに入っていないので、polyhaven などから
  2k の .hdr を 1 つ置くと金属が「何かを映す」ようになる（無くても起動する）。
- **未**: 材質テクスチャ（baseColor / 法線 / ラフネスマップ。いまは 1 物体
  1 色）、ガラス（屈折・透過）、面光源、スクリーン空間を超える GI（Filament
  はパストレーサではない）。glTF モデルは gltfio が持つ自前のマテリアルで
  描かれるので、`<geom>` の材質属性は**組み込みメッシュ（箱・球・円柱・
  ソフトボディ）とプレハブの部品にだけ**効く（モデル側の材質はファイルの
  ぶんが使われる）。

## ガウシアンスプラッティング（3DGS の .ply。`src/splat/` + `render/SplatRenderer` + `splat.mat` / `splat_composite.mat`）

写真から学習した **3D Gaussian Splatting** の `.ply` を、glTF と同じ口でシーンに置く。
**文書の面は増やしていない**: `<asset><mesh name file="….ply" scale>` を**拡張子で見分け**
（`splat::isSplatFileName`）、`<geom type="mesh" mesh="名前">` とプレハブのメッシュ部品が
そのまま使える。見本は `assets/scenes/splat.xml`（合成のデータ = `samples/splat/gen_splats.py`
が作る `assets/models/splat/*.ply`）。

```
<asset><mesh file="x.ply">  ->  Renderer::loadModel（.ply なら SplatRenderer、他は GltfLoader）
splat/SplatCloud … PLY を読む（標準 / 圧縮）   splat/SplatSort … 並べ替えと球面調和の色（純粋）
render/SplatRenderer（RENDER スレッド + ワーカー 1 本）
  モデル = 中心・大きさ・向きのテクスチャ / 実体 = 四角 1024 枚 × インスタンス
  各ビューの直前: ①深度の前パス → ②スプラットを表示値のまま重ねる → ③主のビューの四角で合成
```

- **読める PLY**（`splat/SplatCloud.{h,cpp}`、Chrono も Filament も知らない）: INRIA の参照実装の
  書式（`x y z`・`f_dc_0..2`・`f_rest_*` = チャンネルごとに K 個（K = 3 / 8 / 15 = 球面調和 1〜3 次、
  無ければ 0 次）・`opacity`（sigmoid 前）・`scale_0..2`（log）・`rot_0..3`（w x y z）。
  binary_little_endian / big_endian / ascii、列の型と順は見出しどおり、知らない列と他の要素は
  読み飛ばす）と、**SuperSplat / PlayCanvas の圧縮 PLY**（`element chunk` + `packed_position` /
  `packed_rotation` / `packed_scale` / `packed_color`、任意の `element sh`）。読んだ値は使う形に
  直して持つ（大きさは exp 済み・不透明度は sigmoid 済み・向きは正規化した x y z w・高次の係数は
  1/4096 刻みの int16）。有限でない値・不透明度 1/255 未満のスプラットは捨て、外れ値を除いた
  範囲（1%〜99% = `coreMin / coreMax`）を大きさと並べ替えのしきいに使う。上限 1600 万個
  （`kMaxSplats`）。**3DGS でない PLY（ただの点群・メッシュ）は理由付きで断る**（`scale_0` などが
  無い）= 取込とアセットパネルの一覧は見出しだけ見る `looksLikeSplatPly` で先に弾く。
- **番号は glTF と同じ口**（`Renderer::loadModel / addModelInstance / setModelInstanceTransform /
  setModelInstanceTint / releaseModelInstance / modelSize`）: スプラットのモデル・実体の番号には
  `Renderer::kSplatIdBit`（上から 2 番目のビット）を立てて返し、各関数がそれで振り分ける
  （`kInvalidModel` = 全ビット 1 は先に見る）。だから Scene・PrefabComponent は無変更。
  `SplatRenderer` は最初の .ply を読むときに作る（使わないシーンは何も払わない）。
- **重ねるのは表示値（ガンマ空間）のまま**（フォトリアルの肝）: 3DGS は sRGB の写真に対して、
  符号化した値のまま奥から手前へアルファ合成して学習している。リニアに直してから重ねると
  半透明の縁が明るくにじみ、参照ビューアと違う絵になる。そこでスプラットだけを別の描画先
  （RGBA16F、後処理なし）へ表示値のまま重ね、**重ね終わった絵を主のビューへ合成するときに
  主のビューのトーンマップを逆に解いた値へ直す**。主のビュー 1 つにつき 3 段
  （`renderFrame` / `renderXrEye` / `captureSnapshot` が、`beginFrame` の**前**に
  `SplatRenderer::prepareView`、後・主の `render` の前に `beforeView` = 前の 2 段を描く、
  主の `render` の後に `afterView`）:
  1. **深度の前パス**: 主のシーンを同じカメラで、深度のテクスチャ（DEPTH32F・SAMPLEABLE）付きの
     描画先へ（後処理・影・画面空間の屈折を切る。可視レイヤは主のビューと同じ）。
  2. **スプラット**: スプラットだけのシーン（`splatScene`）を同じカメラで別の描画先へ。材質
     `splat.mat`（unlit・`blending : transparent` = 乗算済みアルファ・深度を書かない / 見ない・
     `instanced`）が 1 の深度を `texelFetch(ivec2(gl_FragCoord.xy))` で引き、**不透明な物の後ろの
     画素を捨てる**（逆 Z）。消去の色は Renderer の ClearOptions（このプロジェクトは灰青）が
     「そのフレームで初めて描く描画先」に使われるので、この 1 回だけ (0,0,0,0) に差し替えて戻す。
  3. **合成**: 主のシーンに置いたビューいっぱいの四角（`splat_composite.mat`、`vertexDomain :
     device`、`priority(0)` = 半透明の物の最初、レイヤ `Renderer::kLayerSplatComposite` = 0x08 を
     そのビューを描く間だけ見せる）が 2 の絵を引き、色 = rgb ÷ 覆った割合 を**逆トーンマップの
     3D の表**でシーンのリニア値へ直して、乗算済みで重ねる。= ブルーム・ビネット・色調整・
     FXAA はメッシュとスプラットに同じように掛かり、粒子・水・UI の板はその上に描かれる。
     後処理を切ったビュー（`<postprocess enabled="false">`）は表示値のまま書く。
- **材質のパラメータは `beginFrame` の前に入れる**（`prepareView`）: Filament は材質
  インスタンスのパラメータ（ユニフォームもテクスチャも）を `beginFrame` の中の
  `engine.prepare()` で GPU へ送るので、その後に `setParameter` した値は**次のフレームまで
  効かない**（描くときに古い値のまま束ねられる。初版はここで入れていて、Filament が
  "Descriptor set … was set between begin/endRenderPass" と警告した）。実体の材質
  インスタンスは全ビューで 1 つを使い回し、ビューごとの値（描く順・色・深度のテクスチャ・
  手前の切り捨て距離）を `prepareView` で差し替えるので、1 フレーム遅れるとビューが 2 つ
  以上のとき隣のビューの値で描くことになる。**主のビューごとに beginFrame〜endFrame が
  1 組**、が前提（いまの 3 つの経路はそう）。
- **スプラット 1 個の式は参照実装（diff-gaussian-rasterization）と同じ**（`splat.mat` の頂点
  シェーダ）: Σ = R S Sᵀ Rᵀ を視点の座標へ（モデルの回転・拡縮 = `<mesh scale>` と物の姿勢も
  ここに入る）、透視投影のヤコビアンで画面の 2×2 へ、+0.3 px²（ローパス）、固有分解した 2 軸で
  四角を張る（広さは alpha が 1/255 を切る所まで・最大 3σ）。alpha = min(0.99, 不透明度 ×
  exp(−½ dᵀΣ⁻¹d))、1/255 未満は捨てる。視点のすぐ手前（near の 2 倍・最低 2 cm）と画面の外は
  描かない。頂点は「四角 1024 枚のメッシュ」を `instances(ceil(N / 1024))` で描き、席 =
  インスタンス番号 × 1024 + 四角の番号 → 描く順のテクスチャ → スプラットの番号、と引く。
- **データは全部テクスチャ**（NEAREST、番号 → (番号 % 幅, 番号 / 幅)、幅 2048 か 4096）: 中心
  RGBA32F・大きさ + 不透明度 RGBA16F・向き RGBA16F（モデルごと、実体で共有）と、**視点ごと**の
  描く順 R32F・色 RGBA8（`rgb × (1 + 3a)` = 1 を超える色も 4 まで持てる）。GPU へ送った後は
  CPU 側の大きさ・向き・不透明度を捨てる（位置と色の係数だけ残す）。
- **並べ替えと視点依存の色はワーカースレッド**（`splat/SplatSort`）: 視点（モデルの座標 =
  inverse(物の姿勢) × カメラ位置）からの距離で奥 → 手前（11 / 11 / 10 ビットの基数ソート。
  距離なので視線の向きに依らない = 見回すだけでは並べ直さない）と、球面調和の色
  （`0.5 + Σ 基底(d) × 係数`、d = スプラット − 視点。20 万個以上は最大 4 スレッド）。どちらも
  視点の位置だけで決まるので、**視点が「外れ値を除いた範囲の半径の 0.4%」動いたときだけ**頼み、
  できた結果を描画スレッドが次のフレームで送る（待たない = 並びは数フレーム遅れて追う。
  まだ 1 回も結果の無い実体は描かない）。状態は（実体, 鍵）ごとで、鍵はふつうそのビュー、
  **OpenXR の両目は 1 つ**（視点 = 左目。目ごとに頼むと並べ替えが左右を行き来し続ける）、
  AI のスクリーンショットは結果を待つ。球面調和 0 次の点群の色は視点に依らないので
  モデルごとに 1 枚。
- **逆トーンマップの表**（`SplatRenderer.cpp` の `buildInverseLut`、32³・RGBA16F）: Filament の
  色作りは「Rec.2020 へ → トーンマッパー → sRGB の原色へ」なので、G(v) = M_out · TM(M_in · v)
  を表示値の格子ごとに数値で逆に解く（表示値の誤差を小さくする減衰つきのガウス・ニュートン法。
  出発点 = 無彩色の曲線の逆。それで届かない色 = その曲線に出せない色は、同じ明るさの灰色から
  彩度を上げていって届く限界の色から探し直す = 白へ飛ばず色相を保つ。層ごとに最大 8 スレッド、
  0.2 秒以内）。表に入れるのは v の 1/2.2 乗。`<grading tonemap>` が変わったら作り直す
  （`Renderer::setRenderSettings` → `SplatRenderer::setRenderSettings`、合わせるのは次の
  `ensureLut`）。**作り直しは別スレッド**: 最初の 1 回だけその場で作り、切り替えでは別スレッドで
  作ってできたら送る（それまでの 0.2 秒は前の表のまま = スプラットの色が少しずれる）。一度
  作った表は覚えておく（6 種類）。その場で作っていた版は描画スレッドが 0.2 秒止まり、直後の
  フレームが間を空けずに続いて、Filament の読み戻しの競合（下の「既知の詰まりどころ」の 10）で
  プロセスごと落ちた（カメラ 2 台を開いて agx へ切り替えたときに 2 回）。**linear は表を
  引かず**、合成の材質が sRGB の式で直す（厳密）。コントラスト・彩度・色温度は逆にしない
  （= 画面全体の色作りとしてスプラットにも掛かる）。**v の上限は 4**（`kSceneMax`）: 白は
  曲線によって無限に明るい光になり（pbrneutral は 255 に 16、253 に 4 が要る）、ブルームが
  1 を超えた分を拾って白い面のまわりが強く光る（16 のとき白の隣の灰色が 6 段明るくなった）。
  4 で止めるので白は pbrneutral 253・filmic 252・acesLegacy 244・aces 240・agx 237 になる。
  **aces / acesLegacy / filmic / agx は鮮やかな色を出せない曲線**で、その色は「いちばん近い色」に
  なる（表示値の誤差の平均: pbrneutral 0.5・filmic 3・aces 6・agx 24 / 255。くすんだ色
  = 彩度 0.5 以下なら 0.1〜0.3、agx だけ 4）= **スプラット中心のシーンは `tonemap="linear"` か
  `"pbrneutral"`**（見本もそうしてある）。
- **当たり判定**: `collision` を書かない `<geom type="mesh">` は glTF と同じく凸包で、入力は
  はっきり見える（不透明度 0.5 以上・外れ値を除いた範囲の）スプラットの中心
  （`MeshCollision::loadCollisionPoints` → `splat::loadSplatCollisionPoints`）。三角メッシュ
  （`collision="trimesh"`）はスプラットに無いので凸包へ倒す（警告）。**`collision="none"` を
  メッシュ形状に書けるようにした**（glTF にも効く）= 見た目だけの物（スキャンした部屋・背景）:
  物理では形の無いフレーム（`addFrame`）で、水・空気の力（FluidComponent）も受けない。
  `clampBody` は箱 / 球に書かれた none を見た目の形へ戻す（読み込みは警告）。動かさないなら
  `fixed="true"` も書く（書かないと落ちていく）。
- **座標**: 学習に使う COLMAP の座標は Y が下なので、たいていの .ply は `euler="180 0 0"` で
  起こす（重力の向きまでは揃っていないことが多い = 残りはギズモで合わせる）。同梱の合成データは
  Y 上で作ってある。
- **ブラウザ**: アセットパネルは .ply を 💠 のタイルで出し（`EditorState` の `listMeshFiles` は
  見出しが 3DGS の .ply だけ拾う）、ダブルクリックで**固定・当たり判定なし・X 180°** で置く
  （`app.js` の `splatPlacement`。`edit.add` に `collision` と `rotation {x,y,z}` のキーを足した）。
  「📥 アセットを取込」とドロップも .ply を受けて `models/` へ置く（`AssetUpload::classify`。
  上限は他と同じ 256 MB = それより大きいファイルは assets/ に直接置く）。Inspector のメッシュ
  （glTF / スプラット）に「当たり判定」（凸包 / 三角メッシュ / 球 / なし = `edit.set {collision}`）。
- **既知の限界**: 半透明の物（パーティクル・水面・流体・板の UI）は**奥にあってもスプラットの
  手前に重なる**（合成が半透明の最初なので）。画面空間の屈折（水・流体）越しにスプラットは
  見えない。SSAO・SSR・影はスプラットに掛からず、スプラットは影を落とさない・ライトで
  照らされない（写真の光のまま）。被写界深度はスプラットを奥の物の深さでぼかす（スプラットの
  シーンでは dof を切る）。別々のスプラットの物どうしが重なると前後は物の単位（実体の並び順）。
  深度の前パスのぶん、スプラットのあるビューは不透明な物を 1 回余分に描く。読み込みは
  RENDER スレッドで同期（数百 MB のファイルは数秒止まる）。AI のシーン構築は .ply を知らない
  （資産の一覧に出さない）。4DGS・2DGS・.splat / .spz / .ksplat / .sog は読まない。
  **エディタのグリッド・ギズモ・ジョイント線はスプラット越しに透けて見える**（線の材質
  `line.mat` が半透明の扱いなので合成の後に描かれる。スキャンした部屋を床に合わせるときは
  グリッドが見えて都合がよい。気になれば ⚙ でグリッドを切る）。
  **Filament にガウシアンスプラッティングの機能・ツールは無い**（1.74 と 1.81.2 の配布物の bin と
  ヘッダで確認。gltfio も `KHR_gaussian_splatting` を読まない）= 全部このエンジンの実装。
- **確認**: 読み込み・並べ替え・球面調和の色は単体テスト（スクラッチ。標準 / ASCII /
  ビッグエンディアン / 圧縮の PLY を生成元の配列と照合、点群の PLY と切れたファイルを断る、
  並べ替えが順列で奥 → 手前、色が Python の参照と 3e-4 で一致）。逆トーンマップの表は
  Filament のトーンマッパーをリンクした単体テスト（上の誤差の数字）。**Windows 実機の
  web モードで見本 `splat.xml`**: 警告 0 件で読める、球と色見本が出る、柱（メッシュ）の後ろで
  隠れる、背景が消去色のまま、Camera 0 と Camera 1 を同時に開いて両方正しく出る、Filament の
  警告なし。映像（H.264）から読んだ色見本の色（pbrneutral・ブルーム 0.05・ビネット 0.2）:
  橙 (199,80,39) / 青 (40,159,220) / 緑 (28,200,61) / 黄 (236,198,20) / 灰 130 / 黒 0 =
  元の値 (200,80,40) / (40,160,220) / (30,200,60) / (240,200,20) / 128 / 0 と数段以内、
  黒の上の不透明度 0.5 の白 = 121（表示値のまま重ねると 128、リニアで重ねると 188）。
  凸包の剛体として読める（`hull points 273 (from 16000 splats)`）。**白の上限 4 の実機の絵**
  （同じ見本・Camera 1）: 白 248・白の隣の灰 130・離れた側 128（上限 16 のときは 253 / 136 /
  130）・半透明の白 118。**トーンマップを切り替えた色**（元の値は上と同じ）: linear = 橙
  (199,80,39) 青 (40,159,221) 緑 (30,200,61) 黄 (239,200,20) 白 249、filmic = 緑 (35,198,61)
  黄 (240,200,20) 白 251、aces = 青 (37,159,218) 緑 (32,190,60) 黄 (230,184,42) 白 (246,240,232)、
  agx = 橙 (193,77,52) 青 (70,139,207) 緑 (81,161,58) 黄 (205,161,94) 白 237（= 上の「出せない
  曲線」のとおり）。灰 128 と半透明 118 はどの曲線でも同じ。**ブラウザ**: 💠 のタイル（ローカル
  2 個 + グローバルの `orb_compressed`）、グローバルのタイルのダブルクリックで宣言して置かれる
  （`euler="180 0 0" fixed="true" collision="none"`、圧縮 PLY が本体で読める = `16000 splats,
  SH degree 3, compressed`）、Inspector の「当たり判定」を凸包に替えると `/scene.xml` から
  `collision="none"` が消える、`/scene.xml` の往復。**シミュレート**: 球を掴んで引くと転がり
  （模様が回る）、メッシュの箱と球の後ろで隠れる、カメラを回す・寄せるに並べ替えが付いてくる
  （60 fps のまま）。トーンマップの切り替え 30 回（カメラ 2 台・agx 5 回）で落ちない。
  **未確認**: 実物の学習済みの .ply（合成データだけ）・本物の SuperSplat が書いた圧縮 PLY
  （書き手も読み手も自作）・取込（アップロード）・OpenXR の目・AI のスクリーンショット・
  Window モード・数百万個の速さ。

## 車輪の部品（`<wheel>` / `<powertrain>`。`src/vehicle/` + `src/components/VehicleComponent.{h,cpp}`）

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

## 車輪の剛体のソフトタイヤ（`<softtire>`。`components/SoftTireComponent` + `vehicle/SoftTire`）

車両のソフトタイヤ（上の章）を、レイキャスト式の車両ではない**ジョイントで組んだ車の車輪の剛体**
（RZ34 の `wheel_fl` など）に付ける見た目だけの物（物理へ力を返さない）。文書は `<body>` の中の
`<softtire radius width rimradius rimwidth pos axis force lateral longitudinal segments rows sidewall
stiffness damping pressure grip iterations rgba roughness …>`（`ed::SoftTireDesc`、`BodyDesc::hasSoftTire`。
形の 3 つはいつも、他は既定値と違うときだけ書く。既定 = 225 幅・17 インチ・56 × 7 + 4・240 kPa・grip 1.2。
rimradius が 0 か radius 以上なら警告して半径の 65 %）。pos / axis は車輪の中心と車軸（ボディのローカル）。
- **force = 路面の力を読む制御器の変数の頭**（`var:<force>.x / .y / .z` = 路面がタイヤに掛けている力、
  ワールド N。`ControlComponent::varValue`）: 法線の向きを除いた接線の力を、車軸の向き（横）は `lateral`
  （既定 160 kN/m）、前後は `longitudinal`（既定 320 kN/m）で割った量だけ**接地面をリムに対してずらす**
  （`SoftTire::setPatchShift`。横は幅の 25 %・前後は半径の 15 % で頭打ち）。force が無い / まだ書かれて
  いなければ食いつき（grip）で自分でずれを出す。垂直は形で決まる（車輪の中心の高さ = 物理のたわみ
  なので、潰れ方は物理と同じ）。
- **スレッド**: PHYSICS（`onPhysicsPassEnd`）が物理の 1 パスの終わりに車輪の姿勢（`bodyTransform`）・
  地面の面（置き場所の面と広さ、`<ground enabled>` のときだけ）・ずれを取り、前に渡したときからの区間を
  ワーカー（タイヤの数まで、最大 4 本）へ渡す（busy なら飛ばして次にまとめる = 物理を待たせない）。
  ワーカーは区間の姿勢を補間しながら `SoftTire::step` を細かく回し（路面が 1 刻みに進む距離 3 cm・回転
  10° 以下・最低 1000 Hz、96 刻みまで、1 回 50 ms まで）、結果を**車軸の枠**（車軸 + 路面の法線で組む、
  車輪の回転を含まない向き）での粒子の位置にして置く。RENDER（`onRender`）は描く車輪の姿勢（補間した
  姿勢）にそれを置いて `addSoftShape` の変形メッシュ（`buildSurfaceMesh`、色 1 つ + 材質）を組む =
  接地面はこの枠でいつも下にあり、タイヤは一様な色なので粒子が車輪と一緒に回る位置まで合わせなくてよい
  （最新の結果をそのまま描く）。**エディタでも解く**（置いた姿勢 = 静止荷重で潰れた形。路面の力は読まず、
  姿勢が変わらないまま 0.5 s 解いたタイヤはもう渡さない）。シミュレートの開始・Reset・モードの切り替えで
  静止形状からやり直す。壊れたら（有限でない）静止形状へ戻す。
- **計測**: `/stats` の `softtire`（タイヤごとの名前・接地した粒子の数・垂直の力・接線の力・接地面の
  ずれ shiftLat / shiftLong = 路面から 3 mm 以内の粒子の、リムに付いた静止位置からの変位の平均。
  キャンバーが付いていても 0 から測れる。最初は「一番低い 3 mm」で測っていて、キャンバー 3° で片側の
  縁だけを拾い 7 cm と出た）。
- **確認（Windows 実機の web モード・RZ34）**: 警告 0 件・`/scene.xml` の往復、エディタとシミュレートで
  接地面が平らに潰れてサイドウォールが膨らむ（目で確認）、静止で前 3060 N・後 2665 N・ずれ 0、60 km/h の
  定常円（横 0.8 G）で外側の接地面が 3.2〜4.0 cm・内側が 0.8〜1.1 cm 横へずれる（横の力 ÷ 160 kN/m と合う）、
  全開加速の結果と物理の速さは付ける前と同じ（0→100 km/h 4.50 秒・実時間 0.2 倍）。
- **未**: テレインの上（地面の面だけ当てる）、タイヤどうし・車体との当たり、トレッドの溝・文字（色 1 つ）、
  パンク・空気圧の変化、旋回中の変形を近くから見た目での確認（数値だけ）。

## 計算式（ノード式。`src/formula/` + LuaJIT）

研究者が計算式をノードかテキストで組むための**汎用の部品**（特定の用途には
依らない。以前は車両のタイヤ式・空気圧式の差し替え口だったが、それは廃止し、
いまの使い手は制御器 = 下の章）。ユーザーは Lua を見ない: ノード → Lua
ソース → LuaJIT、はエンジンの中で閉じている。名前空間は `wizengine::formula`。

- **型は 3 つ**: `FormulaGraphDesc`（文書の値 = ノード + ワイヤー + 元の
  テキスト `source`）、`FormulaProgram`（検証・整列済みの線形命令列。入出力は
  名前で結び、状態を持つノードに状態スロットを割る）、`FormulaInstance`
  （1 実体の実行口）。実行口は **C++ の参照インタプリタ**
  （`FormulaProgram::interpret`）と **LuaJIT**（`LuaFormula.h`）の 2 つで、
  同じ命令列から作るので結果は一致する（差 0 を確認）。LuaJIT の無いビルド
  （`WIZ_HAVE_LUAJIT` 未定義）はインタプリタに落ちる（遅いが同じ結果）。
- **語彙は全部スカラー**（`Formula.h` の冒頭に一覧）。in / out / const / dt、
  四則と min max pow atan2 gt lt、単項の neg abs sqrt sin cos tan atan exp log
  sign、clamp / lerp / select、折れ線 curve、lag / integrate、**制御ブロック**
  （time / gain / saturate / deadzone / delay / derivative / ratelimit / pid。
  係数は params、既定値は `Formula.cpp` の `paramDefaults`）。未接続の入力は
  0（警告）、循環はエラー。ただし **delay（単位遅延 z⁻¹）と integrate を
  挟んだ輪は組める**: どちらも直達しない（出力は今の状態、入力の取り込み
  `DelayStore` / `IntegrateStore` は命令列の最後）ので、整列はこの 2 つへ入る
  線を数えない（`formulaBreaksFeedback`。ブラウザの線の循環検査
  `EditorState::addFormulaWire` も同じ規則）。**integrate は前進オイラー**
  （以前は入力をその場で足して出す直達型だった）= Simulink の積分器と同じく
  連続系 x' = f(x) を輪のまま組める。車両専用だった magic / ellipse は廃止。
- **数式の再帰には上限がある**（`FormulaText.cpp`）: 読み手は入れ子（括弧・関数の
  引数・単項 -・^）400 段と式木の深さ 400（`a + b + …` の項の数）まで、超えたら
  行番号付きのエラー。グラフ → テキストは 1 回だけ使う値の埋め込みを 64 段で切って
  変数にする（XML に手で書いた数千ノードの直列でも `/scene` が落ちない。切った式は
  必ず読み戻せる）。どれも再帰がスタックを使い切ってプロセスごと落ちるのを防ぐため。
- **数式のテキスト ⇄ グラフ**（`FormulaText.{h,cpp}`）: `e = ref - y` /
  `out u = pid(e, kp, ki, kd, -50, 50)` / `joint:arm.target = u` のような
  1 行 1 文のテキストを再帰下降で読み、ノードのグラフに起こす
  （`formulaFromText`。代入しない名前・信号名・"…" は入力、`out 名前` と信号名・
  "…" の左辺は出力、`kp = 40` のような定数の変数は係数に使える名前付き定数、
  後で代入する変数も参照できる = フィードバック。起こしたグラフは compile まで
  通して確かめる = 壊れた式はアセットに入らない。エラーは行番号付きの英語）。
  逆にどんなグラフもテキストに起こせる（`formulaToText`。1 回だけ使う値は
  式へ埋め込み、何度も使う値と輪で後から参照される値は変数 v<id>、括弧は
  優先順位で必要なところだけ）。**読み戻すと同じ計算**（差 0 を確認）。
  **テキストで作った式はテキストが正**（`source`。XML では `<formula>` の中の
  `<source line="…"/>` を行ごとに書き、`<node>` / `<wire>` は書かない = 読み込みで
  起こし直す。LLM や人が `<source>` を直せばそのまま効く）。以前は保存にノードも
  書き、読み込みはノードを使っていたので、`<source>` を直しても効かなかった。
  ノード / ワイヤーを編集したらテキストを捨てて、その式はノードが正になる（位置だけの
  移動は保つ）。ブラウザはテキストの式（/scene の `fromText`）をノードで直そうと
  すると確かめる（ノードエディタの下に注意 `#ndTextNote`、app.js の `fEditAllowed`）。
  /scene の formulas.assets[].text は source があればそれ、無ければ formulaToText。
  ノードで組んだ式の係数は読み戻すと同じ値になる桁数で書く（以前は 10 桁に丸めて
  いて、保存のたびに pi が 3.141592654 になった）。
  **起こしたグラフの配置は自動**（`FormulaText.cpp` の `layout`、Sugiyama 風の
  簡易版）: 列 = 依存の深さ（delay / integrate へ入る線は数えない）、入力・定数は
  使う先のいちばん左の列のすぐ左へ寄せ（全部を左端に積むと線がキャンバスを
  横断する）、出力は右端の列。列の中はつながる相手の高さの平均で並べ、ノードの
  高さの見積もり（`nodeHeight`、app.js の `fNodeHtml` と同じ作り）で重ならない
  ように積む。**ノードエディタのキャンバスはノードの範囲に合わせて広がる**
  （app.js の `ndFitCanvas`。CSS の 2000 × 1400 は最小。以前は固定で、外に出た
  ノードの線が SVG に切られて描かれなかった）。数百ノードの式（V6 の combustion
  = 約 800 ノード）はノードで追うより 📝 数式で読む方が速い。
  **ノードエディタ（⚡ / 🧮 共用）の表示はスクロールバーの無い作業面**（app.js の
  `ndApplyView`）: 中身（`#ndZoom` = ノードと線）を `transform: translate() scale()` で動かし、
  **ホイール = カーソルの位置を中心に拡縮**（5〜300%、1 刻み約 14%、タッチパッドのピンチ =
  Ctrl 付きのホイールも）、**中ボタンのドラッグ（どこでも）か何もない所の左ドラッグ = 移動**、
  何もない所のダブルクリック = 全体を表示（`ndFitView`、100% まで）、見出しの倍率ボタン =
  100% に戻す。ノードと線の座標は拡縮前の値のまま（サーバーへ送る位置も同じ）で、画面の点 →
  キャンバスの座標は `canvasPos` の 1 か所（移動を引いて倍率で割る）。ドットの下地は
  `#ndCanvas` 自身に描いて大きさと位置を合わせる。以前のスクロールでは左上より先へ動かせず、
  縮めるとカーソルの下の点が左上へ逃げた。中ボタンの既定の動き（Windows の自動スクロール）は
  mousedown で止める。倍率と移動はページだけの表示の状態（保存しない）。
- **関数（def。`FormulaText.cpp` の `Expander`）**: 数式のテキストに `def sq(x) = x * x`
  （1 行）・`def f(x, T) -> y` … `end`・`def g(x) -> (a, b)` … `end`（値 2 つ以上は
  `p, q = g(u)`、要らない値は `_`、左辺に信号名も書ける）を書ける。使う所より後に書いて
  よい。本体で読めるのは引数・本体の変数・一番外の名前付きの定数・time / dt / pi だけ
  （信号や変わる値は引数で渡す = 何を読むかが呼び出しの行で見える。展開した後に定数で
  なければエラー）、本体から出力・信号へは書けない、再帰は不可。**実装はコンパイル時の
  展開**: 呼び出しごとに本体の変数を `f#3.名前` に付け替えて平らな文の並びへ開く（引数は
  `f#3.a = 実引数` の文。`#` は数式に書けない字）。だから状態を持つブロックは呼び出し
  ごとに別、定数を渡した引数は名前付きの定数になってブロックの係数にも使え、実行は
  今までどおりのグラフ = C++ と LuaJIT の結果が一致する。起こしたノードには呼び出しの id
  （`FormulaNodeDesc::group`、入力・定数・time / dt は共有なので空）と呼び出しの一覧
  （`FormulaGraphDesc::groups` = id・関数名・外側の呼び出し・行・引数と出力の名前）が付く
  （ノードエディタで呼び出しを 1 つの箱にまとめるため。文書には書かない）。エラーは
  `line 12 (in cylinder, called from line 140): …`。確認: 展開した式と手で開いた式の出力がビット一致・LuaJIT と
  一致・グラフ → テキスト → グラフの往復も一致（1 行 / 複数行 / 複数の値 / 呼び出しごとの
  状態 / 係数への定数 / 本体の中の輪 / 入れ子 / curve）、エラーの文（信号・定数でない名前・
  再帰・引数の数・end 抜け・ライブラリとの衝突）。V6 の combustion をバンク・気筒の関数で
  書き直して（243 → 201 行、28 か所の繰り返しが消えた）元の式と出力がビット一致。
- **同梱シーンの式は関数でまとめてある**（どれも書き直す前と出力がビット一致 = C++ / LuaJIT の両方・
  テキストの往復も。比べたのは HEAD の式）: V6 の combustion・valvetrain（計算は
  `lib/vr30`）と dyno（`dynamometer`・
  `freerun`・`car`）、at_jr913e の driver（`program_pedals`・`engine_torque`）、planetary_gear
  （標準ライブラリの `rpm` / `radps` / `planet_carrier`）、double_wishbone の rig（`timer` / `initial` +
  `lib/kinematics`）、地震の quake（`samples/earthquake/quake.txt`: `washout_axis`・`room_force`・
  `hold_angle` + `increased` / `timer` / `initial`）。小さい式（cloth・control_arm・shm_demo・vehicle の
  cruise・at_jr913e の anim）は繰り返しが無いのでそのまま。**標準ライブラリの関数を使うので、
  assets/formulas/lib/std.fml が無いとこれらの式は起こせない**（警告が出て式が空になる）。
- **名前・コメント・見出し（ノードに出る）**: 変数名と `#` コメントは起こすときに捨てず、値を出すノードの
  `FormulaNodeDesc::label` / `note`（行の右か、文のすぐ上の行のコメント）、`section`（`# ---- 見出し`。`: ` `：` `（` の
  前まで）、`line` に入る。呼び出し（`FormulaGroupDesc`）には受け取る変数 `label`・`note`・def の上の説明 `doc`。計算と
  signature には無関係。/scene では文を `notes` の配列にまとめ、番号で持つ。名前には日本語・ギリシャ文字も使える
  （`core/Utf8.h` の `isNameCodepoint`。全角の英数字・記号・空白は不可で、エラーに半角の字を添える）。見出しが 2 つ以上
  ある式は、formulaview.js の `fvSectioned` が一番外を**見出しごとの箱 ▦** にまとめる（箱の入出力 = 見出しをまたぐ値）。
  ノードで組んだ式は右クリックの「🏷 名前を付ける」「💬 コメントを付ける」（`edit.fnode.set {label, note}`、XML は
  `<node label note>`、テキストに起こすと変数名と `# コメント`）、テキストの式は「📝 数式のこの行を開く」。数式エディタに
  「≡ 見出しへ移動」。
- **語の繰り返し**: `for w in fl, fr, rl, rr … end`、変数 2 つ以上は `for w, a in fl f, fr f, rl r, rr r`（項ごとに空白で
  並べる）。`WordLoops` が字句の段階で名前・信号名・文字列の中の `{w}` を置き換えて並べる（数の語は `{i}` だけで値にも
  なる）。車輪 4 本・前後の軸・気筒のように名前だけ違う式を 1 回で書くためのもの。関数の本体の中でも `a, b = f(…)` と
  複数の値を受けられる。
- **車とエンジンの式は関数ファイルにまとめてある**: `lib/vehicle`（ペダル・舵・車速の PI・スリップ比と滑りの絞り・ABS・
  横滑り防止・空転側のブレーキ・スタビライザ・空気抵抗・姿勢と加速度）、`lib/vr30`（V6 の諸元と吸気・燃焼・排気・
  ターボ・ECU・動弁）、`lib/edrive`（ワンペダル・電池と限界・モーター・前後の配分・駆動ユニット）、`lib/tire`、
  `lib/kinematics`。シーンの式はそれをつなぐ流れだけ（コード行: V6 combustion 155 → 62、RZ34 の 4 本で 413 → 220、
  Model 3 の 3 本で 301 → 211）。書き直しは C++ のインタプリタで全出力がビット一致。**LuaJIT では最後の桁が変わる
  ことがある**（最適化の仕方が式の形で変わる）: RZ34 の全開加速は 4 秒まで一致、その後 1e-8 の差が育って 6 秒で車速
  0.004 km/h。
- **関数ファイル（`use "lib/名前"`）**: 一番外に `use "lib/kinematics"` と書くと
  `assets/formulas/lib/kinematics.fml` の def を読む（シーンをまたいで関数を使い回す。名前は
  英数字と _ - を / でつないだ assets/formulas/ からのパス、拡張子なし）。ファイルに書けるのは
  def と名前付きの定数（`g = 9.81`）と別のファイルの `use`（読めるのは直接書いたファイルの関数だけ）。本体が読めるのは
  引数・本体の変数・そのファイルの定数（展開では `@lib/x.名前` の変数）・time / dt / pi、
  呼べるのはそのファイルと標準ライブラリの関数（`ModuleDef::table`）。2 つのファイル・
  ファイルとこの式の def で同じ関数名はエラー、標準ライブラリと同じ名前はファイルが勝つ。
  読み手は `setFormulaModuleResolver`（既定 = カレントの assets/formulas/<名前>.fml を読む、
  テストが差し替える）。ノードエディタの箱は 📦 と黄土色。見本は `kinematics.fml`
  （`rotate_euler` = R = Rz Ry Rx でベクトルを回す、`camber_toe`）で、double_wishbone の rig が
  使う（元の式とビット一致）。グローバルの計算式アセット（`formulas/*.xml`）とは別物
  （あちらは式全体、こちらは関数の部品）。
- **丸め・剰余・移動平均・乱数**（組み込みのブロック。`Formula.cpp` のインタプリタと
  `luaSource` に同じ式・同じ順で）: `floor` `ceil` `round`（.5 は 0 から遠い方 = x >= 0 なら
  floor(x + 0.5)、std::round ではなく両方この式）`mod(a, b)` = a - b floor(a / b)、`movavg(x, n)`
  = 直近 n 回（定数の整数 1..4096）の評価の平均（状態 2 + n = 書く席・埋まった数・輪。和は席の
  順に足す = 両方で同じ丸め。状態の数が params で決まる唯一のブロック = compile が数える）、
  `rand([seed])` = 0..1 の一様乱数（Park-Miller 16807 / 2^31 - 1 を double で厳密に。reset で種から）。
  時間の窓の移動平均は評価の周期 × n（`<controller period>` で決まる）。
- **Simulink の基本ブロックに当たる組み込み**（2026-12-18。`Formula.h` の冒頭が正。どれもインタプリタと
  `luaSource` に同じ式・同じ順で書き、LuaJIT とビット一致を確かめた）:
  * 数学 `asin acos sinh cosh tanh log10`、比較 `ge le eq ne`（テキストは `>= <= == !=`）、論理
    `and or xor not`（0.5 より大きい = 真、結果は 1 / 0。テキストは `a and b` `a or b` `not a`。優先順位は
    低い順に or < and < not < 比較 < + - < * / < 単項 - < ^。比較は連ねられない）。字句は `>= <= == !=` を
    2 文字の演算子として読む（`->` は今までどおり `-` と `>`）。`and or not` は予約語。
  * `randn([seed])` = 標準正規の乱数（Park-Miller を 1 評価に 2 歩 + Box-Muller）。
  * `tdelay(x, T[, init, n])` = 時間遅れ（T は信号、記録の間は直線補間、記録の前は init、記録 n 回 =
    2..65536・既定 1024 が足りなければ一番古い値。状態 3 + 2n）。直達する。
  * **列 `[a, b, …]`**（`Expr::List`）: 係数に列を持つブロックだけに書ける（要素は定数、名前付きの定数
    `num = [1, 2]` にもでき、def の引数でも渡せる）。ノードの params は「列の長さ（列の数だけ）+ 列の
    中身 + 数」で、形はノードの種類の `FormulaKindInfo::shape`（'L' = 列、'N' = 数）、分けるのは
    `formulaShapeSplit` / `formulaShapeJoin`。テキストへ起こすと列の形で書く。
  * `poly(x, [c])`（Horner）・`lookup2(x, y, [xs], [ys], [z])`（2 次元の表。z は x の行ごと、双線形補間、
    外は端の値）・`tf(u, [b], [a])`（連続の伝達関数、s の高次から）・`dtf(u, [b], [a])`（z^-1 の昇順 =
    MATLAB の filter）・`ss(u, [A], [B], [C], D)`。tf / dtf / ss は可制御正準形の状態空間にして
    （`formulaLinearSystem`、次数 16 まで）、**連続は評価の dt で厳密に離散化**（零次ホールド =
    [[A, B], [0, 0]] dt の指数関数をスケーリングと 2 乗 + 18 項のテイラーで。dt が変わったときだけ
    計算し直して状態に持つ）= 硬い系・粗い刻みでも安定。どれも**直達しない**（出力 = C x、更新は
    命令列の最後の TfStore）= integrate と同じく輪を切れる（`formulaBreaksFeedback`、formulaview.js も）。
    直達項 D はノードに持てないので、数式のテキストは `tf(u, …) + D * u` に分けて起こす
    （`formulaSplitDirect`。分子の先頭はちょうど 0）。ノードエディタで直達のある係数を書くと compile の
    エラー。作業領域（離散化の行列）は実体ごとに 1 つ（`FormulaProgram::workSize`）。
  * std.fml に足した関数: `integrator(x, x0, lo, hi, reset)`（範囲とリセットのある積分、直達しない）・
    `trapz`・`difference`・`quantize`・`backlash`・`coulomb`・`wrapto`・`whitenoise(psd, seed)`・`relay`・
    `zoh(x, T)`・`dcmotor(V, w, R, L, ke, kt) -> (torque, i)`（電流は厳密な一次の解 = L / R が刻みより短くても安定）。
  * 確認: スクラッチの検査で全部の新しいブロックを 1 つの式に入れて C++ / LuaJIT / テキストの往復が
    一致、値（tf の 1 次のステップが 1 - e^-1 に 1e-12、時定数 1 ms を 0.1 s 刻みで回しても 1、
    無減衰の振動の ss が (1 - cos wt) / w^2 に 1e-11、(s + 1)/(s + 2) のステップ、dtf の FIR と IIR、
    tdelay の正弦・初期値・補間、lookup2 の角・双線形・範囲外、poly、randn の平均と標準偏差、論理の
    優先順位、integrator の頭打ちとリセット、backlash、dcmotor の拘束電流）、エラーの文（列を信号に使う・
    分子の次数が高い・表の数の不足・定数でない列・比較の連ね）。同梱の全シーンが従来どおり一致。
    実機（web モード）で /formula/check・/formula/run と、シーンの制御器で tf・tdelay・lookup2・論理が
    理論値どおり。
- **繰り返し・列・有効ブロック・状態機械**（2026-12-18。`FormulaText.cpp`。書き方は FormulaSpec.cpp の
  「繰り返し・列・有効ブロック・状態機械」）。どれもテキストの段階で普通の文に開くだけ = グラフと実行系は
  無変更（C++ と LuaJIT の一致・テキストの往復もそのまま）:
  * **`for i = a, b[, step] … end`**: **読み込みの時点で開く**（`Parser::unroll`。中の文を変数 = 数にして
    並べる）。関数の展開より前なので、中の関数の呼び出しは繰り返しごとに別の状態になる。中の for は外の
    for を開くときに開く（中の範囲に外の変数を使える）。範囲は数か、それより前に書いた一番外の名前付きの
    定数（`Parser::knownConsts`）。関数の本体の中も書ける（範囲は同じ規則 = 引数は使えない）。10000 回まで。
  * **添字つきの名前 `p[i]`**（`Expr::Index`、左辺は `Statement::targetIndex`）: 展開で添字を定数の整数に
    畳んで `"p[3]"` という名前の変数にする（`Expander::indexName`、定数は一番外の名前付きの定数を数に畳んだ
    表 `topConsts`）。関数の本体の局所の名前は元の名前で見る（`baseName`）。
  * **信号名への差し込み `body:piston{i}.fy`**（字句は信号名の中の `{…}` を読む。`"…{N}…"` も）: for を
    開くとき（と一番外の文の読み込みの直後）に `{}` の中を式として畳んで整数を入れる（`Parser::interpolate`）。
    畳めない `{}` は展開でエラー。
  * 添字・範囲・`{}` で畳める計算に `mod floor ceil round abs min max` を足した（`constValue`。実行時の
    ブロックと同じ式）。
  * **列 `v = [a, b, c]`**: 要素の文 `v[1]` … を出す（`Expander::push`。列の長さは `listLens`）。集計
    `sum prod mean minof maxof len dot norm` は展開で足し算などに開く（`listCall`。引数は列の名前か `[..]`。
    同じ名前の def・use の関数があればそちらが勝つ）。
  * **有効ブロック `when 条件 … end` / `on 条件 … end`**（on = `when rising(条件)`）: 中の文（中で呼んだ
    関数の文も）に条件の変数（`when#N`、入れ子は外 and 中）の印を付け、展開の後で `gateStatements` が
    「無効な間は前の値を保つ」形に直す: `x = select(g, 式, delay(x))`、中の integrate / pid は入力を 0、
    lag は時定数を 1e300、delay / ratelimit は入力を自分の前の値、derivative は入力を保持、dt は 0。
    rand randn movavg tdelay tf dtf ss は止められないのでエラー。time は全体の時刻。キーワード
    （for when on machine）は文の頭で続きが代入でないときだけ = 変数の名前としても使える（std.fml の
    `timer(on)` のように）。
  * **状態機械 `machine M = 最初の状態` / `元 -> 先 when 条件` / `元 -> 先 after 秒` / `end`**（一番外だけ）:
    `desugarMachines` が `M#prev = delay(M, 0)`・`M#tp`（前の状態に入ってからの時間）・`M`（前の状態ごとに
    遷移を書いた順に見て最初に真の行き先）・`M#tin` の文に開く。式の中の `M:状態` は `(M == 番号)`、
    `M:time` は今の状態に入ってからの時間（遷移の条件の中では前の評価の値 = 輪にならない）。状態の番号は
    書いた順（最初の状態が 0）。
  * **見本**: V6 の valvetrain のバルブ 12 行を `for i = 1, 6` と列（`ci` `ce` `camIn` `camEx`）・
    `joint:in{i}.target` で書き直した（元の式とビット一致）。
  * 確認: スクラッチの検査（展開と手で開いた式の一致・LuaJIT と一致・往復: for と添字・入れ子の for と
    繰り返しごとの状態・集計・列の要素・def に列を渡す・when で積分 / delay / 出力 / lag が止まる・入れ子の
    when・on で立ち上がりを数える・状態機械の遷移の順・信号名の差し込み、エラーの文）、同梱の全シーンと
    書き直した式が従来どおり一致。
- **数式テキストの往復の不具合を直した**: `formulaToText` が `a + (b - c)` / `a * (b / c)` の
  右の括弧を外していて（数学では同じだが浮動小数点の丸めの順が違う）、読み戻すと末尾の桁が
  ずれた。右が同じ優先順位なら + と * でも括弧を残す。
- **LLM で直しやすくする口（仕様・検査・試し回し）**:
  * **仕様の文書** `GET <prefix>/formula/spec`（Markdown を text/plain で）= 文法とよくある間違い・
    組み込み関数の表（`FormulaSpec.cpp` の `builtinDocs`。`formulaBuiltinFunctions` と名前を
    突き合わせ、説明の無い関数は「(説明なし)」で出る）・標準ライブラリと関数ファイル（`lib/*.fml` の
    def の直前の `# ` 行と `# ---- ` の見出しから = ファイルを直せば一覧も変わる）・信号の一覧（`control/ControlSpec.cpp`。量の名前は
    ControlSignals の表から）。中身は `control::formulaSpecMarkdown`。
  * **エラー**: 場所は `line 3, col 12`（列は文字単位）、一番外の文ごとに読み続けて**全部**を返す
    （20 件まで。複数行の def で壊れたら end まで飛ばして続ける）、展開のエラー（知らない関数・
    引数の数など）も文ごとに全部。知らない関数・関数の本体の知らない名前には「did you mean」
    （`core/NearestName.h` の編集距離）。代入していない 4 文字以上の素の名前が代入した変数に
    近ければ警告（`"sped" is never assigned, so it is read as an input (did you mean "speed"?)`）。
  * **検査** `POST <prefix>/formula/check`（本文 = テキスト）→ `{ok, errors:[{line, col, message}],
    warnings, inputs, outputs, nodes, calls}`、**試し回し** `POST <prefix>/formula/run`（本文 = JSON
    `{text, dt, steps, inputs:{名前: 数 | [列]}}`）→ `{ok, time, outputs:{名前:[...]}}`（C++ の
    インタプリタ。シーンを使わない、10 万ステップ・200 万値まで、NaN は null）。どれも保存も
    シーンの書き換えもしないので、どのカメラのページからでも（`HttpServer::setFormulaTools`、
    中身は `control/FormulaTools.cpp`、Window モードの /cam0 にもある）。
  * **数式エディタ**（`#fxEd`、control.js）: 打つたびに 0.6 秒待って検査し、エラーと警告を
    全部並べる（`#fxDiag`、クリックでその場所へ）。「📖 仕様」、「🤖 LLM 用にコピー」= 仕様 +
    このシーンの名前（body / joint / param と範囲 / table）+ 今の式 + 検査結果 + 「直した全文を
    返して」の指示を 1 つの文章にしてクリップボードへ（外のチャットで直して貼り戻す）。
  * 確認: 列・全件（parse と展開）・もしかして・打ち間違いの警告の単体テスト、仕様に説明の
    抜けが無い、実機の web モードで spec / check / run を curl、ブラウザで打つたびの検査・
    クリックでその場所へ・LLM 用のコピー（22,000 文字）。
- **ノードの中にノード（`web/formulaview.js`）**: 関数を使った計算式（/scene の計算式に
  `groups` がある = テキストから起こしたもの）は、ノードエディタで階層として見せる:
  いま見ている階層（一番外か呼び出しの id）のノードはそのまま、そこから呼んだ関数は
  **1 つの箱**（左に引数・右に出力のポート、見出しに関数名と呼んだ行、標準ライブラリは緑）、
  ダブルクリック（か「▸ 開く」・右クリック）で中へ入り、中では左端に引数のピン ▶（値の出どころ =
  定数・入力の名前）、右端に出力のピン ◀、共有の入力・定数・time / dt は破線の写し。
  見出しの下のパンくず（`#fvCrumbs`）で上の階層へ戻る。サーバーは平らなグラフにノードごとの
  `group`（呼び出しの id、`FormulaNodeDesc::group`）と呼び出しの一覧（`groups` = id・関数名・
  親・行・引数と出力の名前・**引数 / 出力の値を出すノードの id** `paramNodes` / `outputNodes`）を
  付けるだけで、見え方（どのノードがどの箱・ピンに当たるか、線をどのポートへ引くか）と並べ方は
  formulaview.js が階層ごとに組む（サーバーの layout と同じ考え方の簡易版。ドラッグした位置は
  このページだけが覚える = テキストが正なので保存しない）。階層の見え方では線を引いて直せない
  （直すなら 📝 数式で）。ノードを直接直すとテキストと一緒に呼び出しの境目も捨てる
  （EditorState の `detachFormulaText`）= 平らな表示に戻る。確認（Windows 実機・ブラウザ・V6）:
  一番外が 797 → 433 項目（箱 8 個）、cylinder の中は 57 項目（中の箱 3 個・ピン 17 個）、
  volume の中へ入ってパンくずで戻る、全部の箱の入力ポートに線があり、使わない出力（`_`）だけ
  線が無い、関数の無い計算式は従来の表示。
- **標準ライブラリは C++ に焼き込まない = `assets/formulas/lib/std.fml`**（実行中にユーザー・LLM が
  直せるように。以前は `FormulaLibrary.cpp` の文字列）。`FormulaText.cpp` の `loadLibrary` が式を
  起こすたびに更新時刻 + 大きさを見て、変わっていれば読み直す（同じなら前に読んだ中身）。
  **壊れた・消えた**ら前に読めた中身のまま続け、理由を式の警告・ステータス・ログ・仕様の文書の
  「注意」に出す（`formulaLibraryStatus`。一度も読めていなければ空 = ライブラリの関数を使う式は
  「知らない関数」）。読み直しで FuncDef が消えないよう、式を起こす間は中身を shared_ptr で握る。
  **実行中の読み直し**: ControlComponent（PHYSICS、エディタ中も）が 1 秒ごとに
  `formulaFilesStamp`（std.fml とこれまでに use で読んだ関数ファイルの更新時刻 + 大きさ）を見て、
  変わったらテキストで書いた計算式を全部起こし直し、計算が変わった式（`formulaSignature`）だけ
  `replaceFormulaAsset` で差し替える（変わらない式の制御器は作り直さない = 状態が続く。起こせない
  式は前のグラフのまま、ステータスに本数）。**ブラウザから直す**: 数式エディタの見出しの
  「📚 関数ファイル…」で std / lib/* を開いて直し ✓ で保存（打つたびに検査、新しいファイルも作れる）。
  口は `GET <prefix>/formula/lib`（一覧 = 名前・関数の数・問題）・`GET …/formula/lib?name=lib/x`
  （中身）・`POST …/formula/lib/check?name=`（検査）・`POST …/formula/lib?name=`（書く。**読めない
  テキストは書かない**、エディタカメラのページだけ = main の handler、Window モードは不可）、中身は
  `control/FormulaTools.cpp`。書く先は実行フォルダの assets/（保存したシーンと同じ = リポジトリの
  assets/ へは手で写す）。確認: 単体テスト（一時フォルダで std.fml を書き換えて読み直す・壊すと
  前の中身・消しても前の中身・直すと戻る・更新の要約が変わる）、実機で口から kinematics.fml を
  書き換えて rig が 1 秒で起こし直される・壊れたテキストは書かない・数式エディタで std を開いて検査。
- **標準ライブラリの中身**（`assets/formulas/lib/std.fml`）: 同じ書式の def の並びで、
  どの式からも呼べる（展開されて普通のノードになる = 実行系は無変更）。本体が読めるのは
  引数・本体の変数・time / dt / pi だけ、中から呼べるのはライブラリの関数だけ（利用者が
  同じ名前を書いても中身は変わらない）。**利用者の式が同じ名前を def で書く・一番外の変数に
  代入するなら、その式では利用者が勝つ**（V6 の `rpm = …` のように、関数を足しても既存の
  式が壊れない）。def の直前の `# ` の行が説明、`# ---- ` が節の見出し。状態を持つ関数は
  最初の評価（time = 0）で落ち着いた値から始まる（フィルタは入力そのまま、ハイパスは 0）。
  中身: 角度と単位（wrap wrap2pi wrapcycle deg rad rpm radps kmh mps）・数学（sq hypot norm3
  clamp01 remap smoothstep polar rotate2）・論理と時間（rising falling increased initial hold
  latch toggle hysteresis inrange timer counter pulse）・信号（stepat rampat phase sine square
  sawtooth triangle chirp）・フィルタ（smooth lowpass highpass bandpass biquad bqk lowpass2
  highpass2 bandpass2 notch ddt washout。一次は指数の厳密な離散化、二次は双一次変換 +
  プリワープの双 2 次 = 刻みが粗くても安定）・機械（piston_disp piston_vel cyl_volume
  gear_speed planet_carrier planet_ring planet_sun）・物理（spring_damper drag drag3 friction
  polytropic air_density kinetic power）。名前と引数の並びは変えない（足すのはよい）。
  確認: 全関数を 1 つの式で呼んで LuaJIT と一致・NaN 無し、値の検査（ローパスの時定数と
  最初の落ち着き、2 次の直流利得と遮断周波数で -3 dB、ハイパス / ノッチの直流、ノッチの
  中心、時計・回数・開始値、ピストンの変位と速度（数値微分と一致）、行程容積、遊星歯車の
  逆算、正弦の位相、ウォッシュアウトで変位が戻る）。double_wishbone の rig（timer / initial /
  deg）と V6 の combustion（wrapcycle）を書き換えて元の式とビット一致。
- **Lua の作法**（`LuaFormula.cpp`）: Lua ステートは使い手ごとに 1 つ（物理
  スレッド専用。ControlComponent が持つ）。1 グラフ = 1 関数
  `function(I, O, S, dt)` で、ノードは関数のローカル変数になる = トレース JIT が
  境界を消す。**Lua の関数は局所変数を 200 個までしか持てない**ので、定数と入力は
  使う所へ直接書き、残りは生存区間で変数を使い回し（`luaSource` のレジスタの割り当て、
  180 個まで）、それを超えたぶんはチャンクの FFI 配列 `X[k]`。同じ点列の curve は
  1 本にまとめ、25 本以上は表 `CV` に入れる（上位値は 60 個まで）。以前は命令ごとに
  local を作っていて、V6 の combustion・valvetrain と地震の quake は LuaJIT で作れず
  インタプリタに落ちていた（"has more than 200 local variables"）。入出力と状態は Lua 側で確保した FFI の double 配列で、C++ は
  そのアドレス（intptr → double で運ぶ）に直接読み書きする。**ティック内で
  テーブルも文字列も作らない**（GC を起こさない）。呼び出しは `lua_rawgeti` ×
  4 + `lua_pcall`。LuaJIT は `third_parties/luajit`（v2.1、サブモジュール）。
  `cmake/LuaJIT.cmake` がライブラリを探し、無ければ configure 時にビルドする
  （Linux は `make BUILDMODE=static`、Windows は `msvcbuild.bat static` = VS の
  開発者環境が要る）。`-DWIZ_WITH_LUAJIT=OFF` で外せる。
- **計算式はシーンのアセット**（イベントアセットと同じ扱い）。文書では
  `<asset>` の `<formula name>`（`FormulaXml.h`。`<source line>`、
  `<node id type name params pos>` と `<wire from fromPort to port>`）で、
  制御器（`<control><controller formula>`）が名前で参照する。本体は
  `EditorState::formulaAssets()`（`formulaVersion()` は式が変わるたびに進む）。
  **`<source line="…"/>` のある `<formula>` は、読み込みで数式のテキストからグラフに
  起こす**（`FormulaXml.cpp`。`<node>` も持つ古い文書もテキストを使う = ノードは
  テキストの写しだった。テキストが起こせなければ警告して、ノードがあればノード、
  無ければ空の式）。
- **雛形**（`control/ControlTemplates.{h,cpp}`、車に限らない）: 空・PID で
  ジョイントの角度を目標へ・PD + 重力補償で物体の高さを保つ・一次遅れ系の
  応答・質量-ばね-ダンパ・PI 制御 + 一次遅れプラント・信号発生器。中身は
  **数式のテキスト**（`{joint}` / `{body}` を相手の名前で置き換える）で、
  変換器を通してグラフにする = 雛形の書き損じは作成時にエラーになる。
  `edit.formula.add {name, template, target}` が雛形から作って制御器として
  付ける。一覧（id・表示名・説明・相手の種類・テキスト）は /scene の
  formulas.templates。
- **UI**: アセットパネルの **🧮 タイル**（ダブルクリックでノードエディタ、右クリックで
  開く / 📝 数式で編集 / 制御器にする / 外す / スコープ / 作成 / 削除）、
  **ノードエディタは ⚡ と共用**（見出しの選択が「⚡ イベント」「🧮 計算式」の
  2 グループ、`ndKind` で切替。計算式ノードは左に入力ポート・右に出力ポートが
  **行ごと**に並び、座標は app.js の `FPORT_Y0` / `FPORT_DY` と CSS の
  `.ndPortRow` の高さで揃える。同じ入力に繋ぐと張り替え、循環はサーバーが
  弾く。見出しの「📝 数式で編集」）、**数式エディタ**（`#fxEd`、control.js。
  名前・テキスト・雛形の差し込み・✓ 適用 = `edit.formula.text {name, text}`。
  INPUT スレッドで一度起こして検証し、壊れていれば行番号付きの理由を
  ステータスへ出して積まない。物理スレッドがもう一度起こして
  `replaceFormulaAsset` で丸ごと差し替える = ノードの id と位置は振り直し）。
  コマンドは edit.formula.add / remove / text、edit.fnode.add / set / remove、
  edit.fwire.add / remove で、すべて EditorComponent → Op → 物理スレッド
  （イベントと同じ配管）。
- **ノードの値のライブ表示**（2026-12-18）: シミュレート中にノードエディタで計算式を開いていると、
  各ノードの見出しに今の値の札（`.fVal`）が出る（app.js の `fUpdateValues`、0.25 秒ごとに
  `GET <prefix>/control/values?formula=名前` → `{formula, time, execs, values:{ノード id: 値}}`。札は DOM を
  組み直さずに書き換える）。階層の見え方（formulaview.js）では関数の箱に出力の値、中の引数 / 出力の
  ピンにその値（`fvValueIds`）。**値は LuaJIT からは読めない**（Lua の局所変数）ので、頼まれている間だけ
  ControlComponent がその式を **インタプリタへ差し替えて**回す（`swapInstance` が状態の配列を写す =
  `FormulaInstance::stateData`。両方の実行系は同じ状態の並び・ビット一致なので計算はそのまま続く）。
  3 秒頼まれなければ LuaJIT へ戻す（同じく状態を写す）。値はインタプリタの値スロット
  （`slotData`）から命令ごとに出す（`publishProbe`）。確認: 差し替えを挟んだ実行と LuaJIT だけの実行が
  ビット一致（V6 の combustion / dyno・地震の quake・rig と、tf / 時間遅れ / 乱数 / movavg / when /
  状態機械を入れた式。スクラッチの `--swap`）、実機で control_arm（19 ノード全部・見ている式だけ
  interpreter に替わり、閉じると luajit に戻る）と V6 の combustion（312 項目・箱と中のピン）。
- **未**: vec3 / 行列の信号、サブシステム（式の入れ子）。

## 制御器（ブロック線図。`src/control/` + `components/ControlComponent`）

Simulink の置き換えを目指す仕組みの第 1 段。**ノード式（🧮 計算式アセット）を
そのままブロック線図として使い、Chrono をプラント（制御される側）にして
シミュレート中に回す**。ロボット（ジョイントのモータ）・浮遊体（力）・車両
（アクセル / ブレーキ / ハンドル）の制御を 3D で確かめるためのもの。見本は
`assets/scenes/control_arm.xml`（PID の腕と高さ制御の箱）と
`assets/scenes/vehicle.xml` の `cruise`（クルーズコントロール、既定は無効）。

- **制御器 = 計算式アセット + 実行周期**。文書ではルートの
  `<control><controller formula="arm_pid" period="0.01" enabled="true"/></control>`
  （`ed::ControllerDesc`、`EditorState::controllers()` / `controlVersion()`）。
  同じ計算式は 1 回だけ付く。計算式を消すと制御器も外れる。
- **信号は in / out ノードの name**（`control/ControlSignals.h` が唯一の定義）。
  センサ: `time`、`body:<名前>.x y z vx vy vz wx wy wz rx ry rz qw qx qy qz speed vfwd vlat`
  （rx ry rz = オイラー角は Y 軸まわり ±90°（車が ±X を向く）で特異点 = 姿勢から向きのベクトルを
  組むなら四元数 qw qx qy qz。関数ファイル lib/kinematics の `rotate_quat`）、
  `drive:throttle brake steer handbrake`（ブラウザ・ゲームパッド・窓のキーの運転の入力 = drive
  コマンドの最後の値、`VehicleComponent::driveInput`。<wheel> の無い車（ジョイントで組んだ車）を運転する口）、
  `joint:<名前>.angle rate pos vel force torque`、`vehicle:<名前>.speed rpm gear`、
  `shaft:<軸>.w angle`（物理プラグインのシャフト網の軸の角速度 rad/s・回転角 rad、直前の刻みの値。約束 v52）、
  `trans:<名前>.<量>`（遊星歯車式 AT。下の「遊星歯車式 AT」の章）、
  `param:<名前>`（下のパラメータ）、`var:<名前>`（下の変数）、`table:<名前>.<列名>`
  （CSV の時系列。下の「時系列の表」）、`air:<量>`（空気。
  下の「流体」の章の空気の項）、`gravity:<量>`（重力場の cx cy cz strength）、`ray:<名前>.hit dist px py pz nx ny nz`
  （線分の当たり。線分はアクチュエータ `ray:<名前>.ox oy oz dx dy dz len` で書き、読んだときに直前のステップの後の姿勢で
  全部のボディに当てて一番近い当たりを返す。法線は始点の側を向く。テレインは当てない。Core は Chrono の RayHit、プラグインは約束 v26）、
  `contact:<名前>:<名前>.touching`（直前の物理ステップで 2 体が触れていたら 1。`PhysicsWorld::activeContactPairs` を
  ステップごとに 1 度読む = Core もプラグインも同じ。world = 地面、その名前の物が無ければ名前がその文字で始まる物を
  全部 1 つの組にする。読むのはステップの後なので、触れた刻みの次の刻みに効く）。
  アクチュエータ: `audiogroup:<グループ>.volume`（`<audiosource group>` の音源をまとめて「文書の音量 ×
  この値」に。書くのをやめると戻る）、`joint:<名前>.target`（モータの目標値）、`joint:<名前>.enabled`（ジョイントを外す / 戻す、約束 v25）、`contact:<名前>:<名前>.enabled`（2 体の接触を切る / 戻す、world = 地面、約束 v30）、`shaft:<部品>.ratio torque throttle`（シャフト網の `<gear name>` の比・`<clutch name>` のトルクの上限・`<combustionengine name>` のスロットル、約束 v52）、`body:<名前>.fx fy fz
  tx ty tz`（ワールド）/ `lfx lfy lfz ltx lty ltz`（ローカル）、
  `vehicle:<名前>.throttle brake steer handbrake`、AT への入力
  `trans:<名前>.engine_torque engine_rpm throttle brake select manual output_rpm grade couple`、パーティクルの量
  `emitter:<名前>.rate`（下の「パーティクル」の章）、音の `audio:<名前>.play trigger
  volume pitch`（下の「オーディオ」の章）、パラメータの書き換え
  `param:<名前>`・変数への書き込み `var:<名前>`（下記）、表の再生時刻 `table:<名前>.time`、空気の書き換え `air:<量>`、重力場の中心・強さの書き換え `gravity:cx cy cz strength`、記録だけの `scope:<ラベル>`。
  共有メモリのチャンネル `shm:<名前>` はセンサにもアクチュエータにもなる（下の「共有メモリ」の章）。
  **キーボード**: センサ `key:<名前>` = シミュレートの開始・Reset からそのキーを押した回数（ブラウザ
  （app.js・panel-host.js）と Window の窓（main.cpp）が押した瞬間に 1 回 `key {key}` を送る =
  押しっぱなしの繰り返しは数えない。シミュレート中だけ・どのページからでも。綴りは
  `core/KeyName.h` の `normalizeKeyName` = 小文字の英数字と _、space enter escape left …）。押した
  瞬間は `key:space > delay(key:space)`。運転・XR の歩行と同じキーでも送る = 何に使うかは式が
  決める。**`scene:reset`**（アクチュエータ）= 立ち上がりで Reset を頼む（`Scene::requestReset` →
  物理のループが次のパスの始めに reset コマンドと同じ道で）。パラメータの値は残る。
  **`xr:recenter`**（アクチュエータ）= 立ち上がりで OpenXR の HMD の視点を合わせる（上の「XR カメラ」の
  章の位置合わせ。イベントのアクション XrRecenter と同じ）。
  受け渡しは `Scene::postKey` / `takeKeyPresses`（モードの世代をまたいだ物は捨てる）、回数は
  ControlComponent の `keys_`（世代で空）。HMD のコントローラのボタンは未。
  **UI のボタン**: センサ `ui:<Canvas>:<ボタン>.clicks` = 開始・Reset からボタンを押した回数（key: と
  同じ数え方。イベントの OnUiClick が取り出したのと同じクリックを `Scene::takeUiClicks` で受け取る。
  一時停止の間のクリックは効かない）。アクチュエータ **`table:<名前>.open`** = 立ち上がりで表の CSV を
  選ぶダイアログを開く（窓の O キーと同じ）、**`app:quit`** = 立ち上がりでアプリを終える。どちらも
  Scene に頼みを置き（`requestTableDialog` / `requestQuit`）、main の描画ループが実行する =
  Window / OpenXR モードだけ（web モードはステータスで断る。XR ビューアは見ない）。
  **`scene:freeze`**（アクチュエータ）= 0.5 より大きい間、動く物（設計で固定・キネマティック・
  ノード＆ビーム構造でない物）を全部その場で固定する（`Scene::freezeDynamicBodies` → `setBodyFixed`、
  速度 0）。0.5 をまたいだときだけ切り替え、戻すと設計の固定状態へ。イベントの SetFixed と同じ記録
  （`fixedTouched`）なので開始・停止・Reset でも戻る。積み重なった物は Core / NSC の反復ソルバの
  解き残しで細かく震え続ける（地震の部屋で 99 体中 34 体が 0.05〜0.14 m/s、位置は 1 mm 未満。反復
  80 回で止まるが物理が実時間の 0.48 倍に落ちる。眠らせても動き続ける部屋に載っているので眠れない）
  ので、待機画面のように止めて見せたい間はこれで止める。
  **`scene:pause` / `scene:stop`**（アクチュエータ）= 立ち上がりで一時停止 / シミュレートを止めてエディタへ
  （エディタの無い起動 = Window / XR モードでは一時停止）。`Scene::postCommand` で `pause {paused: true}`
  （`pause` コマンドは `paused` の真偽があればその状態に、無ければ従来どおり切り替え）/ `mode {editor}` を頼む。
  **検証 `assert:<ラベル>` / `check:<ラベル>`**（アクチュエータ、Simulink の Assertion）= 真（0.5 より大きい）で
  あるべき条件。偽になった瞬間（最初の評価で偽なら最初）に LOGW とステータス（「検証 … が t = … s で偽に
  なりました」）へ知らせ、assert は一時停止もする。真に戻るまで次は知らせない。回数と最後の時刻は `/scene` の
  `control.asserts`（失敗したステップはすぐ公開する）。確認（実機・web モード）: check が理論値の時刻
  （0.139 s → 0.14 s の評価）、assert で一時停止、scene:stop でエディタへ戻る。
  **UI**: アクチュエータ `ui:<Canvas>:<要素>.<性質>` = Canvas の要素の性質（数 1 つか真偽 = visible alpha
  enabled fontSize outline wrap。真偽は 0.5 より大きいと true）を書き換える。イベントの setUiProp と同じ
  実行時の上書き（`UiState::setNodeProp`）で、Reset・停止で設計値へ戻る。値が変わったときだけ書く。
  Canvas は制御器を組むときに名前で番号を引く（無い Canvas・要素は warnings）。
  **単位は SI で角度は rad**（文書の度とは違う。ジョイントの目標値も換算しない）。
  名前はオブジェクト / ジョイントの name で引く（無い・重複は警告）。ポート名に
  `: . -` を通すため `sanitizePortName` を広げた（96 文字まで）。
- **パラメータ**（`<control><param name value min max/>`、`ed::ParamDesc`、
  `EditorState::params()`）: 式からセンサ `param:<名前>` で読む値で、制御盤
  （下記）のスライダーで**シミュレート中に**変えられる（アクセル開度・目標値・
  ゲインなど）。値の変更は `paramVersion` だけを進め、ControlComponent は変わった
  ときに名前 → 値の表を写す = **式を作り直さない**（PID の積分もターボラグの状態も
  続く。式の定数を書き換える方法だと制御器ごと作り直しになる）。コマンドは
  `edit.param.add / remove / set`。**値の set だけはどのカメラのページからでも
  可**（edit.sim と同じ扱い。走らせながら観察用のカメラで触るのは普通の使い方）、
  追加・削除・範囲はエディタカメラのページだけ。スライダーは 40 ms に 1 回送り、
  最後の値は必ず送る。保存すると今の値が文書に残る。
  `label`（表示名、日本語可 = `sanitizeLabel`）と `step`（刻み、0 = 自動）を持ち、
  **min 0・max 1・step 1 のパラメータはスイッチ**として出る（`paramIsSwitch`）。
  **`options="A|B|C"`（選択肢、2〜16 個）を持つパラメータは切り替え**: 値は
  選んだ項目の番号 0..n−1（`clampParam` が min 0・max n−1・step 1 に揃え、
  値を整数に丸める）。制御盤ではボタン列で出す。
  式からは普通の数値として読む（`param:mode` が 0 / 1 / 2）。
- **変数（`var:<名前>`）**: 制御器の間で共有する名前付きの値（ControlComponent の
  `vars_`。宣言は要らず、最初に書くまでは 0、開始・Reset で空に戻る、シーンには
  保存しない）。どの制御器からも読み書きでき、書くのは出力を当てるとき
  （`applyOutputs`）なので、**一覧の上の制御器が書いた値は同じステップの下の
  制御器が読み、下が書いた値は次のステップ**。式の中で読む var: は**いつも評価を
  始めたときの値**（数式のテキストで同じ変数に代入した後の行でも同じ）= 自分で
  書く変数を読めば前回の値 = 状態を持つ変数（`var:count = var:count + 1` で
  カウンタ）。ノードエディタではキャンバスの右クリック →「📦 変数を読む / 変数に
  書く」（中身は名前が `var:…` の in / out ノードで、見出しが「📦 変数 名前 …」・
  左の帯が水色になる）。今の値は `/scene` の `control.vars`（0.2 秒ごと。状態の
  公開を「64 ステップごと」から実時間 0.2 秒ごとに改めた）と、制御盤の「変数」の段。
- **式からパラメータを書き換える（`param:<名前>` アクチュエータ）**: 値が
  **変わったときだけ**書く（同じ値を出し続けている間はスライダーで上書きできる）。
  ControlComponent の写し（`params_`）へすぐ入れ（後の制御器が同じステップで読む）、
  ステップの終わりに `EditorState::setParamValues` でまとめて書く（min / max と
  選択肢の番号へ丸め、変わったら paramVersion を 1 回進める = 制御盤のスライダーが
  動く・保存すると残る）。右クリックの「🎛 パラメータを書き換える」。
- **時系列の表（`<control><table name file rate time loop outside columns/>`、`ed::TableDesc`、
  `EditorState::tables()` / `tableVersion()`、最大 32 個）**: CSV の列を制御器のセンサ
  `table:<名前>.<列名>` で読む（地震波形・走行ログ・目標値の軌道）。file は assets/
  相対の .csv / .tsv / .txt（`tableFileAllowed`）、rate = サンプリング周波数 Hz
  （0 = 自動）、time = 時刻の列の名前（空 = 自動）、loop、outside = `hold`（端の値）/
  `zero`、columns = 見出しの無いファイルの列の名前（"NS EW UD"。1 列多ければ先頭は時刻）。
  既定値と同じ属性は書かない。**読み手は `control/TableData`（純粋）**: BOM 可、
  区切りはカンマ / セミコロン / タブ（無ければ空白）、`#` の行は無視、先頭の数値でない
  行は前置きで、最初の数値の行の直前が同じ列数なら見出し（無ければ c1, c2, …。列名は
  英数字と _ 以外を _ に、引くときは大文字小文字を区別しない。制御器の結び付きは
  `findColumn` = ぴったりの列が無ければ _ で区切った語の並びが一致する列 = "N-S" "NS(gal)" も
  NS、2 つ以上当たれば選ばない）。前置きの
  `SAMPLING RATE= 100Hz`（気象庁の強震波形の CSV）をサンプリング周波数に読む
  （優先は rate 属性 > 前置き > 100 Hz）。時刻の列（time / t / sec / s か指定の名前）が
  あればその値（単調増加でなければ警告して等間隔）。値は再生時刻で線形補間。上限
  64 MB・200 万行・64 列、読めない行は警告して飛ばす。**再生時刻（最初の行 = 0）は、
  どの制御器も `table:<名前>.time` を書いていないステップはシミュレート開始からの時間
  （`time` と同じ）**。書いた値はすぐ入り（var: と同じ = 一覧の下の制御器は同じステップで
  読む）、書くのをやめた次のステップから元へ戻る。センサ `table:<名前>.time` /
  `.duration` は再生時刻と長さ（同じ名前の列より優先）。ファイルを読むのは
  ControlComponent（PHYSICS。`tableVersion` が変わったときとシミュレートの開始・Reset。
  設計値とファイルの更新時刻・大きさが同じなら読み直さない = CSV を差し替えたら始め直せば
  効く。エディタ中も読む = 列名が候補に出る）。読めない・無い列は LOGW と制御器の
  warnings でセンサは 0。`/scene` の `formulas.tables`（文書の値）と `control.tables`
  （rows・duration・rate・columns・error・warnings・今の再生時刻）。設定（rate・time など）の
  編集は 📄 XML。アセットの取込は .csv / .tsv → `data/`。
- **表のファイルは走らせたまま替えられる**（`scene/TableImport`。冒頭が正）: 入口は 3 つで、
  ①**Window / OpenXR モードの窓の O キー（Ctrl+O も）= Windows のファイル選択ダイアログ**
  （`app/FileDialog` = IFileOpenDialog。自分のスレッドで開く = 選んでいる間も描画・物理・HMD は
  止まらない。全画面の窓の上に出し、閉じたら映像の窓へフォーカスを返す。表が 2 つ以上なら
  ダイアログの中で選ぶ。Windows だけ）②制御盤の「表（CSV）」の段（assets/ の CSV の一覧から選ぶ =
  `edit.table.set {name, file}`、どのカメラのページからでも。「📂 CSV を選ぶ…」とドロップ =
  `POST <prefix>/table?name=&file=`、本文 = CSV。エディタのある起動ではエディタカメラのページだけ、
  Window / OpenXR モードの制御盤からは可）③コードから `tableimport::importFile`。どれも**替える前に
  中身を確かめ**（読めるか・付いている制御器の式が使う列があるか）、だめなら理由を出して今の表の
  まま。assets/ の外のファイルは `assets/data/` へ写す（英数字の残らない名前は表の名前から、同じ
  名前で中身が違えば `_2` …、同じ中身なら使い回す）。**制御器は作り直さない**
  （`ControlComponent::rebindTables` が表と列の番号だけ引き直す = 積分・遅延・再生時刻は続く。以前は
  全制御器を作り直していた）。始め直すかどうかは式が決める: センサ **`table:<名前>.changes`** = この
  走行の間に替わった回数（開始・Reset で 0）。文書の `file` も替わるので web モードでは 💾 で残る、
  Window / OpenXR モードは起動し直すとシーンのファイルに戻る。一覧は `/scene` の
  `formulas.tableFiles`（表のあるシーンだけ、5 秒ごと）。確認（Windows 実機・地震の見本）: O キー →
  日本語名のファイル（assets の外）・assets の中のファイル・取り消し・列が足りないファイル（理由が
  出てもう一度選べる）・ダイアログを開いたままの終了、制御盤の一覧 / アップロード / ドロップ、
  見出しなし・"N-S(gal)" の見出し・Shift-JIS の前置き、カメラ 1 のページのアップロードは 403、
  `CharonCore xr`（OpenXR のランタイムが無く窓に落ちた状態）でも O キー。**HMD をかぶった状態と、
  表が 2 つ以上のシーンの選択欄は未確認**。Linux にはダイアログが無い（制御盤から）。
- **制御盤**（`web/panel.js`、Scene タブの Events の下の「🎛 制御盤（コントローラ）」）:
  別ウィンドウに**制御器の一覧**（有効・周期・評価回数 / エラー・警告、🧮 ノード
  エディタ / 📝 数式 / 📈 スコープは元のページに開く）・パラメータ（スライダー /
  スイッチ）・メーター（全制御器の `scope:*` の現在値）・グラフを並べる。グラフは**文書の
  `<control><chart title signals span/>`**（`ed::ChartDesc`、`EditorState::charts()`、
  /scene の `formulas.charts`）で、signals は「計算式/入出力の名前」
  （`dyno/scope:torque_Nm`）、span は表示幅 (s、0 = 全部)。= ダッシュボードは
  シーンと一緒に保存される。**制御盤の設計は窓の中の「✎ 編集」**（エディタ
  モード × エディタカメラのページだけ出る。シミュレートに入ると抜ける）: パラメータの
  追加（末尾の「＋ パラメータを追加」カード）・表示名・範囲・刻み・スイッチ化・
  並び（◀ ▶ = `edit.param.set {move}`、`EditorState::updateParam` が入れ替える）・
  削除と、グラフの追加（＋ グラフ）・⚙ で信号と表示幅・◀ ▶ で並び・✕
  （`edit.chart.add / set {index, title, signals, span, move} / remove`）。窓の
  💾 保存は `edit.save`（無題なら名前を聞く）。欄は離れた（change）ときに送る。
  **値（スライダー / スイッチ）は編集モードと関係なく、どのカメラのページからでも
  変えられる** - サーバーはエディタカメラ以外から来た `edit.param.set` を値だけに
  削る（範囲・表示名・並びは制御盤の設計 = シーンの書き換えなので）。窓の中の
  prompt / confirm / alert は `panel.win.*` で呼ぶ（このページの関数で呼ぶと
  ダイアログが元のページ側に出る）。**窓の中身はこのページの JS が描く**:
  `window.open('')` の空ページは同じオリジンなので DOM を直接組み、送信・取得は
  このページの send / fetch（窓にはスクリプトも状態も無い。ボタンは
  addEventListener で結ぶ = onclick= 文字列は窓のグローバルで評価されて関数が
  見えない）。データは /control の差分をスコープとは別の since で取り、グラフが
  参照する制御器ごとに「最大の表示幅 + 1 s」だけ持つ。このページを離れると窓も
  閉じる。**見出しの ▶ Play / ⏸ Pause / ■ 停止 / ⟲ Reset と速さ**: Play はエディタなら
  シミュレートを始め（`mode`）、一時停止中なら再開（`pause` は切り替えなので、窓が
  自分で /stats の `paused` / `timeScale` を 0.4 秒ごとに読んでから送る）、■ 停止 =
  エディタへ戻る（エディタの無い起動では出さない = /scene の `editorEnabled`）、
  速さは `timescale`（1〜0.01x）。**表の段**: `<table>` のあるシーンで CSV を替える（上の
  「時系列の表」の次の項）。**メッセージの段**: イベントアセットの 📨
  OnMessage が受ける名前をボタンにする（`event.send`、シミュレート中だけ）。名前の
  無い 📨 があれば名前を打って送る欄も出す。**単独のページとしても開ける**
  （`web/panel.html` + `web/panel-host.js`。Window モードの http://127.0.0.1:<port>/ =
  /cam0/ がこれ、web モードでも /cam<N>/panel.html）: `panelMountHere()` が今のページに
  同じ中身を組み（DOMParser。読み込み後の document.write はページごと置き換わる）、
  panel-host.js が app.js の代わりに sceneData（/scene の 0.5 秒ポーリング）・send・
  setMode などを用意する。盤の編集と元のページに開く 🧮 📝 📈 は出さない
  （`panel.standalone`）、ページにフォーカスがある間は W / S / A / D・Space で運転。
  panel.js が借りる DOM に触らない部品（制御器の一覧・`controlSet`・パラメータの
  `paramInput` など・`niceStep` / `fmtNum`）は `web/controlcore.js` に分けてあり、
  index.html と panel.html の両方が読む（control.js より前）。
- **時刻の意味**: ControlComponent は物理ステップの**積分の前**（`onPhysicsStep`、
  **車両より先に登録** = 車の入力の上書きが同じステップに効く）に、周期が来た
  制御器を評価する。センサは前のステップの結果、出力はこのステップから効く
  （プラントが状態を持つので代数ループは無い）。**出力は次の評価まで保持して
  毎ステップ当てる**（ゼロ次ホールド。力は毎ステップ掛け続ける必要がある）。
  評価の dt は前回の評価からの実際の経過（周期が物理の dt の倍数でなくても
  積分が合う）。NaN・実行時エラーのティックは出力を前回のまま（1 回だけ LOGW）。
- **ジョイントの計測は自前**（`control/ControlMath.h` の `JointMeasure`）: body1
  を body2 から見た相対回転の twist（軸 = ジョイントの axis を body2 のローカル
  に固定）を、シミュレート開始時の姿勢を 0 として連続化する（±π で折り返さ
  ない）。符号はモータが body1 に正のトルクを掛ける向き（Chrono の
  `ChLinkMotorRotation` と手計算のトルクモータの約束）。基準は世代
  （`Scene::runGeneration` = 開始・停止・Reset で進む）の最初のステップで全
  ジョイントぶん取るので、途中で制御器を作り直しても角度は続く。PhysicsWorld
  には触らない（物理のリファクタと衝突しないため）。
- **トルクは力の対**（PhysicsWorld にトルクの口が無いので、`torqueAsCouple` で
  重心の両側に逆向きの力を `applyForceAtPoint`）。力は `applyForce`（固定ボディ
  には掛からない - 既存の約束）。ジョイントの目標値は値が変わったときだけ
  `setJointMotorTarget`（Multicore の速度モータはランプを引き直すため）。
  モータの無いジョイントへの target は警告して無視。
- **ジョイントでつないだ物どうしも接触する**（Chrono はリンクで接触を切らない）。
  トルク / 力で制御する物が相手と重なっていると、摩擦付きの接触が操作量と押し
  合ってプルプルし、トルクが小さくなった所で摩擦に捕まって止まる（実機で確認:
  初版の `control_arm.xml` は腕が柱の上端にめり込んでいた）。見本は腕を柱の
  手前（z）にずらし、先端の球は見た目だけのプレハブにしてある。重ねたいなら
  衝突レイヤ（`<geom layer nocollide>`）で当たりを切る。
- **車両**: `VehicleComponent::setControlDrive`（書いた項目だけブラウザの入力を
  置き換える、このステップ限り）と `telemetry`（前のステップの計測値）。
- **作り直し**: 制御器の一覧か式の中身（`formulaSignature`）が変わったときだけ
  コンパイルし直す。ノードを動かしただけ・周期 / 有効の変更では PID の積分も
  遅延の状態も消えない。世代が変わる（開始・Reset）と全部やり直し、記録も
  新しい世代にする。実行エンジンは LuaJIT（ControlComponent が Lua ステートを
  1 つ持つ、物理スレッド専用）、無ければ C++ インタプリタ。
- **スコープ**: ControlComponent が評価ごとに `[t, 入力..., 出力...]` を記録
  （制御器ごとに最大 5 万行、mutex_ の下）。`/control?since=N` が通し番号 N より
  後の行を最大 4000 行返し（ブラウザは差分を積むだけ）、`/control.csv?formula=`
  が全行を CSV で返す。`/scene` の `control` はコンパイルの成否・エラー・警告・
  評価回数（`statusJson`）、`formulas.controllers` は文書の値、
  `formulas.sensors / actuators` は候補を組むための量の一覧。
- **UI**: 制御器の操作の口は**制御盤の窓**（`web/panel.js`。有効と周期は
  エディタカメラのページならいつでも、付け外し・「＋ 新しい計算式」（名前だけ聞いて
  空の計算式を作る = 雛形は選ばせない。雛形の中身は 📝 数式エディタの差し込みから。
  `newFormulaAsset(panel.win)` でダイアログを窓の側に出す）・「📝 数式で書く」は
  窓の「✎ 編集」の中）と 🧮 タイルの右クリックだけ（World タブにあった「制御器」
  節は廃止 - 制御盤と二重になるため）。`web/control.js` は映像の
  右下に浮かぶ**スコープ窓**（`#scopeWin`、モーダルにしない = 映像を見ながら
  使う。見出しのドラッグで移動、右下で拡縮、表示幅 5〜60 s / 全部、凡例の
  チェックで系列の表示切替 = localStorage、停止、CSV。横 1 ピクセルに複数点
  来たら min / max だけ描く）。ノードエディタの in / out の名前は自由入力 +
  `<datalist>` の候補（シーンの名前から組んだ信号名）、制御
  ブロックの係数は 1 行のテキスト欄。🧮 タイルの右クリックに「制御器にする /
  外す」「スコープで見る」。コマンドは `edit.control.add / remove / set` と
  `edit.formula.add {template, target}`（雛形を作って制御器として付ける。
  上の「計算式」の章）。edit.* なのでエディタカメラのページ専用
  （シミュレート中も可）。一覧とスコープはどのページでも見える。
- **確認**: ブロックの C++ インタプリタと LuaJIT の結果は一致（差 0）、delay の
  輪の整列、信号名の解析、
  ジョイント角の連続化、`<control>` の XML 往復、同梱シーンが警告 0 件、見本の
  2 制御器を簡単なプラント（1 自由度の回転 / 並進）で閉ループに回して収束する
  こと、ブラウザ UI をモックのサーバーで描画・操作できることまで（いずれも
  手元のスクラッチで。`tests/` は .gitignore 済み）。**実機で確認済み**:
  ビルドと、`control_arm.xml` で腕が目標角に追従する・箱が浮く（トルク
  モータ = Core の `ChLinkMotorRotationTorque`、ボディの力）。車のクルーズ
  制御（`vehicle.xml` の `cruise`）は未確認。
- **見本: V6 エンジンのダイナモ試験**（`assets/scenes/v6_engine.xml`、日産
  VR30DDTT 相当 = 60° V6・2997 cc・86 × 86 mm・圧縮比 10.3・点火順 1-2-3-4-5-6）。
  制御器を「プラントのモデルの一部」として使う例: `combustion` が筒内圧から
  ピストンへの力を毎ステップ出し、`dyno` が回転数を PI 制御で保って吸収トルクを
  測る（1200 rpm で 5 秒保ち、2000 rpm までは 30 秒・そこから 6800 rpm まで 30 秒で
  掃引。公表の性能曲線 catalog_Nm / catalog_kW と並べてスコープに出る。低回転を
  ゆっくりにしたのは、過給が増える → 排気が増える → タービンがさらに回る、の正の
  帰還で立ち上がるので、速く上げると過給が追いつかないため）。**公表の曲線は
  VR30DDTT 基準車の「エンジン性能曲線」**（475 Nm が 1800〜5600 rpm・出力の
  ピーク 298 kW / 6400 rpm。図から 1250〜6850 rpm を読み取った折れ線で、その外は
  傾きの延長。**比べるだけの値で、計算には使わない**）。
  **燃焼モデルは物理の式で、トルク曲線の形を決める表は持たない**（以前は
  「燃焼で圧力が R = 3 倍」の係数と、カタログに合わせた回転数ごとの目標過給圧の
  表 `boost_map` で形を決めていた - 廃止）:
  * **吸気**: 閉じ込めた新しい空気 = (吸気圧 × IVC の容積 − 残留ガスの p V) /
    (R × 吸気温度)。IVC で筒の中は吸気圧で、前のサイクルの残留ガス（排気上死点の
    すきま容積に背圧で残った分）と同じ比熱で混ざるので p V = R (m_air T_air +
    m_res T_res) から差し引ける。オーバーラップ中に吸気圧が背圧より高いと残留ガスを
    追い出す（掃気。以前の「掃気で充填 +15%」の経験式は廃止）。吸気圧は吸気バルブの
    流れの詰まり `VEv = 1 / (1 + (Sp / 22.5)^10)`（Sp = 平均ピストン速度。高回転で
    急に効く = マッハ指数の効果を損失の係数で）を掛けた値。
  * **燃焼**: 燃料 = 空気 / 空燃比（理論空燃比より濃いぶんは酸素が足りず燃えない）、
    熱 = 燃料 × 低位発熱量 44 MJ/kg × 燃焼効率 0.97 × (1 − 壁への熱損失
    0.12 (3000 / rpm)^0.3)。筒内圧は熱力学の第 1 法則: 容積 V' で熱 dQ を加えると
    圧力が (n − 1) dQ / V' 上がり、その後 (V'/V)^n で膨張するので、
    p = p_ivc (V_ivc / V)^n + (n − 1) Q Gw(ψ) (Vc / V)^(n−1) / V。重みの積分
    Gw(ψ) = ∫ (V/Vc)^(n−1) dxb（Wiebe の xb）は点火時期と燃焼期間だけで決まるので
    折れ線の表（`curve`）にした。熱 1 J が IVC〜EVO で出す仕事 Hw = 0.46 も同じ
    積分から出した定数。
  * **排気**: EVO の筒内の温度（状態方程式）→ 背圧まで膨張 → ポートと排気管で壁へ
    熱が逃げる（逃げる割合 1 − exp(−0.2 流量^−0.2)。熱伝達率は流量の 0.8 乗 = 流量が
    少ないほど大きく冷える）。背圧 = タービン入口の圧力（ノズルを流れる量で決まる）を
    1 ステップ遅れで排気行程の筒内圧に使う（代数ループを delay で切る）。
  * **ターボ**: タービン（排気の流量 × 温度 × 膨張比）とコンプレッサーの仕事の差で
    軸が加減速（integrate）。コンプレッサーは**速度線**: 流量 0 での圧力比
    1 + 4.5e-9 ω²、流量が増えると `PR0 (1 − (m / 0.19)^4)` で下がりチョーク流量
    0.19 kg/s（1 基）で 0。吸気圧はインタークーラーとマニホールドを満たす遅れ
    （時定数 0.02 s の integrate）でその圧力へ近づく。
  * **ECU**: トルクの上限（パラメータ `torque_limit`、既定 475 Nm = 仕様）になる
    吸気圧を、このモデルの 1 サイクルの仕事 W = Q Hw + 圧縮・膨張 + 吸排気（吸気圧に
    比例する部分と背圧の部分に分かれる = 1 次式）から逆算して目標にし（0.3 s の
    フィルタ。背圧がウェイストゲートで変わる輪を切る）、ウェイストゲートの PID で
    保つ。ターボの過回転（約 224 krpm）も同じ PID で防ぐ。`boost` は過給圧の上限
    （bar ゲージ、既定 1.5 = 普段は効かない）。アクセルを戻すと 900 rpm より上は
    燃料カット、下はアイドルの燃料（回転で絞る）。
  * **摩擦**: FMEP (bar) = 0.4 + 0.06 Sp + 0.002 Sp² + 0.08 × 吸気圧 (bar)。ポンプ損失
    は吸排気行程の筒内圧からそのまま出る（以前 dyno が持っていた「アクセルを戻すほど
    増える損失」の経験式 `Tloss` は廃止 = 二重に数えるため）。
  * **形の出どころ**: 低回転の立ち上がり = ターボ（流量が少ないと回らない）、平らな
    所 = ECU のトルク上限、高回転の落ち込み = ターボの回転上限に達した後の
    コンプレッサーの速度線と吸気バルブの詰まり。**係数は損失と部品の諸元だけ**
    （燃焼効率・壁の熱損失・吸気バルブ・摩擦・排気ポートの熱損失・タービンのノズル
    82000 と効率 0.7・コンプレッサーのチョーク流量と速度線・ターボ回転の上限）で、
    公表の曲線に合うように選んだ（調整は `samples/` には置いていない作業用の
    スクラッチ。式の値は `combustion` の数式テキストの先頭にまとまっている）。
  負荷のかけ方はパラメータ `mode`（選択肢）で 4 通り（4 つ目の **AT (JR913E)** は
  下の「遊星歯車式 AT」の章の Chrono のシャフト網を、クランクのボディに直結してつなぐ。
  他のモードでは `couple = 0` で切り離す）:
  **ダイナモ**（回転数を保つ。`dyno_rpm` 0 = 掃引、> 0 = その回転数、変化は
  1500 rpm/s まで。**回転数を保つので、スロットルで変わるのはトルクだけ** =
  実物のダイナモと同じ）・**フリーラン**（負荷 kload ω²、プロペラの形）・
  **車両**（9 速 AT の車。車重 1650 kg・タイヤ半径 0.345 m・最終減速比 3.13・
  転がり + 空気抵抗は仮定値。トルコンは粘性結合で、容量は回転数の 2 乗 =
  アイドルでは弱く這い出し、回すほど強くつながる。`gear`（選択肢 N・1〜9）と
  `brake` を制御盤で変える。車速は式の integrate が持ち、`scope:speed_kmh`）。
  どのモードも 800 rpm 以下はアイドル補助が押す。軸トルク（`scope:torque_Nm`）は
  負荷が受け取るぶん（摩擦・ポンプ損失を引いた正味）。ダイナモ以外では回転数の
  指令を今の回転数に追従させておくので、ダイナモへ戻しても跳ねず PID の積分も
  溜まらない。車両とエンジンは強く結ぶので dyno は毎ステップ回す（period 0）。
  燃料カットは 7000 rpm（ニュートラルで踏むとそこで頭打ち）。
  **パラメータ**（制御盤）: `torque_limit`（ECU のトルク上限）・`boost`（過給圧の
  上限）・`turbo_inertia`（タービン軸の慣性 3e-5 kg m² の倍率 = ラグ）・
  `intercooler`（効率 0..0.95、既定 0.8）・`afr`（空燃比、既定 12.5）・`ambient`
  （外気温、既定 25 ℃）。トルク上限で平らな所では ECU が過給圧で補うので、
  インタークーラー・空燃比・外気温の違いはターボが限界の回転域（低回転と高回転）で
  トルクに出る。計測値は `scope:boost_bar / target_bar / turbo_krpm / wastegate_pct /
  air_gs / fuel_gs / charge_mg / intake_C / egt_C / exhaust_bar / friction_Nm`。
  式の名前は `p1`〜`p6`（筒内圧）・`p4` と重ならないように、タービンの入口 / 出口は
  `pt3` / `pt4`。**炎のパーティクル**: 6 気筒の
  ピストンに `<emitter name="flameN">`（頂面の上の燃焼室、粒子はその場に残る =
  inherit 0）を付け、`combustion` が燃えている間（点火〜燃焼期間）だけ
  `emitter:flameN.rate` を出す（1 回の燃焼で約 60 粒 × 吸気圧、角度の幅を時間に
  直すので回転数によらず同じ数）。右バンク（カットモデルの側）は点光源も持ち、
  頂面と筒を照らす。パラメータ `flame`（スイッチ）で消せる。
  **点火音**: 同じピストンの同じ点に `<audiosource name="fireN">`（3D、
  `audio/combustion.wav` = 0.12 秒の燃焼 1 回ぶんの音、playonawake なし、doppler 0 =
  ピストンの往復はフレームごとの位置の差では速度にならない、mindistance 2 m = どの
  カメラでも同じ大きさ）を置き、`combustion` が燃焼の始まるステップで
  `audio:fireN.trigger`（立ち上がりで一発）を立て、`audio:fireN.volume` で燃やした熱の
  平方根に比例した大きさ（全開 = パラメータ `ignition_sound`、既定 0.8）にする。燃料
  カット中は熱が 0 なので鳴らない。エンジン音のループを pitch で回すのではなく、
  **一発の音の並びがそのまま点火の周波数（回転数 / 120 × 6）のエンジン音になる** -
  そのためミキサーが音の頭をステップの時刻へ割り付ける（下の「オーディオ」の章）。
  左バンク（2・4・6 番）は pitch を少し下げて排気の違いを出してある。**音は重低音寄り**
  （`samples/audio/gen_clips.py` の `combustion`: 100 → 45 Hz へ下がるサブ低音 + その
  2 倍音とブロックの鳴り 120 Hz + 短いノイズと打音）。点火の間隔は 1 回の長さより短い
  ので音は重なり、低音だけのクリップは互いに打ち消し合って中高回転で痩せる - 2 倍音と
  120 Hz の芯はそのため、頭のノイズと打音は輪郭（無いとこもる）。確認（式を C++
  インタプリタで回し、その trigger と volume を本物のミキサーへ通して WAV にした）:
  1 気筒あたり 720° に 1 回・点火順 1-2-3-4-5-6 の 120° 間隔、全開 0.67 / 部分負荷 0.30 /
  燃料カット 0 の大きさ、1200 → 6800 rpm の掃引で −15 → −13 dBFS（最大 0.74 = 頭打ち
  無し）、重心の周波数は 1200 / 3000 / 6800 rpm で 120 / 258 / 360 Hz（最初の版は
  146 / 443 / 496 Hz）、点火の周波数の倍音が他より 7〜14 dB 強い（音の頭をフレームに
  丸めると逆に −4〜−15 dB = エンジン音に聞こえない）。Chrono・ブラウザでの実機確認は未。
  **イベントは無し**（空の `<events/>`。節を書かないと既定の pickup が付くが、
  ジョイントで組んだ機構を掴んで引っぱる用途は無いので外してある）。
  **物理モデル版の確認は式を C++ インタプリタで回したところまで**（回転数を指令
  どおりに与え、ピストンの力を仮想仕事でクランクのトルクに直す。Chrono では
  未確認）: 一定回転に保つと 1250〜6850 rpm が公表の曲線に ±2.6% 以内（1800〜
  5600 rpm は ±0.3%、出力のピーク 304 kW / 6200 rpm、最高筒内圧 約 88 bar、
  全開の吸気圧 1.22〜2.47 bar 絶対圧、ターボ 65〜224 krpm、排気温度 590〜860 ℃、
  燃費率 約 260〜300 g/kWh）。掃引では 1300〜1600 rpm がターボのラグで −5〜−7%、
  1700〜5600 rpm が ±1.6%、6000 rpm 以上が軸トルクの lag（0.3 s）で +1.3〜+2.8%。
  3000 rpm で開度 0.3 → 87 Nm、0.1 → 23 Nm、0（燃料カット）→ −41 Nm（7000 rpm で
  −84 Nm）、開度 0.3 → 1 で約 1 s で 475 Nm。torque_limit 550 で 4000 rpm が 549 Nm。
  インタークーラー効率 0.3 で 1600 rpm が 474 → 426 Nm・6400 rpm が 441 → 404 Nm
  （4000 rpm は 474 のまま、吸気温度 45 → 88 ℃）、空燃比 15 で 6400 rpm が 430 Nm、
  外気温 40 ℃ で 1600 rpm が 411 Nm。部分負荷の排気温度は 770〜840 ℃ と高め
  （残留ガスと排気ポートの熱損失までで、部分負荷で増える壁の熱損失は入れていない）。
  フリーラン・車両のモードの数値（以前の確認: フリーランで開度 1 / 0.3 / 0.1 →
  約 6000 / 2140 / 1210 rpm、車両で 1 速発進 → 4 速まで手で上げて 16 s で約
  164 km/h、ニュートラルで全開 → 戻すと 2.5 s で 7000 → 3100 rpm）は物理モデル版では
  未確認（ポンプ損失と燃料カットが式に入ったので変わる）。制御盤の既定のグラフ
  （回転数・トルクとカタログ・出力 (kW) とカタログ・過給圧と目標・ターボ回転数と
  ウェイストゲート・吸気量と燃料・吸気温度と排気温度・車速・トルコンの滑り・
  筒内圧・VTC・バルブリフト）も文書に入っている。
  **見た目は実寸の部品メッシュ**（`assets/models/v6/*.glb`、17 個・計 約 7 MB）。
  CSG（manifold3d）で作るスクリプトが `samples/v6_engine/`（`geom.py` が寸法の唯一の
  定義、`meshes.py` = 動く部品、`statics.py` = ブロック以下、手順は同じフォルダの
  README）。各部品は**そのボディの座標系**で作り、プレハブの部品（`type="mesh"`、
  pos 0・倍率 1）として付ける。I 断面のコンロッド（キャップのボルト・メタル）・
  リング溝とバルブリセスのあるピストン・カウンターウェイトとリングギヤ付きの
  クランク・**valvetrain のリフト式どおりの形のカムローブ**（平らなバケットで受けた
  包絡線 = 半平面の交わり）・36T / 18T のスプロケット（2:1）とチェーン・ガイド・
  ばねとバケットとリテーナ・ペントルーフの燃焼室とポートとウォータージャケット・
  点火プラグとコイル・サージタンク・左バンクの排気とターボ・架台とダイナモ。
  **右バンク（1・3・5 番）の外側半分はカットモデル**（断面は赤 = `add_split` が
  切り口の面だけ別の材質にする）。**バルブは挟み角 32°**（シリンダ軸から 16°、
  カム軸間 約 100 mm）に傾けてある - 以前の平行なバルブ（カム軸間 38 mm）では
  スプロケットが重なって実寸にできなかった。式はジョイントの角度と位置しか見ない
  ので、配置を変えても計算は同じ（Chrono で確認: 3000 rpm の 476 → 101 Nm、
  6500 rpm の 426 Nm とも変わらず。いずれも物理モデル版より前の燃焼モデルでの値）。動く部品とブロック / ヘッドの食い込みは
  クランク 15° ごとに体積で調べて 0、バルブとピストンの最小すき間は 6.4 mm。
  コンロッドとピストンの `<geom>` は質量と慣性を持たせる芯で、メッシュの中に隠れる
  大きさにしてある（コンロッドの面内の慣性はほぼ長さで決まるので幅を細くしても
  1% 程度）。環境光は `assets/env/engine_studio.hdr`（`studio_hdr.py` が手続きで作る
  スタジオ。HDR が無いと Filament の一様アンビエントでは金属が暗く沈む）。
  組み方の要点:
  * **拘束はちょうど 1 自由度に**: クランク = hinge（トルクモータ = ダイナモ）、
    コンロッド = クランクピンへ hinge、ピストン = シリンダ軸へ slide、
    コンロッドの小端 ⇄ ピストン = **pointline（Z 軸の線）**。hinge / ball を
    使うと平面機構の面外方向が冗長になる。
  * **60° V で等間隔点火にするには分割ピン**（対になる 2 気筒のピンを 60°
    ずらす）。ピン角は「TDC の角 = バンク角 − ピン角」から逆算してある。
  * **形の無いボディの慣性は 1 辺 0.5 m の箱 = m / 24**（`BodyFactory::addFrame`）
    なので、クランクの mass は欲しい回転慣性から逆算した値（見た目はプレハブ）。
  * **力の式はステップの始点のクランク角で評価する**（センサの値そのまま）。
    制御器の力は「積分の前の速度の力積」として入り、始点の姿勢のジョイントを
    通ってクランクへ伝わるので、角度もそこに揃えるのが正しい。中点（θ + ω dt/2）
    へずらすと位相が遅れ、Chrono で回した軸トルクが 7〜17% 低く出た。
  * **高速で回る機構は `<option recovery>` を大きく**（見本は 10 m/s）。Chrono は
    ジョイントのずれを直す速さも recovery（接触の押し戻し速さと同じ値）で頭打ちに
    する。1 ステップのずれは r (ω dt)² 程度なので、既定の 0.2 m/s・3840 Hz では
    約 2000 rpm で直しきれなくなり、ずれが指数的に育ってクランクが急に止まった
    （拘束の反力が数ステップで 7 kN → 1.6 MN。ソルバ・反復回数・直接法・
    ジョイントの組み方を替えても同じで、recovery だけが効いた）。接触の無い
    シーンなので大きくしても副作用は無い。
  * 刻みは 240 Hz × 16 サブステップ = 3840 Hz（6800 rpm で 10.6°/ステップ）。
    そのため **substeps の上限を 8 → 32 に上げた**（`clampSim` と System タブ）。
    Chrono 9.0（Core / NSC / bb 100 回）で実時間の約 1 倍、軸トルクはカタログの
    曲線に 1.5% 以内で合う（471〜476 Nm、約 400 PS / 6500 rpm。物理モデル版より前の
    燃焼モデル・旧カタログでの値）。実時間より遅く
    回っても、制御器の時刻は物理の時刻なので結果は同じ。
  * **動弁系**: カムシャフト 4 本（hinge の速度モータ。目標 = w/2 + K·位相の誤差
    で位相ロック、吸気側は電動 VTC の位相を足す）とバルブ 12 体（1 気筒の吸気 /
    排気 2 本ずつ。slide の位置モータ、目標 = カムの**計測角**から求めたリフト）。
    燃焼モデルも IVC / EVO をカムの計測角から出す = VTC を動かせば実圧縮（ミラー）
    とオーバーラップ（掃気）がそのまま効く。位置モータを角度で使う（hinge の
    position）と目標の微分が 0 なので recovery で頭打ちになり高速で追えない
    → カムは速度モータ + 位相ロックにした。ボディ 30・ジョイント 35 で、
    iterations 50 で 100 と同じ結果、実時間の約 0.65 倍（Chrono 単体）。
  * HHT（`integrator="hht"`）は使えない: 力を速度の力積として入れる作りと合わず
    "Reached minimum allowable step size" で止まる。`projected` は安定するが
    数値の散逸が大きい（6800 rpm で −300 Nm 相当）。
- **頭の無いバッチ実行**（2026-12-18。`src/app/BatchRun.{h,cpp}`、冒頭が正）: `CharonCore batch <シーン>
  [--until 秒] [--out フォルダ] [--set 名前=値]... [--sweep 名前=始め:終わり:個数 | 名前=v1,v2,...]...
  [--formula 名前]... [--every N]`。描画・配信・ブラウザを使わず（Renderer は Scene が要るので 64 × 64 で
  作るだけ）、物理のスレッドと同じ回し方（シーンのレート × サブステップの `stepPhysics` + `endPhysicsPass`）を
  実時間を見ずに main のスレッドで回す = 結果は web / window モードと同じ（同じ走行を 2 回すると CSV が
  バイト単位で一致）。走行ごとに `--set` / `--sweep` の値を制御盤のパラメータへ入れて `Scene::reset`
  （掃引を複数書けば全部の組み合わせ、1 万回まで。知らない名前はエラーでパラメータの一覧を出す）。止まるのは
  `--until`（既定 10 秒）・制御器の `scene:pause` / `scene:stop` / `assert:`（posted の pause / mode で
  気づく）・`scene:reset`・例外。書くのは `<out>/run_NNNN/<計算式>.csv`（time + 入力 + 出力、
  `ControlComponent::rowsSince` で 2000 ステップごとに取り出す = 記録の上限 5 万行で前が落ちない）と
  `<out>/summary.csv`（走行・実際に使ったパラメータの値（丸めた後）・t_end・steps・wall_s・status
  （ok / assert / paused / stopped / scene:reset / exception）・assert_failures・各制御器の scope: の最後の
  値）。`--out` の既定は `batch/<シーン名>`（カレント = build/ の下）。main は `batch` を server.mode に
  許し、materialPath を決めた直後に `runBatch` へ渡す（web の index.html の検査より前）。`batch --help` は
  バッチの使い方を出す。確認（Windows 実機）: control_arm 5 秒が 0.11 秒（45 倍）・2 回で CSV が一致、
  double_wishbone の `--set mode=1 --sweep amp=0.01:0.05:3 --sweep freq=1,4 --every 10` で 6 走行（走行ごとに
  最初から・段差の高さが 10 / 30 / 50 mm）、assert で t = 1.01 s に止まり status = assert、earthquake を
  `--set start=1` で 20 秒（1.4 倍 = 物理が律速）、知らないパラメータのエラー。
- **次の段（未）**: ブロックごとの複数周期を
  1 つの式の中で、パラメータの式（他のパラメータから計算する値）、ベクトルの
  演算（いまは列の要素と集計・for まで）、FMI / FMU の取り込み、制御器の C コード生成。
  （サブシステム = def、離散伝達関数 / 状態空間 = tf / dtf / ss、状態機械 = machine は済。
  上の「計算式」の章）

## 遊星歯車式 AT（Chrono の 1D シャフト。`physics/ShaftNetworks` + `components/AtDriveline` + `src/transmission/`）

エンジンのトルク・回転数から、トルクコンバータ・遊星歯車列・締結要素の油圧・変速制御を
通って出力軸（車軸）のトルク・回転数までを解く。**動力学はすべて Chrono**（Chrono::Vehicle の
パワートレインと同じ 1D シャフトの部品を、3D の剛体と同じ `ChSystem` に入れる）。見本は
JATCO **JR913E**（FR 9 速。VR30DDTT と組む日産 Z / Q50 系）で、`assets/scenes/at_jr913e.xml`
（エンジンのトルクマップ + AT + 車両）と `assets/scenes/v6_engine.xml` の負荷モード
「AT (JR913E)」（Chrono の V6 のクランクに直結）が使う。

```
シーン文書 <control><transmission>（AtDesc）
  ├ transmission/AtKinematics … 構造の解決・段の変速比・要素の分担（純粋）
  ├ transmission/AtControl    … TCU（変速の判断・掛け替え）と油圧（純粋）
  ├ transmission/AtSignals    … 計測値と trans:<名前>.<量> の名前（純粋）
  └ components/AtDriveline    … AtDesc → ShaftNetworkSpec を組み、毎ステップ容量と荷重を与え、
        │                       結果を読む（ControlComponent が持つ）
        └ physics/ShaftNetworks … Chrono: ChShaft / ChShaftsPlanetary / ChShaftsClutch /
                                  ChShaftsTorqueConverter / ChShaftsTorsionSpring / ChShaftsGear /
                                  ChShaftsMotorSpeed / ChShaftBodyRotation（PhysicsWorld の担当）
```

- **Chrono のシャフト網**（`physics/ShaftTypes.h` が値型、`ShaftNetworks` が実体、PhysicsWorld の
  `addShaftNetwork / removeAllShaftNetworks / setShaftLoads / setShaftClutchLimits /
  setShaftMotorSpeeds / readShaftNetwork`）は AT を知らない汎用の口。ケースは網ごとの固定軸
  （-1）。遊星は `ChShaftsPlanetary`（shaft1 = キャリヤ、r = −(1 + k), 1, k = Willis）、締結要素・
  ロックアップ・ブレーキ・パーキングは `ChShaftsClutch`（箱型の拘束 = 止まるか容量で滑るかを
  ソルバが決める。容量は毎ステップ `SetTorqueLimit`）、ダンパとドライブシャフトは
  `ChShaftsTorsionSpring`、終減速は `ChShaftsGear`、トルコンは `ChShaftsTorqueConverter`
  （ステータ = ケース）。Core 専用（Multicore は ChShaft を積分しない）なので、
  `Scene::requiredBackend` が AT のあるシーンを Core にする。系を作り直すと網は消え、
  `PhysicsWorld::systemSerial()` が進む = ControlComponent が作り直す。
- **シャフトの並び**（`AtDriveline.h` の冒頭が正）: エンジン軸（torque は クランク + カバー +
  羽根車、speed / body はカバー + 羽根車だけ）・ロックアップ / ダンパの 1 次側・歯車列の軸
  （タービンは入力軸に、出力側の慣性は出力軸に足す）・終減速の後の軸・車輪 + 車両
  （m r² + 車輪の慣性）。
- **1 ステップの順番**（ControlComponent、PHYSICS スレッド）: ①read（直前の積分の角速度と
  各部のトルク → `trans:<名前>.<量>`）②制御器を評価して出力を当てる（`trans:` の入力は次に
  書くまで保持）③apply（TCU = AtControl が各クラッチの容量を決め、軸に荷重 = エンジンの
  トルク・油圧ポンプ・軸受と開いた要素の引きずり・かみ合いと終減速の損失・車両の抵抗を
  与える）④Chrono が積分。損失は前のステップのトルクから見積もる陽的な荷重。締結要素は
  滑っている間は動摩擦（`<element dynamic>`、すべり速度で 1 へ戻る）。
- **トルコンの表**（`<converter sr k tr>`、K は rpm/√(N·m)、0 = 容量ゼロ）: Chrono は容量係数
  K（(rad/s)/√(N·m)）を直線補間するので、AtDriveline が「容量 1/K² を直線でつなぐ」細かい
  折れ線（201 点）に引き直して渡す。K を直線でつなぐと 0（SR = 1）の手前でトルクが崖になり、
  Chrono が陽的に与える流体のトルクが振動する。逆駆動（エンジンブレーキ）は Chrono の約束で
  SR を 1 で折り返して同じ表を引き、トルク比 1（自前モデルの頃の `reverse` は廃止）。
- **物理のレートは 200 Hz 以上、ソルバは bb か psor**（Chrono のトルコンとねじりばねは各ステップ
  の初めに陽的に力を与えるので、ダンパの固有振動 ≈ 220 rad/s に対して刻みが粗いと発散する。
  本物の Chrono 9.0.0 で 120 Hz は発散・200 Hz は安定、APGD は 240 Hz でも発散 = シャフトの
  クラッチを解けない）。外れると網を作るときに LOGW。at_jr913e は 240 Hz、V6 は 3840 Hz。
  反復回数は 30 でも 100 と同じ結果。
- **入力の 3 通り**: `input="torque"`（エンジン軸に正味のトルクを荷重で与える。アイドル制御・
  燃料カット・TCU のトルク絞り `torque_request` もここ）・`input="speed"`（エンジン軸を速度
  モータで回す。AT が取ったトルクは `engine_torque` / `load_torque`）・**`input="body"`**
  （`<engine body="crank" axis="0 0 1">`。エンジン軸をシーンの剛体へ `ChShaftBodyRotation` で
  **直結**。トルクは Chrono の中でそのまま行き来する = 受け渡しの遅れが無い。axis はワールドの
  向きで、網を作るときの剛体の姿勢でローカルへ直す）。body では剛体へ直結した短い軸と
  エンジン軸の間に**切り離しのクラッチ**（入力 `couple`、1 = つなぐ・0 = 切る = フレックス
  プレートを外した状態）がある。V6 は AT を使わないモードで切り離す（ダイナモの測定に
  トルコンとポンプを掛けない）。body の TCU のトルク絞りは外のエンジンが受け取らない限り
  効かない（V6 の燃焼の式は読んでいない）。出力は `load="axle"`（下の項）か `load="vehicle"`（終減速・ドライブ
  シャフトのねじり・車輪 + 車両の転がり / 空気 / 勾配 / ブレーキ）か `load="dyno"`（出力軸を
  速度モータで回す台上試験）。
- **歯車列はデータ**（`<shaft>` `<gearset sun carrier ring zs zr>` `<element type a b>`
  `<gear name elements>` `<neutral>`）。段の変速比・要素の分担（入力 1 N·m あたり）は
  AtKinematics が解き、容量 0 の要素は「分担の最大 × rating × 1.4」。**JR913E の形と歯数は
  公表のギア比からの逆算**（JATCO の図面は無い）: 9G-TRONIC 系の 4 遊星 + 6 要素（ブレーキ
  A B C・クラッチ D E F、1 段 3 要素・隣の段と 1 要素の掛け替え）の全構成を総当たりし、
  9G-TRONIC の歯数（46/98・44/100・36/84・34/86）で 9G の公表比 10 個を 4 桁で再現する形が
  P4 のつなぎ方違いの 3 つだけ = 同じ運動学、と分かったので、その形で JR913E の比を小数
  3 桁で再現する整数の歯数（P1 60/128・P2 41/91・P3 38/86・P4 39/97、遊星は等配できる数）を
  選んだ。締結表は 1 ABD・2 BDE・3 ABE・4 BEF・5 AEF・6 DEF・7 ADF・8 CDF・9 ACF・R ABC。
- **変速（TCU = AtControl。冒頭の注記が正）**: 変速線はタービン回転（その段のとき）で、開度の
  1.5 乗で上げ線 1500〜6500 rpm / 下げ線 1050〜3500 rpm の間を動く。下げは下げ線より上に
  収まるいちばん高い段へ飛び越す（1 要素の掛け替えで行ける段だけ）、キックダウン、ブレーキ中は
  上げない、M レンジは 1 段ずつ。掛け替えは「パワーオンの上げ / コーストの下げ」= 準備 →
  トルク相 → イナーシャ相（締結側の容量を PI でタービン回転の軌道に合わせる。上げはエンジン
  トルクを 40% 絞る）→ 同期、「パワーオンの下げ / コーストの上げ」= 解放側を滑らせて先に
  回転を合わせてから掛け替え。**パワーオン / オフはエンジンが出しているトルクで決める**
  （body では切り離しのクラッチのトルク。Chrono の `GetTorqueReactionOnShaft` は剛体の側への
  向きなので、そのまま使うと符号が逆で、全開の上げをコースト扱いにして同期しなかった）。
  油圧は充填（fill 秒は力が出ない）+ 一次遅れ。ロックアップは 2 速以上・18 km/h 以上、
  アイドル + 250 rpm を割ったら素早く開ける。
- **文書は `<control>` の `<transmission>`**（`AtXml.h` の冒頭に全体）。**`preset="名前"` は資産
  `assets/transmissions/<名前>.xml`**（同じ書式の `<transmission>` がルートのファイル。同梱 =
  JATCO JR913E の `jr913e.xml`）の値から始めて、書いた節・属性だけを上書きする。ファイル自身も
  preset を書ける（4 段まで・輪は断る）、読めない / 不正な名前は警告して既定値から。読み手は
  `setAtPresetResolver` で差し替えられる（テスト用、既定 = `atPresetPath` を読む）。**特定の AT の
  値は C++ に持たない**（以前の `jr913eDesc()` は資産に出した。資産経由で読んだ値は以前の関数と
  書き出しが一致、at_jr913e の 8 秒のバッチ実行の CSV もバイト単位で一致）。同梱のシーンは中身を
  全部書いているので preset を使っていない。保存は常に全部を書く。読み込みは `clampAt` で
  丸め、AtKinematics で構造を解いてつなぎ先の打ち間違い・段の拘束の過不足・等配できない
  歯数を warnings に出す。本体は `EditorState::transmissions()`（`transmissionVersion()`）。
  数値の編集は 📄 XML。網を作るのは開始・Reset・定義の変更・系の作り直し・つないだ剛体の
  作り直し、エディタへ戻ると外す。/scene の `control.transmissions`（段・回転・車速・ロック
  アップ・作れなかった理由 `error`）と `formulas.transmissions`（ノードエディタの候補）。
- **信号**（`trans:<名前>.<量>`）: センサは engine_rpm turbine_rpm output_rpm wheel_rpm /
  engine_torque load_torque turbine_torque input_torque output_torque axle_torque / gear
  target_gear shifting phase ratio / tc_speed_ratio tc_torque_ratio tc_slip lockup lockup_slip /
  speed speed_kmh accel efficiency torque_request line_pressure power_in power_out と、要素ごと
  `torque_<要素>`（Chrono のクラッチの反トルク）`pressure_<要素>` `slip_<要素>`・軸ごと
  `rpm_<軸>` `w_<軸>`。入力は engine_torque engine_rpm throttle brake select（0 P 1 R 2 N 3 D
  4 M）manual output_rpm grade (rad) couple。
- **見本 `at_jr913e.xml`**: 制御器 `driver`（VR30DDTT 相当の全開トルク = 公表曲線、過給ぶんは
  0.35 s の遅れ、摩擦は回転数の 2 次式。program = 手動 / 全開加速 / 市街地 / ストール）と
  `anim`（3D の模式図: AT の軸ごとのボディを hinge の速度モータで回す。回転は 0.03 倍）。
- **確認（本物の Chrono 9.0.0 をこの環境でビルドし、PhysicsWorld + AtDriveline を同じ
  ソースのまま回して）**: 10 段の比が公表値どおり、ストール 2519 rpm・トルク比 1.90・車軸
  14.2 kN·m、全開で 0–100 km/h 4.74 s（ターボの遅れ無し）/ 4.98 s（at_jr913e の driver 式 =
  遅れ込み）、6 速直結の効率 93.5%（6000 rpm 全開）、キックダウン・急ブレーキの下げ・R、
  直結（クランクに見立てた剛体 + トルクモータ、燃焼トルクの脈動 ±200%）で 1→6 速、切り離しの
  間は駆動が抜ける。いずれも以前の自前の 1D モデル（陰解法 + 能動集合法。比較用に手元に
  残した）と変速の時刻まで一致。**エンジン本体（Scene・ブラウザ）での実行は未確認**。
- **走る車へ載せる口（2026-12-19）**: `<output case="chassis">` でケース（網のハウジング）を
  固定の軸ではなくその剛体の回転（エンジン軸 = `<engine axis>` の向き）に `ChShaftBodyRotation` で
  結ぶ（`ShaftNetworkSpec::housingBody`）= ブレーキ・ステータ・速度モータの反トルクが車体へ返り、
  車体が回ればケースも回る。**`load="axle"`** は 3D の車輪までつなぐ: 出力軸 → 傘歯車の終減速
  （`ShaftNetworkSpec::AngledGear` = `ChShaftsGearboxAngled`、ケースの剛体から見た相対回転で
  ω_diff = ω_out / finalDrive、向きを変える反トルクはケースの剛体へ）→ デフ（遊星 k = 1 = オープン、
  `lsdPreload` / `lsdLock` があれば左右のサイドギヤの間の摩擦クラッチ = 容量はイニシャル +
  ロック率 × 前のステップの車軸のトルク）→ 左右のドライブシャフト（ねじりばね、片側は stiffness /
  damping の半分。0 なら直結）→ `left` / `right` の車輪の剛体（`ChShaftBodyRotation`、軸は
  `axle` = ワールドの向きを開始時の姿勢でローカルへ。この向きに右ねじで回るのが前進）。車両の質量・
  抵抗・ブレーキはシーンの側（剛体・タイヤ・制御器）。センサに `wheel_l_rpm wheel_r_rpm
  axle_l_torque axle_r_torque lsd_torque`。つなぐ剛体は名前で引き（ControlComponent の
  `rebuildTransmissions`）、どれかが作り直されたら網も作り直す（`TransRuntime::linked`）。
  **Chrono 9.0.0 の `ChShaftsGearboxAngled` は剛体の項の符号が逆**（拘束が t0 ω1 − ω2 + (t0 d1 − d2)·ω
  = 0 で、ケースごと剛体回転する動きを満たさず、剛体へ返す反トルクが軸と同じ向き = 角運動量が
  保たれない。同軸の `ChShaftsGearbox` は正しい）。`ShaftNetworks::add` が軸の向きを反転して渡して
  補正している（補正前は停止中にクリープのトルクで車体が余計にピッチ・ロールした）。Chrono の版を
  上げたら `ChShaftsGearboxAngled.cpp` の `LoadConstraintJacobians` を見直す。見本は
  `assets/scenes/rz34.xml`（下の「RZ34 相当の車」の章）。
- **未**: 一方向クラッチ（JR913E には無い）、遠心振り子ダンパ、油温による摩擦係数・粘性の
  変化、ライン圧の油圧回路（ソレノイド・バルブボディ）、変速の学習制御、要素の発熱、
  VehicleComponent（レイキャスト式）の車輪へつなぐ口、3D の歯車の形（いまは模式図）、
  Inspector での数値編集。

## 起動設定（`config.json` + `src/app/AppConfig.{h,cpp}`）

**実行環境・システムに関わる設定はすべて `config.json`**（リポジトリ直下に
説明付きの見本。ビルドが `build/config.json` へ**無いときだけ**コピーする =
編集したビルド先のコピーは上書きしない）。読むのはカレントディレクトリ
（`assets/` と同じ場所）の `config.json`、`--config <path>` で別のファイル。

| 節 | 中身 |
|---|---|
| `server` | `mode`（web / window / stream / rtsp / xr）・`httpPort`・`streamHost` / `streamPort`・`rtspUrl` |
| `window` | `fullscreen`（Window モードの窓を全画面で始める。exe 引数 `--fullscreen` / `--windowed` で上書き）・`hideCursor`（全画面で 5 秒動かさないマウスカーソルを消す）・`allCameras`（有効なカメラごとに窓を出す）・`monitors`（カメラ N の窓を出すモニターの番号） |
| `audio` | `enabled`・`volume`（0〜2）・`muted`・`sink`（Window / OpenXR モードで、このマシンの音声デバイスへ出す音。web モードでは使わない） |
| `video` | `width` / `height`（偶数）・`fps`・`codec`（h264 / h265 / av1 / vp9）・`encoder`・`bitrate`・`gpuConvert` |
| `cpu` | `physicsCores` / `renderCores`（"0-11" 形式）・`physicsThreads` |
| `log` | `level`（debug / info / warn / error。環境変数 `WIZENGINE_LOG` が優先） |
| `sharedMemory` | `enabled`（既定 false）・`name`（英数字と _ - .）・`channels`（1〜65536）・`bodies`（0〜100000）。下の「共有メモリ」の章 |
| `scene` | `startupScene`・`startMode`・`maxCameras`・`editorCamera`・`idleWhenUnwatched` |
| `physics` | `backend`（core / multicore / plugin）・`plugin`（外部物理プラグインの DLL / .so）・`multicoreForSoftBodies`・`multicoreMinBodies`・`terrainForcesCore` |
| `ai` | `llm`（url / model / apiKey / temperature / timeoutSec / repairs / maxSceneKB）・`meshy`（url / apiKey / refine / artStyle / aiModel / targetPolycount / pollSec / timeoutSec / maxDownloadMB）・`vision`（rounds / width / detail / quality）・`history`・`maxMeshes`・`caFile`・`generatedDir` |

- **優先順位は「既定値 < config.json < exe 引数」**。既定値の定義はコードに
  1 か所ずつ（`AppConfig.h` の構造体・`scene/SceneSystemConfig.h`・
  `autogen/AiConfig.h`）で、同梱の config.json は同じ値を書いてあるだけ
  （書かないキーは既定値 = 古い config.json のままでも起動する）。exe 引数は
  従来の分（モードとポートの位置引数・`--physics-cores` など・`--max-cameras`・
  `--codec`・`--encoder`）と `--scene NAME`（起動シーン = `scene.startupScene` の上書き。
  拡張子やパスを付けても名前だけを使う）。**API キー**は config.json の apiKey が
  空のときだけ環境変数から補う。
- **Window モード**（`CharonCore window [シーン名]`）: このマシンの窓（GStreamer の
  ビデオシンク）でシミュレーションを見るだけの起動。**エディタは無い**
  （`SceneSystemConfig::editorEnabled = false`、`Scene::editorEnabled()`）: 起動から
  シミュレートで、`mode` でエディタへ戻れず（ステータスで断る）、EditorComponent は
  どのページもエディタカメラでないものとして扱う = `edit.*` は `edit.param.set` の
  値だけが通り、`edit.sim` も受けない。物理の例外はエディタへ戻す代わりに Reset。
  起動シーンは引数（無ければ default。config.json の startupScene / startMode は見ない）。
  **ブラウザからは制御盤だけ**: HTTP の口を 1 つ（`httpPort`、/cam0 に HttpServer 1 個。
  WebRTC は無い）立て、`/` → /cam0/ が `panel.html`（`HttpServer::setIndexPage`）。
  /scene /stats /control /input はカメラ 0 として入る（INPUT スレッドが `controlHttp` を
  drain）。**窓のキー / マウス**: シンクが上流へ流す navigation イベントを appsrc の出口の
  プローブで拾い（`VideoStreamer::setNavigationHandler`、`NavEvent`）、main が
  `Scene::postCommand(その窓のカメラ, …)` に直す。**操作はブラウザ（app.js の映像の上）に合わせる**:
  左ドラッグ = 物を掴む（ブラウザと同じ pick → drag → release。座標は映像のピクセルを
  ブラウザと同じ正規化座標に直す。引き寄せるのはイベントアセット = 既定の pickup）、
  Ctrl + 左ドラッグ = orbit、Ctrl + 右 / 中ドラッグ = pan、Ctrl + ホイール = zoom（窓には
  スクロールするページが無いので Ctrl 無しのホイールも zoom。どれもブラウザと同じ `mouse` の
  生の入力として送り、イベントアセットに受けるトリガーがあればそれ、無ければ組み込みの操作で
  動かす。下の「イベントアセット」の章。ホイールは 1 刻み = 100 px。
  Windows の d3d11 / d3d12 シンクは WM_MOUSEWHEEL の値をそのまま渡す =
  1 刻み 120 なので 120 で割る。割らずに使っていたときは 1 刻みで最小 / 最大まで飛んだ）、何も押していない間は
  hover（14 Hz）、W / S / A / D・Space = drive（変わったときだけ。Ctrl 付きは送らない。
  **キーを離したぶんは修飾キーに関係なく受ける** = Ctrl / Alt を押したまま離しても
  アクセルが入りっぱなしにならない。ブラウザの `driveKey` も同じ）、
  Alt+F = 全画面、Ctrl を離したらカメラのドラッグは終わる。修飾キーは navigation イベントの
  modifier state（GStreamer 1.22 以降、`NavEvent::ctrl / alt`）とキーの押し離しの両方で見る。
  **窓にはボタンが無いので、ブラウザのボタンに当たるものはキーにも置く**: ← → ↑ ↓ =
  camera（stepOrbit）、P = pause、R = reset、- / + = 速さ、M = 音のミュート、F11 = 全画面の切替、
  O = 表（CSV。地震波形など）を読み込むファイル選択ダイアログ（下の「制御器」の章）。キー名は
  シンクで違う（d3d11 / d3d12 は GetKeyNameText の小文字 = "f11" "num +" "ctrl"。JIS 配列の
  + は ";"、US の = の位置は "^" と出る）ので別名をまとめて受ける。
  **窓はカメラごと**（main の `windows` = `CameraWindow`: カメラ番号・ビュー・VideoStreamer・
  窓の入力の状態 `WindowInput`）: 起動時に有効なカメラ（`cameraActive`）ごとに 1 つ、
  カメラ 0 はビュー 0、他は `renderer.addView()`。描画ループは開いている窓ごとにカメラを
  ビューへ当てて `renderFrame(view)` し、その窓へ押し込む（3 窓・1080p で 60 fps を確認）。
  config.json の `window.allCameras = false` ならカメラ 0 だけ。**カメラを書かない文書は
  初期構成の 3 台**（`cameraConfigs()`、ブラウザの一覧と同じ）なので default は 3 窓になる。
  掴み・hover・カメラの操作はその窓のカメラ、運転・P / R / 速さはどの窓からでも同じ。
  制御盤（ブラウザ）は従来どおりカメラ 0。**窓を閉じるとその窓だけ畳み**（シンクが出す
  エラーを描画ループが `VideoStreamer::pollError` で見て streamer を捨てる）、**最後の窓を
  閉じたら終わる**。
  **窓のタイトルは「Charon Core - <シーン名>」、窓が 2 つ以上なら「 - Camera N」を足す**
  （拡張子は付けない）（`VideoStreamer::WindowOptions::title`）: appsrc へ GST_TAG_TITLE の
  タグを流すが、d3d12videosink はそれに " : CharonCore.exe" を足すので、Windows では描画
  ループの `maintainWindow` が直す。**窓はタイトルで探す**（このプロセスの見えている窓の
  うち、文字列がタイトルそのものか「タイトル : 」で始まるもの。見つけた HWND は覚える）
  ので、窓ごとにタイトルを別々にしてある。イベントでシーンを切り替えたら、描画ループが
  シーン名の変化を見て `VideoStreamer::setTitle`（タグを流し直し、Windows は次の
  `maintainWindow` で書き直す）。
  **出すモニター**: config.json の `window.monitors`（`[カメラ 0, カメラ 1, ...]` の順に
  モニターの番号、0 / 書かない = OS 任せ）。番号は `VideoStreamer::monitors()`
  （EnumDisplayMonitors）で **1 = 主モニター、2.. = 残りを左から（同じ左端なら上から）**、
  起動ログの `monitor N:` に一覧が出る。無い番号は警告して OS 任せ。`maintainWindow` が
  見つけた窓を、大きさはそのまま（作業領域に収まるように縮める）でそのモニターの作業領域の
  中央へ `SetWindowPos`（`SWP_ASYNCWINDOWPOS` = 窓のスレッドを待たない）し、
  `MonitorFromWindow` で着いたのを確かめる（3 フレームに 1 回、20 回で諦める）。
  **全画面はモニターへ着いてから当てる**（`fullscreenPending_`）: シンクの全画面は窓のいる
  モニターに広がるため。モニターの指定が無い窓は従来どおり PLAYING の前に全画面にする。
  **Linux は X11 で同じことをする**（`src/streaming/X11Window.{h,cpp}`、Xlib のヘッダは
  この .cpp の中だけ = None / Bool などのマクロを他へ漏らさない。CMake が X11 を見つけたら
  `WIZ_HAVE_X11`、XRandR も見つけたら `WIZ_HAVE_XRANDR`。`-DWIZ_WITH_X11=OFF` で外せる）:
  シンクは autovideosink のまま（xvimagesink / ximagesink / glimagesink などから動く物を
  選ぶ）。窓は**シンクがバスに出す `have-window-handle`**（`gst_video_overlay_got_window_handle`
  の要素メッセージ。バスの同期の受け手 `onBusSync` が X の窓 ID を拾う）で知り、無ければ
  タイトル（`_NET_WM_NAME` / `WM_NAME`、根から 4 段まで）で探す。モニターは XRandR 1.5 の
  `XRRGetMonitors`（無ければ画面全体を 1 台）、作業領域は `_NET_WORKAREA` との重なり。
  移動は `USPosition` の size hints + `XMoveResizeWindow`、**全画面は EWMH の
  `_NET_WM_STATE_FULLSCREEN`**（根へ ClientMessage。autovideosink は fullscreen を持たないので
  F11 もこれ）。どちらも窓が map されてから（前に頼むとウィンドウマネージャが捨てる）。
  X11 の接続はシンクとは別に窓ごとに 1 本、描画スレッドだけが使う。Xlib の既定のエラー
  処理は exit するので、消えた窓を触った BadWindow などは黙って捨てる（`XSetErrorHandler`、
  プロセスで一度）。古い X のシンクはホイールを「ボタン 4 / 5 を押した」で送るので、
  main がそれも 1 刻みのホイールにする。**Wayland だけの環境ではモニターの選択も全画面も
  効かない**（アプリから窓の位置を決める口が無い。XWayland = DISPLAY があれば効く）。
  確認: 複数台のモニターでの移動は未確認（この開発機は Windows・1 台。主モニターへの配置・
  遅らせた全画面・無い番号の警告までを確認）。**Linux（X11）側は Linux のビルド環境が無い
  まま書いたので、コンパイルも実行も未確認**。
  **全画面**: シンクは autovideosink に任せず明示で選ぶ（d3d12videosink
  `fullscreen-on-alt-enter=true` → d3d11videosink `fullscreen-toggle-mode=alt-enter+property`
  → autovideosink）= どちらも `fullscreen` プロパティを持つ。初期状態は config.json の
  `window.fullscreen`（PLAYING の前に設定。モニターの指定があれば着いてから）、切替は
  Alt+Enter（シンク自身）と F11（navigation のキー → 窓ごとの `WindowInput::fullscreenToggle`
  → 描画ループがその窓の `toggleFullscreen`）。
  全画面のプロパティが無いシンクでは F11 は何もしない（LOGW）。
  **動かさないマウスカーソルは消す**（config.json の `window.hideCursor`、既定 true。Window /
  OpenXR モード。`src/streaming/CursorHider`）: 全画面のまま 5 秒、基準の点から 10 px 未満しか
  動いていなければ消し、10 px 以上動いたら出してそこから数え直す（小さな揺れでは出さない）。
  描画ループが毎フレーム `VideoStreamer::updateCursor` で見る。全画面かは頼んだかではなく窓の形で
  判定（Alt+Enter はシンクが自分で切り替える）。px は実際の画面の px（プロセスは拡大率を申告して
  いないので、読む間だけスレッドの DPI の扱いを替える）。Windows はシンクの窓の手続きに割り込んで
  WM_SETCURSOR で形を無しにする = 上に開いたファイル選択ダイアログではカーソルが出る。X11 は
  透明なカーソル（コンパイルも未確認）。確認（Windows 実機・150%）: 5 秒で消える・9 px で出ない・
  10 px で出る・F11 で窓に戻すと出る・false で消えない・xr 起動（窓に落ちた状態）でも効く。
- **外部物理プラグイン**（`physics.backend = "plugin"` + `physics.plugin`）: 剛体と接触の計算を
  別の物理エンジンの DLL / .so に任せる（描画・エディタ・イベントは Charon のまま）。約束は
  `src/physics/PhysicsPlugin.h` が唯一の定義（POD 型と素の配列だけの C++ インターフェース +
  `extern "C"` の `wiz_physics_plugin_create`、`kApiVersion` が合わなければプラグインが断る）、
  読み込みと Chrono の型との詰め替えは `physics/PluginWorld.{h,cpp}`。PhysicsWorld はボディの
  操作をここへ中継し、下の Chrono の系は Core で空のまま。約束が持つのは剛体（箱・球・凸包・
  形の無いフレーム + 追加形状）・重力（ボディごとのオン / オフも）・共通の接触材質・転がり抵抗・
  減衰・置き直し・固定・力・速度・接触の報告と、**ジョイント**（v2。`JointDesc` は `JointSpec` と
  同じ意味 = ワールドの anchor / axis、b から見た a が axis まわりに右ねじで正、0 = 張った姿勢、
  モータ・範囲・ばね・破断・反力。v3 で拘束の柔らかさ `linCompliance / rotCompliance / complianceDamping`
  を足した（負 = エンジンの既定）。v4 でモータの力の上限 `motorMaxForce`（負 = 上限なし）、v5 で拘束の遊び `linSlack / rotSlack`（m・rad、負 = 遊びなし）、v6 で重力場 `World::setGravityField`（点へ向かう一定の大きさ / 距離に比例）を足した。v7 でボディごとの接触材質 `World::setBodySurface`（摩擦・反発・転がり抵抗、負 = 共通の値。`<geom friction restitution rolling>` と実行中の `PhysicsWorld::setBodySurface` を中継）と 2 体の合わせ方 `setSurfaceCombine`（`<option combine>`、転がり抵抗はいつも小さいほう）を足した。v8 で面の速度 `World::setBodySurfaceVelocity`（m/s、ボディの座標 = コンベア。文書は `<geom surfvel="x y z">`、JSON は `surface.velocity`。組み込みの物理には無く、1 度警告して無視）を足した。v9 で質量の分布 `World::setBodyMassProperties`（主慣性モーメント kg m^2・重心のずらし m、ボディのローカル。文書は `<geom inertia="ixx iyy izz" com="x y z">`、0 = 自動。ボディの原点 = 読み出す姿勢は動かさない。組み込みの物理は慣性だけ効かせ、com は 1 度警告して無視）を足した。v10 で衝突レイヤ `World::setBodyCollisionLayer`（層 0〜7 と当たらない層のビット。文書の `<geom layer nocollide>` をそのまま渡す。片側が拒めば当たらない。既定でないときだけ呼ぶ）を足した。v11 でボディごとの接触の固さ `World::setBodyContactStiffness`（ヤング率 Pa、負 = エンジンの既定。文書の今までの `<geom young>` を渡す。2 体の合わせ方とばねへの換算はエンジンに任せ、直列を勧める。読み込みでは 0 以上のときだけ、実行中の物性の変更では毎回呼ぶ。組み込みの物理は今までどおり SMC のときだけ効く）を足した。v12 で破断の判定から軸方向の力を除く `breakLateral`、v13 で軸の向きだけ別の柔らかさ `linComplianceAxial / rotComplianceAxial`（負 = linCompliance / rotCompliance と同じ）を足した。v14 でキネマティックのボディ `World::setBodyKinematic`（力・重力・接触では動かず、`setBodyVelocity` の速度で進む。文書は `<body kinematic="true">`（fixed より勝つ）、JSON は `kinematic`、速度は初速 `velocity / angvel` と制御器のアクチュエータ `body:<名前>.vx vy vz wx wy wz`（書いた成分だけ毎ステップ置き換える）。組み込みの物理は「固定 + step の前に速度 x dt だけ置き直す」近似で、Core は固定の物の速度を接触に入れないので摩擦で運べない（Multicore は動く床として見る））を足した。v15 で自在継手の十字軸 2 本のモータ `motorTarget2`（`<joint type="universal" motor="speed|position" target="1 本目 2 本目">`、deg/s・deg。十字軸はフレーム（Z を axis へ最短で回したもの）の X と Y。組み込みの物理には無く、1 度警告して自由なまま）、v16 で距離ジョイントの端点（`hasAnchor2` なら anchor / anchor2）と距離の範囲（「距離 - 長さ」m、上限 0 で縄）を足した。v17 で三角メッシュのボディ `World::addTriangleMesh`（`<geom type="mesh" collision="trimesh">` の頂点・三角形をそのまま渡す。プラグインが断れば凸包 + 固定へ倒す。前は凸包で代用し、固定も落ちていた）を足した。v18 で直動 + 自在継手のジョイント `JointKind::SlideUniversal`（`type="slideuniversal"`、並進は body1 の軸に沿い、range は m）を足した。v19 で球ジョイントのコーン制限 `coneAngle1 / coneAngle2`（`<joint type="ball" cone="度 度">`、フレームの X へ・Y へ倒れる向きの半角）と、ball の range = axis まわりのねじれの幅を足した。v20 でジョイントの摩擦 `friction / coneFriction`（`<joint friction="係数" conefriction="係数">`。自由な向きの摩擦の上限 = 係数 x |反力|、回転は m を含むトルクの上限。組み込みの物理には無く、1 度警告して無視）を足した。v21 で凸包の部品を複数持つボディ `World::addConvexParts`（`<geom type="mesh" parts="true">`、JSON は `hullParts`。glTF のプリミティブごとの点の凸包を部品にした 1 つの動くボディ = 凸分解した形。質量を部品の体積で分け、重心・慣性は部品の和。ボディの原点 = pose。組み込みの物理は凸包と同じく原点を重心へ寄せて hullCenter を返す。読めない・断られたら凸包 1 つへ倒す）を足した。v22 でボディを休ませる / 戻す `World::setBodyEnabled`（休ませた物は動かず何とも当たらず、姿勢は残る。戻すと元の固定 / 動くの状態・速度 0 で次の step から当たる。`disableBody`（片道の削除）とは別で `bodyActive` は true のまま。文書は `<body enabled="false">`（休ませて始める）、JSON は `enabled`、実行中は制御器のアクチュエータ `body:<名前>.enabled`（0.5 をまたいだときだけ）。開始・Reset で文書の値へ戻す。組み込みの物理は「固定 + 当たり判定を切る」（Multicore は固定だけ）。シミュレート中は休ませた物を描かない（`Scene::snapshot` の latestHidden_、エディタでは描く））を足した。v23 で摩擦モデル `World::setBodyFrictionModel`（`FrictionModel` = 円錐 / 箱（接平面の 2 軸それぞれで μN まで）/ 法線力に合わせる箱・解き方の希望・上限に使う法線力の固定（N、接触点ぜんぶで）・箱の 1 本目の軸（ボディの座標）。2 体の片方だけが持てばその値、両方なら番号の小さいほう。文書は `<geom frictionmodel="cone|box|scaledbox" frictionsolve="direct|iterative|split" frictionnormal frictiondir>`、JSON は `surface.frictionModel` など。既定でないときだけ呼び、実行中の物性の変更では毎回呼ぶ。組み込みの物理には無く、1 度警告して無視）を足した。v24 で接触点の間引き `World::setBodyContactReduction`（ボディの全部の形・全部の相手の接触点をまとめて 1 組として間引く。bins = 位置と法線を区切る 1 軸あたりの数、0 = 間引かない。小さな形をたくさん並べたボディを軽くする。文書は `<geom contactreduce="5">`、JSON は `surface.contactReduce`。0 でないときだけ呼び、実行中の物性の変更では毎回呼ぶ。組み込みの物理には無く、1 度警告して無視）を足した。v25 でジョイントを実行中に外す / 戻す `World::setJointEnabled`（外している間は拘束もばね・モータの力も掛けず反力 0、破断も見ない。戻すと張ったときのつなぎ方のまま効く。破断とは別の状態で `jointBroken` は false、破断したものは戻らない。文書は `<joint enabled="false">`（外して始める）、JSON は `enabled`、実行中は制御器のアクチュエータ `joint:<名前>.enabled`（0.5 をまたいだときだけ。モータが無くてよい）。開始・Reset で文書の値へ戻す（`Scene::buildJoints`）。組み込みの物理は破断と同じリンクの無効化 `SetDisabled`（荷重の Bushing は変えず警告））を足した。v26 で線分の当たり `World::rayCast`（始点・単位の向き・長さ m → 一番近い当たりの距離・点・始点の側を向く法線・ボディ番号。step の間に呼ぶ。物理には影響しない。制御器の `ray:<名前>` が読んだときに呼ぶ。組み込みの物理は Chrono の衝突系の `RayHit`。テレインは当てない）を足した。種類ごとにプラグインが受けるか決め、受けない種類は v27 で曲線に沿うジョイント（`JointKind::Spline`。`JointDesc` の `points` / `pointCount`（呼び出しの間だけ有効）・`tension`・`twistLocked`。文書は `<joint type="spline" points tension twist>`）を足した。v28 で折れ線に沿う面の速度（`World::setBodySurfacePath(id, 点, 個数, 速さ)`。点はボディの座標、接触点に一番近い線分の向き x 速さ。文書は `<geom surfpath="x y z ..." surfspeed>`、JSON は `surface.path` / `surface.pathSpeed`）を足した。v29 で向きで違う摩擦（`FrictionModel` の `secondaryFriction`（2 本目の軸の摩擦係数、合わせ方の後の μ の代わり）・`slipViscosity` / `slipViscosity2`（1 本目 / 2 本目の軸の滑りの柔らかさ = 接触点 1 つが受ける摩擦力 1 N あたりの滑りの速さ m/(N s)）。文書は `<geom friction2 slipvisc slipvisc2>`、JSON は `surface.friction2` など）と任意の機能の宣言 `World::supports(Feature)`（持たない機能は false を返して無視してよい。Charon は文書がそれを使うとき 1 度警告する）を足した。組み込みの物理には無く、摩擦モデルと同じく 1 度警告して無視。v30 で 2 体の接触を実行中に切る / 戻す `World::setPairContactEnabled`（切った組は次の step から当たらず、その刻みに見つかった接触点も捨てる = ソルバにその組の接触が無い。他の相手との接触はそのまま。順番は問わない。制御器のアクチュエータ `contact:<名前>:<名前>.enabled`（world = 地面、0.5 をまたいだときだけ）。開始・Reset で切った組を全部戻す（`Scene::restoreAuthoredPoses` → `PhysicsWorld::enableAllPairContacts`）。組み込みの物理は Bullet の narrowphase のコールバックで捨てる（Multicore は 1 度警告して無視））を足した。
  kInvalidJoint = そのジョイントだけ張らない）。ソフトボディ・ケーブル・テレイン・流体・
  シャフト網・モーダルは作らずに断る。読めない・作れないときは LOGW を出して
  Core で走る。**商用エンジンの実装はこのリポジトリに入れない**（利用規約で API の公開が
  禁じられているものがある。プラグインは別の非公開リポジトリで作る）。
- **SceneConfig.h との分担**: 「どのマシンで・どう動かすか」で変わる値が
  config.json、物理の手触り（摩擦・減衰・反復回数・スリープ）やライトの初期
  構成・掴みのばねといった**エンジンの既定値**は従来どおり `SceneConfig.h`
  （コンパイル時）。Scene は実行環境の値を `SceneSystemConfig`（コンストラクタで
  受けて `sys_` に持つ）として受け取る。`PhysicsBackend` は Chrono 抜きで読める
  `physics/PhysicsBackend.h` に分けた。
- **読み方はシーン文書と同じ約束**: コメント（`//` と `/* */`）可、UTF-8 の BOM
  可。知らないキー（打ち間違い）・型違い・範囲外・不正な列挙値は**警告して
  既定値 / 丸めた値**で続ける（起動ログの `config: ...` に全件）。`_` か `$`
  で始まるキーは注記として読み飛ばす。**JSON として壊れているときだけ起動を
  止める**（行と列付き。壊れた設定で黙って既定値のまま動くと、どの値が
  効いているのか分からなくなるため）。`--config` で指定したファイルが無いときも
  止める。カレントに config.json が無いのは既定値で起動（ログに 1 行）。
- **値を足すとき**: 構造体にメンバ（既定値付き）→ `parseAppConfig` に 1 行
  （`r.str / r.integer / r.number / r.boolean`、範囲と許す値を書く。読んだパスが
  「知っているキー」になる）→ 同梱の config.json に説明付きで 1 行。

## 共有メモリ（Windows / Linux。`src/shm/` + `components/SharedMemoryComponent`）

外のプログラム（Python・C++・計測器のソフトなど）と**同じマシンの上でデータをやり取りする口**。
config.json の `sharedMemory.enabled = true` で起動時に名前付きの領域を作る（Windows = 名前付きの
ファイルマッピング `CreateFileMappingW`（ログオンセッションの名前空間、ページファイルが裏付け）、
Linux = `shm_open` + `mmap` = `/dev/shm/<名前>`。Android は「使えない」を返す = bionic に shm_open が
無い）。見本は `assets/scenes/shm_demo.xml`、外のプログラムの見本は `samples/shm/`
（`charon_shm.py` = 標準ライブラリだけの Python、`shm_tool.cpp` = C++ の道具、README.md）。

```
src/shm/ShmLayout.h      … 並びの唯一の定義（ヘッダ 256 B・チャンネル 128 B × N・スナップショット
                            64 B + 8 B × N・フレーム 256 B・物 176 B × M。版 2。標準ライブラリだけ =
                            外の C++ がそのまま使う）
src/shm/SharedMemory     … OS の窓口（作る / 開く / 閉じる、持ち主のプロセスが生きているか）
src/shm/ShmTable         … 表の読み書き（チャンネルの引く・作る・読む・書く、フレームの書く・読む）
components/SharedMemoryComponent … エンジンの係（作る・物の状態を毎パス書く・/stats の shm）
ControlComponent         … 制御器の shm:<名前>（センサ = 読む、アクチュエータ = 書く）
```

- **`src/shm/` はエンジンの他の部分に依存しない**（Log も使わない）: 外の C++ のプログラムは
  `ShmLayout.h` + `SharedMemory.{h,cpp}` + `ShmTable.{h,cpp}` だけでビルドできる
  （`samples/shm/CMakeLists.txt`）。並びを変えたら `kLayoutVersion` を上げ、Python の見本の
  オフセットの表も直す（どちらも開くときに版を照合して断る）。
- **チャンネル** = 名前付きの double。値は 64 bit の atomic（ビット列）なので読み書きは途中で
  切れない。`writes` は書くたびに +1（新しい値かの目印）。名前は 1〜63 バイトの英数字と
  `_ - . : /`（数式のテキストでは `/` が書けないので、式から使う名前は `_ . :` まで）。
  **作るのは誰でもよく**（制御器は bind = 開始時に無ければ作る、外のプログラムも作れる）、作る
  ときだけヘッダの `createLock` を取る（同じ名前を 2 つ作らない。持ったまま死んだ相手からは
  200 ms で奪う。Python は atomic な比較交換を持たないので「印を書いて 2 ms 後に確かめる」近似）。
  探すのはロック無し。**消せない**（席は前から詰めて使い、領域を作り直すまで残る）。1 つの
  チャンネルの書き手は 1 か所が望ましい（壊れはしないが後の方が勝つ）。
- **制御器の `shm:<名前>`**: センサは今の値（無ければ作って 0）、アクチュエータは**値が変わった
  ときだけ**書く（NaN は書かない）。書いた値はすぐ入る（var: と同じ = 一覧の下の制御器は同じ
  ステップで読む）。**開始・Reset で 0 に戻さない**（外のデータなので。var: とはここが違う）。
  共有メモリが無いとき（無効・作れなかった）は読むと 0・書いても捨てる（制御器の警告に出す）。
  今の値は `/scene` の `control.shm`（0.2 秒ごと）で、ノードエディタの信号名の候補にも出る。
- **スナップショット = 同じステップの組**（版 2 で足した）: チャンネルは 1 つずつ書かれるので、
  別々に読むと時刻と値が 1 ステップずれた組になりうる（earthquake で 4 つを順に get すると 3189 回中
  19 回、最大 50 gal ずれた）。そこで SharedMemoryComponent が**物理のステップごと**
  （`onPhysicsStep`。制御器より後に登録 = 制御器がそのステップの出力を書き終えた後）に全チャンネルの
  値を `values[席の番号]` へまとめて写す（seqlock はフレームと同じ。エディタ中は毎パス、一時停止中は
  写さない）。時刻はそのステップの始め（`Scene::physicsSimTime` = 制御器のセンサを読んだ時刻）。
  読み手は `ShmTable::readSnapshot`（名前で引く版もある）、Python は `snapshot()` / `group(names)`、
  `shm_tool snapshot [CH...]`。**式の側の注意**: 1 つの評価の中で「書いてから読む」量（table: の
  再生時刻など）は、読む値が前の評価で書いた値になる = 時刻のチャンネルには「その値を読んだ時刻」を
  出す（earthquake の `shm:quake.time = table:quake.time`。`t` を出すと 1 ステップ先になる）。
- **フレーム**（エンジンが書く。読むのは外）: シーン名・シミュレーション時刻・世代
  （runGeneration）・モードと、生きている物ごとの名前・番号・固定 / キネマティックの印・位置・
  姿勢の四元数 (w x y z)・速度・角速度（ワールド、SI）。書くのは PHYSICS スレッドで、シミュレート
  中は物理の 1 パスの終わり（`onPhysicsPassEnd` = 描画が補間する姿勢と同じ区切り）、エディタ中は
  毎パス（`onEditorStep`）。一時停止の間は書かない（`heartbeat` も止まる）。**seqlock**: 書く前に
  `seq` を奇数、書き終えて偶数。読み手は写してから `seq` が同じか確かめる（`ShmTable::readFrame`）。
  `bodies` の席より多い物は先頭から席の数だけ。
- **持ち主**: エンジンが作り（`ownerPid`・`ownerAlive = 1`）、作るたびに `epoch` を変えて表を空から
  始める。閉じると `ownerAlive = 0`（Linux は名前も消す = 次のエンジンは新しい領域を作る。Windows は
  誰かが開いている限り同じ領域が残り、次のエンジンが引き継いで作り直す。大きさが足りなければ
  作れない = 開いているプログラムを閉じる）。**読み手の「持ち主が居るか」は印とプロセスの両方**を
  見る（強制終了・異常終了したエンジンは印を下ろせない）。印が下りた・プロセスが居ない・epoch が
  変わったら開き直して名前を引き直す（`ShmTable::stale`、Python の `CharonShm` は次の操作で自動）。
  同じ名前で生きている持ち主が居れば、後から起動したエンジンは共有メモリ無しで走る（LOGW と
  `/stats` の `shm.error`）。持ち主が死んでいれば引き継ぐ。
- **書かないもの（未）**: 外から物の姿勢・力を直接書く口（いまはチャンネル → 制御器 → body: / joint:
  のアクチュエータで動かす）、配列・文字列のチャンネル、変化の通知（イベント / futex。いまは
  ポーリング）、別のユーザー・管理者のサービスとの共有（Windows の Global\ 名前空間）、
  フレームの書く頻度の設定、イベントアセットからの読み書き。
- **確認（Windows 実機）**: エンジン本体と道具が警告なしでビルドできる（道具は /W4）。`shm_tool host`
  （エンジンの代わりの持ち主）に Python と shm_tool から読み書き・往復（echo）、5 プロセスが同時に
  計 53 個のチャンネルを作り合って重複・抜け 0、フレームの読みの破れ 0（1200 回）、持ち主が居る
  名前での 2 つ目の作成を断る、Python が開いたまま持ち主が替わると開き直して新しい表を見る、席が
  埋まったら理由付きで断る。**エンジン**: `shm_demo.xml` を web モードで回し、Python から
  `arm_target = 0.8`・`height_offset = 1.0` を書くと腕が 0.800 rad・箱が 2.50 m へ動き、
  `arm_angle` / `hover_height` が返る・フレームに 3 体が載る・`/stats` の shm・`/scene` の
  control.shm・Reset で値が残る、エンジンを強制終了すると Python が「居ない」を検出する。
  スナップショット: earthquake で `group()` を 8 秒（3189 回・801 ステップ）読み、時刻と CSV の
  補間値が誤差 0 で一致、実時間 1.00 倍のまま。
  **Linux は未確認**（この開発機に Linux の環境が無い = POSIX の経路はコンパイルもしていない）。

## AI によるシーン自動構築（`src/autogen/` + `components/AutoGenComponent`）

依頼文（日本語でよい）から **OpenAI 互換の LLM** がシーン文書（XML）を書き、
必要な物は **Meshy 互換の Text to 3D** で .glb を作って、今のシーンへ適用する。
入口は**映像の右の開閉式サイドバー = AI アシスタント**（`#aiSidebar`、`web/autogen.js`。
映像ヘッダー右端の 🤖 AI で開け閉めする。アセットパネルにあった 🤖 AI は廃止 =
入口は 1 か所）、コマンドは
`ai.generate {prompt, mode: new|edit|append, meshes}` / `ai.cancel`（エディタ
モード × エディタカメラのページ専用、判定はサーバー）。状態は `/scene` の `ai`。
**シミュレート中は同じサイドバーが「操作 AI」になる**（下の「エディタの AI と
シミュレートの AI」の項）。

- **AI アシスタント（右サイドバー）はチャットの形**: 上から接続先・会話・入力欄
  （新規 / 編集 / 追加の切り替え・3D 生成と「これ」のチェック・依頼文・送信）。
  **会話の中身はサーバーの「これまでの流れ」**（下の履歴の項、シーンごと）をそのまま
  吹き出しにしたもの = AI の依頼（右・青）→ 結果（左。outcome の英文を日本語の一言に
  直し、変わった所の一覧）、手で変えた所は中央の注記、LLM に渡らない古いぶんは薄く。
  送ったばかりでまだ記録に載っていない依頼は、ページが覚えている `aiPending`
  （送った時点の履歴の最後の印が変わったら消す）を吹き出しにし、生成中の段階・
  進み具合・ログをその下に出す。最後の結果にはサーバーの一言（`ai.message`）と
  詳細ログ（`ai.log`）が付く。**Enter で送信・Shift+Enter で改行**（IME の変換確定
  = `isComposing` は送らない）、送ると欄は空になる（打ちかけは localStorage に残す）。
  開いているか・幅（`--ai-width`、左のサイドバーと同じ `makeSplitter` に `invert`
  を足した）・最後のモードもこのブラウザが覚える。閉じたまま生成中なら 🤖 AI に
  点が付く。`?popup=1` の窓では出さない、狭い画面では映像の上に重ねる。
  モーダルだった頃と違い Esc で閉じない（チャット欄は開いたまま使う物なので）。
- **エディタの AI とシミュレートの AI**（`src/autogen/SceneOperator.{h,cpp}`）: AI の
  役目をモードで分ける。**エディタ** = シーンを書く AI（`ai.generate`、SceneGenerator。
  エディタモード × エディタカメラのページだけ）、**シミュレート** = 走っている
  シミュレーションを操作する AI（`ai.operate {prompt}`、SceneOperator。シミュレート中の
  どのカメラのページからでも = 運転・制御盤の値と同じ扱い）。**シーンは書き換えない**:
  できるのは制御盤のパラメータの値（`edit.param.set {name, value}` = 値だけ）・運転
  （`drive`、`seconds` 秒保って値 0 で離す）・**名前付きメッセージ**（イベントの
  OnMessage へ。下の「イベントアセット」の章）・UI のボタンを名前で押す
  （`UiState::pushNamedClick` = OnUiClick が受ける。候補は `namedButtons()` = どれかの
  カメラに映っているキャンバスの、名前付きで見えていて押せる物）・待つ・一時停止 /
  再開・最初から・時間の速さ。LLM は JSON（`{"reply", "actions":[...]}`）で返し、
  `parseOperatorReply` が無い名前・範囲外を理由付きで返して直させる（`llmRepairs` 回）。
  操作は 32 個・1 回の保持 30 s・合計 120 s まで。依頼のたびに AutoGenComponent が
  `buildSurface` で「操作できる物と今の様子」（パラメータと選択肢・メッセージの名前 =
  付いているイベントアセットの OnMessage・ボタン・車両の有無・時刻 / 一時停止 / 速さ・
  車の計測値・制御器の出力・変数・名前付きの物の位置、英文）を組む。計測値は main が
  渡す `setRuntimeProbe`（PerfStats・PhysicsTuning・車両 / ノード＆ビーム構造 / 制御器の
  係から JSON）。実行は SceneOperator の切り離したスレッドで、コマンドは
  `Scene::postCommand`（キュー、INPUT スレッドが毎周 `takePostedCommands` で
  `dispatchCommand` へ流す = ブラウザから来たのと同じ道を通る）、メッセージは
  `Scene::postMessage`。**モードの壁はサーバーが持つ**: `ai.generate` はエディタ
  以外で断り、生成の結果もシミュレート中に出来上がったら適用しない
  （`SceneGenerator::ApplyFn` が bool を返す = 断ったら false）。モードが変わったら
  （`modeEpoch`）走っている側を止める（エディタへ戻る = 操作 AI を、シミュレートへ
  入る = 生成を）。操作 AI の会話はシーンごと・メモリだけ（30 件、直近
  `ai.history` 件を LLM へ「EARLIER REQUESTS」として渡す）で、`/scene` の `ai.op`
  （busy・stage・seq・log・message・history）。`ai.cancel` は両方を止め、
  `ai.history.clear` はモードに応じた方を消す。LLM との往復は
  `assets/generated/last_operate.txt`。ブラウザはシミュレート中に `#aiSidebar.sim`
  （見出し「🎮 AI（シミュレート）」・新規 / 編集 / 追加と 3D 生成・@ の補完を隠す、
  `renderOpGen` / `renderOpChat`。送った吹き出しは seq が進むまで「受け付け待ち」、
  走り出さずに 5 秒経てば下ろす = 断った理由はステータス）。手での操作（Inspector・
  制御盤・運転）は従来どおりで、分けたのは AI だけ。

```
依頼文 ─► （編集 / 追加なら）今のシーンの XML + 要約（SceneDigest）+ 選択中の物・@名前
          + これまでの流れ（SceneHistory: AI の依頼と結果・その間にユーザーが手で変えた所）
       ─► LLM ─► XML（壊れていれば・文書の警告が出れば LLM に直させる = llmRepairs 回）
          <mesh name generate="英語の説明" height="m">  ← 生成の依頼（WizEngine 内部の印）
       ─► Meshy: 作成を全部先に投げて並行に待つ ─► assets/generated/*.glb
          倍率 = 頼んだ高さ ÷ モデルの高さ（GlbBounds: POSITION の min/max × ノード変換）
       ─► SceneLayout: 動く物の重なり・床へのめり込みを真上へ載せ直す
       ─► toXmlText ─► EditorState の Op "xml"（置き換え）/ "xml.append"（appendDocument）
       ─► 見た目の見直し（ai.vision.rounds 回）: 適用後のシーンを低解像度で 4 枚撮り
          （エディタカメラ・正面 +Z・横 +X・上）、JPEG の data URL で LLM へ
          ─► NO_CHANGES なら終わり / 直した全文なら Op "xml" で置き換えてもう一度
```

- **`src/autogen/` は Chrono も Filament も知らない**（文書層 + HTTP だけ）。
  ネットワークの待ちは分単位なので、エンジンのどのスレッドでも回さず、
  `SceneGenerator` の**切り離したスレッド**で 1 件ずつ回す。適用は Op で物理
  スレッドへ（📄 XML の「✓ 適用」と同じ経路 = Chrono を触るのは物理スレッド
  だけ、の約束どおり）。`shutdown()` の後は結果を Scene へ渡さない（main が
  join の後に呼ぶ。Scene の破棄も係を先に壊すようにした = `~Scene()` が
  `components_.clear()`）。通信中のスレッドは待たない（終了が LLM の応答待ちで
  数分止まらないため）。**切り離したスレッドの本体は例外の受け皿で包む**
  （SceneGenerator / SceneOperator の `worker` → `Shared::failWorker`）: 適用・撮影・
  画像の符号化・記録のどこかが投げても、その依頼を「内部エラー」で終えるだけで
  プロセスは落ちない。状態ログへ載せる依頼文は字の境界で切る（`utf8PrefixLength`）。
- **接続先は実行環境の設定 = config.json の `ai` 節**（下の「起動設定」の章。
  キーの一覧は `AiConfig.h` の冒頭）: `ai.llm.url`（既定
  https://api.openai.com/v1、Ollama なら http://127.0.0.1:11434/v1）・
  `ai.llm.model`（必須。空 = 機能オフ）・`ai.meshy.url`・`ai.meshy.refine`・
  `ai.maxMeshes` など。**API キー**は `ai.llm.apiKey` / `ai.meshy.apiKey`、空なら
  環境変数（`WIZ_LLM_API_KEY` → `OPENAI_API_KEY`、`WIZ_MESHY_API_KEY` →
  `MESHY_API_KEY`。`fillAiKeysFromEnvironment`）。AI 専用の exe 引数は無い。
  ブラウザへは「設定済みか」とホスト名しか出さない。
- **HTTPS は OpenSSL 付きのビルドだけ**（CMake が OpenSSL 3 を見つけたら
  `CPPHTTPLIB_OPENSSL_SUPPORT` を**ターゲット全体**に立てる。httplib はこの
  定義で class の中身が変わるので TU ごとに立て分けると ODR 違反）。無ければ
  http:// の接続先だけ（ブラウザの 🤖 の見出しが「https ですが、このビルドは
  OpenSSL 無し」と理由を出す = `/scene` の `ai.llmIssue`）。**Windows**: Win64
  OpenSSL の**完全版**（Light は DLL だけでヘッダもライブラリも無い = ビルドに
  使えない）を入れれば `OPENSSL_ROOT_DIR` 無しでも見つかる。FindOpenSSL が見落とす
  配置（3.2 以降 / 4.x のインポートライブラリ `lib/VC/x64/MD/`、FireDaemon などの
  zip の `x64/{include,lib,bin}`、PATH の openssl.exe の親）は CMake が先に探して
  `OPENSSL_ROOT_DIR` と `LIB_EAY_RELEASE` / `SSL_EAY_RELEASE` を渡す。見つからない
  ときは configure に見た場所と理由（「DLL だけ = Light では」「ヘッダはあるが
  .lib が無い」）を出す。実行時の DLL（3.x は `libssl-3-x64.dll` /
  `libcrypto-3-x64.dll`、4.x は `-4-`。名前にメジャー版が入るので見つけた版で探す）は
  ビルド後に exe の隣へコピーする（PATH にある GStreamer 同梱の別の版を拾わない
  ため）。**OpenSSL 4.x も可**: httplib が使う API は 4.1.0 のヘッダと照合済み
  （`X509_get_subject_name` が const を返す・`ASN1_STRING` が不透明になった・
  `X509_NAME_get_text_by_NID` が非推奨、のどれも httplib 0.15.3 の書き方で通る。
  非推奨の警告 C4996 は出る）。プロキシは `HTTPS_PROXY` / `NO_PROXY`、CA は
  `ai.caFile`。送るのは `model`・`messages`・`stream: false` と、config.json の
  `ai.llm.temperature` を書いたときだけ `temperature`（既定 null = 送らない。
  `max_tokens` / `response_format` は提供元とモデルの世代で可否が違うので
  送らない）。
- **LLM に教えるのは文書の部分集合**（`ScenePrompt.cpp` の指示文、英語）: 箱・
  球・生成モデルの剛体、ライト、カメラ、地面、描画、基本のジョイント。車両・
  テレイン・ソフトボディ・ケーブル・プレハブ・イベントのノードは書かせない
  （数値の整合を LLM が取れず、黙って動かないシーンになるため）。編集モードは
  今のシーンの XML を渡して「触らない物はそのまま返せ」と言う（96 KB を超える
  シーンは断る - 途中で切った XML を渡すと壊れた文書が返る）。
- **指示文の構成**（`buildSystemPrompt`）: ①エンジンが文書をどう使うか（エディタで
  置かれ、シミュレートで書いた姿勢から物理が始まる・fixed 以外は落ちる・マウスで
  掴める・1 body = 1 geom・cam0 がブラウザの視点・問題は送り返される）②座標と
  単位 ③見本の文書（`systemPromptExample()`）④要素ごとの注意（読込が警告にする
  組み合わせ = motor と range の併用・存在しない body 名・入れ子 body などを
  先に言う。ジョイントの単位はモードと種類ごと）⑤**実在するファイルの一覧**
  （`scanAssetInventory` が assets/ を歩いて HDR・地面テクスチャ・.glb を集め、
  モデルは倍率 1 の外接箱つき = LLM が scale を決められる。作り上げた
  ファイル名は文書としては正しいので検査を通ってしまうため）⑥書かない物 ⑦出す前の
  点検表。**見本の文書は警告 0 件で読めること**（以前の見本は存在しない body
  "door" を参照していて、真似た LLM が毎回修正の往復になっていた）。文書の
  書式を変えたら見本も `fromXml` に通して確かめる。
- **手元の Text to 3D（`samples/meshgen/`、Python）**: Meshy を使わずに .glb を作る
  第 1 段。LLM（接続先は同じ `ai.llm`）が `cad.py` の API（box / cylinder /
  revolve / extrude / tube / hull と + - &、材質）で `build(m)` を書き、別プロセスで
  制限付きに回して .glb と確認用 PNG にする。例外・規則違反（import など）・
  **浮いた部品**（全部品の和を `decompose` して 2 個以上）は LLM に返して直させる。
  スクリプトは .glb の隣に残る = 手で直して `--script` で作り直せる（v6_engine と
  同じ「コードが正」）。出力は既定で `assets/generated/local/`（.gitignore 済み）で、
  シーンからは `<mesh file="generated/local/x.glb">` で使える。**動く所のある物は
  部品（`m.part`）と関節（`m.joint` = hinge / slide / ball / weld、range / motor）で
  書く**と、V6 の見本と同じく部品ごとの .glb（原点 = その部品の凸包の体積重心 =
  エンジンが凸包の剛体の原点を寄せる先。文書の pos がそのまま置き場所になる）と、
  剛体 + `<equality>` のシーン文書（質量 = 体積 × 材質の密度、部品どうしは
  `layer="7" nocollide="7"` で当たらない）を出す。`--scene` で `assets/scenes/` にも置く。
  確認用 PNG の右は関節を range の 70% まで動かした姿勢（開く向き = range の符号の確認）。
  文書は `fromXml` で警告 0 件まで確認済み、Chrono での動きは実機待ち。**まだエンジンの
  生成経路（`<mesh generate>`）にはつながっていない**。
- **今のシーンの要約と名指し**（`src/autogen/SceneDigest.{h,cpp}`、編集 / 追加 /
  見直しの往復）: XML だけでは「左の赤い箱」「テーブルの上のコップ」「これ」がどれかを
  LLM が座標から推理しきれないので、エンジンが文書から決まった計算で出せることを
  英文にして XML の後ろに添える（`describeScene`）: 物ごとの形・実寸（回転込みの外接箱）・
  色の名前（`colorName`、リニア → 表示値の HSV）・中心と底 / 上面の高さ・固定 / 質量、
  何の上に載っているか（底が相手の上面に 3 cm 以内 + 水平に重なる）・めり込み・宙に
  浮いている（固定でもジョイントでもなく何にも載っていない = 落ちる）、**エディタ
  カメラから見て左 / 中央 / 右・上下・距離**（ユーザーは画面の左右で話すので）と
  「画面の右 ≒ +X」のような軸の対応、ジョイントの相手、ライト。**選択中の物**:
  ブラウザの 🤖 の「選択中の ○○ を「これ」として渡す」（`useSelection`、既定 on）で、
  AutoGenComponent がエディタカメラの選択を文書の番号（削除済みを詰めた番号）に直して
  `GenRequest::focus` に入れる → 要約に「SELECTED BY THE USER」と「これ・それ = この物」。
  **@名前**: 依頼文の `@table` のような名指し（body・ジョイント・ライト・ケーブル・cam<N>）。
  照合は「シーンにある名前のうち最も長く一致するもの」（`resolveMentions`。日本語の名前の
  後ろに助詞が続いても切れる、`@box10` を `box1` と取り違えない、英数字の直後の @ =
  メールアドレスは名指しではない）。**無い名前はサーバーが送らずに断る**（ステータスに
  名前、「新規」での @ も断る）。名前の無い物は送る前の写しに `body<番号>` を付ける
  （`nameUnnamedBodies`。編集モードでは返ってきた文書に残る = 適用後は名前付き）。
  ブラウザ（`web/autogen.js`）は `@` で候補を出す補完（↑↓・Enter / Tab・Esc は一覧だけ
  閉じる）、欄の下に ✓ / ✗ の確認、オブジェクトの右クリック「🤖 AI の依頼で名指し」
  （@名前 を入れて AI アシスタントを開く。「新規」なら「編集」に切り替える）。名前の一覧と照合は
  サーバーと同じ規則を JS に写してある（`aiObjectNames` / `aiResolveMentions`）。
  開始のステータスに「選択中 cup、@table」と受け取った指し示しを出す。
- **これまでの流れ（履歴）**（`src/autogen/SceneHistory.{h,cpp}`）: LLM は依頼ごとに今の
  シーンしか見ないので、「さっき足した物」「元に戻して」が通じず、ユーザーが手で直した所を
  次の生成で黙って戻すこともある。そこで**シーンごと**に「AI の依頼・モード・結果・AI が
  変えた所」と「その間にユーザーが手で変えた所」を 1 件ずつ記録し、直近 `ai.history` 件
  （config.json、既定 10、0 = 渡さない）を英文（`formatHistory`）にして user メッセージに
  添える（全モード。XML の全文は持ち回らない = 毎回送る今のシーンが唯一の正。最後が手の
  変更なら「意図した変更なので戻すな」と言う）。**変わった所は 2 つの文書の差**
  （`diffScenes`: body・ジョイント・ライトを名前で突き合わせ、追加 / 削除 / 移動 / 回転 /
  大きさ / 色 / 固定 / 質量 / プレハブなど。カメラは見ない = 視点を回すたびに変わるため）。
  基準は **AI が適用し終えた直後のシーン**: AutoGenComponent が積む Op に `"ai": true` を
  付け、SceneEdit の xml / xml.append がそれを適用した後に `EditorState::setAiBaseline
  (documentXml())`（番号付き）。生成の終わりの知らせ（`SceneGenerator::DoneFn`、busy の
  うちにワーカーから）が積んだ Op の数だけ番号が進むのを待って読み、「依頼の直前の写し →
  直後」の差を AI の 1 件に（新規は中身の一覧 `describeNewScene`）、基準もそれに進める。
  次の依頼のとき INPUT スレッドが「基準 → 今」の差をユーザーの 1 件として記録し、基準を
  今へ進める（同じ変更を 2 回書かない）。保存は `assets/generated/history/<シーン名>.json`
  （無題は `_untitled`、50 件まで、基準の XML も入る = 再起動しても続く。シーン名ごと =
  別のシーンを開くと別の流れ）。ブラウザは AI アシスタントの会話（`/scene` の
  `ai.history` / `historyLimit`、LLM に渡らない古いぶんは薄く）と見出しの 🧹
  （`ai.history.clear`）。
- **エディタカメラは cam0 と決め打ちしない**: 文書の `<camera>` は**並び順がスロット番号**
  なので、指示文は `scene.editorCamera` の N で「エディタの視点 = `<camera name="camN">`」と
  言い（`PromptOptions::editorCamera`、見本・点検表も camN）、生成側が返ってきた文書を
  **名前 camK でスロット K へ並べ直す**（`arrangeCameras`。名前の無いカメラは最初の 1 つを
  エディタカメラのスロットへ、残りは空きへ。書かれなかったスロットは今のシーンのカメラで
  埋める = `GenRequest::currentCameras`）。
- **見た目の見直し（スクリーンショット）**: 文書だけでは LLM に「大きさ・浮き・
  色・カメラの構図が依頼どおりか」が見えないので、適用の後に画面を撮って送る。
  設定は config.json の `ai.vision`（`rounds` 既定 1・0 で切る、`width` 既定 512 =
  16:9 で 512×288、`detail` = OpenAI の image_url.detail で既定 low = 1 枚 85 トークン
  ほど、`quality` = JPEG の品質）。流れ: SceneGenerator のワーカーが `SnapshotFn`
  （AutoGenComponent が渡す）を呼んで待つ → **RENDER スレッドの
  `AutoGenComponent::onRenderUnlocked`** が、依頼から 1.5 s 経ち EditorState に積み
  残しの Op が無くなったフレームで `Renderer::captureSnapshot` を 4 回呼ぶ（視点は
  `planShots`: 文書のエディタカメラと、全 body の外接球に合わせた正面・横・上。
  画像の向きを英文で添える）→ 撮ったときの文書（`toXmlText(document())`）と一緒に
  返す → `buildReviewPrompt`（ScenePrompt.cpp）+ 画像で LLM へ。返答が `NO_CHANGES`
  なら終わり、`<wizengine>` の全文なら通常と同じ検査・修正・配置の後始末を通して
  Op "xml" で置き換え、`rounds` まで繰り返す。撮影に失敗・20 s で撮れない
  （視聴者がいなくて描画が止まっている等）・画像を受けないモデルで断られた、は
  見直しを省くだけ（シーンは適用済みのまま）。**撮影は専用のビュー**
  （`Renderer::snapshot_`、`src/render/RendererSnapshot.cpp`）: views_ に入れない =
  カメラのページの番号をずらさず映像にも映らない、エディタ専用レイヤ（ギズモ）と
  UI は映さない、描画設定はカメラのビューと同じ（TAA だけ切る）。1 枚ごとに
  flushAndWait で待つ同期の読み戻し（毎フレームではなく生成の後に数枚なので）。
  撮った絵は `assets/generated/last_shots/shot1..4.jpg` に残る（毎回上書き。
  last_chat.txt と並べて「LLM が何を見て直したか」を確かめる）。JPEG は
  stb_image_write（`src/autogen/ImageEncode.cpp`、Filament 同梱の stb と衝突しない
  ように STB_IMAGE_WRITE_STATIC）。
- **LLM との往復は `assets/generated/last_chat.txt` に残る**（system / user /
  assistant の全文と、エンジンの検査で見つかった問題。返答のたびに上書き、
  キーは入らない）。「なぜこのシーンになったか」はまずこれを見る。
- **生成モデルのキャッシュ**は `assets/generated/index.json`（キー = 説明文 +
  画風 + refine + モデルの FNV-1a）。同じ説明文は再生成しない（再課金しない）
  ので、指示文にも過去の説明文を最大 40 件載せて再利用を促す。モデルはでき
  た順に目録へ書く（後で全体が失敗しても払った分は残る）。失敗・時間切れ・
  上限超えのモデルは**箱の代役**（頼んだ高さ × geom の半径）に差し替え、
  シーンは必ず完成させる。
- **重なりの後始末**（`SceneLayout`）は決定的な計算: 動く物（固定でもジョイント
  でもない物）だけを、低い物から順に、重なった相手の上面（外接箱）へ載せ
  直す。床の下は床の上へ。横へはずらさない。編集モードは「動かした / 新しい
  物」だけ、追加モードは既存の物を障害物として見る。
- **生成物は `/scene.xml` と同じ文書**なので、気に入らなければ 📄 XML で直す、
  💾 で保存する、がそのまま使える。適用はファイルに書かない。
- **できないこと / 効率の悪いこと**（実装しない判断）: 生成中の LLM 通信の
  中断（キャンセルは今の通信が終わってから効く。Meshy 側で走り始めたタスクは
  止まらず課金される）、生成モデルの凹形状の当たり判定（凸包のまま。器の中に
  物は入らない）、物理的に妥当な配置の保証（外接箱での後始末まで）。操作 AI は
  計測値を見ながらの閉ループ（「100 km/h になったら離す」）はできない: 計画は
  依頼のときに 1 回作り、待つ時間で書く。
- **確認**: 文書層とパイプラインはモックの OpenAI / Meshy サーバーで結合テスト
  済み（修正の往復・生成・リダイレクト付きダウンロード・倍率・重なり・
  キャッシュ・追加モードの改名・Meshy 無しの代役・スレッド経由の適用）。
  履歴は単体テスト（差の行・保存と読み直し・50 件で切る・消す・文章）とモック（履歴が
  user メッセージに入る、エディタカメラ 2 番で cam2 / 名前なし / cam0 を返したときの
  スロットの並べ直し、終わりの知らせ）で確認済み。要約と名指しは単体テスト（載っている・浮いている・めり込み・選択・名指しの印、
  @ の照合 = 日本語名 + 助詞・box1 / box10・メール・無い名前）と、モックで編集モードの
  user メッセージに要約・選択・名指しが入ることを確認済み（ブラウザの照合は Node で
  サーバーと同じ結果）。見た目の見直しも同じモックで確認済み（画像 4 枚が data URL + detail で届く・
  直した全文の適用 → 次の往復で NO_CHANGES・1 回目で NO_CHANGES）。撮影
  （RendererSnapshot.cpp / AutoGenComponent の onRenderUnlocked）は Filament 1.74 の
  ヘッダで構文検査まで = 実機で絵が撮れるかは未確認。エンジン側（AutoGenComponent / main / SceneEdit の `xml.append`）は Chrono /
  Filament の無い環境で書いたので実機でのビルド確認待ち。本物の OpenAI /
  Meshy への接続も未確認。

## Chrono の拘束・物性（`PhysicsWorld::JointSpec` / `BodyOptions`）

Chrono が持っていて WizEngine が使っていなかった機能のうち、既存の
`PhysicsWorld` の口を広げるだけで入るもの（「A」の一群）。文書の定義は
`SceneDocument.h` 冒頭、値の型は `EditorTypes.h`、Chrono への変換は
`SceneInternal.h`（`toJointSpec` / `toBodyOptions`）に 1 か所ずつ。見本は
`assets/scenes/mechanisms.xml`。**遊星歯車の見本は `assets/scenes/planetary_gear.xml`**
（AT のトランスミッションを組む 1 段ぶん。歯数は CAD 図どおり太陽歯車 A 16・遊星歯車
B 22 × 4・内歯車 C 60・遊星キャリヤ D、モジュール 5 mm。太陽 ⇄ 遊星は外歯車、遊星 ⇄
内歯車は `epicyclic` の歯車拘束、遊星はキャリヤに hinge。太陽と内歯車は速度モータ
（制御器 `planetary` がパラメータ `sun_rpm` / `ring_rpm` から指令）、キャリヤが出力で、
ウィリスの式（キャリヤ = (Za × 太陽 + Zc × 内歯車) / (Za + Zc)）の値と並べてスコープに
出す。歯車の形は**インボリュート歯形の .glb**（`samples/planetary_gear/gears.py` が
作る `assets/models/planetary/*.glb`。寸法の唯一の定義もそこ）で見た目だけ = 当たり
判定は無く、回転の関係は拘束が決める。歯の位相は遊星の位置でかみ合うように合わせて
あり、拘束どおりに回る限りかみ合ったまま（断面で重なり 0・すき間 約 0.19 mm を確認）。
geom の無いボディなので慣性は `addFrame` の既定（m / 24）で、動力の流れ（トルク・
クラッチ・ブレーキ）の評価にはまだ向かない。**実機で動作を確認済み**（歯数を CAD 図に
合わせる前の 30 / 18 × 3 / 66 の版で）。

- **ジョイント 16 種**（`JointKind` / `JointType`）。基本 5 種に加えて
  Universal（`ChLinkUniversal`、axis = シャフト）、Cylindrical、Planar
  （axis = 面の法線）、PointLine（axis = 線）、PointPlane、Gear
  （`ChLinkLockGear`、`ratio` と 2 本目のシャフト `anchor2` / `axis2`。
  シャフト座標系はボディローカルへ手計算で直す `worldToBodyLocal`。
  **`epicyclic="true"` = body2 が内歯車**（`SetEpicyclic`。body1 の歯車がその内側で
  かみ合う = 遊星歯車のプラネット ⇄ リングギヤ。ratio は大きさだけが効き、
  回る向きはこれで決まる: 外歯車どうしは逆向き、内歯車は同じ向き。かみ合いの
  関係は 2 本のシャフトを結ぶ線から見た回転で立てるので、キャリアに載って公転する
  プラネットでもそのまま効く。Inspector のジョイント節の「内歯車」、JSON は
  `epicyclic`）、Screw
  （`ChLinkLockScrew`、`pitch` m/回転）、Spring（`ChLinkTSDA`、拘束ではなく
  力。地面側の取り付け点はアンカー、ボディ側は中心）。文書の type 名は
  `weld / hinge / ball / slide / distance / universal / cylindrical / planar /
  pointline / pointplane / gear / screw / spring / bushing / slideuniversal / spline`。歯車とねじはヘッダを
  `__has_include` で見て、無い版では「作らない」で済ませる（Distance と同じ）。
- **直動 + 自在継手（約束 v18、`type="slideuniversal"`）**: axis に沿った並進 1 つと axis に直交する
  2 つの回転が自由で、軸に直交する並進 2 つと axis まわりのねじれを止める。滑る線は body1 と一緒に
  回る（body2 の anchor の点が body1 の軸の線の上を滑る）。並進の位置は「body2 から見た body1 の変位」を
  その軸へ写した長さ（slide と同じ符号、0 = 張った位置）で、`range="lo hi"` は m。モータ・ばね・遊びは無い。
  Chrono は `WizLinkLockMasked(並進 X・Y、回転 Z)` を体の順を入れ替えて張る（ChLinkLock は 1 体目の
  マーカーを 2 体目の座標系で測るので、線を body1 に付けるため。範囲は符号を返して [-hi, -lo]）。
  ねじれは相対の四元数の成分で止めるので、十字軸の自在継手とは大きく傾いたときに違う（等速ジョイント寄り）。
  Multicore（手計算の範囲）では範囲を付けず警告する。
- **曲線に沿うジョイント（約束 v27、`type="spline"`）**: `points="x y z x y z ..."`（ワールド座標、2 点以上）を
  順に通る 3 次の補間曲線（区間ごとのエルミート、点 i の接線 = (1 - tension)(P[i+1] - P[i-1]) / 2、端は外に
  同じ点があるとみなす。`tension` は 0..1、既定 0 = Catmull-Rom）の上に body1 の anchor を保ち、axis を接線に
  揃える。body2 は `world` か固定のボディ（曲線はそこに付く）。自由なのは曲線に沿う並進と接線まわりの回転で、
  `twist="lock"` なら張ったときの横の向き（axis x 世界の +Y）をいつも +Y と直交に保つ（上り下りでも横へ転ばない）。
  モータは `motor="speed"`（target = 曲線に沿う速さ m/s、axis の向きで正、`maxforce` は N）だけ、`range="lo hi"` は
  曲線の端から外へ出られる長さ（m。lo は axis の逆向きの端、hi は axis の向きの端の先）。外部の物理プラグイン専用で、
  組み込みの物理は 1 度警告して張らない。制御器のセンサ `joint:<名前>.pos / vel` は axis への射影のままで、曲線に
  沿った長さではない。
- **掘れる地面（約束 v34、`<terrain deform="true">`）**: `<terrain deform="true" depth="2.5" soil="名前">` の高さ格子を、
  `Feature::DeformableTerrain` を宣言した外部の物理プラグインが持つ「掘れる地面」として張る（`World::setDeformableTerrain`。
  地面の当たりは物理が持ち、自前の接触は張らない）。子の `<digger body="名前" cut="x y z x y z" top="x y z x y z"
  dir="x y z" options="名前=値 ..."/>` でそのボディを掘る道具にする（点はボディの座標。cut = 刃先、top = 受ける面の上の縁、
  dir = 刃が入る向き、options = 物理固有の設定）。物理のパスの後（`Scene::endPhysicsPass`）に高さ（動く土を含めた値）を
  読み戻して描画の格子を差し替え、チャンクを送り直す（`SceneTerrainDeform.cpp`）。`/cam0/scene` の `terrainDeform` に
  地面の高さ（動く土を含めない値、行優先 `j * count + i`、地面のフレーム）・道具ごとの力（separation / deformation / contact、N）・
  かかえる土 `soilMass`・動く土 `looseMass` / `looseCount` が出る。作り直し（Reset）は張ったときの格子から張り直す。
  組み込みの物理は 1 度警告して今までどおり動かない地面にする。
- **1 次元のシャフト網（約束 v35、最上位の `<shafts>`）**: `<shaft name inertia w0>`（回転の 1 自由度。inertia 0 =
  物理の既定）・`<gear a b ratio>`（ω_b = ratio ω_a、負 = 逆回転）・`<jointlink shaft joint>`（軸をヒンジの相対回転に
  結ぶ。joint は `<equality>` の hinge の名前）・`<electricmotor shaft voltage resistance inductance torqueconstant
  emfconstant>`（L di/dt = V − R i − Ke ω、トルク Kt i）。`Feature::ShaftNetwork` を宣言したプラグインへ
  `World::setShaftNetwork` で渡す（`Scene::buildShafts`、buildJoints の最後 = ジョイントを張り直すたび）。
  `/cam0/scene` の `shafts` に軸ごとの `w` / `angle` とモータごとの `current` / `torque` が出る（`SceneShafts.cpp`）。
  AT の Chrono のシャフト網（`addShaftNetwork`）とは別の口（`setPluginShaftNetwork`）で、AT の作り直しに消されない。
  組み込みの物理は 1 度警告して無視する（ジョイントへの接続・電気モータは Core の網に無い）。
  **v36**: `<shaft damping>`（角速度の減衰 1/s、dω/dt = −damping ω。プラグインは軸と世界の間の粘性として
  歯車と一緒に陰に解いてよい）と `<engine shaft table torque throttle>`（トルク表のエンジン: 軸へのトルク =
  throttle × T(rpm)、`table="rpm トルク rpm トルク ..."` は rpm が増える順の折れ線で端の外は端の値、表が無ければ
  `torque` の一定。反トルクは固定のケースへ）。`ShaftEngineDesc` / `ShaftNetworkDesc::engines`。
  **v37**: `<engine targetrpm pgain dgain igain irange>`（回転数の制御器。targetrpm > 0 で有効、刻みの前に
  e = targetrpm − rpm から要るトルク pgain e + dgain (e − 前の刻みの e) + igain clamp(Σ e dt, ±irange) を出し、
  throttle = 要るトルク / T(rpm) を 0〜1 に制限する。throttle= は初めの値）。
  **v38**: `<planetary carrier sun ring k>`（単純遊星: ω_sun + k ω_ring − (1 + k) ω_carrier = 0、角速度の 1 行。
  k = 1 は差動 = carrier が入力、sun・ring が左右の出力で、入力の速度は出力の平均・出力のトルクは等しい。
  Core の AT の網の `ShaftNetworkSpec::Planetary` と同じ式）。`ShaftPlanetaryDesc` / `ShaftNetworkDesc::planetaries`。
  **v39**: `<clutch a b torque viscosity>`（クラッチ: ω_a − ω_b = 0 の角速度の 1 行、b を省くと固定のケース =
  ブレーキ。torque="時刻 上限 ..." で |τ| ≤ 上限（乾式: 上限より小さい間は付いて回り、超えると滑る）、
  viscosity="時刻 c ..." で τ = c (ω_a − ω_b) の柔らかい行（粘性、c = 0 は伝えない）。どちらも折れ線で端の外は
  端の値、省くと上限なし / 固い。時刻は網を張ってからの秒）。`ShaftClutchDesc` / `ShaftNetworkDesc::clutches`。
  **v40**: `<gear a b ratio ratios>`（変速機: ratios="時刻 比 ..." でその時刻から比を切り替える階段。最初の時刻より
  前は ratio、時刻は網を張ってからの秒。刻みの初めの時刻で引き、比が変わる刻みで角速度は拘束の撃力で新しい比へ
  飛ぶ）。`ShaftGearDesc::ratioTime / ratioValue / ratioCount`。Core の AT の網は読まない。
  **v47**: `<torqueconverter pump turbine geometry efficiency density diameter>`（トルクコンバータ: 流体で 2 本の軸を
  つなぐ。速度比 ν = ω_turbine / ω_pump、ポンプへの反トルク M_p = geometry(ν) density diameter^5 ω_pump |ω_pump|、
  タービンへ M_t = efficiency(ν) M_p（efficiency はトルクの倍率で、ν が小さいほど大きく 1 で 0 になるのがふつう）。
  geometry= / efficiency= は「速度比 値 ...」の折れ線（2 組以上、速度比は増える順、端の外は端の 2 点の直線）、
  density の既定 890 kg/m^3、diameter は必須。刻みの前の角速度で計算して陽に掛ける。ロックアップは無い）。
  `ShaftTorqueConverterDesc` / `ShaftNetworkDesc::torqueConverters`。Core の AT の網の Converter とは別。
  **v48**: 油圧の網。`<shafts tankpressure>` の子に `<hydraulicnode name compliance pressure>`（圧力を 1 つ持つ接合点。
  compliance = 溜まる体積 / 圧力 m^3/Pa、既定 1e-10）・`<pipe name from to length diameter density viscosity flow>`
  （流量を持つ管。流体の慣性 ρL/A と層流の抵抗 R = 128 ρν L / (π d^4)、ν は動粘度、既定 密度 800・ν 1e-5、flow は初めの
  流量で from → to が正）・`<pump name shaft from to displacement>`（軸で回すポンプ: 流量 displacement ω、軸へ
  −displacement (P_to − P_from)）。from / to の `tank` はタンク（圧力 tankpressure で一定、既定 0、pump の from の既定）。
  式は節点 compliance dP/dt = Σ入 − Σ出、パイプ (ρL/A) dQ/dt = P_from − P_to − R Q。キャビテーションは扱わない（負圧も出る）。
  /scene の `shafts.hydraulics` に nodes（pressure）・pipes（flow）・pumps（flow・torque）。軸の無い油圧だけの網も張れる。
  `HydraulicNodeDesc` / `HydraulicPipeDesc` / `HydraulicPumpDesc`、`World::hydraulicState`。Core の網は読まない。
  **v49**: 油圧のシリンダ・流量を抑えるパイプ・リリーフ弁。`<cylinder name joint in out areain areaout>`（直動ジョイント
  joint の 2 つの部屋を節点 in / out に結ぶ。body1 が body2 に対して axis の正へ動く速さ v で節点 in から areain v が出て、
  節点 out へ areaout v が入る。ジョイントの向きの力 P_in areain − P_out areaout を body1 に +、body2 に −。モータの付いた
  ジョイントには付けられない）・`<pipe maxflow pumping>`（maxflow > 0 で |Q| <= maxflow、pumping="true" で必要なだけ
  圧力を足して Q = maxflow に保つ = 定流量の弁・流れの源）・`<reliefvalve name node to cracking fullopen area drains length
  density viscosity>`（節点 node から to（既定 tank）へ drains 本（既定 6）の逃がし道。k 本目は圧力差が
  cracking + k (fullopen − cracking) / (drains − 1) を超えている間だけ開く面積 area / drains・長さ length（既定 0.1）の
  層流のパイプで、Q >= 0）。/scene の `shafts.hydraulics` に cylinders（force・velocity）・reliefvalves（flow・open）。
  `HydraulicCylinderDesc` / `HydraulicReliefValveDesc`、`World::hydraulicDeviceState`。
  **v50**: スプール弁 `<spoolvalve name ports="a b c ..."><stage time links="a b, c d"/>...</spoolvalve>`（口 = 節点の名前、
  tank は不可）。段は time（シミュレーションの時刻 s、増える順）から次の段まで効き、links の「,」で区切った組ごとに
  口どうしがつながって 1 つの圧力を持つ（損失・慣性の無い合流。体積を保つので、つないだ刻みの圧力は柔らかさで重みを
  付けた平均）。組に入らない口・最初の段より前はすべて閉じる（その節点へ入るパイプは行き止まり）。切り替えは刻みの
  始めの時刻で決める。/scene には出さない（段は文書と時刻で決まる）。`HydraulicSpoolValveDesc`。
  **v51**: 燃焼エンジン `<combustionengine shaft displacement maxtorque maxtorquerpm idlerpm maxrpm friction airfuel
  heatvalue volumetric volumetriccurve idleangle maxangle revolutions throttle>`（平均値エンジンモデル: 吸気の圧力 p の
  微分方程式 dp/dt = R T_im / V_im (絞りを通る流量 − シリンダへ入る流量) と、軸へのトルク = 図示トルク − 摩擦
  （friction="cfr0 cfr1 cfr2" の平均有効圧 bar、既定 0.97 0.15 0.05）− ポンプ損失。絞りの開き = idleangle（既定 10 度）
  + throttle (maxangle（既定 90）− idleangle) で、スロットル 0 でも閉じ切らない = アイドルとエンジンブレーキが式から出る。
  throttle= は「時刻 値 ...」の折れ線（0〜1、空なら 0）。公開しない絞りの最大面積と熱効率は「スロットル 0・負荷なしで
  idlerpm に釣り合う」「全開・maxtorquerpm で maxtorque」の 2 条件で決める。体積効率は volumetric（既定 0.92）を頂点に
  maxtorquerpm で最大の 2 次式（曲がり volumetriccurve、既定 0.9）。rpm > maxrpm（> 0）で止まる。p の初めはアイドルの
  釣り合い、軸の初めの速さは `<shaft w0>`。式の全部は `ShaftCombustionEngineDesc` のコメント。/scene には軸の w だけ）。
  **v52**: 部品へ実行中に値を書く。`<gear>` `<clutch>` `<combustionengine>` に任意の `name` を付け、制御器から
  `shaft:<部品>.ratio`（歯車の比 ω_b = ratio ω_a）・`shaft:<部品>.torque`（クラッチの伝えるトルクの上限 N m。b の無い
  クラッチ = ブレーキ）・`shaft:<部品>.throttle`（燃焼エンジン、0〜1）を書く。書いた値は次の刻みから、書き直すか網を
  張り直すまで文書の時刻表（ratios / torque / throttle）に代わる（制御器は毎刻み渡す）。センサ `shaft:<軸>.w angle` は
  直前の刻みの軸の角速度・回転角。車速で変速・クラッチ・ブレーキを切り替える状態機械を式で書ける。
  `World::setShaftInput(ShaftInput, index, value)`（index は setShaftNetwork の配列の並び）。Core は網を張らないので効かない。
- **向きで違う円錐の摩擦（約束 v53）**: `<geom frictionmodel="cone" friction2>` は、1 本目の軸（`frictiondir`）に μ・
  2 本目に friction2 の楕円の円錐（`(f1/μ)^2 + (f2/friction2)^2 <= N^2`）。frictionmodel を書かない friction2 は今までどおり
  2 軸の箱（v29 の意味）。円錐で 2 本の係数を持たないプラグインは `supports(Feature::AnisotropicCone)` に false を返して箱へ
  倒し、Charon は 1 度警告する。組み込みの物理は向きで違う摩擦そのものを持たない（今までどおり警告して無視）。
- **点列を通る縄（約束 v33、`type="rope"`）**: `points="x y z x y z ..."`（ワールド座標、2 点以上）を順に通る 1 本の
  縄。`via="world body1 body1 world"` で点ごとの持ち主（`world` = 世界に固定、`body1` / `body2` = そのボディに付いて
  一緒に動く。足りない点は world）を書く。縄は区間の長さの和が `distance`（0 = 張ったときの和）を超えないように
  引くだけ（たるむ・押さない）。途中の点はアイ / 滑車で、縄は摩擦なしで滑る = 張力はどの区間でも同じ。
  縄の質量・太さ・当たりは無い。反力（`/cam0/scene` の joints・`joint:<名前>` の力）は張力 N。`compliance` の 1 つ目は
  縄の伸びの柔らかさ (m/N)。モータ・range は無い。外部の物理プラグイン専用（`JointKind::Rope`、`JointDesc` の
  `points` / `pointCount` / `pointOwners`）で、組み込みの物理は 1 度警告して張らない。ジョイントの線は点列を
  順に結ぶ（ボディの点はそのボディの中心で近似して描く）。
- **折れ線に沿う面の速度（約束 v28、`<geom surfpath surfspeed>`）**: `surfpath="x y z x y z ..."`（ボディの座標、
  2 点以上）を順につないだ折れ線を経路とし、接触点に一番近い線分（3 次元の距離、同じ距離なら番号の小さいほう）の
  向き x `surfspeed`（m/s、負 = 逆向き）をその点の面の速度にする（曲がる・折り返すコンベア、長円の履帯）。
  線分の間の向きはぼかさない。閉じた輪は最初の点を最後にもう一度書く。2 点以上ある間は `surfvel` の代わりに効く。
  角の外側（一番近いのが 2 本の線分の共有する点 v）では、接触点が v より経路の先（`(p - v)・(前の向き + 次の向き) > 0`）
  なら次の線分の向き、そうでなければ前の線分の向き（角を回り損ねた物が前の向きのまま外へ運ばれ続けない）。
  効き方（接平面の成分だけ・摩擦で運ぶ）は `surfvel` と同じ。外部の物理プラグインだけが効かせ、組み込みの物理は
  1 度警告して無視する。速さを実行中に変える制御器の口は無い（エディタで geom を直すと呼び直す）。
- **回転の面の速度（約束 v31、`<geom surfspin surfcenter surfradius>`）**: 面が `surfspin="wx wy wz"`（度毎秒、
  ボディの座標）で `surfcenter`（ボディの座標 m、既定 0）を通る軸まわりに回っているとして、接触点 p の面の速度を
  `surfspin x (p - surfcenter)`（rad/s に直して）にする（回る円盤・ターンテーブル・曲がりコンベアの扇形）。
  `surfradius`（m、> 0）があれば、軸からの距離がそれ以上の点は 0。`surfspin` が零でない間は `surfvel` の代わりに効き、
  `surfpath` があればそちらが先（読み込みで警告）。効き方は `surfvel` と同じ。外部の物理プラグインだけが効かせ、
  組み込みの物理は 1 度警告して無視する。ボディは回らない（回るのは面の速度だけ）。
- **距離ジョイントの端点と縄（約束 v16）**: `<joint type="distance" anchor=".." anchor2="..">` で
  端点を body1 の上の anchor・body2 の上の anchor2（ワールド座標、張る瞬間の姿勢で固定）にする
  （anchor2 が無ければ今までどおり中心どうし。body2="world" なら anchor2 はワールドの点）。
  `range="lo hi"` は「距離 - 保つ長さ」(m) の幅で、`range="-1000 0"` のように上限 0・下限が長さ以下
  なら縄（短くはなれるが長くはなれない）。組み込みの物理は `ChLinkDistance` の片側の mode
  （UNILATERAL_MAXDISTANCE、下限 0・上限 1e4 以上なら MINDISTANCE）で、他の幅は固いまま警告。
- **可動範囲 `range="lo hi"`**（hinge / cylindrical は度、slide は m、screw は軸方向の m = 約束 v54 で外部の物理プラグインだけ。
  `ChLinkLock::LimitRz()` / `LimitZ()`）。**モータ `motor="speed|position|
  force" target=".."`**（hinge / slide のみ。screw は speed だけ = 回転 deg/s と maxforce N·m、約束 v54 で外部の物理プラグインだけ。`ChLinkMotorRotationSpeed /
  Angle / Torque`、`ChLinkMotorLinearSpeed / Position / Force`。拘束ごと
  置き換わるので Chrono では range と併用できない = 文書には両方残し、物理の側
  （`Joints::add`）が警告して範囲を捨てる。外部の物理プラグインには両方渡す
  （`JointDesc::limited` とモータが同時に立つ。掛けられるプラグインは両方掛ける）。
  目標値は `ChFunctionConst` で持ち、`setJointMotorTarget` が実行中に
  書き換える = イベントの `setMotor`）。**ばね `stiffness damping`**
  （spring 種類は 2 点間、hinge は `ChLinkRSDA` を拘束に添える、slide は
  中心間の TSDA）。**破断 `breakforce`**（`step()` の末尾 `Joints::checkBreaks`
  が `GetReaction2()` の力の大きさを見て `RemoveLink`。外れた番号は
  `takeBrokenJoints()` → Scene が文書の番号に直して `onJointBreak`
  トリガーへ。線も消える）。`breakmode="lateral"`（JSON の breakLateral、約束 v12）は
  反力から軸（axis を body2 と一緒に回した向き）の成分を除いた大きさで比べる（ヒンジが軸の
  向きに重さを支えたまま、横へ引きはがす力で切れる）。Chrono で分けられるのは拘束リンクの
  反力だけ（`linkReactionWorld` = GetFrame2Abs で回した GetReaction2）で、手計算・柔らかい
  Fixed・ばね・ブッシュは全体の大きさのまま（1 度警告）。
- **拘束の柔らかさ**（`<joint compliance="並進 回転" compliancedamping="時定数">`。m/N・rad/(N·m)・s、
  1 つだけなら両方に同じ値、書かない = 既定。柔らかさの上限 1、時定数の上限 1000 s）。止めている向きを力に
  比例して譲らせる。外部の物理プラグインへそのまま渡す。Chrono（core）では **Fixed だけ**効く: 柔らかい向きを
  拘束から外し（並進だけ柔らかい = ChLinkLockAlign、回転だけ = ChLinkLockSpherical、両方 = ChLinkLockFree）、
  リンクの ForceX.. / ForceRx..（ばね定数 1/柔らかさ、減衰係数 = ばね定数 x 時定数の線形ダンパ）で引き戻す。
  力は陽に入る（BB ソルバのまま使える代わりに、周期が刻みの数倍より短い固さでは振動が育つ）。反力はばねの力も
  含み、破断も効く。他の種類と Multicore は固いまま（1 度だけ LOGW）。柔らかさ 0 = 固い。
  **軸の向きだけ別の柔らかさ**（`axiscompliance="並進 回転"`、約束 v13 の `linComplianceAxial / rotComplianceAxial`）:
  axis に沿った並進と axis まわりの回転に compliance= の代わりに掛ける（負・書かない = compliance= と同じ、
  1 つだけなら並進だけ）。軸に垂直な 2 向きは compliance= のまま。例: ヒンジの軸方向だけ固く横へは柔らかい
  （`compliance="1e-3 1e-3" axiscompliance="0"`）、ロックの 1 自由度だけ柔らかい（`compliance="1e-10" axiscompliance="-1 2e-7"`）。
  減衰の時定数は柔らかさを書いた向きへ。Chrono の Fixed では 6 つの向きを個別に外せるリンク（Joints.cpp の
  WizLinkLockMasked、Z = axis）にして、柔らかい向き（正の値）だけをばねで引き戻す。
- **モータの力の上限**（`<joint motor="speed|position" target=".." maxforce="..">`。回転は N·m、直動は N、
  0 = 力を出さない = 自由に動く、書かない = 上限なし）。目標に届くのに要る力が上限を超えると、モータは上限の
  力で押すだけになる。外部の物理プラグインへそのまま渡す。Chrono のモータは拘束型で上限を持たず無制限のまま
  （1 度だけ LOGW）。
- **モータの柔らかさ**（`<joint motor="speed|position" motorcompliance="..">`、約束 v32 の motorCompliance）。
  モータが出す力 1 あたりに目標から外れてよい量（speed は m/s / N・rad/s / N·m、position は m / N・rad / N·m）。
  書かない = エンジンの既定、0 = エンジンが許すかぎり固く。力の上限ちょうどで重さを支えるブレーキで、既定の
  柔らかさによる這い（速さ = 柔らかさ x 力）を消すのに使う。外部の物理プラグインへ渡す。Chrono は 1 度 LOGW して無視。
- **ジョイントの解き方の希望**（`<joint solve="direct|iterative|both">`、約束 v41 の `JointDesc::solve`、
  並びは `FrictionSolve` と同じ。書かない = エンジン任せ、both = 直接法で解いた上で反復法の接触・摩擦の解きにも
  加える）。長い鎖（柔らかい weld の木・梁）を接触で支えるとき、接触の摩擦を反復法で解くエンジンでは、鎖を
  直接法だけで解くと摩擦が鎖を支えきれず根元が滑ることがある。外部の物理プラグインへ渡すだけで、組み込みの
  物理は使わない（JSON は `solve` = 0〜3）。
- **戻したら今の姿勢でつなぐ**（`<joint capture="true">`、約束 v44 の `JointDesc::captureOnEnable`、JSON は `capture`）:
  `enabled="false"` で始めたジョイントを制御器の `joint:<名前>.enabled` などで戻すとき、張ったときの 2 体の相対の
  姿勢へ引き戻さず、戻した時の相対の姿勢を保つようにつなぐ（つなぐ点は body1 側の張ったときの点のまま）。
  触れたらつかむ吸着のグリッパ（つかむ瞬間の相手の位置が前もって分からない）に使う。外部の物理プラグインへ
  渡すだけで、組み込みの物理には無い（1 度警告して、張ったときの姿勢で戻す）。
- **実行中にキネマティックに固める**（制御器のアクチュエータ `body:<名前>.kinematic`、約束 v56）: 0.5 をまたいで 1 にした
  刻みに速度 0 を書いてから `setBodyKinematic(true)` にし、その場に固める（力・接触では動かず、動く物を押し返す）。
  0 にすると力で動く物へ戻す（速度 0 から）。組み込みの物理（固定 + 速度）も外部の物理プラグインも同じ口。
- **接触の粘りの効く距離 `<geom cohesiondist>`**（約束 v56、m。`cohesion` の力と組で `World::setBodyCohesion` に
  渡す。任意の機能 `Feature::Cohesion`、持たないプラグインは 1 度警告）。組み込みの物理には距離の欄が無いので、
  力だけ使って 1 度警告する。
- **三角メッシュの大きさを実行中に変える**（制御器のアクチュエータ `body:<名前>.meshscale`、約束 v45 の
  `World::scaleTriangleMesh`）: `<geom type="mesh" collision="trimesh">` の物の当たりの形を、作ったときの頂点の
  その倍率（ボディの原点まわり、0 以下は無視）に置き換える。密度を保つ（質量は倍率の 3 乗、重心のずれは倍率倍、
  慣性は形から決め直す）。速度は変えず、大きくなって床にめり込んだぶんは接触が押し返す。見た目も同じ倍率で描く
  （`GameObject::meshScale`）。同じ値は渡し直さない。外部の物理プラグインへ渡すだけで、組み込みの物理には無い
  （1 度警告して形を変えない）。膨らんだり縮んだりする物（呼吸する袋・形の変わる道具）に使う。
- **触れたら外す**（`<joint release="<名前>:<名前>">`、約束 v42 の `World::addContactRelease` / `clearContactReleases`、
  JSON は `release`）: 2 つの組（オブジェクトの name、その名前の物が無ければ名前がその文字で始まる物の全部。制御器の
  touching と同じ決め方）の接触が初めて見つかった刻みに、その刻みの解く前にジョイントを外す（`setJointEnabled(false)` と
  同じ状態、1 回だけ）。同じ文字のジョイントは 1 つの決まりにまとめる（`Scene::buildContactReleases`、`buildJoints` の
  たびに張り直す）。制御器の `contact:..touching` → `joint:..enabled` は 1 刻み遅れる（触れた刻みは外す前の拘束で解く）ので、
  止めておいた物を触れたら動かす場面に使う。組み込みの物理は Chrono の接触を足すときのコールバック
  （`ChContactContainer::AddContactCallback`、衝突判定の後・Setup の前）で外す。Multicore は step の後に接触の組を見て
  外す（1 刻み遅れる、1 度警告）。外した刻みの時刻を `contact release: ... at t` のログに出す。
  **触れたら動かす**（約束 v43、`<body kinematic="true" release="<名前>:<名前>">`、JSON は body の `release`）:
  同じ文字の release を持つキネマティックのボディも同じ決まりに入り、その刻みの解く前に動く物へ戻す
  （`setBodyKinematic(false)` と同じ、速度は引き継ぐ）。当てられるまで動かない物（留めた木など）を世界への
  ジョイントで留めると相手を押し退ける固さが変わるので、キネマティックで留めて触れたら戻す。開始・Reset で
  キネマティックに戻る（`restoreAuthoredPoses`）。ジョイントだけ・ボディだけの決まりでもよい。
- **自在継手のモータ**（`<joint type="universal" motor="speed|position" target="1 本目 2 本目">`。deg/s・deg、
  1 つだけなら 2 本とも同じ、force は無い）。十字軸はジョイントのフレーム（Z を axis へ最短の回転で向けたもの、
  張ったときの姿勢）の X（1 本目、body1 に付く）と Y（2 本目、body2 に付く）で、符号はヒンジと同じ
  「body2 から見た body1」。maxforce= は 2 本に同じ上限。外部の物理プラグインへ渡す（約束 v15 の motorTarget2）。
  Chrono の ChLinkUniversal にはモータが無く、自由な自在継手のまま（1 度だけ LOGW）。
- **拘束の遊び**（`<joint slack="並進 回転">`。m・度、1 つだけなら並進だけ、書かない = 遊びなし）。weld / hinge /
  slide / cylindrical が止めている向きを、張った姿勢から ±この量までは自由に動かし、超えたところで止める。
  外部の物理プラグインへ渡す（回転は rad に直して）。Chrono（core）は遊びのある向きを拘束から外し、ChLinkLock の
  片側拘束の可動範囲（LimitX.. / LimitRx.. = [-遊び, +遊び]）で止める（`Joints.cpp` の slackDone）。並進は body1 に
  付いたリンク座標系で測る（Chrono へは body1 を 2 体目として渡す = body1 が傾くと遊びの向きも傾き、直動・円筒の
  自由な軸も body1 に付く。外部の物理プラグインの測り方に合わせた）、回転は相対の
  四元数の成分と sin(遊び/2) を比べる（小さい角向け。ヒンジが大きく回ると傾きの遊びがずれる）。モータ・可動範囲・
  柔らかさ・ばねと一緒のとき、Multicore、他の種類は遊びなし（1 度だけ LOGW）。
- **球ジョイントのコーン制限とねじれの範囲**（`<joint type="ball" cone="半角 1 半角 2" range="lo hi">`。度、cone が 1 つなら
  円のコーン）。フレーム（Z を axis へ最短で回したもの、張ったときの姿勢で両体に付く）で、body1 の Z が body2 の Z を
  中心の楕円のコーンに収まる。半角 1 = フレームの X へ倒れる向き、半角 2 = Y へ倒れる向き（0 < 角 < 90）。ball の
  range は body1 の Z まわりのねじれ（「body2 から見た body1」が右ねじで正）。外部の物理プラグインへ rad で渡す
  （約束 v19 の coneAngle1 / coneAngle2 と、Spherical の limited / limitLo / limitHi）。Chrono（core）は
  ChLinkLockSpherical の LimitRy（半角 1）・LimitRx（半角 2）・LimitRz（ねじれ）= 四元数の成分と sin(角/2) を比べる
  箱の形の近似（斜めへはコーンより多く倒れる）。Multicore は掛けない（LOGW）。
- **ジョイントの摩擦**（`<joint friction="係数" conefriction="係数">`、hinge / slide / cylindrical / ball）。
  拘束していない自由度に、動きと逆向きのクーロンの摩擦を掛ける: 上限 = 係数 x |ジョイントが位置を保つ反力|
  （回転の自由度はトルクの上限なので、係数は軸の半径を含む長さ m として読む。ball は回転の 3 自由度それぞれ）。
  conefriction は ball のコーンの縁に当たっている間だけ、縁に沿う動きと axis まわりの回転に効く。外部の物理
  プラグインへそのまま渡す（約束 v20 の friction / coneFriction）。Chrono（core）には無く、1 度 LOGW して無視。
- **反力の計測**（`jointReaction`。ばねはばね力）。Scene が毎ステップ
  `jointStats_`（poseMutex_ の下）へ写し、`/scene` の joints[] に `force /
  torque / broken`、UI の一覧に出る。モータの出力トルクもこれ。
- **ボディごとの接触物性 `<geom friction restitution rolling cohesion>`**
  （`SurfaceDesc`、負 = シーン設定に従う = 書かない）。指定のあるボディだけ
  専用の `ChContactMaterialNSC` を持ち（`materialFor`）、シーン設定の変更は
  「シーン任せ」の欄に追従する（`setSurfaceMaterial` が再解決）。共有材質の
  ボディを実行中に専用へ変えるのは形状に焼き込まれていて無理なので、
  `setBodySurface` が false を返し Scene が `physDirty` で作り直す。
  **合成方式 `<option combine="min|average|max">`**（`CombineStrategy`。
  Chrono の `ChContactMaterialCompositionStrategy` の仮想関数を上書き。
  `override` は付けない - 版によって無い関数があるため）。
- **衝突レイヤ `<geom layer="0..7" nocollide="1 3">`**（Chrono の衝突
  ファミリ。剛体が 0〜7、**ソフトボディの粒子は 8〜15**（以前の 1〜14 から
  移した）。Bullet は片側が拒めば当たらないので片方に書けば足りる。変更は
  衝突モデルの作り直し = `physDirty`）。当たらない相手とは接触も生まれない
  ので衝突トリガーも鳴らない。
- **接触の力と法線**（`activeContacts()`。`ReportContactCallback` の
  react_forces と plane_coord の X 軸。`activeContactPairs()` はここから
  導出）。`onCollision` ノードの `minforce`（value）と `normal`（vec =
  対象から相手へ向く法線と 60° 以内。零 = 問わない）がこれで絞る。vec の
  既定 (0,5,0) は impulse 用なので、`clampNode` が衝突ノードでは零へ倒す。
- **重力 3 成分 `<option gravity="x y z">`**（`SimSettings::gravityX / Z`、
  `setGravity`）と**ボディ別の重力オフ `<geom gravity="false">`**
  （`SetUseGravity` / `SetNoGravity` を SFINAE。Multicore は自前の積分で
  効かない版がある）。
- **重力場 `<option gravityfield="uniform|point|linear" gravitycenter="x y z"
  gravitystrength>`**（`SimSettings::gravityField` ほか、`PhysicsWorld::setGravityField`）。
  point = 中心へ向かう大きさ strength（m/s^2、距離によらない）、linear = 加速度
  -strength x (重心 - 中心)。場があるあいだ一様な重力は掛けない。Chrono は
  `GravityOverride::cancel` が毎ステップ速度に (場 - 一様な重力) x dt を足す（系の一様な
  重力は残す = 作り直しで当て直されても崩れない）。エディタの画面には欄が無い（文書と JSON だけ）。
  **制御器から中心・強さを動かせる**: 信号 `gravity:cx cy cz strength`（センサも同じ名前）。
  書いている間だけ文書の値より勝ち、やめると文書の値へ戻る（空気と同じ。保存しない）。
  種類は文書のまま（一様な重力のシーンで書くと 1 度警告して無視）。`Scene::setGravityOverride` が
  前に物理へ渡した値と比べ、変わったステップだけ `PhysicsWorld::setGravityField` を呼ぶ
  （外部プラグインへも毎ステップ届く）。
- **積分器 `<option integrator="euler|projected|implicit|trapezoidal">`**
  （NSC で組める 4 つだけ。HHT / Newmark は滑らかな系向け）と**ソルバ
  `solver="bb|apgd|psor|jacobi|minres"`**。どちらも Core のみ（Multicore は
  `setIntegrator` / `setSolver` が false を返し、既定以外を頼まれたときだけ
  1 回警告）。ソルバを替えたあとに反復回数を入れ直す順序に注意。
- **初速 `<geom velocity="x y z" angvel="x y z">`**（m/s, deg/s。
  `restoreAuthoredPoses` が置き直しの直後に `setBodyVelocity`。Reset でも
  同じ）と**イベントの `setVelocity`**（vec、value = 1 で加算）。
- **円柱部品の当たり判定**（`ExtraShape::cylinder`、`ChCollisionShapeCylinder`。
  Chrono の円柱は Z 軸なので部品の X 軸へ回す。固定の持ち主では 1 部品だけ
  の `addFrame` にする - 単独の円柱ボディの口は無い）と**三角メッシュの
  当たり判定 `<geom type="mesh" collision="trimesh">`**（`ShapeKind::Trimesh`
  は当たり判定だけの値。`ChCollisionShapeTriangleMesh`、`MeshCollision` の
  `loadCollisionTriangles`。凹形状の器・トンネル用で**固定の物に向く**。
  無い版・読めない場合は凸包へ倒す）。車輪のレイ（VehicleComponent）は
  円柱部品には当たらない（箱 / 球のみ、従来どおり）。
- **ジョイントの番号参照**（`onJointBreak` / `setMotor` の target、
  `NodeTargetKind::Joint`）。ジョイントを消したら `pruneJointNodes` が
  そのノードを消し、後ろの番号を 1 つ前へずらす。保存では端点の消えた
  ジョイントが落ちるので `jointRemap` で付け替える。
- **ブラウザ側**: Inspector の「物性」節（摩擦・反発・転がり・粘着・レイヤ・
  当てないレイヤ・重力・初速）、ジョイント節の追加行（`renderJointForm` が
  種類に合う行だけ出す。一覧の行クリックでフォームへ読込、✎ で
  `edit.joint.set`）、World タブの重力 X/Z・積分器・ソルバ・合成。
  コマンドは edit.set の新キー（surface / layer / nocollide / gravity /
  velocity / angularVelocity）、edit.joint.add の追加キー、edit.joint.set。
- **Multicore バックエンドでの扱い**（ソフトボディや大量の剛体のシーンで自動的に選ばれる系。下の「バックエンドの自動切替」）。
  Chrono::Multicore は自前の積分で、リンクが `IntLoadResidual_F` で足す力
  （`ChLinkTSDA` / `ChLinkRSDA` / トルク・力モータ）を拾わず、速度モータ
  （`ChLinkMotor*Speed`）は専用の一覧に登録されて `RemoveLink` で外れない
  （停止 → 再開で解放済みのポインタを触る）。そのため Multicore では
  **ばねとトルク / 力モータを手計算の力積**（`JointRec::Manual`、
  `Joints::applyManual` を `DoStepDynamics` の前に。ソフトボディのばねと
  同じ流儀）にし、**速度モータは角度 / 位置モータ + ランプ関数**
  （`ChFunctionRamp`、傾き = 速度。目標変更は今の角度から引き直す）で
  作る。Core では Chrono のリンクをそのまま使う。**可動範囲も Multicore は
  手計算**: Chrono の `ChLinkLimit`（片側拘束）は Multicore で範囲に
  当たった瞬間に系全体が NaN になった（実機で確認: 初速付きの振り子が
  ±60° に達する step 7 で全ジョイントの反力が NaN）。そちらでは接触と
  同じ速度レベルの力積（範囲を超えて進む相対角速度 / 速度だけを打ち消し、
  めり込みは 1 ステップ 20% で押し戻す）にする。Core は `ChLinkLimit`。
- **破断は `RemoveLink` ではなく `SetDisabled`**（`Joints::checkBreaks`）。走行中に
  リンクを外して `Setup()` を呼ぶと Multicore のデータマネージャが崩れ、
  拘束の付いた物が全部 NaN になった（実機で確認: 1 ステップ目に距離拘束が
  325 N を返して破断 → 5 ステップ後に全 NaN）。無効化したリンクは停止時の
  `removeAllJoints` がまとめて外す。開始直後 10 ステップは反力が収束途中で
  跳ねるので破断を見ない（`kWarmupSteps`）。
- **ボディ別の重力オフは手計算**。Chrono 9.0 には `SetNoGravity` /
  `SetUseGravity` が無い（SFINAE が両方落ちた）ので、`step()` が重力ぶんの
  速度を毎ステップ打ち消す（両バックエンド共通）。
- **衝突ファミリは `AddBody` の前に付ける**（`prepareBody`）。登録後に
  `SetFamily` すると Bullet はモデルを Remove / Add し直し、Multicore の
  衝突系は Remove が未実装で例外を投げる（ソフトボディの粒子が先に
  この順序だった理由）。
- **物理スレッドは例外を捕まえる**（main.cpp の `guarded`）。Chrono の
  例外はそれまでプロセスごと落として原因が残らなかった。捕まえたら
  `LOGE` とステータスに理由を出してエディタへ戻し、**通算 3 回**で物理を
  止めて描画だけ続ける（回数は成功しても戻らず、止まった後は編集も読込も
  処理しない = 再起動が要る）。包んであるのは編集の適用（`applyPendingEdits`）・
  エディタの更新（`stepEditor`）・Reset・ステップ・パスの終わり（`endPhysicsPass`）。
  「シミュレート開始で落ちる」の切り分けはまずコンソールのこの行を見る。
  **型の違う値を持った編集操作は回数に数えない**: `applyPendingEdits` が Op を
  1 件ずつ受け、nlohmann の型違いの例外はその Op だけ捨てて LOGW とステータスに
  出す（以前は `edit.set {"mass":"x"}` を 3 通送るだけで物理が止まった）。
- **実機で確認済み（Windows / Multicore、`mechanisms.xml`）**: モータ付きの
  腕・可動範囲付きの振り子・ばね・歯車・破断・材質違い・レイヤ・初速・
  無重力が動く。上の Multicore 向けの手計算（ばね / トルクモータ /
  可動範囲）・`SetDisabled` 方式の破断・重力オフの手計算は、その確認の
  過程で NaN と例外の原因を潰して辿り着いた形。**Core バックエンドの
  Chrono リンク経路**（`ChLinkTSDA` / `ChLinkRSDA` / `ChLinkLimit` /
  `ChLinkMotor*Speed`）は実機で未検証（Core を既定にしてから見つかったのは
  スリープの計時の問題だけ - 上の PhysicsWorld の項）。文書層は `g++ -fsyntax-only` と
  往復テストで通している。
- **診断ログ**（`PhysicsWorld::step`）: シミュレート開始の 2 ステップ目と
  1 秒後に `diag step ...`（バックエンド・ボディ数・リンク数・接触数）、
  最初の 2 秒で NaN を検出したらジョイントごとの反力の有限性を `LOGE`。
  `joint #N: ...` は生成ごと。「拘束の付いた物が消える」はまずこれを見る。

## Chrono の B 群（FEA ケーブル・荷重・直接法・SMC・モーダル・取込）と バックエンドの自動切替

Chrono の「中規模」の機能（新モジュールのリンクか設計変更が要るもの。
車両 Chrono::Vehicle は自前実装があるので対象外）。**バックエンドは Scene が
文書の中身から自動で選ぶ**（`Scene::requiredBackend` / `syncBackend` /
`rebuildPhysicsWorld`）: ①Multicore が扱えない機能を使っていれば Core、
②無くてソフトボディがあるかボディが `physics.multicoreMinBodies`（config.json、既定 200、
粒子と collide 部品も数える）以上なら Multicore、③どちらでもなければ
`physics.backend`（既定 **Core**）。値は `SceneSystemConfig`（Scene が持つ `sys_`）。見本は `assets/scenes/flexible.xml`。

- **なぜ Core が既定か**。Core（`ChSystemNSC` + Bullet）は Chrono の全機能が
  そのまま使え（B 群は全部 Core 専用、A 群のばね / トルクモータ / 可動範囲も
  Chrono のリンクをそのまま）、スリープが効き、数十個の剛体なら Multicore より
  速いか同等（Multicore は OpenMP のスレッド起動と Blaze の行列組み立てが
  毎ステップ固定費で乗る）。Multicore が勝つのは接触が大量に立つ場面 =
  ソフトボディ（1 個で最大 512 粒子）と数百個以上の剛体なので、その 2 条件で
  だけ選ぶ。**Core も一部は並列**: `SetNumThreads(solver, collision, FEA)` の
  3 つ全部に `--physics-threads` を渡していて、Bullet の衝突判定・FEA の内力と
  ヤコビアン（ケーブル）・Eigen（admm の内側の直接法）はスレッドを使う。
  NSC の接触ソルバ（bb / apgd）自体は Core では逐次。「互いに干渉しない
  群ごとに別スレッド」（島分割）は Chrono の系を複数持つ設計になり、島は
  動的（あとで落ちてきて触れる）なので今は持たない。
- **規模の判定はオブジェクトの増減では呼ばない**。シミュレート中に系を作り
  直すと全部が設計値の姿勢へ戻るので、ソフトボディを足した・箱が 200 個を
  超えたぶんは**次のシミュレート開始**で Multicore になる（`enterMode`）。
  Core 専用の機能の増減（ケーブル・ブッシュ・荷重・edit.sim）は従来どおり
  その場で切り替える。

- **自動切替の仕組み**。`PhysicsWorld::recreate(backend, contact)` が
  Chrono の系をまるごと作り直す（設定 = 重力・反復回数・許容差・スレッド
  数・スリープ・減衰・合成方式・積分器・ソルバ名は PhysicsWorld が控えて
  いて当て直す）。ボディ番号は全部無効になるので、`Scene::rebuildPhysicsWorld`
  が地面 → 全オブジェクト（設計値から `rebuildBody`）→ シミュレート中なら
  ジョイントとケーブルの順で組み直す。判定（`requiredBackend`）は Core を
  要する理由を英文で集め、`backendNote()`（`/scene` の `engineNote`、
  `/stats` の `engineNote`、World タブの「バックエンド」）に出す。Core を
  要するのは **FEA ケーブル・ブッシュ / 定常荷重（ChLoad）・MINRES と直接法・
  HHT / Newmark・モーダル解析**。呼ぶのはシミュレート開始（`enterMode`）・
  `edit.sim`・読込 / 全消し / 取込・ジョイント / ケーブルの増減・荷重の
  変更。**Multicore がビルドに無ければ常に Core**（`multicoreAvailable`
  を見るので毎回作り直しにはならない）。接触モデル（nsc / smc）も系の種類
  なので同じ口で切り替わる。
- **FEA ケーブル（15）**: `<worldbody>` の `<cable name body1 anchor1 body2
  anchor2 segments diameter young density damping collide rgba>`
  （`CableDesc`。端は名前 / 番号 / world = 固定点 / none = 自由端）。
  `PhysicsWorld::addCable` が `ChBuilderCableANCF` で ANCF 梁を直線に並べ、
  端を `SetFixed` / `ChLinkNodeFrame` で留め、`ChContactSurfaceNodeCloud`
  （半径 = ケーブルの半径）で接触させる。**留め先のボディの内側にある節点は
  接触面に入れない**（`CableSpec::clearA / clearB` = 外接半径 + 節点半径 +
  2 cm。Scene が BodyDesc の大きさから出す）: 端の節点はボディの中心に留まる
  ので、入れるとケーブルが自分の留め先と深くめり込んだ接触を作り、留め先が
  暴れた（実機で確認）。**ジョイントと同じくシミュレート
  開始で作り停止で捨てる**（`Scene::buildCables` / `removeAllCables`、
  `cablePhysIds_`）。節点位置は `snapshot()` が `latestCables_` に積み、
  RENDER の `Scene::syncCables` が **円柱（ShapeMesh::Cylinder）の連なり**で
  描く（エディタ中は設計値の直線）。**ソルバは admm か pminres が要る**:
  Chrono 9 の bb は剛性行列があると例外を投げ（実機で確認: "Do NOT use
  Barzilai-Borwein solver if there are stiffness matrices"）、apgd / psor /
  jacobi は Schur 補元で解くので剛性を黙って無視する。ケーブルのある系では
  `applySimSettings` が **admm に置き換える**（`ed::solverHandlesStiffness`。
  admm の内側の直接法は Pardiso / MUMPS があればそれ、無ければ SparseQR）。
  minres と直接法は線形ソルバなので `contact="smc"` のときだけ使える。編集は
  Inspector の「🧵 ケーブル」節（コンポーネント = 関わるケーブルがある物と、「＋ コンポーネントを追加」で開いた物にだけ出る。edit.cable.add / remove / set、EditorState の
  `cables()`）。オブジェクトを消すと端は固定点（-1）に付け替わる。
- **直接法ソルバと HHT / Newmark（16）**: `<option solver="sparselu|sparseqr|
  pardiso|mumps">` と `integrator="hht|newmark"`。SparseLU / QR は Chrono
  本体（`ChDirectSolverLS.h`）、Pardiso / MUMPS は CMake の `WIZ_WITH_PARDISO`
  / `WIZ_WITH_MUMPS` でモジュールをリンク（無ければ bb に戻して警告）。
  **直接法は片側拘束（NSC の接触・可動範囲）を解けない**ので、`contact="smc"`
  でないときは `setSolver` が bb に戻して警告する（読込も同じ警告）。
  `PhysicsWorld::solverName()` が実際に使っている名前（`/scene` の
  `solverUsed`）。
- **ボディの本当の削除（18）**: Core では `disableBody` が退避のあとに
  `detachBody` = `ChSystem::RemoveBody`（Bullet は Remove を実装している）。
  ChBody のオブジェクトは `bodies_` に残す（番号を詰めない・接触の逆引きが
  壊れない）。Multicore は従来どおり退避だけ。定常荷重は先に荷重コンテナから
  外す（変数が消えた後に荷重が残ると古いオフセットへ書く）。
- **ChLoad（19）**: ブッシュ = `JointKind::Bushing`（`<joint type="bushing"
  stiffness damping rotstiffness rotdamping>`、`ChLoadBodyBodyBushingMate`）と
  定常荷重 = `<geom force="x y z" torque="x y z">`（`BodyDesc::force /
  torque`、`ChLoadBodyForce / ChLoadBodyTorque`）。どちらも `ChLoadContainer`
  経由（ジョイント用 `jointLoads_` とボディ用 `bodyLoads_` を分けてあり、
  停止時はジョイント側だけ `RemoveAllLoads`）。**Multicore は荷重コンテナを
  積分に取り込まない**（TSDA と同じ理由）ので Core 専用 = 自動切替の対象。
  ブッシュの反力は `GetForce / GetTorque`、破断は付かない。
- **モーダル解析（20）**: `<option modal="N">`。シミュレート開始時に
  `PhysicsWorld::modalFrequencies` が M / K / Cq を取り出して
  `ChModalSolveUndamped`（Lanczos）で N 本の固有振動数を求め、ログ・
  ステータス・`/scene` の `modal`（World タブに一覧）に出す。CMake の
  `WIZ_WITH_CHRONO_MODAL`（`chrono_modal/ChEigenvalueSolver.h`、Chrono 9.0.0
  の API）。接触は入らないので、ケーブルのある系で意味を持つ。
- **取込（21）**: `src/physics/ModelImport.{h,cpp}`。`edit.import {file}`
  （assets/ 相対。.urdf / .osim / .adm）を物理スレッドが受け、一時的な
  `ChSystemNSC` に Chrono::Parsers で読ませてから歩いて `SceneDocument` に
  直し、`Scene::appendDocument` で今のシーンに**足す**。当たり形状が箱 / 球
  1 個ならそのまま geom、それ以外は geom の無いフレーム + collide 部品の
  プレハブ（凸包・三角メッシュは外接箱で警告）。リンクは ChLinkLock 系・
  モータ・自在継手・距離・TSDA（可動範囲 `LimitRz / LimitZ` も拾う）。URDF は
  Z-up なので X まわり -90° で Y-up に置く。見た目のメッシュは読まない。CMake の
  `WIZ_WITH_CHRONO_PARSERS`。入口は Assets パネルの「📥 アセットを取込」で .urdf / .osim /
  .adm をアップロードすると、置いた `robots/<名前>` をブラウザが `edit.import` で頼む
  （下の「アセットの取込」の項）。
- **SMC（22）**: `<option contact="nsc|smc" young poisson>` と `<geom young
  poisson>`（`SurfaceDesc::young / poisson`、-1 = シーン設定）。Core は
  `ChSystemSMC`、Multicore は `ChSystemMulticoreSMC`（`use_material_properties`
  で材質から接触剛性を出す）。**材質は `ChContactMaterial` 基底で持ち**
  （`mat_` / `mats_`）、`applySurface` が NSC（転がり・スピン・粘着）と SMC
  （ヤング率・ポアソン比・付着 = cohesion）を dynamic_cast で振り分ける。
  剛い材質ほど小さな dt が要る（rate を上げる）。
- **ビルドの有無は `physicsFeatures()`**（`/scene` の `features`。UI が
  選べない選択肢を灰色にする）。FEA と ChLoad は Chrono 本体なので常にある
  （ヘッダを `__has_include` で見る）。Parsers / Modal / Pardiso / MUMPS は
  CMake オプション（既定 OFF = 素の Chrono で configure が通る）。
- **未検証（実機待ち）**: この B 群は Chrono / Filament の無い環境で書いた
  （文書層は往復テスト、UI は構文検査のみ）。使っている Chrono の API 名は
  **9.0.0 のヘッダ（GitHub のタグ 9.0.0）と照合済み**: `ChBeamSectionCable::
  SetRayleighDamping`、`ChContactSurfaceNodeCloud(material, mesh)` +
  `AddAllNodes(radius)`、`ChLoadBodyBodyBushingMate(a, b, ChFrame, k, c, kr,
  cr)`、`ChLoadContainer::GetLoadList()`（Remove は無いので配列から消す）、
  `ChSystem::RemoveMesh / GetMassMatrix(ChSparseMatrix&)`、
  `ChModalSolveUndamped::Solve(M, K, Cq, V, eig, freq)`、
  `ChCollisionModel::GetShapeInstances`、`ChLinkBase::GetFrame2Abs`、
  `ChSolverSparseLU / QR`（`ChDirectSolverLS.h`）。**MINRES は Chrono 9 では
  線形ソルバ**（`ChIterativeSolverLS.h`。専用ヘッダは無いので
  `SetSolverType(MINRES)` で作る）= NSC の接触を解けないので直接法と同じ
  扱い。それでもコンパイルが止まったら該当ヘッダの名前を見る（A 群と同じ
  手口で直す）。実機での確認は Multicore → Core の切替が起きること、
  ケーブルが垂れること、ブッシュの箱が止まること、荷重の箱が押されることの順。

## ダブルウィッシュボーン式サスペンション（見本 `assets/scenes/double_wishbone.xml`）

クォーターカーの加振試験台。**エンジンへのコードの追加は無く、既存のジョイント
（Chrono の拘束）とばね（`ChLinkTSDA`）と制御器だけで組んだシーン文書**。文書は
`samples/double_wishbone/gen.py` が作る（ハードポイント・質量・ばねの唯一の定義。
手で XML を直すより gen.py を直して作り直す。手順は同じフォルダの README）。

- **拘束の組み方（冗長なし = 自由度は車体の上下・サスの上下・ホイールの回転・
  加振台の 4 つ）**: 車体の 1/4（400 kg）= 世界に slide、ロア / アッパー A アーム =
  車体に hinge（前後軸。A アームの 2 点のブッシュは見た目）、アップライト = 両アームに
  ball、タイロッド = 車体に universal + アップライトに ball（キングピンまわりを止める）、
  ホイール = アップライトに hinge、コイルオーバー = 上端 universal・シリンダ ⇄ ロッドの
  slide・下端 ball。リンクのボディは形（geom）を持たない（質量だけ = `addFrame`）ので
  部品どうしは当たらない（Chrono はジョイントでつないだ物どうしの接触を切らない）。
- **見た目は実寸の部品メッシュ**（`assets/models/double_wishbone/*.glb`、ボディごとに 1 個、
  計 約 0.7 MB。`samples/double_wishbone/meshes.py` が V6 の `meshlib.py` で作る。各 .glb は
  そのボディの座標系 = `gen.body_frames()`）。色は役割ごと（車体 紺・ロア 橙・アッパー 緑・
  ナックル 銀・タイロッド 青・コイル 赤・ボールジョイント 真鍮）。コイルばねは上下の
  ボディに半分ずつ載せてある = 縮むと真ん中で重なり、伸びると開く。カメラは cam0 =
  内側の斜め前（ホイールに隠れない）・front = 真正面・outside = 外側の斜め前。
- **ばねの端はボディの中心**（`spring` の約束: 動くボディは中心、固定なら
  アンカー。`distance` は中心どうし、`anchor2` を書けば anchor = body1 の上・anchor2 = body2 の上の点）。だからコイルはシリンダとロッドの 2 体の中心の間に張る（軸上に中心を
  置いたので、中心間の距離の変化 = コイルの長さの変化）。タイヤはホイール中心 ⇄
  加振台の中心の縦ばね（250 kN/m。引っぱりも出る = 浮き上がりは表せない。
  `scope:tire_N` が負なら実車では浮いている）。
- **設計姿勢 = 1G の釣り合い**: コイルとタイヤの `distance`（自然長）を予圧ぶん長くして
  ある。コイルの予圧は gen.py が仮想仕事で出す（サスを微小に動かしたときの重力・
  タイヤ力・ばね力の仕事の和 = 0）。ばね定数はばね上の固有振動数 1.4 Hz（タイヤと直列）
  ÷ レバー比²、ダンパはばね上の減衰比 0.3。アッパーが短い SLA なのでバンプで
  ネガティブキャンバー、タイロッドでバンプステアが出る（`gen.py --report` の表）。
- **制御器 `rig`**（`samples/double_wishbone/rig.txt` の数式）: 加振台の slide の位置
  モータの目標を作る（`param:mode` = 静置 / 段差 / 正弦掃引 0.5→20 Hz / 正弦、各モードは
  自分の時計を `select(m, delay(t) + dt, 0)` で持つ）。計測はスコープと制御盤のグラフ:
  変位・ストローク・キャンバー / トー変化（`body:upright.rx ry rz` から R = Rz Ry Rx で
  ホイール軸を組み直す = 設計姿勢で 0）・コイルとタイヤの力・車体の加速度。
  開始時の値は `y0 = select(time > 0, delay(y0), 今の値)` で覚える。
- **確認（本物の Chrono 9.0.0 = Core をこの環境でビルドし、PhysicsWorld を同じソースの
  まま組んで、rig を C++ インタプリタで回して）**: 静置で車体の沈み 0.07 mm（= 予圧どおり
  釣り合う）。段差 30 mm で車体が約 1.4 Hz で減衰しながら追従、正弦掃引 30 mm で
  ストローク ±60 mm のときキャンバー −2.07 / +1.03°（gen.py の運動学の表 −1.99 / +1.04°
  とほぼ一致）。13 Hz・30 mm の正弦ではタイヤ力が負まで振れる（ホイールホップ = 実車なら
  浮く）。NaN なし、実時間の約 10 倍の速さ。**エンジン本体（Scene・ブラウザ）での実行は未確認**。

## RZ34 相当の車（見本 `assets/scenes/rz34.xml`。`samples/rz34/`）

フェアレディ Z（RZ34、9AT）相当の「走る車」。エンジン → AT → プロペラシャフト → 終減速とデフ →
ドライブシャフト → 車輪 → タイヤ → 路面を全部 Chrono の中でつないである。**エンジン側の追加は
AT の `load="axle"` と `<output case>`（上の「遊星歯車式 AT」の章）・制御器のセンサ `drive:` と
`body:<名前>.qw qx qy qz`（上の「制御器」の章）だけ**で、残りはシーン文書と計算式。文書は
`samples/rz34/gen.py` が作る（寸法・質量・ばねの唯一の定義。V6 の機構と式は v6_engine.xml から
読み込む = v6 を直したら作り直す）、部品のメッシュは `samples/rz34/meshes.py`（手順は同じフォルダの
README）。

- **エンジン**: v6_engine.xml の V6 の剛体・ジョイント・炎・点火音・動弁と燃焼の式を平行移動
  だけで車体へ載せる（クランク軸 = 車の前後、前 = -Z。クランクの中心は前車軸の真上の前後位置（実車の写真でエンジンのほぼ半分が前車軸より前）・
  高さ 0.375 m）。ワールドに留めていたジョイントは全部エンジンブロック（`block`、250 kg = エンジン
  + AT）へ、ブロックは車体へ weld。**燃焼の力はピストンのローカル**（`lfy = -F`、シリンダの軸）で
  掛け、同じ大きさの反力をブロックへ返す（軸はクランクの中心線を通るので、ブロックのローカルの
  力 Σ F u とモーメント Σ z × F u = gen.py の `engine_reaction_lines`）。ワールドの向きで掛けたままだと
  車が向きを変えると力が回らず、反力が無いと燃焼の力が車を押す。摩擦のトルクもクランクの
  ローカル + 反トルクをブロックへ。アクセルは `var:throttle`（driver が書く）。
- **AT**: v6_engine.xml の JR913E を写して `load="axle"`・`case="chassis"`・`left="wheel_rl"
  right="wheel_rr" axle="-1 0 0"`・LSD（イニシャル 40 N m・ロック率 0.25、仮定）。入力は
  クランクに直結（input="body"）。
- **サスペンション**: 前はダブルウィッシュボーン（double_wishbone.xml と同じ組み方と
  ハードポイント。左は x を反転）で、タイロッドはステアリングラック（`rack`、車体へ slide の
  位置モータ、目標 = 舵角 × gen.py が運動学から出した m/rad）へ。**全舵でナックルアームと
  タイロッドが一直線（死点）に近づかないように**ナックルアームの点を置く（いまは全舵の内輪 40°・
  外輪 35°、死点はラックをさらに 1.26 倍動かした所）。以前は死点が全舵の 5% 先しかなく、全舵で
  内輪が死点を越えてナックルごと裏返った（内輪 72°・横滑り角 −50°、車輪が内側を向いて見えた）。
  ハードポイントを動かしたら `steer_of` の舵角とラックの関係で死点までの余裕を見る。**後ろはダブルウィッシュボーンを
  元にしたマルチリンク**（実車と同じ形）: アッパー A アーム（hinge + ball）+ ロアの A アームを分けた
  前後 2 本のリンク（前のロアリンクは前へ斜め・後ろのスプリングリンクはほぼ真横で、コイルオーバーが
  載る。どちらも車体側 universal = 自分の軸まわりに回らない・ナックル側 ball）+ 車体に留めたトー
  コントロールリンク。ナックルを止めるのは 2 + 1 + 1 + 1 = 5 つ = 残るのは上下の 1 自由度
  （冗長な拘束なし）。2 本のロアリンクの延長の交点（平面で見た仮想の回転中心）は車輪の外側。
  運動学は gen.py の `CornerKin.solve_multilink`（アッパーアームの角度で UBJ を決め、ナックルの向きを
  3 本のリンクの長さで解くニュートン法）。タイロッド / トーコントロールリンクの内側の高さはバンプ
  ステアが前 = バンプでわずかにトーアウト・後 = トーイン（30 mm で +0.19°）になるように選んだ。コイルの予圧は前後の重量配分
  （54 : 46、仮定）から出した静止荷重で 1G の釣り合いに、車輪の中心はタイヤのたわみぶん低く
  （開始で沈まない = 静止荷重 4477 / 3814 N がそのまま出る）。スタビライザは制御器が左右の
  アームの角度の差からトルク（アームのローカル Z、反トルクは車体。前はロアアーム、後ろは
  アッパーアーム = 剛性は gen.py がアッパーアームの角度で出す）。後輪のドライブシャフトは
  見た目（universal + slide + ball、回らない）、プロペラシャフトは AT の出力回転で回す速度モータ。
- **タイヤは計算式の関数ファイル `assets/formulas/lib/tire.fml`**（`tire` / `wheel_axis` /
  `wheel_brake`）: 車輪は当たり判定の無い剛体で、路面（y = 0 の平面）との接触はこの式だけ。
  縦ばね + 減衰の接地荷重、過渡スリップ（緩和長 = 停止〜低速でも発散しない）。
  **摩擦は接地面で計算する**（ブラシモデル。式の冒頭が正）: たわみから接地面の長さと放物線の圧力を出し、トレッドが路面に
  食いつく部分は静摩擦係数、滑る部分は動摩擦係数（滑り始め = 静摩擦、滑りが速いほど静摩擦 × `mu_slide` へ下がる）を受ける。
  摩擦係数を下げてもトレッドの硬さ（小さい滑りでの効き）は変わらず、小さい滑りで限界に達する（以前の Magic Formula は曲線ごと
  縮めていた）。ソフトタイヤのメッシュは見た目で、力はこの式が出す。**縦と横の合力を
  摩擦円で切る**（別々に切ると斜めに滑ったとき √2 倍出て、スピンで横転した）、荷重感度、
  3 m/s 以下の滑り速度の減衰、転がり抵抗（**車輪の回転に逆らうトルク**で掛ける。以前は接地点の力で掛けていて、その力が
  車輪を前へ回すぶんで打ち消され、定常走行ではまったく効いていなかった）。過渡スリップは**状態を 1 歩進めてから
  力を出す**（半陰的。以前の完全な陽解法では、スリップと車輪の回転の振動（約 40 Hz）が刻みに比例して育ち、1200 Hz の
  model3 は 10〜20 km/h で車輪が振れ続けた）。静摩擦係数の既定は前 1.20・後 1.30（制御盤の `mu_f` / `mu_r`、
  路面の倍率 `mu`・左だけの倍率 `mu_left`。使っている摩擦 `scope:use_<輪>` と接地面で滑っている割合 `scope:slide_<輪>_pct` がグラフに出る。高性能の夏タイヤ・乾いた路面。
  1.10 / 1.15 では全開加速が 0.62 G で頭打ちになり 0→100 km/h が 5.4 秒だった）。力は接地点に掛かる = 重心へ力 + r × F のトルク。
  **車輪の軸は四元数から**（オイラー角だと車が ±X を向いた所で特異点に入り、タイヤの力が暴れて
  破綻した）。ブレーキは滑っている間は回転と逆向きに上限、止まりかけたら止まった角へ戻す
  ばね（静止摩擦の代わり。ずれが減る向きの回転はいつでも積分する = 以前は上限に張り付いて
  止まった後もばねが回し続けた）、反トルクはナックルへ。
- **制御器**（一覧の順 = 同じステップの変数の受け渡し）: `driver`（drive:<量> か自動運転の
  program = 全開加速（**ローンチコントロール**: 2 秒ブレーキを踏んだままアクセル全開、ECU が回転の PI で
  `launch_rpm` = 1500 rpm に保って過給を立ててから離す。それより上はトルコンのストールのトルクに後輪の
  ブレーキが負けて後輪が回る。cruise_kmh でフルブレーキも選べる）/ 一定速 / 定常円旋回、ペダルのなまし、
  **TCS** = 後輪のスリップ比（周速と「**その車輪が滑らずに転がるときの周速**」= `lib/kinematics` の `wheel_speed` の差 ÷
  車速、3 m/s 以下は 3 で割る。chassis が `var:rear_slip` に書く。以前は車体の速さと比べていて、全舵では外側の車輪が
  空転に見えて駆動が切れ、10 km/h から加速しなかった）を 0.12 に保つ PI でエンジンへのアクセルを絞る（タイヤの式の過渡スリップは止まっている間にも
  溜まるので使わない。比例だけで強く切ると 0 と全開を行き来して発進で回転が沈んだ。ローンチで待つ
  間は働かせない）、**変速中は TCU のトルク要求 `trans:jr913e.torque_request` も掛ける**（input="body" では
  AT のトルク絞りがエンジンへ届かないので、式が渡す = ECU と TCU の協調。上げ変速のトルクダウンは 6 割 =
  `<shift reduction="0.6">`。4 割では落ちるエンジン回転の慣性のトルクで後輪がスリップ比 0.5 まで空転した）、
  VDC の絞り、ステアリング = 最大 34° を車速で絞る、AT の入力、アイドル補助）→ `valvetrain` → `combustion` → `chassis`（タイヤ 4 本・
  ブレーキ（容量は前 3500・後 2500 N m = グリップより大きい）・**ABS** = 2 m/s 以上でスリップ比 -0.12 超の輪を緩める・**VDC** = 目標のヨーレート
  （定常円 + 弱アンダー、摩擦で頭打ち）との差と**後輪の位置の横滑り角** 5° 超（重心の横滑り角は低速の全舵では滑っていなくても 15° を超え、以前はそこで働き続けた）を打ち消すヨーモーメントを、
  オーバーステアは外側の前輪・アンダーステアは内側の後輪の個別ブレーキで出し、アクセルも絞る
  （var:vdc_cut）・**ブレーキ LSD** = 後輪の左右の速さの差から旋回ぶんを引いた残りが 1 m/s を
  超えたら空転側にブレーキ（アクセル中・80 km/h 以下）・スタビライザ・空気抵抗（Cd 0.3557 × 前面投影面積 1.96 m²（面積は仮定）= CdA 0.697）・
  計測）。どの運転支援も制御盤のスイッチ（既定で入り）、`mu_left` で左の車輪の路面の摩擦を
  下げられる（μ スプリット）。
- **物理**: 240 Hz × 16 サブステップ（V6 と同じ）・**反復 80**（50 だとスピンのような大きな力で
  ソルバが収束しきらず、車輪のヨー角速度が 1 ステップごとに符号を変えて振動して破綻した。75 で
  安定、30 / 20 は全開加速で発散）。ボディ 約 75・ジョイント 約 90 で実時間の約 0.2 倍
  （反復を減らしても速くならなかった）。
- **確認（Windows 実機。頭の無いバッチ実行と web モード）**: 警告 0 件で読める、ブラウザで描ける（実時間の約 0.28 倍・60 fps）・W キーで `drive:throttle` が 1 になって加速する、
  静止荷重が設計どおり（前 4477・後 3814 N）、アイドル 約 790 rpm・D でクリープ 5.6 km/h、
  全開加速（ローンチコントロール・TCS あり）で **0→100 km/h 4.54 秒**（動き出しから。0→60 km/h 2.51 秒、
  実車の目安 4.3〜4.7 秒）・6500〜7000 rpm で変速、100 km/h からのフルブレーキ（ABS あり）で約 1.18 G・
  約 2.6 秒（約 34 m）で止まってロックしない・止まったまま動かない、60 km/h・ハンドル 0.25 の定常円で
  横 0.79 G・半径 約 35 m・ロール 約 3°/G・前輪の滑り角が後輪より大きい（弱アンダー）、限界旋回（TCS 切り）で VDC なしはパワー
  オーバーステアでスピンを繰り返す（破綻しない）・VDC ありは回らずに旋回を続ける、μ スプリット
  （左 1/4）の全開発進でブレーキ LSD が空転側の速さの差を 11.6 → 0.6 m/s に抑える・運転支援を全部
  入れるとヨー 5°/s 以下でまっすぐ発進する、定常円（横 0.8 G）では VDC が介入しない（目標のヨーレートの
  弱アンダーの係数 0.0004 s²/m²。0.0012 では実際より強いアンダーを目標にして、普通の旋回で介入した）。
  後ろをマルチリンクにした後も同じ（警告 0 件・静止荷重・0→100 km/h 4.50 秒・定常円の横 0.80〜0.83 G で
  VDC 介入なし・フルブレーキ 1.18 G・VDC なしの限界旋回でスピンしても破綻しない）。
  **タイヤの式（転がり抵抗・半陰的）と TCS / VDC の判定を直した後に測り直した**: 0→100 km/h は 4.50 → 4.54 秒、
  100 km/h 付近の車軸の駆動力は 156 → 375 N（手計算どおり転がり抵抗のぶん増えた。スロットルは 0.10 → 0.20）、
  全舵で頭打ちの車速 10.8 → 28 km/h（横 0.96 G = グリップの限界）、VDC ありの限界旋回で横滑り角の最大 20° → 7°。
  **接地面の摩擦の式にした後**: 0→100 km/h 4.56 秒、100 km/h からのフルブレーキ 2.53 秒・36.5 m（速く滑るほど動摩擦が下がるぶん、前の式の
  34.3 m より伸びた）、定常円 横 0.78 G、全舵 29 km/h・0.94 G、VDC ありの限界旋回で横滑り角の最大 3.4°（TCS も切ると 23°、前の式は 28°）、
  VDC も TCS も切るとスピン。後輪の `mu_r` 0.8 で 7 秒後の車速 69 km/h（既定は 100 km/h 超）、路面 `mu` 0.25 で 26 km/h。
- **タイヤの見た目は車輪の剛体のソフトタイヤ**（`<softtire>`、上の「車輪の剛体のソフトタイヤ」の章）: ホイールのモデルにタイヤを入れず、
  255/40R19・275/35R19 の断面（リム 9.5J / 10J、64 × 8 + 4）の変形メッシュで描く。chassis の式が
  タイヤの力を `var:tire_<輪>.x/y/z` に書き、接地面がその力でリムに対してずれる。
- **未**: ブラウザ / 窓で操作して走らせる手触り（ハンドル・ブレーキ・ゲームパッド）、ボディの外形（いまは骨組みの線）、
  パワーステアリングと路面からの反力、空力の揚力、タイヤのキャンバースラストとセルフアライニング
  トルク、路面の凹凸・テレイン（タイヤの式は y = 0 の平面だけ）、ESC の細かい介入（ブレーキの
  圧の立ち上がり・ABS との協調）、ドライブシャフトの回転（見た目）。

## Model 3 相当の電気自動車（見本 `assets/scenes/model3.xml`。`samples/model3/`）

テスラ Model 3 Performance（2024〜）相当の「走る EV」。**エンジン（C++）側の追加は無く**、シーン文書と計算式
だけで組んだ。文書は `samples/model3/gen.py` が作る（数値の唯一の定義。どれが公表値でどれが仮定かは同じ
フォルダの README）。足回り・ステアリング・部品のメッシュは `samples/rz34` の関数を**写しとして読み込んで
寸法だけ差し替える**（rz34 の gen.py / meshes.py の足回りを直すと、作り直したときにこちらも変わる）。違いは
前輪にもドライブシャフトがあること（前のコイルオーバーは車軸の前へずらす）。

- **駆動系は関数ファイル `assets/formulas/lib/edrive.fml`**（他の車でも使える）: `battery`（開回路電圧 + 抵抗 +
  分極 1 段。電力 → 電流は 2 次方程式）、`motor_limit`（トルク一定 → 出力一定、端子電圧に比例）、`motor_loss`、
  `drive_unit`（ローターの慣性・減速比・オープンデフ = 左右同じトルク・ドライブシャフトのねじれ。戻り値 react =
  車体が受ける反作用）。1D のシャフトは Chrono ではなく式が積分する（AT のシャフト網は使わない）。
- **制御器**（一覧の順）: `driver`（ワンペダル = 40 km/h から上はペダル 15% が中立、離しきって止まると摩擦ブレーキで
  保持。自動運転 = 全開加速（届いた後は そのまま / フルブレーキ / 回生だけ）・一定速・定常円、P R N D）→
  `powertrain`（前後の配分 = 軽い駆動は後ろだけ・強い駆動は荷重の割合、軸ごとのスリップ制御、電池の電流・電圧の
  限界、回生で足りない分は摩擦ブレーキ `var:fric_<軸>`）→ `chassis`（タイヤ 4 本・ABS・横滑り防止・空転側の
  ブレーキ（前後ともオープンデフ）・スタビライザ・空気抵抗）。どれも制御盤のスイッチ。モーター音 =
  `audio/ev_whine.wav`（`samples/audio/gen_clips.py`）の高さを回転数で動かす。
- **タイヤは rz34 と同じ `lib/tire`**。この車を作る中で見つけて直した 2 つ（rz34 の章の「タイヤ」の項）は、どちらも
  1200 Hz と 100 km/h 一定の検算で表に出た。
- **物理**: 240 Hz × 5 サブステップ = 1200 Hz・反復 80。ボディ 45・ジョイント 63 で実時間の 1.0 倍（頭の無い実行で
  約 1.4 倍）。
- **確認（Windows 実機）**: 警告 0 件、0→100 km/h 3.23 秒（公表 3.1）・0→200 km/h 10.8 秒・最大 1.01 G・電池の最大
  404 kW、最高速 261 km/h、100 km/h からのフルブレーキ 33.6 m、回生だけで 100 km/h → 停止 13.8 秒（運動エネルギー
  210 Wh のうち 184 Wh を回収）、100 km/h 一定で 147 Wh/km（機械出力 12.1 kW = 空気抵抗 + 転がり抵抗の手計算と一致）、
  充電率 5% では出力 177 kW まで落ちる・100% では電圧の上限で回生が絞られて摩擦ブレーキが補う、μ スプリット・雪道で
  スイッチの入 / 切の差、後輪駆動 + 横滑り防止なしの限界旋回でスピン・ありでは回らない、全舵の全開で 7 秒で 82 km/h・
  横 0.97 G（雪道でも回らずに伸びる）、後退・P。ブラウザで描画と、
  W / A / S での発進・旋回・制動・停止の保持。
  **接地面の摩擦の式にした後**: 0→100 km/h 3.24 秒、フルブレーキ 2.48 秒・35.0 m（ABS なし・`mu_slide` 0.6 では 48.9 m でも止まりきらない）、
  `mu_f` = `mu_r` = 0.9 で 3.60 秒・減速 0.86 G、雪道 5 秒後 TCS 入 / 切 42 / 36 km/h、後輪駆動の限界旋回は横滑り防止なしでスピン・ありで横滑り角 7.6°。
  ブラウザで走りながら `mu_f` を 1.2 → 0.5 にすると横 0.74 → 0.48 G で前輪の接地面が全部滑り、戻すと元へ。実時間 1.0 倍のまま。
- **未**: ゲームパッドと音の聞こえ方、電池とモーターの温度（連続の全開で出力が落ちない）、モーターの dq 軸の
  モデル、ボディの外形（骨組みの線）、テレインの上（タイヤの式は y = 0 の平面だけ）。

## 地震体験シーン（見本 `assets/scenes/earthquake.xml`。`samples/earthquake/`）

マンションの 1 室を CSV の地震波形（加速度、気象庁の強震波形の書式）どおりに揺らし、家具が
滑る・倒れる・落ちるのを室内（部屋に載った XR カメラ cam0 = ダイニングの椅子に座った視点。カメラはこれ 1 つで、OpenXR モード
`CharonCore xr earthquake` で HMD が使う）から体験する見本。**エンジンへの
追加は `<part visible="false">`・`<control><table>`・`<source>` だけの `<formula>`・布
（`<cloth>`）・背景だけ別のパノラマ（`<environment sky>`）の 5 つ**（それぞれプレハブ・制御器・計算式・布・フォトリアル描画の章）で、残りはシーン文書。作り方・しくみの詳細は
`samples/earthquake/README.md`。

- **モデルは購入したアセットパックで、リポジトリに入れない**: 元データ `ConfidentialAssets/`、
  変換した `assets/confidential/`（.glb）、配置を含む `assets/scenes/earthquake.xml` は
  どれも `.gitignore` 済み（コミットも公開も外部サービスへの送信もしない）。入れてよいのは
  `samples/earthquake/` のスクリプトと、合成した波形 `assets/data/quake_sample.csv`
  （`gen_wave.py`。計測震度 6.2 の合成波で観測記録ではない）・音 `assets/audio/quake_rumble.wav`。
  シーンは `build_scene.py` が Unity のシーン（YAML）と FBX を自前で読んで作る。
- **部屋は重力を切った 100 t の剛体で、制御器 `quake`（`quake.txt`）が力で揺らす**:
  加速度を 2 次のハイパス（ウォッシュアウト 0.08 Hz）に通して速度・変位の目標を作り、
  `body:room.fx fy fz = M ×（加速度 + PD）`、向きは `tx ty tz` の PD で保つ。**ジョイントは
  使わない**: 世界 → 台 → 台 → 部屋を直動の速度モータ 3 本でつなぐ方式は、Core / NSC の
  反復ソルバ（bb、30〜80 回）が重い鎖を解ききれず、開始から約 1 秒で発散した（モータの
  目標が 0 でも起きる）。**`<body mass>` の上限は 1e9 kg**（`clampBody`。以前は 100000 kg で、
  それより重く書くと黙って丸められ、書いた慣性モーメントとの食い違いが出た）。**部屋は掴めない**（`<body name="room" grabbable="false">`。固定ではない
  ので、印が無いとクリック・タッチ・XR の手で壁や床を触ると部屋ごと引っぱった）。
- **家具の当たり判定は見えない collide 部品の箱**（部屋 525 個・動く物 99 体）。躯体は面の
  向きごとの板（格子の箱は角で両側へ膨らんで壁ぎわの家具にめり込む）。置いた姿勢の
  めり込みは `build_scene.py --report` で点検する。**家具の箱は体積の大きい順に上限まで、
  ただし足（底に接する箱）は別枠で残す**（`collision.py` の `_pick_feet`: 選んだ箱の接地面の
  凸包から外へ出る足を、遠い順に 6 個まで）。大きい順だけで切っていたときは、ベッドの脚が
  4 本のうち 1 本しか残らず、動いたとたんに枠の底（床から 15 cm）まで沈んで、見た目の脚が
  床に埋まった（椅子・机・棚も同じ。足した箱はモデルごとに計 16 個）。確認（実機）: 本震を通してベッドの
  傾き 0°・4 本の脚の底が床の高さのまま、椅子と机も沈まない。
- **物がぶつかったときのガシャン**: イベントアセット `crash`（onCollision minforce 30 N → playAudio
  target -1 = 触れた相手）を部屋と全部の動く物に付け、動く物ごとに 3D の音源 `crash_<物>`
  （`audio/quake_crash.wav` = `gen_wave.py` の合成音、重い物ほど低い pitch、音量 0.35、`group="crash"`・
  `playonawake="false"`）を置く（`build_scene.py` が書く）。部屋には音源が無い = 床・壁に当たれば落ちた
  物の位置で鳴る。地震 70 秒で発火は 50〜200 回（本震に集中、回ごとに違う）。**揺れている間だけ鳴らす**:
  `quake.txt` の `audiogroup:crash.volume = on * (t > 1.5)`（S で戻した瞬間・待機中・揺れ始めの 1.5 秒は
  音量 0）。地鳴りは 350 gal で音量 1.5。確認: 窓モードで音を WAV に録って本震の間に鳴り、Space と S の
  瞬間に鳴らない。
- **洗面所と風呂場は消してある**（椅子の席から見えない）: `build_scene.py` の `REMOVED_AREA`（中心が範囲に
  あるまとまりと、頂点が全部範囲にある躯体の三角形を落とす。動く物 99 → 85 体）と `CLOSE_DOORS`
  （洗面所の入口の開いた扉を閉める）。
- **操作はゲーム風（Space でスタート・S でリセットして待機）**: シミュレートを始めると揺れずに
  待ち（`param:start` の既定 0）、Space = 待機中だけ揺らし始める、S = `scene:reset` で部屋と家具を
  全部置いた場所へ戻して待機（同じ S で `xr:recenter` も立て、HMD の視点をその場で椅子へ合わせる =
  体験者を座らせてから S。上の「XR カメラ」の章の位置合わせ）。**波形を最後まで流したら、終わってから
  3 秒で S と同じく待機へ戻る**（`fin`。視点の位置合わせはしない = S だけ）。**波形の CSV は O キーか
  制御盤で替えられる**（待機中に替えたら次の Space から新しい波形、揺れている間なら `swap` =
  `increased(table:quake.changes)` で待機へ戻る）。**窓の下に 3 つのボタン**「波形CSVロード」「スタート」
  「終了」（Canvas `controls` = overlay なので HMD には出ず、窓とブラウザだけ。何をするかは
  `quake.txt` の `ui:controls:<名前>.clicks`。揺れている間は 3 つとも `visible` で消し、待機で戻す）。確認（Windows
  実機・Window モードの窓へマウスを送って）: スタートで揺れてボタンが消える（その間は押しても効かない）・S の後にまた
  押せる・ロードでダイアログ・終了で正常に終わる。OpenXR のミラーの窓では未確認（同じ経路）。**待機中は画面を薄暗くして真ん中にロゴ**: Canvas `standby`（camera
  の板 = 頭の前 0.25 m・2.4 × 2 m で視野を覆う = HMD の目にも出る）の幕 `dim`（黒・不透明度 0.88。
  窓の外のような HDR の明るい所は薄い幕では暗くならないので濃い）と子の `logo`
  （`assets/textures/wizapply_logo.png` = Wizapply のロゴの .ai を Windows.Data.Pdf で描いた PNG）を、
  式が `ui:standby:dim.visible = 1 - on` で揺れている間だけ隠す。待機中は `scene:freeze = 1 - on` で
  動く物を全部その場で止める（止めないと棚の箱や瓶が接触の解き残しで細かく震え続けた）。式は `quake.txt` の先頭（センサ
  `key:space` / `key:s`。上の「制御器」の章）。確認（Windows 実機・Window モード）: 待機の絵・Space で
  幕が消えて揺れる・S で `quake.playing` 0・再生時刻 0・幕とロゴが戻る、押しっぱなしで 2 回
  Reset しない、待機中の動く物の速さが全部 0（止めないと最大 0.14 m/s）・Space で全部が動き出す。ブラウザ・HMD は未確認。
- **CSV の値は共有メモリへも出る**（`quake.txt` の末尾、config.json の `sharedMemory.enabled` のとき）:
  再生時刻で補間した CSV の値そのまま（gal）をチャンネル `quake.NS` / `quake.EW` / `quake.UD` と
  `quake.time`（列を読んだ再生時刻）/ `quake.duration` / `quake.playing` へ毎ステップ書く（下の
  「共有メモリ」の章。時刻と値を組で読むならスナップショット）。確認（Windows 実機）: 外の Python が
  スナップショットで読んだ組が CSV の補間値と誤差 0 で一致、実時間 1.00 倍のまま。
  **WIZMO（SIMVR）で揺らす** `samples/earthquake/quake_wizmo.py`（配布物は `package.py --simvr` で
  `simvr/` に同梱し、`start.bat` がエンジンより先に別の窓で起動する。`--exit-with-engine` = エンジンが
  終わったら中立へ戻して終わる。客先に Python 3 が要る）: その組を cam0 の視点（ヨー −170°）の左右・前後・
  上下に直し、ロール / ピッチ（±1.0 = ±10° = ±0.5 G）とヒーブ（±1.0 = ±0.3 G）で送る（100 Hz・
  ローパス・乗降位置からのソフトスタート。速度ゲイン Normal・速度 0.5・加速度 0.1。シミュレート
  していない（エディタ）・エンジンが居ないときは乗降位置。WIZMO のモジュールは `wizmo_python/`）。
  確認: 装置なしの `--dry-run` でエンジンの起動 / 終了に追従、実機（SIMVR4DOF）で揺れに付いて動く・
  エディタへ戻すと乗降位置になる。
- **カーテンは布（`<cloth>`）**: パックのカーテン（窓の脇へ寄せて束ねた形が 8 枚、幅
  0.3〜0.4 m）は `room.glb` に焼かず、`build_scene.py` が外接箱から `<cloth body="room">` を
  書く（上の辺の中央・幅・高さ・材質の色、束の厚みをひだの深さに、後ろの面 = 窓の側と床の
  `<plane>`）。部屋の加速度が慣性力として揺らす（下の「布」の章）。元のメッシュとテクスチャは
  使わない。
- **絵作りは室内の写真に合わせる**: 光と映り込みは**室内の環境マップ**
  （`samples/earthquake/probe_env.py` が、パックに入っている作者の焼いたリビングの反射
  プローブ = 6 面の帯の EXR を、Filament 付属の mipgen で読んで正距円筒の
  `assets/confidential/jp_apartment/room_env.hdr` にする。コミットしない）、窓の外は**別の空**
  （`<environment sky>`。`sky_hdr.py` が手続きで作る `assets/env/haze_sky.hdr`）。プローブの
  ままだと天井が壁の半分以下の明るさの黄土色になる（天井を照らすのは環境マップの下半分 =
  木の床だけ）ので、平均の色を無彩色へ寄せ・下半分を 1.8 倍に明るく彩度を半分にしてある
  （下から光るライトで補う方法は家具を素通りするのでやめた）。太陽は Unity のシーンの平行光の
  向き（窓から差す仰角 約 18° の日）で 8000 lx、露出は f/4・1/60・ISO 400（EV 7.9）= 窓の外は
  白く飛ぶ。`<visual>` は作者の Post Processing Stack のプロファイルに寄せた（ACES・AO・
  ブルーム・SSR・ビネット・少し暖かい色）+ PCSS の影（4096）。Unity のシーンのライトは全部
  焼き込み（ライトマップ）で、ライトマップは使えない（UV2 と割り当てが `LightingData.asset` の
  中）。ライト・露出だけを直すときは `build_scene.py --no-glb`。
- **確認（Windows 実機・web モード）**: 警告 0 件で読める、開始直後から安定、70 秒の波形を
  通して実時間 1.00 倍（100 Hz × 反復 30 回、ソルバ 約 7 ms）、床の最大加速度 822 gal・
  変位 25.6 / 18.9 / 6.1 cm が波形から計算した値と一致、目標とのずれ 0.09 mm 以下・傾き
  0.004° 以下、揺れの最中の Reset と「地震を始める」の入れ直しで最初から、家具は 99 体中
  55 体が 5 cm 以上動き 9 体が落ちる。**未確認**: HMD（OpenXR モード）・Window モード・
  制御盤の窓の表示・音の聞こえ方。

## 布（`<cloth>`。`document/ClothTypes.h` + `physics/ClothSim` + `components/ClothComponent`）

カーテン・旗のような**一辺を留めて垂らす布**。**見た目だけの物**（剛体とは力をやり取りしない。
越えないのは `<plane>` で書いた面だけ）で、動力学は **Chrono の FEA**: 三角形の薄板シェル
`ChElementShellBST` + Kirchhoff 材料（`ChMaterialShellKirchhoff`）の格子を、線形化した陰的
オイラー + `ChSolverSparseLU` で解く。見本は `assets/scenes/cloth.xml`（斜めに揺れるレールに
吊ったカーテン 2 枚）と地震体験シーンのカーテン 8 枚。

```
シーン文書 <cloth>（document/ClothTypes.h、XML は SceneDocument.cpp）
  -> EditorState::cloths()（版 clothVersion）
  -> ClothComponent（PHYSICS）: 付け先の加速度 → 実効重力（布のローカル）→ 仕事をワーカーへ
  -> ワーカースレッド: physics::ClothSim::step（布 1 枚 = ChSystemSMC 1 つ。主の物理と並行）
  -> ClothComponent（RENDER）: 節点を補間 → 描画の格子（Catmull-Rom + ひだ）→ addSoftShape
```

- **文書**: `<worldbody>` の `<cloth name body pos euler size="幅 高さ" segments="横 縦"
  pin="top|corners|none" density stretch bend damping drag pleats pleatdepth rate margin rgba
  roughness…>` と子の `<plane pos normal/>`（8 個まで）。布のローカルは原点 = 上の辺の中央・
  +X = 幅・-Y = 垂れる向き・+Z = 表。pos / euler と plane は**付け先（body、world = -1）の
  ローカル**。density = 面密度 kg/m²（厚手 0.3・レース 0.08）、stretch = 伸びの剛性 N/m
  （ヤング率 × 厚み）、bend = 曲げの剛性 N·m（この 2 つから等価な厚みとヤング率を出す）、
  drag = 空気抵抗の倍率、pleats / pleatdepth = **見た目だけのひだ**（解く格子は平らなまま）、
  rate = 布を解く周波数（既定 50 Hz）。既定値と同じ属性は書かない。上限 32 枚、segments は
  24 × 32 まで。付け先を消すとワールドへ付け替え、保存は番号を詰めて付け替える（エミッタと
  同じ）。`/scene` の `cloths`（読むだけ）。**編集は 📄 XML**（Inspector の欄・追加の UI は無い）。
- **主の物理の系には入れない（布 1 枚 = 別の `ChSystemSMC`）**: 剛性行列のある FEA を主の系に
  入れるとソルバを ADMM に替える必要があり（bb は例外、apgd / psor は剛性を黙って無視 =
  ケーブルの項）、接触の多いシーン（地震の部屋 = 接触 約 900 点 × bb 30 回）の速さが崩れる。
  布は剛体へ力を返さないので、別の系にして**ワーカースレッド**（布の数まで、最大 8 本）が
  主の `DoStepDynamics` と並行に解く。物理スレッドは待たない: 前の仕事が終わっていない布は
  そのステップを飛ばし、次に経過をまとめて進める（`/stats` の `cloth.skipped`）。バックエンド
  （Core / Multicore）の選択にも関わらない。布の系の `SetNumThreads` は (1, 1, 今の Eigen の
  スレッド数): Chrono は `Initialize` で `Eigen::setNbThreads` を呼ぶ = プロセス全体の設定
  なので、1 を渡すと主の系の値まで変わる。
- **付け先の座標系で解く**: 留めた節点は `SetFixed` のまま動かさず、付け先の留めた点の加速度
  （仕事を渡すたびの速度の差 ÷ 経過。60 m/s² で頭打ち）を重力から引いた「実効重力」を
  `SetGravitationalAcceleration` に渡す（付け先の向きの変化は重力の向きとして入る。
  コリオリ・遠心の相対項は入れない）。留めた節点を毎ステップ動かす方式は、線形化した陰解法
  （ニュートン 1 回）が留めた辺の要素の大きなひずみを解ききれず、20 ms 刻みで暴れた
  （単体のベンチマーク）。空気は付け先と一緒に動く（室内の空気）と見て、ローカルの速度に
  抗力（面に垂直な速度の 2 乗 + 面に沿った分 + 線形の少し。陽に掛けるので速度を反転
  させない大きさで頭打ち）。**空気抵抗は安定にも効く**（無いと揺れが止まらず暴れやすい）。
  シーンの風（`<option wind>`）は見ない。
- **刻みの分割（`ClothSim::substeps`）は 2 つの条件の厳しい方**: ①布を伝わる波
  （√(stretch / density)）が 1 刻みに進む格子の数 ≤ 10、②**圧縮で不安定にならない条件**
  刻み ≤ 0.2 × 格子の間隔 ÷ √(揺れの加速度 × 布の広がり)。布は圧縮されると幾何剛性が負に
  なり、線形化した陰解法の行列（M + h² K）が正定値でなくなる（負の剛性は 面密度 × 加速度 ×
  広がり、慣性の項は 面密度 × 間隔² ÷ h² に比例 = 面密度にも伸びの剛性にもよらない）。
  地震波形（最大 8.5 m/s²）で係数 0.22 は安定・0.44 は節点が 100 m/s で暴れた。揺れが強い
  間だけ細かくなる（最大 8 分割）。さらに節点の速さを 12 m/s で頭打ちにし、それでも壊れたら
  （有限でない・飛び散った）静止形状へ戻す（`cloth.failed`）。
- **面との当たりは速度の段階**（積分の前に、面へ向かう速度を「この刻みで面に届く」分までに
  抑え、越えている節点は外へ戻る速度 = 最大 1 m/s にする）。**位置は直接動かさない**:
  越えた節点の位置だけを面へ戻すと、伸びにくい膜にひずみが入り、その弾性エネルギーが次の
  刻みで速度になって布が暴れた（地震波形で節点が 80 m/s・旗のように跳ね上がった。実機と
  単体テストで確認）。布どうし・家具・自分自身とは当たらない。
- **重さ**: BST 要素の剛性行列は Chrono が数値微分で作るので、時間は要素の数にほぼ比例
  （1 要素 約 20〜30 µs）。8 × 14 分割（224 要素）で 1 回 約 5 ms、3 × 14（84 要素）で
  約 1.5〜2.5 ms（1 コア。分割が入ればその倍数）。陽解法（Chrono の Heun など）は刻み
  0.1 ms 級が要るので使わない。
- **描画**（RENDER）: 結果の「前回 / 今回」を描くフレームのシミュレーション時刻
  （`renderSimTime`）で補間し、解く格子より細かい描画の格子（横 = max(分割 × 3, ひだ × 8)、
  縦 = 分割 × 2）へ Catmull-Rom で写し、面の法線の向きへひだの正弦波を足して、**付け先の
  描くフレームの姿勢**でワールドへ置く（留めた辺は付け先から遅れない）。`Renderer::addSoftShape`
  の変形メッシュ（位置と法線だけ = **色 1 つ + 材質、テクスチャは無い**）。エディタ中は
  静止形状、シミュレートの開始・Reset（世代）で静止形状からやり直す。色・材質・ひだだけの
  変更は解いている状態を引き継ぐ（`sameClothPhysics`）。
- **計測**: `/stats` の `cloth`（count・steps・stepMs・skipped・failed・substeps・sway =
  静止形状からのずれの最大 m）。
- **確認（Windows 実機・web モード）**: `cloth.xml` で 2 枚が揺れて壁の面を越えない（失敗 0）。
  地震シーンで 8 枚（3 × 14 分割）が 70 秒の波形の本震を通して失敗 0・飛ばし 0、振れの最大
  約 0.42〜0.47 m、布 1 回 3.4〜6.8 ms、主の物理は実時間 0.97〜1.02 倍のまま、Reset と
  エディタへ戻すと静止形状、`/scene.xml` の往復。`ClothSim` 単体に同じ波形を与えるテスト
  （スクラッチ）で 1 倍・2 倍とも失敗 0・節点の速さ 2〜11 m/s。**未確認**: HMD・Window モード、
  回転する付け先、Chrono の FEA の無いビルド（静止形状で描くだけになる）。
- **未**: 生地のテクスチャ（UV の口）・透ける布、布どうし / 家具 / 自分自身との当たり、風、
  Inspector での編集と追加の UI、元のメッシュを布に結び付ける描画、留める点の自由な指定
  （リングごと・片側）、カーテンを開け閉めする操作、圧縮に強い解き方（張力だけの材料）。

## パーティクル（`<emitter>` + `components/EffectsComponent` + `Renderer::setParticles`）

炎・火花のような**見た目だけの粒子**（物理には何も返さない）。文書は `<worldbody>` の
`<emitter name body pos euler radius height rate life size grow speed inherit rgba
rgba2 intensity light lightrange max>`（`ed::EmitterDesc`、`EditorState::emitters()` /
`emitterVersion()`、/scene の `emitters`）。付け先（body、world = -1）のローカルの範囲
（+Y を軸にした円柱、height 0 なら球）で生まれ、その瞬間の付け先の速度
（`inherit` 倍、ω × r 込み）にばらつき（`speed`）を足して**等速で飛ぶだけ**（力も
衝突も無い）。`life` 秒で `size` → `size × grow`、色は `rgba` → `rgba2`、明るさは
`intensity` 倍（1 を超えると光って見える = ブルームが拾う）。量は `rate`（粒子 /
秒）か、**制御器のアクチュエータ `emitter:<名前>.rate`**（書いたステップはそちらが
勝つ = 燃焼の式が燃えている間だけ出す、など）。見本は `v6_engine.xml` の炎。

- **2 つのスレッドに分ける**。PHYSICS（`onPhysicsStep`、**制御器より後に登録** =
  そのステップの量を読む）が端数を持ち越しながら粒子を生み（付け先の姿勢と
  速度はそのステップの物理から。生まれる時刻はステップの中で均等にばらす =
  高い回転数でも 1 か所に固まらない）、mutex の下の溜まりへ渡す。RENDER
  （`onRender`）が受け取って**描くフレームのシミュレーション時刻**
  （`Scene::renderSimTime`、補間した姿勢と同じ時刻）で年齢を数える =
  実時間より遅く回るシーンでも炎の長さ（クランク角）が変わらず、まだ描く
  フレームに届いていない粒子（年齢が負）は待つ。シミュレートの開始・停止・
  Reset（`runGeneration`）で全部消える。
- **描画は加算合成**（`assets/materials/particle.mat`、unlit・`blending : add`・
  奥行きは書かない）。粒子 1 個 = **直交する 3 枚の円盤**（中心の頂点だけ色、縁は
  黒 = 補間がそのまま柔らかい減衰。テクスチャ不要、どの向きから見ても玉）。
  `Renderer::addParticleMesh(最大数)` は 1 回、`setParticles` は毎フレームで、
  転送は「今の数と前回の数の大きい方」だけ、残りの席は面積 0（線バッチと同じ =
  実行中にプリミティブ数を変える版依存の API を使わない）。全ビューに映る。
- **点光源**（`light` > 0）: 範囲の中心に置き、生きている粒子の明るさの重みの
  合計（6 で最大）で明るさを揺らす。影は落とさない（壁越しにも照らす）。
- **未**: 力（重力・浮力・抵抗）、当たり判定、テクスチャ付きの粒子、カメラに
  向く板（ビューが共有なので 3 枚の円盤で代える）、エディタでの配置 UI
  （いまは 📄 XML で書く）。

## オーディオ（`<audiosource>` + `<audiolistener>`。`document/AudioTypes.h` + `scene/SceneAudio.cpp` + `src/audio/` + `WebRtcStreamer`）

Unity の **AudioSource / AudioListener** に相当する音の口。**音はサーバーで作り、映像と
同じ WebRTC の回線で Opus の音声トラックとして送る**（映像と同期させるため。以前は
ブラウザの Web Audio で鳴らしていたが、音は映像のエンコードと伝送を待たずに鳴るので、
絵と揃える手段が無かった）。**Window / OpenXR モードは同じミキサーの音をこのマシンの
音声デバイスへ出す**（下の「Window / OpenXR モードの音」の項）。見本は `assets/scenes/audio.xml`（2D の BGM・回る腕の先の 3D の
エンジン音 = 左右の振れとドップラー・箱の衝突音・タイマーのベル）と
`assets/scenes/v6_engine.xml` の点火音（気筒ごとに燃焼のたびに一発。制御器の
`audio:<名前>.trigger`、上の「制御器」の章の V6 の項）、クリップは
`samples/audio/gen_clips.py` が作った `assets/audio/*.wav`。

```
シーン文書 <audiosource> / <audiolistener>（document/AudioTypes.h、XML は SceneDocument.cpp）
  -> EditorState::audioSources() / audioListener()（版 audioVersion）
  -> Scene（SceneAudio.cpp）: 実行中の指示 audioRt_（Play / Stop の回数・制御器の音量と高さ）
  -> RENDER: カメラごとに Scene::buildAudioFrame（描いた姿勢 renderPoses_ と、描いた視点）
       -> audio::AudioOutput::submit                    （絵を描くのと同じ瞬間の状態）
  -> 音声のスレッド（AudioOutput、10 ms ごと）: audio::AudioMixer がカメラごとに混ぜる
       -> WebRtcStreamer::pushAudio（PTS = いま + 映像の読み戻しの遅れ）
       -> appsrc ! audioconvert ! opusenc ! rtpopuspay ! webrtcbin（映像と同じ回線）
  -> ブラウザ: 映像と同じ MediaStream で受け、映像の要素（#video）が鳴らす（RTCP で同期）
Window / OpenXR モード: ミキサーは 1 つ（耳 = 操作した窓のカメラ / HMD の頭）
       -> streaming::AudioPlayer::push（PTS の付け方は pushAudio と同じ）
       -> appsrc ! queue ! audioconvert ! audioresample ! volume ! autoaudiosink
```

- **AudioSource**（`<worldbody>` の `<audiosource name group body pos clip volume pitch loop
  playonawake mute spatialblend pan mindistance maxdistance rolloff doppler>`、
  `ed::AudioSourceDesc`）: 付け先（body、world = -1）のローカルの点にある音源。group = グループの名前
  （Unity の AudioMixerGroup に当たる。制御器の `audiogroup:<名前>.volume` がまとめて動かす。空 = 属さない）。clip は
  assets/ 相対の音のファイル（.wav はエンジンが自前で読む = `audio::decodeWav`、
  .ogg .mp3 .flac .m4a .aac .opus .webm は GStreamer の decodebin = 
  `streaming/AudioDecode`。`audioClipAllowed` = `assetFileAllowed` + 拡張子）。
  **spatialblend 0 = 2D**（距離・向きに関係なく鳴る。pan で左右のバランス）、**1 = 3D**
  （距離で減衰・リスナーの右向きへの成分で等パワーのパン・ドップラー）、間は Unity と
  同じく混ぜる。減衰は Unity の 2 曲線（logarithmic = min / d で max から先は一定、
  linear = max で 0）。既定は Unity と同じ 2D（文書の既定値）だが、Inspector の「＋」で
  オブジェクトに付けると 3D から始まる（`applyAudioOp`）。最大 256 個。
- **AudioListener**（`<audiolistener body camera pos euler volume doppler soundspeed>`、単一要素）:
  **耳は AudioListener が決める**（Unity と同じ）。**書かない = 各ページのカメラが耳**
  （Unity のカメラに付いた AudioListener。カメラ = ページごとにミキサーが 1 つあるので、
  Camera 1 のページでは Camera 1 の位置で聞こえる。Window モードは操作した窓のカメラ）。
  body を書けばその物の位置・向き（前 = ローカル -Z）で聞く。**camera を書けばそのカメラに
  固定**（`AudioListenerDesc::camera`。Unity で AudioListener を 1 台のカメラに付けた形 =
  どのページ・どの窓でもそのカメラの位置と向きで聞く。pos / euler は使わない）: 文書は
  `camera="cam1"`（`<camera>` の name・`cam<スロット>`・番号のどれでも読み、`cam<スロット>` で
  書く）。無い名前・body との併記（body が勝つ）・`<camera>` の数より大きいスロットは
  warnings。固定先のスロットにカメラが居ない間は書かないときと同じ（`buildAudioFrame` が
  `cameraActive` を見る）、エディタで固定先のカメラを消すと各ページのカメラへ戻す
  （物を消したときと同じ）。volume が全体の音量、doppler と soundspeed がドップラーの
  強さと音速。
- **鳴らし方は 3 通り**（Unity の Play / PlayOneShot / Stop）: ①`playonawake`（シミュ
  レート開始と Reset で鳴る）②イベントのアクション **playAudio / stopAudio**
  （target = オブジェクト、-1 = 付けた相手 / 触れた物。文書の `source` = 音源の名前
  （`NodeDesc::element`）。空 = 対象に付いた音源の全部、名前ありは対象かワールドに
  付いたその名前の音源 = シーン全体のイベントから BGM やベルを鳴らせる）
  ③制御器のアクチュエータ **`audio:<名前>.play`**（0.5 を下から上へまたいだら Play、
  上から下で Stop）・**`.trigger`**（0.5 を下から上へまたいだら一発 Play、下がっても
  止めない = PlayOneShot。燃焼・衝突のような短い音を、信号が立っている時間と関係なく
  最後まで鳴らす）・**`.volume` / `.pitch`**（書いている間だけ文書の値より勝つ =
  エンジン音の高さを回転数で、など。書くのをやめると戻る = `flushAudioWrites`）。
  **loop の音源は鳴っている間に Play しても鳴らし直さない**（毎フレームのノードから
  繋いでも途切れない）、**loop でない音源の Play は重ねて鳴らす**（PlayOneShot。
  1 音源 8 声まで、1 回の update で増やすのは 3 声まで。時刻付きの Play は 8 声まで）。
- **音の頭はシミュレーション時刻へ割り付ける**（`AudioMixer` の冒頭が正）: Play の回数は
  描画のフレームごとにしか届かないので、そのまま鳴らすと音の頭がフレーム（約 16.7 ms）に
  丸まる（6800 rpm の V6 の点火 = 340 回 / 秒では 1 フレームに 5〜6 回が同じ瞬間に重なって
  リズムが消え、重なった振幅で頭打ちもする）。そこで制御器（play / trigger）とイベント
  （playAudio）の Play は**鳴らしたステップの物理の時刻**を持ち（`Scene::audioPlay(i,
  simTime)`、`AudioRuntime::playTimes` = 最近 16 回）、`AudioSourceState::playTimes` で
  ミキサーへ渡る。ミキサーは「シミュレーション時刻 → 出力のサンプル位置」の写像を、
  フレームごとの（simTime, そのとき出し始めるサンプル位置）の組から **α-β フィルタ**で
  推定する（位置と傾き = サンプル / シミュレーション秒。初めは最小二乗と同じ大きな利得から
  定常の 0.1 へ下げる = 実時間の 0.65 倍で回る物理でも数フレームで傾きが合う。時間の速さを
  変えたら傾きをその比で直す、0.15 秒以上ずれたら付け直す、一時停止の間は出力の位置も
  止める）。声は `Voice::startAt`（`rendered_` の数え方）まで黙って待つ。余裕（写した位置から
  何秒後ろへずらすか）は**ジッタバッファ**: Play が届くのはその時刻の絵の少し前〜フレーム +
  ブロック後なので、遅れて届いたぶん + 4 ms へ広げ（10〜100 ms）、約 20 秒で下限へ戻す
  （広げた瞬間だけ間隔が 1 つ伸びる）。時刻付きの音は余裕のぶん映像より遅れる（60 fps で
  約 30 ms = 人が気づく遅れより十分小さい）。時刻の無い Play（playonawake・Inspector
  など）は今までどおり次のブロックから。確認（物理 0.4〜1 倍の実時間・スロー 0.25 倍・
  描画 60 fps ± 揺れ・10 ms のブロックと寝坊を模した単体テスト）: 340 Hz の点火の間隔の
  誤差 rms 0.13〜0.38 ms（最大 1 ms 未満）、写像の傾きは理論値の 0.2% 以内（フレームに
  丸めると rms 10〜14 ms）。
  **衝突音は onCollision（新しく触れたときだけ = Unity の OnCollisionEnter）→ playAudio**
  なので、止まって載っている物・床を滑り続ける物は鳴り続けない（離れて触れ直すと鳴る）。
  見本 `audio.xml` は `<option combine="max">`: 既定の min だと床の反発係数 0（シーンの
  restitution）が勝ち、反発係数 0.6 の球も跳ねずに 1 回しか鳴らなかった。物は回る腕の
  届く範囲（軸から半径 4.15 m・高さ 2 m）の外に置く（ベルの柱が中にあったときは腕が
  毎周ぶつかって止まり、落ちる箱と球は途中で腕に叩かれた。本物の Chrono で、腕の
  角速度が 1 周 = 3 秒ごとに目標 2.09 から −0.25 rad/s まで跳ね返るのを確認）。箱は高さを
  変えて横に並べ、1 つずつ別の時刻（0.47 / 0.80 / 1.12 s）に地面へ着地して鳴る。衝突音の
  mindistance は 6 m（1 m だとカメラの 10 m 先で -20 dB になり BGM に埋もれた）。
- **鳴るのはシミュレート中だけ**（Unity の Play モードと同じ。エディタと一時停止は無音を
  送り続ける = 音声のトラックは途切れない。一時停止は声の位置も止める）。指示は**世代
  （`runGeneration`）ごとの回数**で、開始・停止・Reset で 0 に戻す（`audioSyncLocked`）。
  ミキサーは世代が変わったら全部止めて回数を 0 から数え直す = 開始直後の
  onStart → playAudio も取りこぼさない。設計の版（`audioVersion`）が変わったら今の
  回数から数え直す（番号がずれても前の回数で鳴らさない）。時間の速さ（スロー）は音の
  高さに掛けない（Unity と同じ）。
- **`src/audio/` は Chrono も Filament も GStreamer も知らない**（vehicle/ fluid/ と同じ方針）:
  `AudioFrame`（1 フレームの耳と音源の値型）・`AudioClip`（48 kHz ステレオ int16 に揃えた
  PCM、WAV の読み込み、別スレッドで読む `AudioClipCache` = 音声のスレッドはファイルを
  待たない。まだ読めていなければ loop は読めた時点で、一発の音は 0.5 秒以内に読めたとき
  だけ鳴らす）・`AudioMixer`（1 つの耳の混ぜ合わせ。左右の音量と再生速度はブロックの中で
  直線に動かす = プチプチ鳴らない。1 を超えた分は柔らかく頭打ち）・`AudioOutput`（音声の
  スレッド。開始からの経過 × 48000 に追いつくまで 480 フレーム = 10 ms のブロックを作る
  = 実時間ちょうどの量。0.2 秒より遅れたら飛ばす。1 秒 submit の無いカメラ = 視聴者の
  いないページは回さない）。ドップラーの速度はミキサーが前のフレームとの位置の差を
  シミュレーション時刻で割って出す（音源も耳も。追従カメラなら相対速度 0 = 偽の
  ドップラーが掛からない。音速の半分で頭打ち = 置き直しの跳びを拾わない）。
  **実行中の指示（`audioRt_`）の世代は進むだけ**（`audioSyncLocked`）: RENDER がロックの前に読んだ世代は
  Reset で古くなっていることがあり、古い世代で作り直すと制御器の音量の上書きが消えて、音量 0 で黙らせて
  いた声が 1 フレームまとめて聞こえた（地震の見本で S の瞬間に衝突音が 30 ms 鳴った）。古い世代では
  作り直さず、フレームの世代は中身の世代に合わせる。
- **映像との同期**: 映像の PTS は `appsrc do-timestamp=true` = 絵をエンコーダへ押し込んだ
  時刻 = 描いた時刻 + 読み戻しの遅れ（`Renderer` は非同期の読み戻しで 1〜2 フレーム後に
  届ける）。そこで `Renderer::readbackLatency(view)`（描画を投げてから onFrame までの秒、
  `Capture::submitted` から）を main が `AudioOutput::setVideoLatency` に渡し（ならして
  使う）、`WebRtcStreamer::pushAudio` が音の PTS を「パイプラインの時計の今 + その遅れ」
  から始めて、以後は標本の数で途切れなく進める（40 ms 以上ずれたときだけ付け直す）。
  音の中身は「いま描いた状態」なので、同じ瞬間の絵と音が同じ PTS になる。ブラウザは
  2 本を同じ MediaStream（webrtcbin の sink パッドの `msid`。1.24 は無いが Chrome は
  同じストリームに入れた）で受け、RTCP の送信者報告で揃えて出す。
- **WebRtcStreamer**: ブラウザの offer に Opus（`a=rtpmap:N opus/48000/2`）があり、
  `opusenc` と `rtpopuspay` があるときだけ音声の枝を足す（`appsrc name=asrc` → 
  `opusenc bitrate=128000 frame-size=10` → `rtpopuspay pt=N` → `wb.`）。無ければ映像だけ
  （LOGW）。**offer に映像の種類が無いときは音声を足さない**: 映像の m 行と合わないパッドが
  残ったまま音声の m 行だけが合うと、webrtcbin が `assertion failed: (trans->stream)` で
  プロセスごと落ちる（1.24 で確認）。ブラウザが /stats を読む前に別の種類で繋ぐと起きる。
- **ブラウザ**（`web/app.js` の `connectWebRTC` と `web/audio.js`）: 音声の受信の
  トランシーバ（recvonly）を足し、届いた 2 本を 1 つのストリームにして映像の要素へ
  （繋ぎ直した回線の最初のトラックは前のストリームを置き換える = `videoEl.wizPc`）。
  要素は `muted` で始め（自動再生の制限）、最初のクリック / キーで覚えている設定
  （既定 = 音を出す）に戻す。映像ヘッダーの 🔊（`#vhAudio`）がミュートの切り替え
  （localStorage）。`?popup=1` の窓・PiP は音を出さない（PiP の回線は映像だけを頼む）。
  Inspector の ▶ 試聴だけはこのページの Web Audio（`/camN/clip?file=` を復号して 2D で
  1 回。エディタの道具なので同期とは無関係）。
- **UI**: Inspector の「🔊 オーディオソース」節（`secAudioSrc`。コンポーネント = 音源が付いている物にだけ
  出る、最初の 1 個は「＋ コンポーネントを追加」→ 🔊 オーディオソース。選んだ物に付いた音源の
  カード: 名前・クリップ（▶ 試聴）・音量 / ピッチ・ループ / Play On Awake / ミュート・
  2D ⇄ 3D のスライダー・パン・距離・減衰・ドップラー・付け先のローカル位置・削除）と、
  World タブの「🔊 オーディオ」節（`secAudio`、耳の付け先（カメラ（各ページ）・
  🎥 ○○ に固定・オブジェクト）と音量・ドップラー・音速、
  ワールドに付けた 2D の音の一覧と「＋ 2D サウンドを追加」）。ノードエディタの右クリック
  に「🔊 音を鳴らす / 🔇 音を止める」。コマンドは `edit.audio.add {body, clip, name}` /
  `edit.audio.set {index, キー}`（部分更新、名前は一意）/ `edit.audio.remove {index}` /
  `edit.audiolistener {body, camera, pos, rot, volume, doppler, soundSpeed}`（`present: false` で
  各ページのカメラへ戻す。居ないカメラへの固定は断る）。EditorComponent → Op → 物理スレッド（他の edit.* と同じ配管）。
  `/scene` の `audio`（設計値・耳・assets/ の音のファイルの一覧 = 5 秒ごとに取り直す）。
- **オブジェクトを消すと付いていた音源も消える**（Unity で GameObject を消すと
  AudioSource も消えるのと同じ。ワールドへ移すと原点で鳴り続けて紛らわしい）。耳が
  付いていたらカメラへ戻す。保存は他の付け先と同じく番号を詰めて付け替える。
- **AI のシーン構築**は `<audiosource>` / `<audiolistener>` を書かない（指示文の
  DO NOT WRITE）、履歴の差分は音源の数・名前ごとの変更・耳の変更を 1 行。
- **要る GStreamer の要素**: `opusenc`（gst-plugins-base の opus）・`rtpopuspay`
  （gst-plugins-good）・`decodebin`（WAV 以外のクリップ）。無ければ音声のトラックを
  作らない / そのクリップを読めない（LOGW）だけで、映像は従来どおり。
- **確認**: 文書層は単体テスト（同梱シーンが警告 0 件・`audio.xml` の往復・打ち間違い /
  不正なパス / 範囲の警告・JSON の部分更新とクランプ・`audio:` の信号の解析・ノードの
  種類名）。ミキサーは単体テスト（2D の左右・パン、3D の左右、距離 2 倍で 0.500、
  linear の max で 0、ドップラー 34.3 m/s で周波数 ×1.113（理論 1.111）、一発の音の
  重ね鳴らしと Stop、Reset で loop が鳴り直す・重ならない、エディタで黙る、一時停止で
  声が残る、遅れて読めるクリップ、WAV の読み込みと 22.05 → 48 kHz）。**音声付きの
  WebRTC は GStreamer 1.24（この環境に入れた）の本物の webrtcbin + opusenc とヘッドレス
  Chromium で確認**: 音声と映像の 2 本が 1 つのストリームに届く、実際の index.html /
  app.js で最初のクリックでミュートが外れ 🔊 で切り替わる、映像の種類が合わない offer でも
  落ちない。同期は「白い絵とクリック音を同じ瞬間に出し、2 フレーム遅れて絵を押し込む」
  エンジンと同じ流れで測った: 落ち着いた後の音 − 映像が補正なし 約 28 ms / 補正あり
  約 78 ms（測り方の遅れは補正なしの真値 −66 ms から約 94 ms と見積もれるので、補正ありの
  真値は約 −16 ms = 音が少し早い。人が気づく範囲 −45〜+125 ms の内）。エンジン側
  （SceneAudio / main / Renderer）は Chrono 9.0.0・Filament 1.74 のヘッダで構文検査まで。
- **Window / OpenXR モードの音**（`src/streaming/AudioPlayer.{h,cpp}` + main.cpp）: 2D / 3D の
  混ぜ合わせは web モードと同じミキサー（`AudioMixer` は出力先を知らない）で、出口だけが
  このマシンの音声デバイス。
  * **出口**: `AudioPlayer` = `appsrc（48 kHz ステレオ S16LE）! queue ! audioconvert !
    audioresample ! volume ! <sink>`。sink は config.json の `audio.sink`（GStreamer の sink の
    記述、既定 `autoaudiosink` = OS の既定のデバイス。HMD の音は Quest Link / SteamVR などが
    OS の既定のデバイスを HMD に切り替えるので、そのまま HMD から出る）。PTS は
    `WebRtcStreamer::pushAudio` と同じ付け方（時計の今 + 映像の遅れから始めて標本の数で進め、
    40 ms ずれたら付け直す）で、sink は時計に合わせて出す = デバイスの時計のずれは sink が
    吸収する。音声のスレッドの寝坊ぶんとして appsrc の遅れを 40 ms 申告する（`kPushSlack`。
    これより遅れて着いた標本は sink が捨てる）。デバイスが無い・開けない・途中で消えたら
    音を捨てて、別の sink（既定の autoaudiosink のときだけ。Windows は `directsoundsink`、
    他は pulsesink / alsasink）を試し、一巡したら 3 秒おきに作り直す（映像と物理は止めない）。
    デバイスを開けたかは作った後にバスのエラーで分かるので、1 秒エラー無しで流れたら
    「出せている」と見なして LOGI、警告は sink ごとに 1 回。**実機で、既定のスピーカー
    （Realtek SoundWire）が WASAPI で一時的に開けない状態（`AUDCLNT_E_ENDPOINT_CREATE_FAILED`。
    wasapi2sink も loopback の録音も失敗し、directsoundsink は開けた）を踏んだ**のが切り替えの
    理由（数分後には WASAPI でまた開けた）。
  * **耳は 1 つ = ミキサーも 1 つ**（`AudioOutput(1, …)` のスロット 0。スピーカーが 1 組なので）。
    Window モードの耳は**最後に操作した（キーかボタンを押した）窓のカメラ**（main の
    `audioEar`、最初はいちばん先の窓。耳の窓を閉じたら開いている最初の窓）。耳を替えても
    同じミキサーに別の耳の状態を渡すだけなので、鳴っている音（BGM のループなど）は続く。
    `<audiolistener camera>` で耳を 1 台に決めたシーンは、どの窓を操作してもそのカメラ
    （映像の遅れもそのカメラの窓から。窓が無ければ操作した窓）。
    **耳が替わったフレームは耳の速度を数え直す**（`AudioListenerState::camera` / `attached` =
    どの耳か。ミキサーが前のフレームと比べる）: 位置の跳びを速度にすると、替えた瞬間に
    ドップラーで音の高さが揺れた（6 m 離れたカメラへ替えると 1 kHz が約 0.1 秒 760〜1240 Hz）。
    OpenXR モードの耳は HMD のカメラで、**位置と向きは本当の頭**（`Scene::buildAudioFrame` が
    `Scene::viewBasis` = UI の板と同じ基底を使う。`setHmdHead` の頭が 0.5 s より古ければ
    カメラの基底）= 頭を回すと左右が入れ替わる。`<audiolistener body>` / `camera` を書いたシーンは
    どのモードでもその物 / そのカメラが耳。
  * **映像との同期**: 窓は耳の窓の `Renderer::readbackLatency`（描いてから窓へ押し込むまで）を
    `setVideoLatency` へ、HMD が走っている間は 0（描いた絵がすぐ目に出る）。
  * **設定**: config.json の `audio`（`enabled`・`volume` 0〜2・`muted`・`sink`）。窓の **M キー =
    ミュートの切り替え**（ブラウザの 🔊 に当たる）。
  * **確認**（Windows 実機・Window モード・`audio.xml`）: sink をファイル（`audioconvert ! wavenc !
    filesink`）にして 13 秒録り、2D の BGM・3D のエンジン音の左右の振れ（腕の 1 周 = 3 秒
    周期）・着地音・4 秒ごとのベルが入っていること。既定のデバイス（autoaudiosink）へ出して
    WASAPI のループバックで録り、同じ模様が鳴っていて 21 秒間に無音の 10 ms が 0 個
    （途切れなし）、スピーカーから実際に聞こえること。窓へキーを送って（PostMessage の
    WM_KEYDOWN）、音源を右に見るカメラと左に見るカメラの 2 窓で: 操作した窓のカメラへ耳が
    替わって左右が入れ替わる（キーでもクリックでも）・M キーで無音になりもう一度で戻る・
    ミュート中に替えた耳は戻したときに効いている・`<audiolistener body>` を書いたシーンは
    どの窓を操作してもその物の耳のまま・耳を替えた瞬間も 1 kHz が 1000.0 Hz のまま・
    `<audiolistener camera="back">`（カメラ 1 の name）はどの窓を操作してもカメラ 1 の耳の
    まま・無いスロット / 無い名前 / body との併記は警告して各ページのカメラ（併記は body）。
    web モードで `edit.audiolistener` の camera（固定・無いカメラを断る・物へ付け替え・
    型違い・他のページからは弾く）、`/scene.xml` の `camera="cam1"`、World タブの付け先の
    選択、固定先のカメラを消すと各ページへ戻ること。
    **未確認**: デバイスが消えたときの
    作り直しと別の sink への切り替え（切り替えを足した後は WASAPI が開けたので通っていない）、OpenXR モード（HMD から鳴るか・頭の向きと左右）。
- **未**: AudioMixer のエフェクト（リバーブゾーン・ローパス・グループ）、指向性（cone）と
  spread、HRTF（いまは等パワーのパン = Unity の既定のスペーシャライザ無しと同じ。HMD でも
  上下・前後の定位は出ない）、Unity の
  custom rolloff カーブ、声の総数の上限と優先度、stream / rtsp モードの音声
  （VideoStreamer は映像だけ）、窓ごとの音（耳は 1 つ）、音声デバイスの一覧と選択の UI、録音、クリップの読み直し（ファイルを差し替えたら再起動）、
  物理の衝突から自動で鳴らす（いまはイベントの onCollision → playAudio で組む）。

## 流体（`<water>` + `<fluid>`。`src/fluid/` + `components/FluidComponent` + `physics/FluidParticles`）

流体は 2 段構え（調査の経緯と Chrono の他の選択肢は `docs/fluid.md`）:
**水面**（`<water>`）は物理の系の外にある「水の範囲」で、水面より下の物へ浮力・
抗力を掛けるだけ（水そのものは動かない）。**流体粒子**（`<fluid>`）は
Chrono::Multicore の流体コンテナ（`ChFluidContainer`）が水を粒子で解く（注ぐ・
跳ねる・物を押す）。見本は `assets/scenes/water.xml`（プールに物を浮かべる）・
`assets/scenes/ocean.xml`（風浪の海に物を浮かべる）・`assets/scenes/fluid.xml`（水槽の
ダム崩壊）。

```
シーン文書 <water> / <fluid>（document/FluidTypes.h + FluidXml.h）
  -> EditorState::water() / fluid()（版番号 waterVersion / fluidVersion）
  ├ 水面: FluidComponent::onPhysicsStep が fluid/WaterForces で力を求め、
  │       PhysicsWorld::applyForceAtPoint（力 + 力の対のモーメント）で掛ける
  └ 粒子: シミュレート開始で Scene::buildFluid が fluid/FluidSeed で並べ、
          PhysicsWorld::addFluid → physics/FluidParticles（ChFluidContainer）
描画: FluidComponent::onRender（水面の格子 = Renderer::addWaterMesh + water.mat、流体粒子 =
      つないだ水の表面（別スレッドの FluidSurface → Renderer::addLiquidMesh + liquid.mat）か玉）
```

- **`src/fluid/` は Chrono も Filament も知らない純粋な計算**（自前の `Vec3` / `Quat` =
  `FluidMath.h`。vehicle/ と同じ方針）。`WaterForces` = 波の成分（`prepareWaves`）・
  水面の高さ・法線・水の速度（流れ + 深水波の水粒子の速度）・物 1 個に掛かる力・
  水面の格子と白波、`FluidSeed` = 粒子の六方最密
  配置と玉のメッシュ、`FluidSurface` = 粒子をつないだ水の表面（メタボール + Surface Nets）。境界の FluidComponent / Scene が詰め替える。
- **文書**: どちらも `<worldbody>` 直下の単一要素（地面・テレインと同じ。節が無い =
  無い、`hasWater` / `hasFluid`）。`<water pos size density drag lindrag angdrag flow
  wave period heading wind spread waves seed choppy rgba roughness clarity ior ripple foam
  cells enabled>`（pos の y が静水面、size は X / Z の半分の広さ）。`<fluid spacing density viscosity pressure friction cohesion maxspeed
  recovery relaxation epsilon max surface rgba clarity ior roughness drawscale enabled>` と子の `<block pos
  size velocity/>`（size は半寸法、最大 64 個）。読み書きはヘッダだけの
  `document/FluidXml.h`（文書層のテストに .cpp を足さなくて済むように）。既定値と
  同じ属性は書かない。打ち間違い（`<water level>`・未知の子・箱の無い流体）は warnings。
- **波**（`WaterForces.h` の冒頭が正）: Gerstner 波の和。**うねり**（wave / period /
  heading の 1 本）と**風浪**（`wind` m/s から Pierson-Moskowitz のスペクトルで `waves`
  本。ピーク ωp = 0.877 g / U の 0.6〜3 倍を対数で区切って 1 本ずつ、振幅 √(2SΔω)、
  最後に分散を理論値へ合わせる = 有義波高 0.21 U² / g。向きは heading ± spread、並びと
  位相は `seed`）。`choppy` が波頭の尖り（0 = 正弦波、1 = 本来の Gerstner 波、> 1 = 誇張。
  Σ k A × choppy は 0.9 で頭打ち = 波面が折り返さない）。成分は `prepareWaves` が
  設定か重力の大きさが変わったときだけ作る（物理と描画で別々に持つ、同じ値になる）。
  Gerstner 波は水平にも動くので、(x, z) の高さは「真上に来る静止位置」を 4 回の反復で
  たどって求める（`surfaceHeight`、誤差 1e-6 m 程度）= **描画の格子と浮力が同じ波**。
- **浮力・抗力のモデル**: 箱は 4 × 4 × 4 の小箱に分け、
  小箱ごとに「水面下の割合」（鉛直方向の広がりで直線に近似 = 揺れても力が跳ねない）
  と浮心を出す = 傾いた箱の復元モーメント・波の上で傾く動きが出る。球は球冠の厳密な
  式。三角メッシュ（collision="trimesh"、閉じたメッシュ）は三角形を頂点ごとの水深で
  切り、水面下の部分から発散定理で沈んだ体積と浮心を積分する（切り口は重心の真上の
  水面の高さの水平な面と見なす = 静かな水では厳密、波の上では近似。巻きの向きは全体の
  体積の符号でそろえる。抗力の投影面積は外接箱。`FluidComponent::waterMesh` がメッシュ
  ごとに 1 回詰め替える）。凸包のモデルは geom の半径の球、geom の無いフレーム・固定の物は
  対象外、ソフトボディは全粒子へ等しく（モーメントなし）。抗力は浮心の水に対する
  速度 u で二乗 ½ρCdA|u|u（A = u の向きの投影面積 × 浸かった割合）+ 線形
  ρV_sub c u、回転は ρV_sub L²/6 (c_ang ω + Cd|ω|ω)。**安全弁**: 抗力はそのステップで
  相対速度を反転させない大きさで頭打ち（陽に掛けるため、軽い物・速い流れでも
  発散しない）。既定の減衰（lindrag 2・angdrag 1）は上下の揺れの減衰比 0.1 前後 =
  数回揺れて収まる。付加質量・造波抵抗・水の側の反作用は入れない。
- **力の掛け方**: 力は重心へ `applyForceAtPoint`、モーメントは重心の両側の点へ逆向きの
  力の対（PhysicsWorld にトルクの口が無いので。制御器の `torqueAsCouple` と同じ作り）。
  水の範囲から十分離れた物（外接球が水面と範囲の外）は計算しない。**水面の編集は
  シミュレート中でもすぐ効く**（版番号を見て設定を取り直すだけ）。
- **流体粒子は Multicore + NSC 専用**: `Scene::requiredBackend` が「流体がある →
  Multicore」を選ぶ。ただし Core 専用の機能（ケーブル・ブッシュ・荷重・テレイン・AT・
  直接法・モーダル）が先に勝ち、そのときは Core のまま粒子を作らない（理由は
  backendNote と `/scene` の `fluidStatus.error`）。Multicore の無いビルド・
  `contact="smc"` も作らない。
- **粒子は外せない**（Multicore のデータマネージャは 3 自由度の粒子を足す口しか
  持たない = `FluidParticles.h`）。そこで**シミュレート開始のたびに系ごと作り直す**:
  `enterMode` が、前の開始の粒子が系に残っていれば `rebuildPhysicsWorld` してから
  `buildFluid`（モードはまだエディタなので作り直しはジョイントを張らない）。停止では
  粒子は系に残すが写さない（`fluidLive_` を下ろす = 描画は文書の配置へ戻る。エディタは
  積分しないので残っていても動かない）。シミュレート中の系の作り直し（他の編集が
  引き起こすバックエンド切替など）では `rebuildPhysicsWorld` が粒子も作り直す。
  シミュレート中の `edit.fluid` は Reset か次の開始で効く。**Reset**（`Scene::reset` →
  `resetFluid`）: 作ったときの設計のまま（`fluidBuiltVersion_` = `fluidVersion`）なら
  粒子を足したときの位置・速度へその場で書き戻す（`PhysicsWorld::resetFluid` →
  `Ch3DOFContainer::SetPos / SetPosDt`。数は変わらないので外す必要が無い）。シミュレート
  中に流体を足した / 外した / 設定を変えたなら開始と同じく系ごと作り直す。以前は
  Reset が剛体だけを戻し、粒子は崩れたまま残っていた（実機で報告）。一時停止中の
  Reset でも戻った並びが見えるよう、`snapshot(cut = true)` は粒子も写す（毎ステップの
  snapshot は写さない = パスの終わりだけ）。
- **値の決め方は Chrono の `demo_MCORE_fluidNSC` に合わせた**: 粒子は間隔 spacing の
  六方最密格子（1 粒子の体積 spacing³/√2、質量 = 密度 × それ）、カーネル半径 =
  spacing / 0.9、密度拘束の緩和時間 tau = relaxation × 物理の刻み（既定 4 ステップ）、
  人工圧力の届く距離 = カーネル半径 × 0.2。**細かい刻みが要る**（デモは 1 ms）ので、
  刻みが 2.5 ms より粗いと `buildFluid` が LOGW。見本は 250 Hz × 4 = 1 ms。
- **描画は 2 通り**（`<fluid surface>`、既定 true）。
  **表面（既定）**: 粒子どうしをつないだ水の表面を、透けて屈折する水の材質で描く。
  ①`fluid/FluidSurface`（純粋な計算）が粒子ごとの滑らかな山（メタボール、
  w(q) = (1 − q²)³・半径 R = 1.4 d）を格子（0.5 d、粒子の外接箱 + R だけ）に溜め、
  等値面 iso = 0.75 を **Surface Nets**（等値面をまたぐセルに頂点 1 個、またぐ辺ごとに
  周りの 4 セルで四角形）で三角形にし、1 回ならして、法線は隣の三角形の面積の重み付き
  平均。iso と R は「塊の表面が外側の粒子の中心から約 0.6 d 外・孤立した 1 粒は小さな
  水滴として残る」に較正してある（R を変えたら kIso も測り直す）。②**別スレッド**
  （`FluidComponent::workerLoop`）が組み、描画スレッドは「前の表面ができていれば今の
  粒子で次を頼む・できた表面を送る」だけ（待たない = 1〜2 フレーム遅れて追う。開始 /
  停止の切り替わりと、流体が消えたときに仕掛かりの結果を捨てる番号 `hiddenAtSerial_`）。
  ③`Renderer::addLiquidMesh / setLiquidMesh / setLiquidStyle`（`RendererLiquid.cpp`）:
  頂点と三角形の数が毎フレーム変わるので席を 1.5 倍で取り、余った三角形の席は
  インデックス 0（面積 0）で埋める（プリミティブ数を変える API を使わない = パーティクルと
  同じ方針）。影は落とさず受ける。④材質は `assets/materials/liquid.mat`（lit +
  `refractionMode : screenspace`・`refractionType : solid`、パラメータ baseColor /
  absorption / roughness / ior / transmission / thickness）= 背景が屈折率でずれて透け、
  厚みのぶん吸収で色が付く。吸収係数は「厚み `clarity` (m) の水を通すと rgba の色」に
  なる Beer-Lambert の係数（−ln(rgba) / clarity）、厚みは粒子の上下の広がり + d（大きく
  変わったら入れ直す）。画面空間の屈折なので、液体どうしの重なりは屈折で見えない
  （Filament の約束）。**玉（surface="false"）**: 従来の粒子ごとの正八面体（6 頂点・
  8 三角形）を `Renderer::addSoftShape` の 1 スロットに詰める不透明の玉。どちらの描き方も
  シミュレート中は `Scene::renderFluid`（パスの終わりに写した Chrono の粒子を、姿勢と
  同じ 2 フレームの間で補間した値）、エディタでは文書の配置（`seedFluid` = 開始した
  ときと同じ並び）を描き、エディタでは組み直したときだけ送る。**水面（`<water>`）**は
  格子 1 枚（`cells`、既定 96）を Gerstner の写像で毎フレーム動かし（波が無ければ 1 回
  だけ。縁の点は水平に動かさない = プールの壁と隙間を作らない）、`Renderer::addWaterMesh`
  （`RendererWater.cpp`。三角形の並びは固定、頂点の COLOR に白波と水深）を
  `water.mat` で描く: 画面空間の屈折で透け、透過の割合 = exp(−水深 / `clarity`)、残りは
  `rgba`（深い水の色）の拡散 = 浅いプールは底が見え、深い海は水の色。水深は地面の面
  （`Scene::groundPosition().y`、回転は見ない）まで、地面が無ければ深い海。さざ波
  （`ripple`）は材質の中の法線だけ（8 本の正弦波、遠い所は消す）、白波（`foam`）は面の
  縮み 1 − J の絶対値から（`foamAmount`。風浪は 3 m/s 以下で 0）、波頭は高さに応じて
  明るく。**材質は `blending : transparent`**: opaque だと SSAO が水面自身の波に掛かって
  斜めから見た水面に細かい縞が出た（描いて確認）。代わりに SSAO と SSR は水面に掛から
  ない。**確認**: 表面の組み立ては単体テスト（閉じた面・外向き・塊の
  表面の位置・水滴・2 粒子の連結 / 分離）と Chrono で崩した実際の粒子（1,764 個で
  2〜4 ms・NaN 0・折れ目 0.05% 以下）。描画は **Filament 1.74 の本物の Renderer を
  lavapipe（CPU の Vulkan）で回して**目で確認（`docs/images/fluid_surface_*.jpg`）。
- **UI: 水面と流体粒子はシーンに 1 つずつの「オブジェクト」**（地面・テレインと同じ。以前は World
  タブの「💧 流体」節だった）: Scene タブの Objects 一覧に「🌊 Water」「💧 Fluid」と、Fluid の下に
  水の箱ごとの「▫ Block N」（字下げ）の行が出て、エディタモード×エディタカメラのページではクリックで
  エディタ選択（`EditorState::SelKind::Water / Fluid`、`select.water` / `select.fluid {index, block}`、
  Fluid は sub = 箱の番号、-1 = 流体全体）、右クリックで選択 / 箱を足す・複製 / 削除、Delete キーで
  削除（箱が 1 つだけなら流体ごと）。選ぶと Inspector に `secWater` / `secFluid` 節（欄は以前のまま +
  箱の一覧・「＋ 箱を足す」・選んだ箱の中心 / 半寸法 / 初速・削除）。**ギズモ**（GizmoComponent の
  対象の種類 8 = 水面: 移動 + 拡縮 = 全幅 X / Z（Y は無視）、9 = 水の箱: 移動 + 拡縮、10 = 流体全体:
  全部の箱の中心 `fluidCenter` を動かす。どれも回転は無く移動に丸める、ブラウザも ⟳ を無効にする）は
  `Scene::moveWater / resizeWater / moveFluidBlock / resizeFluidBlock / moveFluid`（PHYSICS、設計値を
  書くだけ・変わらなければ版を進めない）。流体を選んでいる間は全部の箱の輪郭（選んだ箱は黄、他は
  水色）、水面は範囲の枠を描く。追加はアセットパネルの 🌊 Water / 💧 Fluid タイル（無ければ置いて
  サーバーが選択にする・あれば選ぶ）。コマンドは `edit.water` / `edit.fluid`（部分更新、
  `"present": false` で外す、`edit.fluid {addBlock, from}` = from の箱（無ければ最後の箱）の写しを
  +X の隣に足して選ぶ、`{removeBlock: i}` = 消して選択の番号を詰める。キーは `/scene` の `water` /
  `fluid` と同じ = `FluidTypes.h` の `toJson` / `waterFromJson` / `fluidFromJson`）。消えた物・範囲外の
  箱を選んでいたら選択を外す（/scene の editorSel も無い物は none）。`/scene` には `fluidStatus`（作った数・
  打ち切り・作れなかった理由）と `features.fluid`。確認（Windows 実機の web モード・fluid.xml）: 行の
  クリックで選んで Inspector と輪郭、Y 軸のドラッグで箱が上がり粒子が付いてくる、X の拡縮で半寸法が
  変わる、全体の移動で 2 つの箱が同じだけ動く、箱の追加 / 削除 / Delete キー / 右クリック、水面の追加 /
  削除と選択、/scene.xml の往復、2 箱でシミュレートして粒子が増える。AI の指示文は `<water>` / `<fluid>` を
  書かせない（`ScenePrompt.cpp`）、履歴の差分は追加 / 削除 / 変更を 1 行。
- **Multicore のソルバは 1 段（SLIDING）にする**（`PhysicsSystem::useSingleSlidingPhase`、
  `FluidParticles::add` が呼ぶ）: Chrono 9.0 の `ChIterativeSolverMulticoreNSC::SetR` は
  段を分けて回すとき（WizEngine の既定 = SPINNING の多段）に流体の拘束の行数を数え
  違え、最初のステップで Blaze の例外 "Invalid subvector specification" を投げる（本物の
  Chrono で確認）。1 段なら行を丸ごと使う経路を通る（Chrono のデモと同じ設定）。
  代わりに流体のある系では転がり / スピン摩擦が効かない。系を作り直すと元に戻る。
- **重さ**: 速さは粒子の数で決まり、反復回数ではほとんど変わらない（本物の Chrono 9.0・
  4 コアで、1,800 粒子・2 ms 刻み・反復 30 が 1 ステップ 9〜14 ms = 実時間の約 1/5、
  7,400 粒子・1 ms 刻みが 40〜90 ms）。見本の `fluid.xml` は前者。
- **確認（本物の Chrono 9.0.0 = Core + Multicore をこの環境でビルドし、PhysicsWorld を
  同じソースのまま回して）**: 水面の浮力は FluidComponent と同じ掛け方で、密度 500 の
  箱の中心が理論どおり水面で止まる（y 1.0000）・25° 傾けて落とした密度 400 のいかだが
  0.09° まで起き上がり喫水も理論どおり（1.0200）。流体粒子はダム崩壊（`fluid.xml` と同じ
  配置、1,764 / 7,363 粒子）で NaN 0・水槽から漏れる粒子 0〜3・波が反対の壁まで届いて
  0.5 m まで跳ねる・浮いた箱を押し流す、浅い水へ落とした密度 500 の箱が浮く（中心
  0.162 m、水面 ≈ 0.157 m）、Reset で最初の並びへ誤差 0 で戻り 2 回目も同じように
  崩れる（1.2 s 後の到達 0.578 m・平均の高さ 0.054 m が一致）。**実機（エンジン本体）で
  動作を確認済み**（流体粒子。Reset の不具合はそこで見つかった）。静止後の水の高さは非圧縮の値より 1〜2 割低い（密度拘束の
  反復で少し縮む）。文書層・純粋な計算は単体テスト（XML 往復・打ち間違いの警告・
  JSON の部分更新・浮力 / 浮心 / 復元モーメント・密度比どおりの喫水・流れに乗る・
  安全弁・波の式・粒子の配置）。**海の波**: 有義波高が 0.21 U²/g に 1% 以内（風速 2〜
  20 m/s）、逆写像の高さが格子の点と 1.4e-6 m で一致・法線も一致、波の上の箱の浮力の
  1 周期平均が重さと 0.05% で一致、`ocean.xml` の物を本物の Chrono（Core）で 40 秒
  回して NaN 0・全部が波に乗って上下。描画は Filament 1.74 を lavapipe で回して確認
  （`docs/images/ocean_*.jpg` / `water_pool.jpg`）。**エンジン本体での海の確認は未**。
- **空気（シーン全体の設定。`<option density wind airdrag airlift magnus atmosphere
  temperature humidity pressure altitude>`）**: MuJoCo の `<option density wind>` と同じ
  置き場・同じ意味（`SimSettings::airDensity` / `windX..Z` / `airDrag` / `airLift` /
  `airMagnus` / `airAtmosphere` / `airTemperature` / `airHumidity` / `airPressure` /
  `airAltitude`）。**密度 0・atmosphere false が既定 = 無し**（従来の挙動・既定値なら
  書かない）。大気は 1.225。
  * **密度は直接か気象条件から**（`fluid/Atmosphere.h`、純粋）: `atmosphere="true"` なら
    気温 ℃・相対湿度 %・海面気圧 Pa（天気予報の値）・標高 m から湿り空気の密度
    ρ = pd/(Rd T) + pv/(Rv T)（pv = 湿度 × 飽和水蒸気圧 = Buck の式、その場の気圧 =
    標準大気の式 p0 (1 − 2.25577e-5 h)^5.25588）。15 ℃・0 %・101325 Pa で 1.2250、
    20 ℃ 50 % で 1.199、標高 1600 m で 1.010。気象条件は atmosphere="false" でも読み
    書きする（制御器が書いたときの土台）。
  * **制御器（スクリプト）から変えられる**: 信号 `air:<量>`（センサ = density temperature
    humidity pressure local_pressure altitude wind_x/y/z drag lift magnus、アクチュエータ =
    local_pressure 以外）。ControlComponent が毎ステップ書いた値を `fluid::AirOverride` に
    集めて `Scene::setAirOverride` へ渡し（後の制御器が勝つ。書く制御器が無くなれば空）、
    流体・車両の係が同じステップに `Scene::airNow()`（文書 + 上書き = `resolveAir`）で使う
    （登録順が Control → Fluid → Vehicle なので同じステップから効く）。上書きは書いた
    世代（runGeneration）とシミュレート中だけ効き、**文書は書き換えない**（止める・
    Reset で文書の値へ戻る。保存されない）。気象条件を 1 つでも書けば密度は気象条件から
    計算し直す、density を書けばそれが勝つ。範囲は `clampAir*`（文書の clampSim と同じ）。
    センサはステップの始めに 1 回取った値（前のステップの上書き込み）。
  * **今の値は `/scene` の `air`**（密度・気象条件から出したか・その場の気圧・
    スクリプトの上書き中か。`Scene::airJson`）で、World タブに「実際の密度」を出す。
  * 式は `fluid/AirDrag.h`（純粋、冒頭が正）:
  * **抗力** F = −½ρ Cd A |u| u（u = 速度 − 風、A は u の向きへの投影面積 = 箱は回転込み、
    球は πr²、Cd は箱 1.05・球 0.47 × airdrag）を重心へ。箱は回転にも面ごとの二乗抵抗。
  * **揚力**（airlift、箱とメッシュ）: 3 組の面をそれぞれ平らな板として C_L = sin 2α
    （平板の形）。立方体は打ち消して 0、薄い板・棒ほど効く。重心に掛ける（圧力中心の
    ずれ = ひらひら・風見は無し）。
  * **マグヌス**（magnus、当たり判定が球の物だけ）: C_L = S / (2.022 S + 0.981)、
    S = r|ω⊥| / |u|、向き ω × û（逆回転で浮く・横回転で曲がる）。
  * 安全弁: 抗力はそのステップで相対速度・角速度を反転させない、揚力とマグヌスは 1 ステップの
    速度変化を |u| の半分まで。
  * **メッシュ**（collision = model / trimesh）は当たり判定の外接箱で受ける
    （`Scene::meshHalfExtents`、凸包か三角形から 1 回だけ。読めなければ球で、マグヌスは無し）。
  * **車輪のある物（駆動系あり）の車体**は形からの力を受けず、`<powertrain drag>`（CdA）で**シーンの密度と風**を受ける
    （`VehicleModel::setAir`、VehicleComponent が毎ステップ渡す）。シーンの密度が 0 なら従来の
    1.225 kg/m³・無風 = 古い文書の走りは変わらない。車の形（Cd 0.3 前後）は箱の Cd 1.05 ×
    箱の面積と合わない（4 倍近く強くなる）ので、CdA は車両側に残してある。
  * 掛けるのは FluidComponent の水と同じループ（水に浸かった割合ぶんは減らす）。対象外は
    固定の物と geom の無いフレーム。速度減衰（lineardamping）とは別で両方効く。
  * UI は World タブのシミュレート設定の「空気抵抗」（チェック・密度の決め方 = 直接入力 /
    気象条件から・密度・気温・湿度・海面気圧 hPa・標高・風 X Y Z・Cd / 揚力 / マグヌスの
    倍率 = `edit.sim` の `airDensity` / `airAtmosphere` / `airTemperature` / `airHumidity` /
    `airPressure`（Pa）/ `airAltitude` / `wind {x,y,z}` / `airDrag` / `airLift` /
    `airMagnus`）。
  * 入れていない: 物どうしの風よけ・突風 / 乱れ・物ごとの係数・流れの可視化。
- **未**: 水平線まで続く海（カメラに付いて動く格子）、水中から見た水面（霧・
  コースティクス）、岸や物の周りの泡、水の側の反作用（物が水を押しのけて
  水面が盛り上がる・航跡）、砕け波、粒子の表面の泡・しぶきの白さ・コースティクス、粒子と水面の
  併用時の相互作用（別々に効く）、流体粒子の UI での箱の追加、Chrono::FSI（SPH・CUDA）。

## ソフトボディ（`src/scene/SoftLattice.{h,cpp}` + `PhysicsWorld::addSoftBody` + `Renderer::addSoftShape`）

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

## ノード＆ビーム構造（汎用のソフトボディ。`src/nodebeam/` + `components/NodeBeamComponent` + `scene/SceneNodeBeam.cpp`）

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

## UI（Canvas。`src/ui/` + `scene/UiState` + `components/UiInputComponent` / `UiRenderComponent`）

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

## プレハブ（`src/components/PrefabComponent.{h,cpp}` + `scene/PrefabDefaults` + `scene/PrefabFrame.h`）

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

## ギズモ（`src/components/GizmoComponent.{h,cpp}`）

選択中のオブジェクトに出る Unity 風の移動 / 回転 / 拡縮ハンドル。
**エディタカメラ専用**: 操作はそのページからだけ受け、描画もそのビューに
だけ出す。バッチを `Renderer::kLayerEditorOnly` レイヤに置き、エディタ
カメラのビューだけ `setViewEditorLayerVisible` で見せている（シーンは全
ビュー共有のままなので、レイヤで映る/映らないを切るのが一番安い）。

- **サーバー側で 3D の線として描く**。ブラウザに届くのは映像なので、HTML/SVG で
  重ねるとカメラを回した瞬間にオーバーレイだけ先に動いて映像が 1〜2 フレーム
  遅れる。シーンの中の線にしておけば必ず同じフレームに乗り、手前の物に
  隠れる挙動も勝手に付いてくる（グラブ線と同じ理屈）。
- **当たり判定は NDC（画面）上**でやる（`scenemath::distanceToSegment2D`）。
  3D で線との距離を測ると奥の軸ほど掴みにくくなり「見えているとおりに掴めない」。
- **`pick` を最初に見る**ので、コンポーネントの登録順は
  UiInput → Gizmo → Camera → Box → UiRender（Scene のコンストラクタ。UI の枠・
  つまみがギズモより先、UI の描画が最後）。ハンドルに当たったら `pick` を
  そこで止め、選択の作り直しと自由移動（グラブ）に渡さない。カメラごとの
  状態（`cams_`）はコンストラクタでカメラ数ぶん作り切る（以前は最初に
  呼ばれたときに作っていて、INPUT・PHYSICS・RENDER が同時に伸ばせた）。
- **ドラッグ中は開始時の値しか見ない**（開始姿勢・開始座標系・軸上の開始
  パラメータ）。現在値から差分を取ると、適用結果が次のフレームの入力に
  混ざって発散する。
- 回転は atan2 の折り返しを差分の積み上げで吸収する。ワールド軸の回転は
  `q_new = AngleAxis(角度, 軸) * q_start`。
- **オイラー角と四元数の変換は `SceneMath.h` に 1 か所だけ**
  （`quatFromEulerDegrees` / `eulerDegreesFromQuat`、順序は R = Rz*Ry*Rx）。
  インスペクタの数字・ギズモの回転・Chrono に渡す姿勢がここで揃う。
- 線は `Renderer::configureLineBatches` / `setLineBatch` で色ごとに 1 個の
  レンダラブルに詰める（1本1レンダラブルのグラブ線方式では回転リング
  144 本が重すぎる）。頂点数は固定にして余りは**面積 0 の三角形**で埋める
  ＝実行中にプリミティブ数を変える API（版によって名前が違う）を使わずに済む。
  中身が前回と同じフレームは転送を省く。
- **バッチには太線と塗りつぶしの面を混ぜられる**（`wizengine::BatchShape`）。
  1 スロットは「四角 2 枚 = 4 三角形」ぶんの席で、太線はそれを丸ごと（板 2 枚）、
  塗りつぶしの四角は片側だけ使い、残り半分は 1 点に潰す。三角形は `d = c` の
  四角として渡す。おかげで矢じり（塗った円錐）・平面ハンドル・拡縮のつまみを、
  インデックスバッファもレンダラブルも作り直さずに同じ入れ物へ入れられる。
  面の向き（巻き方）は `culling : none` なので気にしなくてよい。
- **Filament に線の太さは無い**（`PrimitiveType::LINES` はどのバックエンドでも
  1 ピクセル）。太く見せるため、1 本を**直交する 2 枚の板**＝4 三角形として
  描く（`Renderer::buildTube`）。カメラを向く 1 枚の板にすると別のビューから
  真横になって消えるので、向きに依存しないこの形にしてある。両面を出すため
  `line.mat` に `culling : none` が要る。太さは本ごとに渡す: バッチは全カメラ
  共有だが、太さはそのギズモを見ているカメラからの距離で決まるため。
  太さの調整は `GizmoComponent.cpp` の `kThickness` / `kRingThickness`
  （ギズモ長さに対する割合。0.03 で 720p の約 4 ピクセル）。
- ハイライトのために、掴んでいないときだけブラウザが `hover` を ~14Hz で送る。
  押す前にどの軸を掴めるか分からない、では使いづらいため。
- **Y=0 のグリッドは太線バッチではなく細線セット**（`Renderer::addLineSet` /
  `setLineSet`、1 ピクセルの LINES）。作業の目安にポリゴンのコストを払わない:
  頂点は 1 本 2 個（太線の 1/4）で塗りも無く、頂点を作り直すのは表示の
  ON/OFF か間隔が変わったときだけ（`GizmoComponent::onRender` が前回値と
  比較）。本数が変わったらレンダラブルごと作り直す＝実行中にプリミティブ数を
  変える版依存 API を避ける、はバッチと同じ方針。セットは灰（格子）・赤
  （X 軸）・青（Z 軸）の 3 本立てで、エディタ専用レイヤに乗る。
  広さは `kGridHalf`（50m ＝ 100×100m。見える地面 16m・物理の床 20m より
  広い作業目安なので、床の外はシミュレートで落ちる）。表示と間隔は
  GizmoSettings（`grid` / `gridStep`、Inspector タブ、下限 0.25m）。
- **ジョイント線の表示**も GizmoSettings（`jointLines`、⚙ の「ジョイント線」）。
  線はサーバーが全ビュー共通で描く（`Scene::applyToRenderer`）ので、切ると
  エディタ / シミュレート・全カメラで消える。地面につないだジョイントは「アンカーの
  真下の床」まで線を引くので、宙に浮いた機構（V6 のピストン・バルブ・カム）では
  床へ伸びる縦線が並ぶ - そのための切替。

## イベントアセット（ノードベースのイベント設計）

映像上のノードエディタ（ギズモバーの ⚡、Node-RED 風）で組む「トリガー →
アクション」。**中身（ノードとワイヤー）は名前付きの「イベントアセット」で、
オブジェクトかシーン全体に付けて初めて動く**（Unity のスクリプト資産と同じ
関係）。1 つのオブジェクトに何本でも付けられ、同じアセットを複数の
オブジェクトに付け回せる。

**エンジンには「マウスで掴んだら動く」も焼き込んでいない**。掴みの計算
（対象・カーソルの指す点）は `Scene::pointerGrab` が出すだけで、実際に
引き寄せるのは既定シーンに付いているイベントアセット `pickup`
（onGrab → grabPull）。外せば掴んでも動かなくなり、差し替えれば挙動を
ノードで書き換えられる。**掴めない物の印 `<body grabbable="false">`**（`BodyDesc::grabbable`、JSON
`grabbable`、Inspector の「掴める」）: シミュレート中のクリック / タッチ（`Scene::pickBoxAt` が
当たった物が印付きなら何も選ばない = 当たりはそこで止まり、後ろの物も掴まない）と XR の手
（`updateXrHands` の掴める物の判定）から外し、OnGrab の候補（`runEventGraph`）にも入れない。
エディタでの選択・配置には効かない。部屋・建物のような「揺らすけれど人が引っぱる物ではない」
もの向け（地震の見本の部屋）。確認（Windows 実機の web モード・earthquake）: シミュレート中に
部屋の壁・床・天井を押しても選ばれず、棚は選ばれる・エディタでは同じ点で部屋が選ばれる・
Inspector の切り替えと `/scene.xml` の往復・型違いの値は無視。**掴みは入力の種類で 2 本に分けてある**: OnGrab の `source`
（文書は `<node type="onGrab" source="mouse|hand">`、NodeDesc では text、空 = どれでも。
`ed::normalizeGrabSource` / `grabSourceMatches`）で、`pickup` = マウスと XR の手、
`pickup_touch` = タッチ（ブラウザの指・スマホの画面モード）。中身は同じ 2 ノードで、入力ごとに
強さを変えたり片方だけ外したりできる（2 本とも「どれでも」だと 1 つの掴みを両方が引いて力が
2 倍になる）。掴みの種類は `pick` / `drag` の `touch`（BoxController の `setPointer(x, y, touch)` →
`PointerGrab::touch`）、手は `PointerGrab::hand`。ノードエディタの OnGrab に「入力」（マウス /
タッチ / 手）のチェック。知らない名前だけの source は warnings。イベントの節を持たない文書と
全消し（`edit.clear`）は `Scene::resetEventsToDefaults()` が pickup・pickup_touch を
作って付ける（ライトを 1 灯も書かない文書が初期構成で開くのと同じ扱い）。同梱のシーンも pickup の
隣に pickup_touch を持つ。source の無い古い pickup だけのシーンはタッチも pickup が引く（そこへ
pickup_touch を足すときは pickup に `source="mouse|hand"` を書く）。確認（Windows 実機の web モード）:
タッチ / マウスの掴みで物が持ち上がる、pickup_touch を外すとタッチだけ・pickup を外すとマウスだけ
効かなくなる、`/scene.xml` の往復、ノードエディタのチェック（全部入れると空 = どれでも）、同梱の
全シーンが文書の警告 0 件。スマホ（AQUOS A401SH・画面モード・default）: 球に触れて
引き上げると指の位置にぴったり付いてくる（座標の換算どおり）・離すと落ちる・何も無い所の
スワイプでは画面が動かない（いずれも adb の input motionevent で）。PC 版ビューアの窓（xr_gallery）: 左ドラッグでティーポットを掴んで持ち上げる・空振りの左ドラッグで
向きが変わらない・右ドラッグで見回す（PostMessage でマウスを送って）。

**カメラのマウス操作は、エディタカメラが組み込み・シミュレート中の他のカメラはイベント**
（`CameraControlComponent::routeInput` が唯一の振り分け）: エディタモードの全カメラと、
シミュレート中のエディタカメラ（`scene.editorCamera`）は組み込みの操作でイベントを通らない。
シミュレート中の他のカメラは**イベントを付けたシーンだけ**動く（付いていなければ動かない =
作者が決めた画角のまま。以前は全カメラが既定で付く `camera_control` で動いていた）。エディタの
無い起動（Window / XR モード）は、イベントのトリガーが受ければそれ、受けなければ組み込み
（窓が見回せなくならないように）。ブラウザ（app.js）と Window の窓
（main.cpp）は、カメラのドラッグとホイールを**マウスの生の入力** `mouse {type: drag|wheel,
button 0 左 / 1 中 / 2 右, ctrl, shift, alt, dx, dy}`（px。ホイールは 1 刻み = 100 px の縦の
移動で手前へ回すと正、タッチの 2 本指 = 右ドラッグ、ピンチ = ホイール、何も掴まなかった
1 本指 = 左ドラッグ）として送るだけで、何に使うかはサーバーが決める
（`CameraControlComponent`、Scene.cpp）: 組み込みの操作は左 = 回す・右 / 中 =
平行移動・ホイール = 寄る、イベントは `Scene::runInputEvents` が付いているアセットの
**トリガー OnMouseDrag（🖱 ドラッグしたら。`button` = left / middle / right、空 = どれでも）/
OnWheel（🛞 ホイールを回したら）**（どちらも `keys` = 押していなければならない修飾キー
"ctrl+shift" など、空 = 問わない。NodeDesc では element / text）へ流し、繋いだ**アクション
CameraRotate / CameraPan / CameraZoom**（入力の量でカメラを動かす。target = カメラ番号、
-1 = 操作したページのカメラ。`scale` = 感度の倍率、0 = 1 倍・負 = 逆向き。量の換算は
組み込みと同じ 1 px = 0.005 rad・px のまま・1 刻み = 距離 ×e^0.12 = `kInputRotateRadPerPx` /
`kInputZoomPerNotch`）を動かす。組み込みと同じ割り当て（左ドラッグ → 回す、右 / 中 → 平行
移動、ホイール → 寄る）の共通イベント `assets/events/camera_control.xml` があり、**新規シーンにも
同梱シーンにも付けていない** = 要るシーンでユーザーが付ける。**入力のトリガーは INPUT スレッドがその場で評価する**（物理のステップを
待たない = 一時停止中も効き、遅れも組み込みと同じ）ので、一覧は `graphRt_`（PHYSICS 専用）と
別の写し `inputGraph_`（graphVersion が変わったら取り直す）を持ち、**繋いだ先で動くのは
カメラの入力アクションだけ**（他のアクションは物理の状態を触るので繋いでも何もしない）。
どのクライアントもカメラのドラッグは Ctrl を押している間だけ送る（Ctrl 無しの左ドラッグは
物を掴む = pickup）。矢印キー（`camera`）はどちらのモードでも組み込みのまま。

- **型は EditorTypes.h**（`NodeKind` / `NodeDesc` / `WireDesc` /
  `EventAssetDesc`）。トリガーは衝突（OnCollision）・開始（OnSimStart）・
  毎フレーム（OnUpdate = シミュレート中の毎ステップ）・
  タイマー（OnTimer）・掴み（OnGrab）、アクションは色（SetColor）・力
  （ApplyImpulse）・固定（SetFixed）・引き寄せ（GrabPull）・ライトの色/強さ
  （SetLight*）・カメラ（CameraLookAt / CameraBehind / CameraOrbit）。**名前付きメッセージ
  （OnMessage、📨「メッセージを受けたら」）**: 文書は `<node type="onMessage"
  message="名前">`（`NodeDesc::element`、空 = どの名前でも）。送るのはブラウザの
  `event.send {name}`（ノードの ▶、名前は `sanitizeSafeName`）とシミュレートの AI で、
  どちらも `Scene::postMessage`（エディタ中は断る。積んだときの `modeEpoch` と違う
  メッセージは捨てる = モードをまたいで発火しない、最大 64 件）→ 物理スレッドの
  `collectMessages` が次のステップで受ける。1 通につき合う名前のノードが 1 回ずつ
  発火する。ワイヤーはトリガー →
  アクションの 1 段だけ（連鎖なし）。target の指す種別は
  `nodeTargetKind(kind)` が唯一の定義（object / light は保存で番号が詰まるので、
  詰め替え・掃除が全部ここで分岐する）。
- **対象を書かない（target = -1）が既定**。実際の相手は実行時に決まる:
  ①番号を書いてあればそれ ②トリガーが渡してきた物（OnGrab が掴んだ物・
  OnCollision が触れた物）③そのアセットを付けたオブジェクト。定義は
  `Scene::graphTarget` の 1 か所で、これがあるからアセットを付け回せる。
  ライトとカメラは付け先になれない（付けるのはオブジェクトかシーン全体）
  ので、番号を必ず明示する。
- **アセット本体は EditorState**（ジョイントと同じ mutex 流儀）。ノード id は
  **アセットの中で**一意で、削除しても再利用しない（ワイヤーが別のノードを
  指し直すため）。別のアセットとは番号が重なってよいので、**編集コマンドは
  必ずアセット名を伴う**（edit.node.* / edit.wire.* の `asset`）。作成・削除・
  付け外しは edit.event.add / remove / attach / detach。付け先はオブジェクト側が
  `BodyDesc::events`（Scene が持つ = 保存で番号が詰まっても付け替え不要）、
  シーン全体は `EditorState::worldEvents`。
- **実行は物理スレッド**（`Scene::runEventGraph`、`physics_.step()` の直後 =
  そのステップの接触を見る）。走るのは「付いているアセット」の数だけの
  **実体**（`GraphRuntime::Instance` = アセット + 付け先）。毎ステップのロックを
  避けるため、`EditorState::graphVersion()`（変更ごとに進む版番号。オブジェクトの
  増減と付け外しでも `bumpGraphVersion()` で進む）が変わったときだけ一覧を
  コピーする。タイマー等の実行状態は **（アセット名, 付け先, ノード id）で引く**
  ので、シミュレート中の編集で他のノードの状態がリセットされない。
- **衝突は「新しく触れたペア」だけ**。NSC は載っているだけでも毎ステップ接触が
  立つので、続いている接触は候補にせず、さらに**最初の収集パスは覚えるだけ**
  （priming）にして開始時点で触れていたぶんを発火させない。**ぶつかった瞬間は
  触れてから 0.05 秒の窓**（`kCollisionEnterSeconds`）: 接触はエンベロープ（面が
  触れる数 mm 手前）で先にでき、ゆっくり着地した物はその最初のステップの力が
  ほぼ 0 になるので、1 ステップだけ見ると minforce で落とされてその着地は二度と
  鳴らなかった。窓の間に条件（minforce・向き）を満たした最初のステップで、1 回の
  接触（`GraphRuntime::contacts` の通し番号 = 触れてから離れるまで）につき 1 回だけ
  発火する（`InstanceState::firedContacts`）。minforce 0・向きの指定なしなら従来
  どおり触れた最初のステップで鳴る。本物の Chrono 9.0.0（Core）で `audio.xml` と同じ配置を回して、触れた
  最初のステップの力が 0 N の接触（箱どうし）が実際に出ること、それを 8 ms 後の 5.3 N で
  拾えることを確かめた。接触の列挙は
  `PhysicsWorld::activeContactPairs()`（`ReportContactCallback` を走査、
  ChBody* → physId は追加時に作る逆引きマップ）。Multicore の接触コンテナが
  `ReportAllContacts` を実装しない版では空が返る＝衝突トリガーだけ効かない。
- **アクションは実行時の上書き**で、desc（設計値）は書き換えない。色は
  `GameObject::runtimeColor`、ライトは `LightItem::runtime*`（syncLights が
  実体へ流す直前に重ねる）、固定は `fixedTouched` に記録。シミュレートの
  開始・停止・Reset で `resetGraphRuntime()` が全部戻す（姿勢が desc へ戻るの
  と同じ原則）。SetColor が効くのは組み込みメッシュ描画だけ（glTF
  インスタンスは個別のベース色を持てない）。ApplyImpulse は
  F = m・Δv/dt を `applyForce` に渡す＝レート非依存で Δv がそのまま乗る。
- **掴みトリガー（OnGrab）は毎ステップ・カメラごと**に発火し、掴んだ物と
  カーソルの指す点を文脈として渡す。受けた GrabPull がサーボ
  （F = m・(kp・e − kd・v)、加速度は上限で頭打ち）を毎ステップ掛け、
  引っぱり線（`Scene::setGrabLine`）も引く。ばね定数は `BoxController::Config`
  （SceneConfig.h）で、ノードの value はその倍率。**エディタモードの
  置き直しは今までどおり C++**（BoxControlComponent::onEditorStep）: 配置作業は
  シミュレートではないので、スクリプトの有無に左右させない。
- **カメラのアクションは 3 つの部品で、追従は組み合わせで作る**（一式の
  「追従」ノードは置かない）: 注視（`cameraLookAt`、注視点を物 + 高さ
  `height` へ）・後ろへ回る（`cameraBehind`、方位を物の後ろ = ボディ +Z へ
  `smooth` 秒の時定数で。`angle` でずらす）・距離と仰角（`cameraOrbit`、
  `distance` / `elevation`、0 = マウス操作のまま）。target はカメラ番号
  （追加時は選択中のカメラ、無ければエディタカメラ以外で最初に居るカメラ）、
  other は相手（-1 = 文脈の物 / 付けた相手）。**どれも「そのステップの
  カメラへの注文」**: 物理スレッドは `graphRt_.rigs` に書いて毎ステップ
  `cameraRigs_` へ写すだけで、**カメラを動かすのは RENDER スレッド**
  （`Scene::updateCameraRigs`、applyToRenderer が描画と同じ補間した姿勢で）。
  物理スレッドで動かすと別のステップの物の姿勢と組み合わさって、追わせた
  物が画面で震えるため。そのため main は **applyToRenderer の後に**各カメラを
  ビューへ当てる。注文は項目ごとに時刻を持ち、`kCameraHoldSeconds`（0.25 s）
  来なければその項目だけ手放す = **毎フレーム（OnUpdate）から繋げば追い続け、
  1 回だけの発火ならそこで止まる**。シミュレートを止める・Reset する
  （`rigGeneration_` が進む）と掛かる前の視点へ戻す。見本は
  `assets/scenes/vehicle.xml` の `follow_car`（onUpdate → 3 つ、Camera 1。
  編集の視点 = Camera 0 は取られない）。
- **シーンの切り替え（アクション LoadScene、🎬「シーンを切り替える」。Unity の
  SceneManager.LoadScene + Play モード。`scene/SceneSwitch.cpp`）**: 文書は `<node
  type="loadScene" scene="名前">`（`NodeDesc::element`、assets/scenes/<名前>.xml。**空 = 今の
  シーンを読み直して最初から** = リトライ。名前の決まりは英数字と _ -、`.xml` は落として
  読み、他の字を書いたら警告して詰めた名前で読む）。target は持たない。ノードエディタの
  欄は保存済みシーンの選択（/scene の `files`）。シミュレート中に発火すると
  `requestSceneSwitch` で頼むだけで、**そのステップのイベントを全部終えてから**
  （`stepPhysics` の終わり = `startSceneSwitch` → `switchSceneTo`）読み込む = イベントの実行中に
  一覧を作り直さない。同じステップで何度来ても最後の 1 つ。読み込んだら**開始の手順をやり直す**
  （`enterMode` の中身を `beginSimulationRun` / `endSimulationRun` に分けた。設計の姿勢・
  ジョイント・ケーブル・流体粒子・モーダル。`resetGraphRuntime` も通るので OnSimStart は
  新しいシーンでもう一度発火し、世代（runGeneration）が進んで制御器・音・車・XR のリグも
  やり直す）。モードはシミュレートのまま（modeEpoch は進まない）。読めない名前は今の
  シーンに留まり、ステータスと LOGW に理由。**戻り先**: 最初に切り替える直前の
  `document()` の写し（`Scene::SwitchReturn`、シーン名と保存の目印 `libBaseline_`・変更の
  ある共通イベントの名前も）を持ち、**シミュレートを止める（エディタへ戻る）・Reset で
  その写しへ戻す**（`restoreSwitchedScene`。Reset は戻してから始め直す = 「最初から」）。
  戻すときは共通イベント・グローバルの計算式 / プレハブ・共用 UI を**ファイルから読み
  直さず写しの中身を使い**（`loadKeepsLibraries_`）、目印も入れ直す = 走らせる前の未保存の
  編集は失われず、戻った後の 💾 保存でそれまでどおり書かれる。テレインの格子は写しに
  入らない（.terrain が持つ）ので、**テレインに未保存の編集があるときは切り替えを断る**
  （ステータスで知らせる）。戻すとテレインの取り消しの記録は消える（保存済みの形には
  戻る）。利用者が自分で読込・📄 XML の適用・全消しをしたら戻り先は捨てる
  （`loadDocument` の先頭。切り替え / 戻しそのものは `sceneSwitching_` で除く）。走らせて
  いる間の編集（シミュレート中の edit.*）は、戻すと切り替える前のシーンの状態になる
  （Unity と同じ）。Window / XR モードにはエディタが無いので、Reset だけが戻す。XR モードは
  切り替えのたびに HMD のカメラを選び直し（`Scene::ensureHmdCamera`）、Window モードの窓の
  タイトルもシーン名を付け直す（`VideoStreamer::setTitle`）。シミュレートの AI はメッセージ
  （OnMessage → LoadScene）で切り替えられる。掴んでいる最中に切り替わっても、読み込みが
  選択を外すので切り替え先の物を掴んだままにはならない（掴み直す）。Multicore のシーンでは、
  前のシーンの退避したボディを開始の手順が系ごと作り直して捨てる（上の「削除しても番号は
  詰めない」の項）。
  **フェード（暗転）**: ノードの「フェード」（文書は `fade="true"`。既定は無し = その場で
  切り替える = 古い文書はそのまま）・秒数（`fadetime`、既定 0.5 s = `kSceneFadeSeconds`、
  0.05〜10）・色（`fadergba`、リニア値、既定は黒）。NodeDesc では value（0 / 1）・seconds・
  color。fadetime / fadergba は既定値なら書かない（フェードを切っても値は残す = もう一度
  入れると戻る）。loadScene に `seconds` / `rgba` を書いたら警告して無視、fade の綴り違いは
  警告してフェード無しで読む。時刻は**シミュレーション時刻**（`simClock_`）: 暗くなる
  （fadetime）→ 0.1 s 保つ → 切り替える → 0.1 s 保つ → 明ける（fadetime）。切り替えるのは
  **描画が補間に使う前のフレーム（`framePrev_`）も真っ暗になってから**（`advanceSceneFade`）=
  古いシーンの絵が暗転の中に混ざらない。暗くなっている間も古いシーンは走り続ける。一時停止
  すると暗転も止まり、時間の速さ（スロー）でゆっくりになる。暗くなっている途中に来た切り
  替えは無視（先の 1 つが勝つ）、明けている途中に来たフェード付きの切り替えは今の暗さから
  暗くし直し、フェード無しの切り替えはその場で切り替える（明けるのは続く）。止める・Reset・
  利用者の読込・📄 XML の適用・全消しは暗転ごと取り消す（`cancelSceneTransition`、すぐ
  明るくなる）。ファイルは頼んだ時点で読む（読めない名前・テレインの未保存で断るときは
  暗くならない）。**暗さはフレームに載せて描画へ渡す**: 物理スレッドの `snapshot` が
  `sceneFadeLevel(simClock_)` を `latestFade_` に書き、`endPhysicsPass` が `PoseFrame::fade` へ、
  `buildRenderFrame` が姿勢と同じ α で補間した `renderFade_` を作り（色は暗い方のフレームの
  色）、`applyToRenderer` が `Renderer::setScreenFade` へ渡す。**描画**は
  `src/render/RendererFade.cpp` + `assets/materials/fade.mat`（unlit・transparent）: 各カメラの
  ビュー（映像・Window の窓）と OpenXR の目の最後に（UI のビューより後 = UI も覆う）、ビュー
  いっぱいの板 1 枚だけの専用シーンを、`BlendMode::TRANSLUCENT`・後処理なしの小さなビュー
  （`ViewSlot::fadeView`、初めて暗くなったときに作る）で重ねる。色は sRGB へ直して濃さを
  掛けた乗算済みの値（濃さ 1/512 未満は描かない）。AI の見直しのスクリーンショットには
  重ねない。**音も一緒に消える**: 耳の音量 × (1 − 暗さ)（`buildAudioFrame`。ミキサーが音量を
  ブロックの中で直線に動かすのでプチプチ鳴らない）= 真っ暗の間は無音。
  **見本は `assets/scenes/switch_title.xml`**: タイトル →「スタート」
  ボタン（onUiClick）→ `switch_stage1`（坂を転がるボールがゴールに当たる = onCollision）→
  `switch_stage2`（ボールを掴んで運ぶ。赤い床に触れたら scene 空のやり直し、ゴールに
  触れたらタイトルへ）。スタート・次のステージ・タイトルへは黒く暗転、赤い床のやり直しは
  赤く 0.3 秒で暗転（`fadetime` / `fadergba` の例）、「やり直す」ボタンはフェード無し。ステージには「やり直す」「タイトルへ」のボタンもあり、制御盤と
  シミュレートの AI 向けにメッセージ start / next / retry / title も受ける。流れは各シーンの
  ワールドに付けた 1 本のアセット（title_flow / stage1_flow / stage2_flow）。どのシーンも
  `<option>` を書く（書かない文書は今の設定のまま読むので、切り替える前のシーンの重力や
  レートを引き継いでしまう）。確認: web モードで切り替え・空の名前の読み
  直し・停止で元のシーン（未保存の追加と共通イベントの未保存の変更込み）へ戻る・Reset で
  元から始め直す・無い名前で留まる・XML の往復と警告、Window モードで切り替え・Reset・
  窓のタイトル（Windows 実機）。見本の 3 シーンで、ボタン・衝突・掴んで運ぶ・赤い床での
  やり直し・メッセージ・停止 / Reset の戻り先（Windows 実機の web モード。どのシーンも
  警告 0 件）、Multicore のやり直しを 5 回続けてもボディ数と物理の時間が増えないこと
  （softbody.xml にメッセージのやり直しを足した一時シーン）。XR モード（HMD）は未確認。
  フェードは Windows 実機の web モードで、映像の明るさを時系列で測って確認: 暗くなる・
  保つ・切り替える・明けるの時間、赤い暗転の色（sRGB で 179 / 25 / 17）、フェード無しは暗く
  ならない、一時停止で暗転も止まる、暗転中の停止 / Reset ですぐ戻る、明ける途中の再要求と
  暗くなる途中の無視、ノードエディタの欄と XML の往復・警告、届いた音（WebRTC の音声の
  RMS）が暗転に合わせて −34 dB → 無音 → 戻る。Window / XR モードのフェードは未確認
  （描く経路は同じ `renderFrame` / `renderXrEye`）。
- **ノードの見出し行の ✕ はドラッグの始まりにしない**（nodesEl の
  pointerdown で `.ndDel` を先に弾く）。ポインタをキャプチャすると続く click が
  キャプチャ先へ送られ、✕ の onclick が呼ばれなかった。
- **対象が消えたノードは掃除**（`pruneGraphForRemoved`、ジョイントの掃除と
  同じ判断）。OnCollision の相手フィルタだけが消えたときはノードを残して
  「何でも」(-2) に戻す。**番号を書いていないノード（target = -1）は触らない**:
  付け先が消えても、アセットは他の相手に付けられる部品として残る。
- **文書では `<asset>` の `<event name>`**（中身）と、`<body>` の
  `<event name/>` / ルートの `<events>` の `<event name/>`（付け先）。保存で
  オブジェクト・ライトの番号を詰めるのに合わせて target / other も付け替える
  （ライトにも remap 表が要る）。読込はジョイントと同じく base / lightBase
  ぶんずらす。**旧形式**（`<events>` の直下に `<node>` / `<wire>` を並べた文書、
  旧 JSON version 3 の nodes / wires）は "events" という名前のアセットに入れて
  ワールドへ付ける。イベントの節が 1 つも無い文書は既定構成（pickup）で開く。
- **共通イベント（イベントライブラリ）**: イベントアセットはシーンごとに
  埋め込む（このシーン専用）だけでなく、**`assets/events/<名前>.xml` に置いて
  シーンをまたいで共用できる**（メッシュの `file` と同じ流儀）。シーンの XML は
  `<asset>` に `<event name="follow_car" file="events/follow_car.xml"/>` と
  参照だけを書き（`EventAssetDesc::file`。子要素を書いても無視して警告）、
  ファイルは `<event name>` をルートにした同じ書式（`parseEventAssetXml` /
  `eventAssetToXmlText`。番号の範囲はどのシーンで使うか分からないので
  見ない = 共通化するスクリプトは target / other を -1 にしておくのが前提。
  カメラはスロット番号なのでどのシーンでも同じ意味）。**文書層はファイルを
  読まない** - `Scene::loadDocument` が `readSharedEvent` で中身を入れ（読め
  なければ空のまま参照を残し、ステータスに件数）、**シーンの保存で変更のある
  ものだけ** `saveSharedEvents` がファイルへ書く（XML より先。.terrain と同じ
  流儀。変更の目印は `EditorState::EventAssetState::dirty` = ノード / ワイヤーの
  編集で立つ。変更の無いものを書き戻さない = 他のシーンの編集を巻き戻さない）。
  保存は文書の側（番号を詰めた後）の中身を書く。操作は edit.event.share
  （今のシーンのイベントを共通化。ライブラリに同名があれば `overwrite` が
  要る）/ unshare（このシーン専用に戻す。ファイルは残す）/ import（ライブラリ
  から読み込む）/ libdelete（ライブラリのファイルをごみ箱へ。今のシーンが
  参照しているものは断る）/ refresh（一覧の取り直し。ブラウザのタブに戻った
  とき、テレインと一緒に送る）と、edit.event.add の `shared`（新規を共通で
  作る = 空のファイルを書く）。一覧は `EditorState::eventLibrary()`（/scene の
  `events.library`）。UI はアセットパネルの ⚡ タイルに 🔗（共通）と *（未保存）、
  ライブラリにだけある物は破線の薄いタイル（クリックで読み込む）、右クリックに
  共通化 / 専用化 / 読み込む / ライブラリから削除。新規は既定で共通（アセット
  パネルの何もない所の右クリックで専用も選べる）。見本は
  `assets/events/follow_car.xml`（vehicle.xml と terrain.xml が共用する車の
  追従）。**注意**: XML の適用（📄 XML）は共通イベントをファイルから読み直す
  ので、保存していない共通イベントの編集はそこで消える。
- **UI は /scene の `events`**（`{assets:[{name,file,dirty,nodes,wires}],
  world:[名前], library:[名前]}`。
  発火回数 fired 付き＝ノードの ⚡ バッジ。オブジェクトに付いているぶんは
  objects / selected の `events`）をポーリングで描く。アセットは**アセット
  パネルの ⚡ タイル**（ダブルクリックでノードエディタがそのアセットに切り替わる）と
  **ノードエディタ見出しの選択**で選び、**付け外しは Inspector の「イベント」**
  （オブジェクト＝選択中の物）と World タブの World 節（シーン全体）。ライト / カメラの
  Inspector は「そのライト / カメラを対象にしているノード」の読み取り専用一覧。
  **作成・削除・付ける・ノードの追加は右クリック（コンテキストメニュー）**が
  入口: アセットパネルの何もない所 =「新しいイベント」、⚡ タイルの上 =
  開く / 付ける / 削除、ノードエディタのキャンバス = 押した場所にノードを追加
  （トリガー / アクションの一覧）、ノードの上 = そのノードを削除、Inspector の
  イベント行 = 開く / 外す。見出しにボタンを並べる方式は種類が増えるほど
  読めなくなるので、置く場所で決まる操作は置きたい場所で選ぶ（実体は app.js の
  `showContextMenu`、CSS は `#ctxMenu`）。
  グラフと選択肢が変わったときだけ DOM を組み直し、
  **ドラッグ中とノード内入力のフォーカス中は組み直さない**（入力欄の
  「フォーカス中は触らない」と同じ理由）。線はキャンバス座標の SVG ベジェ 2 本
  （見える線 + 太い透明の当たり判定）。ポートの座標は DOM を測らず
  「ノード左上 + 定数」で計算する（app.js の NODE_W / PORT_Y）。
  エディタは**画面中央の 90% ウィンドウ（.ndWin）**で、外側の全画面レイヤ
  （.ndBack、position:fixed。サイドバー z:40 より上の z:60。#stage の子の
  ままなのでフルスクリーン中も出る）が後ろを `backdrop-filter: blur` で
  ぼかす（非対応ブラウザは @supports で濃い半透明に落とす）。✕ / Esc /
  外側クリックで閉じる。
- **/input は誰でも叩けるので型を信じない**。値の取り出しは
  `core/Json.h` の `jsonNumber` / `jsonInt` / `jsonBool` / `jsonString`
  （型が違えば既定値。`editor::` にも同じ名前で出してある）を通す。
  nlohmann の `value()` は型違いで投げるため。**最後の受け皿は 2 つ**:
  INPUT スレッドの `dispatch`（main.cpp。受け手が投げたらそのコマンドだけ
  捨てて LOGW。以前は `{"cmd":"camera","yaw":"x"}` の 1 通でプロセスが落ちた）と、
  物理スレッドの `applyPendingEdits`（Op ごと。上の「物理スレッドは例外を
  捕まえる」の項）。古い受け手（EditorComponent・`EditorTypes.h` の `*FromJson`
  など）には `value()` が残っていて、型違いは「既定値で続ける」ではなく
  「そのコマンド / Op を捨てる」になる。巨大な値（1e300 など）は有限なので
  通る: カメラの入力は `CameraControlComponent::routeInput` が ±1e5 px に丸め、
  `cameraYawDeg` は 3600° を超える値を剰余で畳む（以前は while で 360 ずつ
  引いて戻らなかった）。**HTTP で返す JSON は `jsonDumpLenient`**（`core/Json.h`。
  不正な UTF-8 を U+FFFD に置き換える。素の `dump()` は字の途中で切れた
  文字列や Shift-JIS のファイル名 1 つで投げ、`/scene` が 500 になって
  ブラウザの UI が止まる）。

## ファイル

**`src/` は担当ごとのフォルダに分かれ、`src/` が include のルート**
（`#include "core/Log.h"` のようにフォルダ名から書く。同じフォルダでも省略しない）:

```
src/
  main.cpp       起動・引数解析・2 スレッドのループ
  core/          Log, AssetError, Versions, Stats, CpuAffinity, PortScan, FileBytes（ファイルの
                 読み書き）, Trash（ごみ箱へ移す）, Xml（依存の無い XML DOM）, XmlWarnings,
                 Json（型を信じない取り出し）, SafeName / AssetFileRule（名前とパスの関所）,
                 SceneLimits, Clamp, Clock, Ascii, MathConstants（kPi）, Hex / HexColor /
                 ColorText, Guid, Utf8, Vec3d, NearestName（エンジン非依存の土台。どの層からも
                 使える小さな部品はここに 1 つだけ置く）
  physics/       PhysicsWorld（Chrono の窓口。実装は PhysicsWorld*.cpp と、担当ごとの部品 =
                 PhysicsSystem, BodyFactory, BodyRegistry, BodyMotion, BodyLoads, Joints /
                 JointsManual, Cables, ContactMaterials, ContactReport, SoftBodies, Sleeping,
                 GravityOverride, VelocityDamping, StaticPairs, TerrainContact, ModalAnalysis,
                 Diagnostics。入れ物は PhysicsParts.h、Chrono の版の差は ChronoCompat.h）,
                 MeshCollision（glTF / スプラットの凸包）, ModelImport（URDF 等の取込）, PhysicsTuning,
                 ShaftNetworks（1D シャフト網 = AT の駆動系）, FluidParticles（Multicore の流体粒子）,
                 ClothSim（布 1 枚を Chrono の FEA のシェルで解く。主の系とは別の系）
  render/        Renderer（Filament）, GltfLoader, EnvironmentLoader, ImageLoader,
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
  components/    EditorComponent, GizmoComponent, PhysicsControlComponent,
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
  app/           起動設定（config.json の読み込み = AppConfig）、OS のファイル選択ダイアログ（FileDialog）、物理のスレッドのループ（PhysicsLoop）と
                 エンジンの係の登録（EngineComponents。どちらも本体の main と XR ビューアが共用）
  autogen/       AI によるシーン自動構築（LLM / Meshy の HTTP クライアント・指示文・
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
                 earthquake/ = 地震体験の見本（Unity のアセットパック → .glb とシーン文書、合成の
                 地震波形と揺れの音、室内の環境マップと窓の外の空を作る Python。モデルとシーンは
                 ライセンス品なので .gitignore）
                 ocean/ = 海の見本の空の環境マップ（assets/env/ocean_sky.hdr）を作る Python
                 audio/ = オーディオの見本クリップ（assets/audio/*.wav）を作る Python
                 xr_gallery/ = XR の見本（xr_gallery.xml）の床のテクスチャを作る Python
                 xr_controller/ = XR の手に描く汎用のコントローラの .glb を作る Python（標準ライブラリだけ）
                 splat/ = ガウシアンスプラッティングの見本の合成データ（assets/models/splat/*.ply）を作る Python
                 meshgen/ = 手元の Text to 3D（LLM が cad.py の API で CSG のスクリプトを書き、
                 ここで回して .glb にする。動く物は部品ごとの .glb + ジョイントのシーン文書。
                 Meshy の代わりの第 1 段。README.md）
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
  回す。カメラは方位角・仰角オービットで、矢印キーで回す。
- `assets/materials/*.mat` — matc でビルド時に `unlit.filamat` へコンパイル。
- `CMakeLists.txt` — Filament / Chrono / GStreamer のリンク。

## ビルドと実行

```bash
cmake -S . -B build \
  -DChrono_DIR=/path/to/chrono-install/lib/cmake/Chrono
cmake --build build -j
cd build && ./CharonCore window     # ローカル表示。配信は: ./CharonCore stream 127.0.0.1 5000
```

Filament は `CMakeLists.txt` の FetchContent が OS 別プレビルド `.tgz` を自動
ダウンロードして `FILAMENT_ROOT` を設定する（ソースビルドはしない）。ローカル版を
使うなら `-DFILAMENT_ROOT=...`、版を変えるなら `-DFILAMENT_VERSION=...`。

**Filament の版はいま 1.81.2**（2026-12 に 1.74.0 から上げた。`CMakeLists.txt` の
`FILAMENT_VERSION`、`CMakePresets.json` の `third_parties/filament-v1.81.2-windows`、
`third_parties/filament-bluevk`）。版を上げるときに見るもの:
- リリースノートの **[⚠️ Recompile Materials] / [New Material Version]**: `.filamat` は
  同じ版の matc で作り直す（`materials` の custom command は `${MATC}` も依存に入れてあるので、
  `FILAMENT_ROOT` を替えれば次のビルドで全部作り直される）。古い `.filamat` は新しい engine が
  読まない。
- **[API Change]**: 1.75〜1.81.2 で効くのは `TransformManager::Instance` を
  フレームをまたいで持たない（1.78。このエンジンは毎回 `getInstance()` で引くので該当なし）、
  `IBLPrefilterContext` のフィルタが非 const の `Texture*` を取る（1.78。const 版は非推奨なだけ）、
  バックエンドの非同期の完了コールバックが `AsyncCallStatus` を取る（1.76。使っていない）。
- **材質のパラメータの型**: Filament は型の合わない `setParameter` を前提条件の違反として止める
  （プロセスごと終わる）。1.81.2 の gltfio の ubershader では `emissiveFactor` が float3 で、
  掴んだ glTF の物を光らせる `GltfLoader::setInstanceTint` が float4 を入れていたため、スマホと
  PC 版ビューアで glTF の物（xr_gallery のティーポット）を掴んだ瞬間に落ちた。いまは材質の
  パラメータの一覧から型を見て float3 / float4 を選ぶ（`setColorParameter`）。
- `lib/x86_64/md` のライブラリ名（1.81.2 は 1.74 と同じ名前で、`assimp` と `filamentapp` が
  増えただけ = `FILAMENT_LIBS` と gltfio の一覧はそのまま）、matc のオプション（`-a all -p desktop`
  は 1.81.2 でもそのまま）、`VulkanPlatform.h`（OpenXR の項）、`VulkanReadPixels.cpp`（下の
  「既知の詰まりどころ」の 10）。
- **1.81.2 で確認したこと**（Windows・VS 2026・Release、AMD Radeon 8060S）: ビルドが警告も
  エラーも無く通る（Filament のヘッダを含む全 TU とマテリアル 12 個を作り直し）。web モードで
  `default`（エディタのグリッドとアイコン、シミュレート 60 fps）・`photoreal`・`splat`（スプラットの
  色見本と球、柱の後ろで隠れる、IBL = `env/engine_studio.hdr` の映り込み）・`ui`（overlay・SDF の
  漢字・物に付いた板・ボタンのクリック）・`xr_gallery`（glTF のモデルとテクスチャ・プレハブ）が
  描け、Filament の警告がログに出ない。OpenXR モードは HMD の無い状態（ランタイム = SteamVR）で
  `CharonCore xr xr_gallery` を起動し、`XR_ERROR_FORM_FACTOR_UNAVAILABLE` → Window モードへ
  落ちて、2 つの窓（Camera 0 と XR カメラの Camera 1）に絵が出る・60 fps・物理は実時間の 1 倍、
  まで確認。読み戻しの負荷試験（カメラ 2 台・トーンマップの切替 2910 回・シーンの読み直し
  242 回を 30 分）も通ったので、10 の対策（`settleReadbacks`）は外した。**確認していないこと**:
  HMD での OpenXR モード（差し替えた bluevk と platform で Vulkan のインスタンス / デバイスを
  作る所から先）、stream / rtsp モード、Linux / mac のプレビルド、残りの見本シーン。

Chrono は `-DCHRONO_ROOT=<インストール先>`（`ChronoConfig.cmake` を自動探索）か、
`-DChrono_DIR=<ChronoConfig.cmake のあるフォルダ>` を指定する。

**MSVC は `/MP`（.cpp の並列コンパイル）付き**（CMakeLists.txt の `/utf-8` の隣）。Visual Studio の
ジェネレータは無いと 1 プロジェクトの .cpp を 1 本ずつ順に回す。28 スレッドの機械で全部の作り直しが
444 秒 → 60 秒。

**CRT は全体で /MD（動的）に統一**すること。Filament は CRT ごとに別ライブラリ
（`lib/x86_64/{md,mdd,mt,mtd}`）を同梱し、GStreamer 公式ビルドも /MD 前提。Chrono 側の
`USE_MSVC_STATIC_RUNTIME` は **必ずOFF**。ここが食い違うと `std::ios_base::good` の重複定義
（LNK2005）や `type_info::vftable` の未解決になる。WizEngine 側は
`-DWIZ_MSVC_STATIC_RUNTIME=ON/OFF` で明示指定でき、Filament の参照先も自動で追従する。
CRT を変えたときは build フォルダを削除してから再 configure。

物理バックエンドの選択は2段構え。
1. CMake `-DWIZ_USE_MULTICORE=ON`（既定 OFF）… Multicore モジュールを**リンクして使える
   状態にする**だけ。`find_package(Chrono COMPONENTS Multicore)` になる。
2. config.json の `physics.backend`（`core` / `multicore`、既定 core）…
   **シーンが何も要求しないときの系**。実際には Scene が文書の中身で選ぶ
   （Core 専用機能 → Core、ソフトボディ / `physics.multicoreMinBodies` 以上 → Multicore。
   上の「Chrono の B 群」の章）。
CMake が OFF なら Multicore を選ぶ条件でも Core のまま（起動時にメッセージ）。Multicore は `ChSystemMulticoreNSC`＋APGD で設定は
`GetSettings()` 経由。**スリープ非対応**なので `asleep` は 0 のまま。起動ログとブラウザの
計測表示に `engine core|multicore` が出る。

Chrono::Multicore（大量剛体の並列化）を使う場合の Chrono 側設定:
`CH_ENABLE_MODULE_MULTICORE=ON` ＋ `Blaze_ROOT_DIR` ＋ `Thrust_DIR`。Thrust は OpenMP
バックエンドで使うので GPU 不要。Chrono 本体（`third_parties/chrono` = 9.0.0）・
Eigen（`third_parties/eigen` = 3.4.0）・Blaze（`third_parties/blaze` = v3.8.2）・
Thrust（`third_parties/thrust` = 1.17.2）はサブモジュールで取得できる
（Thrust は入れ子の cub を含むので `git submodule update --init --recursive`）。
`Thrust_DIR` は `third_parties/thrust/thrust/cmake`（`thrust-config.cmake` が
あるフォルダ）、`EIGEN3_INCLUDE_DIR` / `Blaze_ROOT_DIR` は各サブモジュールの
ルートを指す。

LuaJIT（ノード式の実行エンジン、上の「ノード式」の章）も `third_parties/luajit`
のサブモジュール。cpp-httplib / nlohmann/json / cgltf / stb は **`third_parties/` の git サブモジュール**
（`git clone --recursive` または `git submodule update --init` で取得。
`.gitmodules` は shallow 指定＝nlohmann/json の巨大な履歴を引かない）。
サブモジュール未取得のクローンでもビルドが止まらないよう、無いものは従来どおり
**単一ヘッダを configure 時にダウンロード**して `build/_deps/single-include/` に置く
フォールバックが残る。オフライン環境ではサブモジュールを取得しておくか、
ヘッダを手動配置すればよい。

受信側:
```bash
gst-launch-1.0 udpsrc port=5000 \
  caps="application/x-rtp, media=video, encoding-name=H264, payload=96" ! \
  rtph264depay ! avdec_h264 ! videoconvert ! autovideosink sync=false
```

配管だけの検証: サーバー役を `videotestsrc ! videoconvert ! x264enc
tune=zerolatency ! rtph264pay ! udpsink host=127.0.0.1 port=5000` に置き換える。

## 最初に潰すべき既知の詰まりどころ（バージョン依存）

1. **Filament のリンク対象と順序** — `CMakeLists.txt` の `FILAMENT_LIBS`。未定義
   シンボルが出たら `${FILAMENT_ROOT}/lib/x86_64/` の実ファイルを見て増減・並べ替え。
2. **Chrono のリンク方式** — 変数方式（`CHRONO_INCLUDE_DIRS` / `CHRONO_LIBRARIES`
   / `CHRONO_CXX_FLAGS` / `CHRONO_LINKER_FLAGS`）を使用。`Chrono::main` 等の
   ターゲットは使わない（この環境の Chrono は提供しない）。Chrono の flags は
   ターゲットに適用済み。
3. **ヘッドレス描画のバックエンド** — Linux で GL コンテキスト生成に失敗する場合は
   `FILAMENT_BACKEND=vulkan ./CharonCore ...`、または `Renderer.cpp` の `Engine::create()`
   を `Engine::create(Engine::Backend::VULKAN)` に。GPU + ドライバ必須。
4. **マテリアルのシェーダ言語** — Filament が Vulkan を選ぶ環境では、`matc` を
   `-a all -p desktop` で通しておく（SPIR-V を含めないと "material not built for
   Vulkan (SPIR-V)" で abort）。`CMakeLists.txt` で設定済み。
5. **映像の上下** — `readPixels` の向きはバックエンド依存。Vulkan はトップダウン
   なので `VideoStreamer` で反転しない。OpenGL バックエンドに切替えると上下が逆に
   なるので、その場合は `videoflip method=vertical-flip` を戻す。
6. **Chrono の API 名は 9.0 以降前提**（`ChVector3d`, `ChContactMaterialNSC`,
   `SetGravitationalAcceleration` など）。古い版なら旧名に読み替え。物理は
   `ChSystemNSC`（相補性ソルバ）を使用。硬い拘束として接触を扱うので 1/60 秒の
   タイムステップでも床を貫通しない。SMC（ペナルティ法）は同条件ですり抜けたため
   NSC に戻した。コリジョン系は既定で Bullet（明示設定不要）。
7. **Chrono のメモリ整列** — 全 Chrono オブジェクト（`ChSystem` 含む）を
   `chrono_types::make_shared` で生成する（Eigen/AVX の整列要件）。値メンバや素の
   `new` は避ける。
8. **Debug/Release を Chrono と揃える（重要・実際の落下しない原因だった）** — Chrono を
   Release だけでインストールした場合、WizEngine も必ず **Release** でビルド・実行する。
   Debug アプリ（/MDd）を Release の Chrono（/MD）にリンクすると、リンクは通っても
   CRT 不整合で実行時に未定義動作になり、物理だけが静かに壊れる（描画は動く）。
   実行は `build\Release\CharonCore.exe`。VS の「フォルダーを開く」では構成を Release に。
   Debug でも使いたいなら Chrono を Debug でもインストールする。
9. **最初のステップ後に追加したボディに当たり判定が無い** — Chrono 9 の
   `ChSystem::AddBody` / `ChSystemMulticore::AddBody` は衝突モデルを衝突系に
   登録しない（登録は初期化時の `BindAll` の 1 回だけ）。実行中に足したボディは
   `GetCollisionSystem()->BindItem(body)` を自分で呼ぶ
   （`PhysicsWorld::bindCollision`）。形は見えるのに床を抜ける、が症状。
10. **Filament 1.74 の Vulkan の readPixels は後始末を排他しない（AMD のドライバで落ちる）** —
   `VulkanReadPixels::run`（ドライバのスレッド）は読み戻しごとに専用のコマンドプールから
   コマンドバッファを取り、終わったら**読み戻し用の別スレッド**が `vkFreeCommandBuffers` で返す。
   プールを守るロックが無い（Vulkan はプールの排他をアプリに求める）ので、返す瞬間と次の
   読み戻しの `run` が重なると `amdvlk64.dll` の中のアクセス違反（アドレス 0x10 への書き込み）で
   プロセスごと落ちる。ふだんは 1 フレームの読み戻しが次のフレームまでの空き時間に片付くので
   重ならないが、**描画スレッドが 1 フレーム以上止まった直後**はループが間を空けずに次の
   フレームを描く（main.cpp の間合いは遅れたら待たない）ので重なりやすい。カメラ 2 台を開いて
   0.2 秒止めた直後に 2 回落ちた（スタック: `TaskHandler::loop` → `vkFreeCommandBuffers`）。
   対策は 2 つ: ①描画スレッドを長く止めない（重い計算は別スレッドへ）②**1 フレーム以上
   遅れた直後は、次のフレームを描く前に読み戻しの後始末を待つ**（main.cpp の間合いの所で
   `Renderer::settleReadbacks` = `flushAndWait`。ドライバの finish が読み戻しスレッドの仕事まで
   待つ。入れ物は空けない = 届いた絵は次の `renderFrame` が配る）。遅れが 1 フレーム未満の
   フレーム（描画が 30〜60 fps で少しずつ遅れるシーン）と、同じ周の別のカメラの読み戻し
   どうしは待たない（毎フレーム待つと以前の「readPixels の直後の flushAndWait」の遅さに戻る）=
   そこで重なる可能性は残る。②を入れた後、カメラ 2 台でトーンマップ切替 44 回 + シーンの
   読み直し 11 回を回して落ちず 60 fps のまま（回数は少ない）。Filament の版を上げたら
   `VulkanReadPixels.cpp` を見直す。落ちた場所を知るには、起動中のプロセスにデバッガとして
   付いてスタックを書き出す（Windows のイベントログには残らなかった）。
   **1.81.2 では Filament 側で直っている**（ソースで確認）: 読み戻しスレッドはフェンスを待って
   `retire()`（ミューテックスの下でフェンスを積むだけ）し、ステージングバッファ・フェンス・
   コマンドバッファを返すのはドライバのスレッドの `gc()`（次の `run` の先頭と毎ティック）=
   コマンドプールに触るのはドライバのスレッドだけになった。**そのため②の `settleReadbacks` は
   外した**（2026-12-12）。外す前の負荷試験: 描画ループの間合いを切って（フレームを間を空けずに
   描き続ける = 読み戻しが常に重なる）、カメラ 2 台を視聴しながらトーンマップの切替を 0.25 秒ごと・
   12 回に 1 回シーンの読み直し（splat ⇄ xr_gallery）。1.81.2 は 30 分（切替 2910 回・読み直し 242 回）と
   10 分（943 回・78 回）とも落ちず、`Failed to wait for readPixels fence` も 0 件。同じ試験で 1.74
   （`settleReadbacks` なし）は 1 回目が 55 秒（切替 35 回）で異常終了、2 回目は 5 分もったが
   フェンス待ちの失敗が 2 件出た = この試験で不具合は再現する。Filament を 1.81 より前へ戻すなら
   ②を戻す。

## 実装済み / 未実装

- 済: エディタモード（配置・プロパティ編集・ジョイント設計・シーンの保存/読込）と
  シミュレートモードの分割。
- 済（未検証・実機待ち）: Chrono の B 群 - FEA ケーブル、ChLoad（ブッシュ・
  定常荷重）、直接法ソルバと HHT / Newmark、Core での本当のボディ削除、
  SMC（ペナルティ法）、モーダル解析、URDF / OpenSim / ADAMS の取込、そして
  **Multicore が扱えない機能を使ったら Core へ自動で切り替える**仕組み
  （上の「Chrono の B 群」の章）。
- 済（Multicore 実機で確認）: Chrono の拘束・物性の拡張（13 種のジョイント・可動範囲・
  モータ・ばね・破断・反力計測、ボディ別の接触物性と合成方式、衝突レイヤ、
  接触の力 / 法線によるトリガー、重力 3 成分とボディ別重力、積分器 / ソルバの
  選択、初速、円柱部品と三角メッシュの当たり判定。上の「Chrono の拘束・
  物性」の章）。
- 済: シーン文書の MuJoCo 風 XML 化（`assets/scenes/*.xml`、`/scene.xml`、
  `scene.startupScene`。上の「シーン文書（XML）」の章を参照）。
- 済: glTF モデルの文書化（`<asset><mesh/>` + `<geom type="mesh" mesh=...>`。
  配置も含め、シーンの中身はコードから文書へ全面移行。Scene.cpp の
  格子自動生成・kBoxModelPath プール・置物 kModelPath は廃止し、既定シーンは
  `assets/scenes/default.xml`）。
- 済（試作）: 車輪の部品（`<wheel>` を何本でも + `<powertrain>` / `<antiroll>` / `<steering>`。
  グラフ型パワートレイン + レイキャスト式の車輪、車輪の描画、ソフトタイヤ、シーンの剛体への接地。
  以前の `<vehicle>` は読み替え。上の「車輪の部品」の章）。
- 済（実機で確認）: 制御器（ブロック線図。ノード式に PID・遅延などの制御
  ブロックを足し、センサ / アクチュエータの信号名で Chrono とつなぐ。スコープと
  CSV。上の「制御器」の章）と、計算式の数式テキスト ⇄ ノードの変換・汎用の
  雛形（上の「計算式」の章）。車両のタイヤ式・空気圧式の差し替えは廃止。
- 済（実機待ち）: 遊星歯車式 AT（JATCO JR913E。Chrono の 1D シャフトでトルコン・ロック
  アップ・ダンパ・遊星 4 組・締結要素 6 つ・終減速・車両、TCU の油圧と掛け替え変速。V6 の
  クランクへ直結。上の「遊星歯車式 AT」の章）。
- 済（バッチ実行とブラウザの操作で確認）: Model 3 相当の電気自動車（電池・前後のモーター・回生・ワンペダル。
  上の「Model 3 相当の電気自動車」の章）。
- 済（バッチ実行とブラウザの描画で確認・操作の手触りは未）: RZ34 相当の走る車（V6 → JR913E → 傘歯車の終減速と
  デフ → ドライブシャフト → 4 輪ダブルウィッシュボーン → 計算式のタイヤ、ABS・TCS・VDC・
  ブレーキ LSD。上の「RZ34 相当の車」の章）。
- 済: イベントアセット（Node-RED 風のノードエディタ。衝突・開始・タイマー・
  掴みのトリガーと、色・力・固定・引き寄せ・ライト・カメラ注視のアクション。
  ノードは名前付きアセットにまとめ、オブジェクト / シーン全体に何本でも
  付けられる。マウスで掴んだ物を動かすのは既定アセット `pickup` の仕事、シミュレート中に
  エディタカメラ以外をマウスで動かすのは共通イベント `camera_control`（ドラッグ・ホイールの
  トリガーと、入力の量でカメラを動かすアクション）の仕事で、要るシーンだけが付ける
  （エディタカメラの操作は組み込み）。シーンの切り替え（LoadScene。暗転のフェードの有無・秒数・色を
  選べる。止める・Reset で元のシーンへ戻る）もアクションの 1 つ。上の「イベントアセット」の章を参照）。
- 済: フォトリアル描画（シーン文書の `<visual>` = 影 PCSS / MSAA / TAA /
  AO / ブルーム / スクリーン空間反射 / 被写界深度 / ビネット・物理カメラの
  露出・トーンマップと色調整、`<geom>` / `<part>` の PBR 材質、
  `<ground roughness metallic>`、`<environment skybox>`。上の「フォトリアル
  描画」の章と `docs/photorealism.md`）。
- 済（実機待ち）: 起動設定の config.json 化（上の「起動設定」の章）。
- 済（Windows 実機で確認・Linux は未）: 共有メモリ（外のプログラムとチャンネルを読み書きし、物の
  状態を公開する。制御器の `shm:<名前>`。上の「共有メモリ」の章）。
- 済（実機待ち）: AI によるシーン自動構築（OpenAI 互換 LLM + Meshy 互換
  Text to 3D。上の「AI によるシーン自動構築」の章）。
- 済（流体粒子は実機で確認）: 流体（水面の浮力・抗力・波と、Chrono::Multicore の流体粒子。
  上の「流体」の章と `docs/fluid.md`）。
- 済（実機でビルドと再生を確認。サーバー側のミキシングは実機待ち）: オーディオ（Unity の
  AudioSource / AudioListener。2D / 3D・距離の減衰・ドップラー。音はサーバーで作り、映像と
  同じ WebRTC の回線で同期して送る。上の「オーディオ」の章）。
- 済（ビルドまで・操作の実機確認待ち）: XR カメラ（一人称のリグ。歩く・飛ぶ・見回す・
  段差・壁・物に載る。ブラウザ / 窓の操作）と OpenXR モード（HMD に目ごとに描く・頭の
  向き・コントローラで歩く・握りボタンで掴む（pickup の XR 版）・トリガーでテレポート。
  HMD の実機確認待ち）。上の「XR カメラ」の章。
- 済（Windows 実機で見本の描画を確認・実物のデータは未）: ガウシアンスプラッティング（3DGS の
  .ply を glTF と同じ `<mesh file>` で置く。球面調和の視点依存色・メッシュとの前後関係・
  表示値のままの合成。上の「ガウシアンスプラッティング」の章）。
- 済（Windows 実機で確認）: 布（`<cloth>` = カーテン・旗。Chrono の FEA のシェルを布ごとの別の系で
  ワーカースレッドに解かせる見た目だけの物。上の「布」の章）。
- 済（Windows 実機の web モードで確認）: 車輪の剛体のソフトタイヤ（`<softtire>`。車両のソフトタイヤに
  タイヤらしい断面と路面への食いつき・接地面のずれを足し、ジョイントで組んだ車の車輪に付ける見た目。
  上の「車輪の剛体のソフトタイヤ」の章）。
- 済（Windows 実機の web モードで確認）: ノード＆ビーム構造（汎用のソフトボディの網の資産と構造編集モード。
  ソフトボディ車はその雛形資産 = 衝突でへこみ・
  ちぎれ・車輪が外れる。上の「ノード＆ビーム構造」の章）。
- 済: ステップ3（姿勢反映）〜6（UDP配信）。
- 未: ステップ7（クライアント→サーバーの入力・制御チャネル。カメラ操作を
  UDP/TCP で受けて `Renderer` にカメラ更新 API を追加）。
- 未: 材質テクスチャ（baseColor / 法線 / ラフネスマップ）、ガラス（屈折・
  透過）、面光源。Filament はラスタライザなので、スクリーン空間を超える
  GI（パストレース相当）は原理的に出せない - 必要ならオフラインの
  レンダラへ文書を渡す（`docs/photorealism.md` の「限界」）。
- 将来: ハードウェアエンコード（`nvh264enc` 等）、readPixels を避けた GPU 直結、
  物理と描画のスレッド分離（姿勢はダブル/トリプルバッファで受け渡す）。

## 規約

- 重力は −Y にしてあり Filament の Y-up と一致。両エンジンとも右手系なので
  姿勢変換に軸スワップは不要。この前提を崩さないこと。
- 自作の `Renderer` クラスは `namespace wizengine` に入れてある（`filament::Renderer`
  と名前が衝突するため）。`Renderer.cpp` では `using namespace filament;` のまま
  でよいが、`filament::Renderer` のネスト型は `filament::Renderer::ClearOptions`
  のように明示修飾する。新規クラスも衝突を避けるなら `wizengine` に入れる。
- **出力引数を持つ関数の戻り値と、その出力引数を同じ呼び出しに並べない**
  （`f(hits(.., dist, normal), dist, normal)` の一行書き）。引数の評価順は
  未規定で、MSVC は右から左に評価するため、値渡しの `dist` が判定前の古い
  値でコピーされる。GCC のテストでは通り、Windows の実機でだけ壊れる
  （車輪のレイが前の部品の距離を使って階段で車が跳ねた）。判定の戻り値を
  一度変数に受けてから使う。
- C++17。外部依存の追加は最小限に。ただし Filament のヘッダが designated
  initializer を使うため、MSVC では Filament のヘッダを含む TU（`src/render/` と
  `src/openxr/` の全部 = `WIZ_RENDER_SOURCES` / `WIZ_OPENXR_SOURCES`）だけ
  `/std:c++20` でビルドする（`CMakeLists.txt` で設定済み）。他は C++17。
