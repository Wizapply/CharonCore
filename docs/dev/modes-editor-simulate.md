# 2つのモード（エディタ / シミュレート）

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
  **この反映と `/stats` への写しは、物理ループがエディタで折り返すより前に置く**
  （`app/PhysicsLoop.cpp`）。以前は後ろにあり、エディタ中に substeps などを変えても
  World タブの数字が動かず、押した iterations / recovery が保留のまま残って、次に読んだ
  シーンの値を上書きした。
  **接触エンベロープ（`<option envelope>`）は形を作るときの値を Chrono が物ごとに覚える**。
  だから読み込みでは系の作り直しより前に `setSim` し、ボタンで変えたときは印を付けて
  （`Scene::applyCollisionEnvelope`）次のシミュレート開始か Reset で系ごと作り直す。走っている
  途中では今ある物に効かない（ステータスに出す）。以前は読み込みで当てておらず、起動時の
  0.002 か最後に押した値のままだった（`magnet_loader` の 0.0005 が効いていなかった）。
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
- **Objects 一覧の物の右の列は「重さ · 今の速さ」**（`app.js` の `bodyStatText`）。値は `Scene::snapshot` が姿勢と
  一緒に公開する `latestStats_`（`/scene` の `objects[].mass` / `speed`、kg と m/s）。速さはシミュレート中だけ。
  固定した物は「固定」、ノード＆ビーム構造は空欄（土台の剛体の値で、構造の値ではないため）。
- ブラウザ側のタブは **Scene / Inspector / World**（`web/index.html` +
  `app.js` の `renderEditor()`。Inspector の内部 id は `tabEditor` /
  `paneEditor`、World は `tabPhysics` / `panePhysics` のまま）。
  Inspector のオブジェクト設定は用途別の `details`、その他の Inspector と World の
  設定は見出しボタンで折りたたむ。開閉状態はページ内だけで保持し、選択やモードで
  切り替える `hidden` とは分ける。Scene の一覧は従来どおり開閉と高さを記憶し、
  再生・速度・ステップ操作はシミュレート中だけ `#playback` にまとめて表示する。
  Objects は番号と表示名の部分一致で絞り込む。英字の大小と全角・半角を正規化し、
  数字だけなら物体を、文字列ならライト・地面・UI などの表示名も検索する。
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
  刻み。グリッドなどの目印は World タブの「表示」）は普段隠れた `secGizmo` 節で、ツールバー右端の ⚙
  （`gzSettings` → `toggleGizmoSettings()`）が開閉する。ブラウザ内の表示
  状態だけの話なのでサーバーには送らない。
  ビューの下には**アセットパネル**（`#assets`、
  `renderAssets()`）: プリミティブ（Box/球）と文書の `<asset>` にある
  メッシュはダブルクリックで配置、**イベントアセット（⚡）はダブルクリックで
  ノードエディタに開く**（「✨ 新しいイベント」で作成）、保存済み
  シーンはダブルクリックで読込（confirm 付き。読込は現在の配置を置き換える
  ため）。見出し下の操作列（`.asBar`）の取込・検索・整理は[アセットパネル](assets-panel.md)を参照。
  エディタモードの Editor Camera では、シーンタブの Cameras の上（`#sceneActions`）に
  「新規」「保存」「XML」を表示する。**シーンの名前は「新規」で決める**（`edit.new {name}` =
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
