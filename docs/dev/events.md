# イベントアセット（ノードベースのイベント設計）

## 登録コマンドの実行

Windows / Linux 版の本体で、⚡ イベントエディタの「登録コマンドを実行」をトリガーにつなぐ。
例: シーン全体に付けたイベントで「開始」→ `massive_roll` とすると、シミュレートの最初のステップで
1 回起動する。エディタで開いただけでは発火しない。Reset すると再び開始する。
`onMessage` や `onTimer`、UI クリック、衝突にもつなげる。ドラッグ・ホイールはカメラ入力専用。

```xml
<event name="start_motion">
  <node id="1" type="onStart" pos="40 40"/>
  <node id="2" type="runCommand" command="massive_roll" pos="380 40"/>
  <wire from="1" to="2"/>
</event>
```

上の定義は `<asset>` に置き、`<events><event name="start_motion"/></events>` で取り付ける。
PC 側の `config.json` には次のように登録する。パスはその PC に合わせる。

```json
{
  "sharedMemory": {"enabled": true},
  "eventCommands": {
    "simvr_massive": {
      "massive_roll": ["C:/Python312/python.exe", "-I", "../samples/simvr_massive/massive_shm.py",
                       "--name", "{shm}", "sine", "roll", "0.3", "10"]
    }
  }
}
```

- キーはシーンのファイル名（拡張子なし）と登録名。どちらも英数字・`_`・`-` の 1〜64 字。
  値は文字列の配列。先頭は実行ファイルの絶対パス（Windows は `.exe`、Linux は例 `/usr/bin/python3`）。
  `PATH` は検索しない。引数は空白を含んでも 1 要素ずつ書く。作業ディレクトリは
  エンジンと同じ。引数全体が `{shm}` のときだけ、エンジンが作成した共有メモリ名に置換する。
  共有メモリを確保できなければ、この引数を使うコマンドを起動しない。
- 登録は既定で空。`/scene` の `eventCommands` は現在のシーン用の名前一覧だけ。XML と
  `/input` も名前（`NodeDesc::element`）だけを扱う。ホストはシェルを介さず、Windows は `CreateProcessW`、
  Linux は `posix_spawn` で起動する。
  **シーンを編集できる人やメッセージを送れる人は登録済みの操作を実行できる**。シーン名は認証には
  使えない。実行してよい操作だけを登録し、スクリプトや設定をアップロード先から分け、必要に応じて
  `server.httpLocalOnly = true` にする。設定を変更したら本体を再起動する。
- `SceneEvents.cpp` → `onEventCommand` → `src/app/EventCommands.cpp` の専用スレッド。
  同時実行は 1 件。実行中と同じコマンドは重ねず、別のコマンドに切り替えると前のプロセスを終了する。
  未処理の依頼は最新の 1 件を保持し、起動間隔を 0.5 秒以上空ける。起動・終了コード・失敗は `command` ログ。
  `resetGraphRuntime`（停止・Reset・シーン切り替え）とエンジン終了時には子プロセスを終了する。
  一時停止や視聴者不在で物理が止まっている間も起動済みプロセスの時間は進む。
  `batch` と XR ビューアには起動処理を登録しない。
- Windows はジョブの `KILL_ON_JOB_CLOSE` を使う。Linux は起動ごとに監視役を `fork` して
  プロセスグループの先頭とし、コマンドをそのグループに入れる。ワーカーは `waitpid` で終了を検出し、
  停止時はグループに `SIGKILL` を送り、直接の子と監視役を回収する。エンジンが異常終了した場合は
  監視役がパイプの EOF を検出してグループを止める。別グループに移る子孫（`setsid` でデーモン化する
  プログラムなど）は対象外。Linux のコマンドは標準入力が `/dev/null`、標準出力・標準エラーは本体を引き継ぐ。
