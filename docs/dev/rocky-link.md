# Charon Rocky との接続（`src/app/RockyLink.{h,cpp}`・`web/rocky.js`）

[Charon Rocky](https://github.com/Wizapply/CharonRocky) は部品と機構を設計する別のプログラムで、
別のポート（既定 8100）で動く。Core は Rocky が無くてもそのまま動き、Rocky のために依存を足さない。

| 向き | 入口 | 中身 |
|---|---|---|
| Core → Rocky | 映像ヘッダーの「🧰 ツール」→ 右サイドバーの「Charon Rocky：3D設計」（`web/tools.js`） | Rocky の画面を開く。Rocky の部品（メッシュ名 `rocky_<設計>_v<版>_<中身の印>`）を選んでいれば、その設計の版を開く |
| Core → Rocky | AI アシスタントの「⚙ 3D設計で作る」（仮の箱 1 件ごと） | Core の AI は 3D モデルや部品を作らない。要る物は仮の箱で置き（[ai-autogen.md](ai-autogen.md) の「モデルは Charon Rocky で作る」）、作ってほしい物の説明と箱の名前を `<rocky.url>/#request=<説明>&box=<名前>&box=<名前>` で渡す |
| Rocky → Core | 下の口 | 部品のモデルとシーンを置き、開いているシーンへ足す。または仮の箱と入れ替える |

設定は config.json の `rocky.url`（空 = 一覧に出さない。出すツールが無ければ「🧰 ツール」も出ない）。Core は動いているかを見に行くだけで、起動はしない。
一覧の緑の点と「起動しています」は 15 秒ごとに確かめた結果。

## 口（`<prefix>` = `/camN`）

| 口 | 中身 |
|---|---|
| `GET <prefix>/link` | `app`（"CharonCore"）・`api`（口の版）・`version`・`sceneVersion`・`scene`・`mode`・`editorPage`（エディタカメラか）・`assetEdit`（プレハブ / 構造の編集中か）・`replace`（true = `append` の `replace` が使える） |
| `GET <prefix>/rocky` | `rocky.url` の先が Rocky を名乗るか（`url`・`online`・`version`）。HTTP のスレッドが 1 回つなぎ、1 秒ほどで諦める |
| `GET <prefix>/scene.xml` | 今までどおり。**`ETag` = 中身の版**（`core/TextHash.h` の FNV-1a） |
| `POST <prefix>/append` | 本文 = 足す物だけのシーン文書。`If-Match` = 見ていた `/scene.xml` の ETag。**適用し終えてから**答える。`?replace=<名前>`（繰り返せる）を付けると、足さずにその仮の箱と入れ替える |
| `POST <prefix>/upload` | 今までどおり（[assets-panel.md](assets-panel.md)） |

`append` は AI の「追加」と同じ `appendDocument` で、設定・ライト・カメラ・地面は足さない。
答えは JSON（`ok`・`error`・`revision` = 適用後の版・`added`・`warnings`）。

| 状態 | 意味（どれもシーンは変わらない） |
|---|---|
| 400 / 413 | XML が読めない・足す物が無い / 1 MB を超える |
| 403 | エディタカメラの口ではない、エディタの無い起動 |
| 409 | シミュレート中、プレハブ・構造の編集中。`replace` の名前の物が無い・複数ある・普通の箱ではない |
| 412 | 版が違う（読んでから誰かが編集した） |
| 428 | `If-Match` が無い |
| 503 | 10 秒待っても順番が来なかった（後から入ることもない） |

500 だけは、適用の途中で例外が出たもので、一部が入っていることがある。

## 仮の箱との入れ替え（`Scene::replacePlaceholders`）

本文のボディはモデルの部品 1 個だけ。`pos` は**箱の底の中心から見た部品の原点**（向きは箱に従う）。

- 替えるのは形・大きさ・質量・色と材質・慣性と重心。**名前・向き・固定・初速・レイヤ・イベント・
  ジョイントは箱のまま**で、番号も変わらない。
- 置く場所は底を揃える。ジョイントかケーブルがつながった箱だけは、端がワールド座標なので中心を保つ。
- 固定した箱は三角形のままの当たり（穴にも当たる）、動く箱は本文の当たり（凸包）になる。
- 全部の箱を確かめてから替える。1 つでも駄目なら 409 で、何も変わらない。
- `replace` を知らない版の Core は黙って部品を足すので、Rocky は `/link` の `replace` を見てから送る。

## 作りの要点

- `/input` は積むだけで、いつも `ok` を返す。別のプログラムは結果を知る必要があるので、`Op` に
  `LinkedEdit`（`scene/LinkedEdit.h`）を載せ、物理スレッドが答えを入れる。キューは 1 本のまま。
- 適用する側と待つ側は `LinkedEdit::state` を取り合う。先に取った方だけが進むので、「時間切れと
  答えたのに後から入った」は起きない。
- 待っている間は、視聴者がいなくて休んでいるエンジンも動く（`EditorState::hasLinkedWait`）。
- 版の照合と適用は、物理スレッドの同じ Op の中で続けて行う。間に別の編集は入らない。
- `If-Match` は必須。よそのサイトを開いたブラウザが勝手に送るのを防ぐ役目もある（独自のヘッダは
  CORS の許可が無いと付けられない）。**ログインの仕組みではない**ので、LAN の他の機器からは送れる。
  それも断つなら `server.httpLocalOnly` を true にする。

口の形を、相手が読めなくなる形で変えるときは `RockyLink.cpp` の `kApiVersion` を上げ、Rocky の
`rocky/core_link.py` も合わせて直す。
