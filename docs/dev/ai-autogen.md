# AI によるシーン自動構築（`src/autogen/` + `components/AutoGenComponent`）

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