- 見本と設定の生成は [SIMVR MASSIVE](../../samples/simvr_massive/README.md#イベントから-python-を自動起動する)。

## イベントの構成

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
物を掴む = pickup）。**キーやボタンでもカメラを動かせる**: この 3 つのアクションを OnKey / OnPad / OnHand など、マウス
以外のトリガーから繋ぐと、`step="右 上"` の量だけ動く（CameraRotate = 度、CameraPan = px、CameraZoom = 刻みで正が寄る。
NodeDesc は vec）。押した瞬間なら 1 回の量、`hold` と OnUpdate なら 1 秒あたりの量（実時間。時間の速さに
よらない）。矢印キーの組み込みは無い。例は `assets/events/app_keys.xml`。

- **型は EditorTypes.h**（`NodeKind` / `NodeDesc` / `WireDesc` /
  `EventAssetDesc`）。トリガーは衝突（OnCollision）・開始（OnSimStart）・
  毎フレーム（OnUpdate = シミュレート中の毎ステップ）・
  タイマー（OnTimer）・掴み（OnGrab）、アクションは色（SetColor）・力
  （ApplyImpulse）・固定（SetFixed）・引き寄せ（GrabPull）・ライトの色/強さ
  （SetLight*）・カメラ（CameraLookAt / CameraBehind / CameraOrbit）。**名前付きメッセージ
  （OnMessage、📨「メッセージを受けたら」。計算式の `message:<名前>` からも届く）**: 文書は `<node type="onMessage"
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
- **glTF のモーションの切り替え（アクション PlayAnim 🏃「モーションを流す」と、トリガー OnAnimEnd
  🏁「モーションが終わったら」。`scene/SceneAnimation.cpp`）**: 対象のオブジェクトに付いたプレハブの、glTF の
  部品を別のクリップへ切り替える。設計のモーション（`<part anim>`。`prefab.md`）は書き換えない。

  ```xml
  <event name="wave">
    <node id="1" type="onMessage" message="hello"/>
    <node id="2" type="playAnim" clip="WaveStart" mode="once" fade="0.25"/>
    <node id="3" type="onAnimEnd" clip="WaveStart"/>
    <node id="4" type="playAnim" clip="WaveLoop" mode="loop"/>
    <wire from="1" to="2"/>
    <wire from="3" to="4"/>
  </event>
  ```

  - `playAnim`: `clip` = クリップの名前（日本語・空白も可、128 バイトまで。`NodeDesc::text`。**空 = 設計のモーションへ
    戻す**）、`mode` = `once`（1 回流して設計のモーションへ戻る。既定）/ `loop` / `hold`（最後の姿勢で止まる）、
    `fade` = つなぎの秒数（0〜5、既定 0.25、0 = すぐ切り替える）、`restart="true"` = 同じクリップを流している最中に
    来たら最初からやり直す。既定の `false` では、同じ `clip` と `mode` を流している間（`hold` で止まっている間も）は
    何もしない = `onUpdate` につないでも先頭で止まらない。知らない `mode` は読み込みの warnings に出して `once`。
  - 効くのは見える glTF の部品すべて。そのクリップを持たない部品は変えず、どれも持たなければ英語で 1 回警告して
    何もしない。名前の照合は `<part anim>` と同じ。同じステップに複数来たら後のものが勝つ。
  - `onAnimEnd`: `once` と `hold` が最後まで流れたときに 1 回発火する（`loop` と割り込まれたものは発火しない）。
    `clip` が空ならどのクリップでも。部品ごとに長さが違えば、一番長いものの終わり。文脈の物は流していた
    オブジェクト。終わりを調べる（`beginMotionStep`）→ トリガーを走らせる → 次が無ければ設計のモーションへ戻す
    （`finishMotionStep`）の順なので、つなげた動きの間に待機の姿勢は挟まらない。
  - **時刻と終わりは物理の側だけで決める**（発火したステップの時刻 + クリップの長さ）。長さは glTF から直接読む
    （`core/GltfClips`。シミュレートの最初のステップで 1 回、PlayAnim を使うシーンだけ）ので、描画の fps やバッチ
    実行で発火するステップは変わらない。描画へは切り替えの並び `GameObject::motions` を渡し、つなぎは描画が作る
    （`prefab.md`）。開始・停止・Reset・読み込みで捨てる（`resetGraphRuntime`）。
- **触れたトリガー（OnTouch ✋「触れたら」。`scene/SceneTouch.cpp`）**: 手・マウス・タッチが物に触れた、離れた、
  なでた。掴み（OnGrab）とは別で、**固定の物と `grabbable="false"` の物にも、手では反応する**。

  ```xml
  <event name="stroked">
    <node id="1" type="onTouch" gesture="stroke" distance="0.15"/>
    <node id="2" type="playAnim" clip="Nod" mode="once"/>
    <wire from="1" to="2"/>
  </event>
  ```

  - `gesture` = `enter`（触れた瞬間。既定）/ `leave`（離れた瞬間）/ `stroke`（触れたまま `distance` m 動かすごと。
    0.02〜5、既定 0.15）。`source` は OnGrab と同じ（`mouse` / `touch` / `hand`、空 = どれでも）。NodeDesc では
    prop / value / text。知らない `gesture` は warnings に出して `enter`。
  - **手**: 握りの中心から表面まで 0.06 m で触れ、0.09 m で離れる（境目で繰り返さない）。握りボタンは要らない。物を
    掴んでいる手と、追跡を失った手は触れていない。複数の物に同時に触れうる（台の上の物をなでる手は台にも触れる）。
  - **マウス・タッチ**: 左ボタン・指で押して選んだ物（選び方はクリックと同じ = `grabbable="false"` には効かない）に、
    カーソルのレイが当たっている間。外れたら `leave`、押したまま戻れば `enter`。HMD が無くても試せる。
  - `stroke` の長さは物のローカルで見た移動を 5 mm ごとに足す（手の震えで溜まらない）。離れたら 0 に戻り、手・カメラ
    ごとに別々に数える。文脈の物は触れた物。
  - **当たりの形は箱・球・円柱だけ**（クリック・掴みと同じ `pickVolumes`）。glTF の形には当たらないので、見えない
    部品（`<part type="sphere" visible="false"/>`）を重ねる。ノード＆ビーム構造の物には効かない。
  - INPUT と RENDER は指している所の標本を積むだけ（`pushTouchSample`）で、判定は PHYSICS（`collectTouches`）が標本を
    1 つずつ見て行う = 物理の 1 ステップより短い「触れて離れた」も両方発火する。触れた・離れたは 1 ステップに 1 回
    までにして、残りを次のステップへ回す（同じステップに両方あると、アクションの順が起きた順にならない）。一時停止
    などで 0.5 秒より古くなった標本と、前の走行の標本は捨てる。このトリガーを使うシーンだけで、見る物だけを調べる。
- **近づいたトリガー（OnNear 🚶「近づいたら」）**: 見ている人（HMD の頭か、見ているカメラ。計算式の `view:viewer` と
  同じ。`control.md`）が、物に近づいた・離れた。

  ```xml
  <event name="greet">
    <node id="1" type="onNear" when="enter" distance="1.5"/>
    <node id="2" type="playAnim" clip="Hello" mode="once"/>
    <wire from="1" to="2"/>
  </event>
  ```

  - `when` = `enter`（近づいた。既定）/ `leave`（離れた）、`distance` = m（0.1〜1000、既定 1.5）。NodeDesc では
    prop / value。知らない `when` は warnings に出して `enter`。
  - 距離は物の原点までの**水平の距離**（高さは見ない = 目の高さや物の置き場所の高さで変わらない）。離れたとするのは
    `distance` の 1.1 倍より遠くなってから（境目で繰り返さない）。
  - 開始・Reset の時点ですでに近くにいれば、最初のステップで `enter` が発火する。文脈の物は近づいた物。対象を書かずに
    シーン全体へ付けると、どの物でも発火する。
- **キー・ゲームパッド・HMD のボタンのトリガー（OnKey ⌨「キーを押したら」/ OnPad 🎮「パッドを押したら」/
  OnHand 🥽「HMD のボタンを押したら」。判定は `scene/SceneInput.cpp`）**:

  ```xml
  <node id="1" type="onKey" key="space" when="press"/>
  <node id="2" type="onPad" button="a" when="press"/>          <!-- pad="2" = 2 台目だけ -->
  <node id="3" type="onHand" hand="right" button="a" when="press"/>  <!-- hand を省く = どちらの手でも -->
  <node id="4" type="onPad" axis="lx"/>                        <!-- スティックなどの量 -->
  ```

  - `when` = `press`（押した。既定）/ `release`（離した）/ `hold`（押している間、毎ステップ）。`key` / `button` を省くと
    どれでも。NodeDesc では prop / element、`pad` は value（0 = どれでも）。知らない名前は warnings に出して「どれでも」。
  - キーの名前は `core/KeyName.h`（space enter escape left a 1 minus plus …。JIS 配列の窓では + の位置が `semicolon`）、
    ボタンの名前は `core/PadState.h`。HMD は `trigger grab a b x y stick menu bumper up down left right`（機種に無い物は
    押されないだけ。機種ごとの表は `xr-camera.md` の「手」）で、OnPad の「どれでも」には入らない。NodeDesc では手が text。
  - **スティックとトリガーの引き**は `button` の代わりに `axis`（`when` は書かない）。OnPad は `lx ly rx ry`（-1..1、右・上が +。
    真ん中の遊び 0.15 は 0）と `ltvalue rtvalue`（0..1）、OnHand は `stickx sticky triggervalue`。0 でない間、毎ステップ発火し、
    「計算式へ送る」は値 × 量、カメラの 3 つのアクションは `step` × 量で動く。どのパッド・どちらの手でもなら、いちばん大きく
    倒した物。ボタンの `lt` `rt` `trigger` は、半分まで引いたら押したことになる。NodeDesc では element（`editor::nodeAxis`）。
  - **計算式は入力を直接読まない**。計算式で使うなら、ここから「計算式へ送る」へ繋ぐ（下の SetVar）。
  - **送り手**: キーはブラウザ（`web/controlkeys.js`）と窓（`src/main.cpp`）が `key {key, down:true}` で押し、`down:false` で離す
    （`key {key}` だけなら短く押したのと同じ）。長押しの間は約 150 ms ごとに `down:true, refresh:true` で期限だけ延ばす
    （リピートは数えない）。運転・XR の歩行と同じキーでも届く。パッドは、web モードはページ（`web/pad.js`。Gamepad API。
    Chrome はボタンを 1 回押すまで見えない。シーンに onPad があるときだけ送る）、窓 / XR モードは本体（`app/PadInput`。Windows は
    XInput = Xbox 互換だけ、Linux は evdev = Xbox / PlayStation / Switch Pro）が、`pad {pad: 1〜4, buttons: [名前], lx, ly, rx,
    ry, lt, rt, connected}` を、変わったときと 300 ms ごとに送る。窓モードは手前の窓のカメラへ送り、窓が後ろにある間は手を
    離した扱い。ボタンの名前は `a b x y lb rb lt rt back start ls rs up down left right guide`（PlayStation は a = ×、b = ○、
    x = □、y = △。`guide` は Windows の窓モードでは読めない）。スタンドアロンの XR ビューアは未対応。運転（`drive:`）と XR の
    歩行・掴み・テレポートは、これとは別に同じ入力で動く。
  - **受け渡し**: `Scene::postKey` / `postPad`（HMD はパッドの後ろの 2 つの枠）→ `collectStepInput`（物理のステップの頭で
    1 回だけ取り出す。モードの世代をまたいだ物は捨てる）→ `runInputVars`（計算式へ送るぶん。制御器の前）→ 制御器 → 物理 →
    `runEventGraph`（ほかのアクション）。キーはカメラごとに持ち、どれかで押していれば押している。実時間 800 ms 途絶えたら
    離したことにし、Reset・途絶の前から押しているボタンは、いちど離すまで押したことにしない（ボタンで Reset するシーンが
    Reset を繰り返さない）。同じパッドを 2 つのページが読んでいても、押したのは 1 回。
  - 押したのが物理の 1 ステップより短くても、押した・離したは両方発火する（`hold` もそのステップは発火する）。一時停止の間に押したぶんは、再開したステップで
    発火する。文脈のカメラは入力が来たページ・窓。
  - **ステップの無い間（一時停止・スローモーションの合間）も動くアクション**がある: 下の AppControl と、カメラの
    CameraRotate / CameraPan / CameraZoom（`editor::nodeRunsIdle`。物理を触らない物だけ）。`Scene::runIdleInput` がその場で
    動かし、次のステップでは繰り返さない。同じトリガーから繋いだほかのアクションは次のステップで動く。
- **アプリの操作（アクション AppControl ⏯「アプリを操作」）**: 一時停止や Reset を、シーンが選んだキーやボタンに割り当てる。
  **どのシーンにも効く決まったキーは無い**（以前の窓モードの P / R / M / O / - / + / 矢印は廃止）。

  ```xml
  <node id="1" type="onKey" key="p" when="press"/>
  <node id="2" type="appControl" do="pause"/>
  <wire from="1" to="2"/>
  ```

  - `do`（NodeDesc では prop）= `pause`（一時停止 / 再開）/ `reset`（最初から）/ `slower` `faster`（時間の速さを 1 段。
    1 / 0.5 / 0.25 / 0.1 / 0.05 / 0.02 / 0.01）/ `mute`（音を消す / 戻す）/ `opentable`（表の CSV を選ぶダイアログ。`table` =
    表の名前、省くとダイアログで選ぶ）/ `quit`（アプリを終える）。知らない名前は warnings に出して何もしない。
  - `opentable` と `quit` は窓 / OpenXR モードだけ（ダイアログは Windows だけ）。`mute` は Reset しても続き、エディタへ戻ると解ける。
  - `hold` と OnUpdate から繋いでも動かない（何度も切り替わるため）。UI のボタン（OnUiClick）は一時停止の間は効かないので、
    **再開はキー・パッド・HMD のボタンに割り当てる**。
  - 共通イベントの見本 `assets/events/app_keys.xml`（P / R / M / O / - / + / 矢印）を、要るシーンで付ける。**最初から付いている
    シーンは無い**。地震の見本は、自分のイベント `keys` に Space / S / O を持つ。
- **計算式へ送る（アクション SetVar 📦）**: 制御器の変数 `var:<名前>` に書く。計算式が入力（キー・パッド・HMD・UI のボタン）と
  できごと（触れた・ぶつかった）を知る唯一の口。`<node type="setVar" var="petted" value="1" mode="add"/>`（`var` = 名前
  （`var:` は付けない）、`mode` = `while`（動いている間だけその値、ほかは 0）/ `add`（足す）/ 省くと置き換え。以前の `add="true"` も
  読む。NodeDesc では element / value / prop）。使い分け・届く時・スティックの量は `control.md` の「イベントとの行き来」。
  逆向き（計算式 → イベント）は、計算式の `message:<名前>` を OnMessage で受ける（`control.md` の「イベントとの行き来」）。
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
