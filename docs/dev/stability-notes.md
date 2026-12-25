# 安定性と性能の約束（2026-12-24 の監査から）

領域ごとの監査（main / 配信・scene・physics・render・components・文書 / 式 / 音 / AI）で見つけて
直したものと、そこから残す約束。**計算結果は変えていない**（頭の無いバッチ実行 14 シーン・CSV
37 本が修正の前後でバイト単位で一致）。直していない候補は末尾。

## 残す約束

- **系を作り直したら、番号をキーにした記録を全部捨てる**（`PhysicsWorld::recreate`）: `kinematic` に
  加えて `suspended`（休ませたボディ）と `noContact`（接触を切った組）。残すと、作り直した後の同じ
  番号の物が「もう休んでいる / もう切ってある」と見なされて何も起きない（新しい衝突系には
  narrowphase のコールバックも付いていない）。番号で覚える記録を足したらここにも足す。
- **Lua のコンパイル済み関数は最後の実体が消えたら手放す**（`LuaFormula.cpp` の `CompiledChunk` の
  デストラクタが `luaL_unref`）。以前は開始・Reset・式の編集のたびに関数と JIT のトレースが
  ステートに残り続けた。前提: 実体（`FormulaInstance`）は `LuaRuntime` より先に壊れる
  （`ControlComponent.h` の宣言順 = `lua_` が `runtimes_` より前）。この順を崩さない。
- **appsrc へは溜まりを見てから押し込む**（`WebRtcStreamer::pushFrame` / `VideoStreamer::pushFrame`）:
  appsrc に上限は無いので、下流（エンコーダ・シンク・ICE）が止まると 1080p で毎秒数百 MB 溜まる。
  4 フレームぶんを超えて溜まっている間は絵を捨てる（流れている間は 1〜2 枚なので何も捨てない）。
- **`HttpListener::start` は listen が走り出すまで待つ**（`wait_until_ready`）: 待たないと、直後の
  `stop()` が「まだ走っていない」で空振りし、その後に始まった listen を `join` が永久に待つ。
  bind の失敗は LOGE に出る。
- **/whep の交渉に失敗したら回線も畳む**（`viewerGoneHandler_` を呼ぶ）。トークンだけ消すと、
  エンコーダと webrtcbin が次の offer まで残った。
- **スレッドの外へ例外を出さない**: 物理スレッドは `runPhysicsLoop` ごと受け皿で包む（`guarded` の
  外で投げたぶん。受けたら LOGE を出して全体を止める）、入力の `dispatch` は `catch (...)` も、
  `AudioClipCache` の読み込みスレッドは「読めなかった」として受ける、スプラットのワーカーは
  `bad_alloc` 以外（スレッドを起こせない）も受ける。`g_run` は `std::atomic<int>`。
- **1 ステップの接触は 1 回だけ取る**（`Scene::stepContacts_`）: `updateContactStats(true)` が物理から
  取り、直後の `runEventGraph` の衝突トリガーが同じ一覧を読む。`runEventGraph` を他から呼ぶなら
  先に `updateContactStats(true)` を通す。
- **ノードの値のライブ表示は物理の 1 パスに 1 回だけ公開する**（`ControlComponent::onPhysicsPassEnd`）。
  評価のたびに JSON を組むと 3840 Hz の式で 1 秒に数千回になる。値は最後の評価のもの（時刻も）。
- **毎ステップ / 毎フレームの経路は入れ物を使い回す**: `buildAudioFrame`（音源の設計値は
  `audioVersion` が変わったときだけ写す）、ソフトボディのばね、制御器の出力、接触の統計。
  個数だけ欲しいときに一覧を写さない（`EditorState::audioSourceCount`）。
- **止まっている線は送り直さない**（`Renderer::updateLine` / `setJointLine` が前に送った端点と色を
  覚える）。細線セットは頂点が 65535 を超えたら 32 ビットの番号で作る（構造編集の大きな網）。
- **外から来るファイルの輪・型違いで止まらない**: glTF の外接箱（`GlbBounds`）はノードへ 1 回だけ
  入る、生成モデルの目録は `jsonString` で読む、プラグインの名前の null・埋め切ったエラー文・
  返し続ける破断の一覧を守る、布の刻みは有限でない値を int にしない。
- `/scene` の JSON の文字列への書き出しは一覧のロックの外（組み立てはまだロックの中）。

- **`ViewSlot` はムーブで例外を出さない型のままにする**（`Renderer::addView` の static_assert）。
  `views_` が伸びるとき、vector は「ムーブが noexcept の型」だけムーブで運び、そうでなければ
  コピーする。MSVC の `std::deque` はムーブが noexcept でないので、`pending` が deque だった間は
  カメラのビューを足すたびに `captures` の `pixels` がコピーされて古い領域が解放され、
  読み戻し（`readPixels`）の最中だと Filament のドライバスレッドが解放済みの領域へ 1 フレームぶん
  書いて落ちた（シーンの読込でカメラが増えた瞬間に、数十回に 1 回）。`pending` は vector。
  非同期の転送に渡したバッファを持つ構造体を vector に入れるときは同じことを確かめる。
- **落ちた瞬間のスタックの取り方**（cdb が無い環境。道具は残していないので、要るときに作る）:
  - 別のビルドフォルダを、Release に `/Zi`（`CMAKE_CXX_FLAGS_RELEASE`）と `/DEBUG /OPT:REF /OPT:ICF`
    （`CMAKE_EXE_LINKER_FLAGS_RELEASE`）を足して構成する。生成されるコードは同じで、pdb が付く。
    Chrono の DLL は `build/Release` から写す。
  - デバッガ API の小さな見張り（`CreateProcess` に `DEBUG_ONLY_THIS_PROCESS` → `WaitForDebugEvent`）の
    下で起動し、2 回目の通知（second-chance）の例外で全スレッドを `StackWalk64` して書き出す。
    1 回目の通知は `DBG_EXCEPTION_NOT_HANDLED` で流す（C++ の例外はアプリが受ける）。
    環境変数 `_NO_DEBUG_HEAP=1` を付ける（デバッグ用ヒープでタイミングを変えない）。
  - シンボルは `SymLoadModuleEx` にファイルのハンドルを渡さず、パスだけ渡す（ハンドルを渡して
    閉じると、最初の DLL 以外が引けなかった）。モジュールの先頭アドレスも記録しておけば、
    後から別のプログラムで同じアドレスに pdb を読ませて引き直せる（exe の先頭は再起動まで同じ）。
  - 稀な不具合は、起動し直しからの手順を curl で数十回くり返す（視聴者はブラウザのタブを開いて
    おけば自動でつなぎ直す）。今回は 51 回目で捕まえた。

- **番号 → 値を覚えるキャッシュは、世代か「今の値との比較」で無効にする**: 制御器の `param:` / `var:` の
  置き場（`Binding::slot`。`params_` / `vars_` を空にする所で `paramsEpoch_` / `varsEpoch_` を必ず進める）、
  イベントの実体の実行状態（`GraphRuntime::Instance::state`。`state` を空にするのは `resetGraphRuntime`
  だけで、`instances` も一緒に空にする）、プレハブのキー（毎フレーム今の設計値と比べ、違うときだけ
  文字列を組む）。センサ用の `bodyState` の覚えは 1 つの制御器のセンサを読む間だけ（出力を当てる前に捨てる）。
- **ジョイント / ケーブルの一覧は版で写す**（`EditorState::jointsIfChanged` / `cablesIfChanged`）。一覧を
  書き換える口（set / add / remove の 6 つ）の中で版を進める。口を足したら版も進める。
- **`/scene` の節のうち一覧（objects）を読まないものはロックの外で組む**（audio・events・library・prefabs の
  タイル・formulas）。main が足す項目は `hierarchyJson` の `extend` で（文字列を解析し直さない）。
  キーの並びは変わりうる（`"ui"` は末尾）ので、比べるときは解析して比べる。
- **線バッチは使っている席だけ送る**（`LineBatch::uploaded` / `filled`。最初の 1 回だけ全席）。粒子・水面・
  液体の頂点は転送に渡す領域へ直接組む（`adoptToDescriptor`）。
- **`WebRtcStreamer::pushFrame` の確保と写しは `pipelineMutex_` の外**。前後で同じ判定
  （`acceptsFrameLocked`）をし、写している間に回線が変わったらその絵は捨てる。
- **カメラごとの fps の間引きは「前の予定」から数える**（`CameraEndpoint::nextFrameDue`）。描けるのは描画ループの
  周（`video.fps` ごと）だけなので、予定に一番近い周で描く（半周ぶん早くてもよい）。描いた時刻から数えると、
  起きる時刻の揺れで 1 周見送るたびに遅れが積もる（30 fps の指定が約 23 fps になっていた）。確かめるときは
  ブラウザの `getStats()` の `framesReceived` を数える（表示の数は、隠れたページで間引かれる）。
- **使わないスプラットのビューの描画先は 10 秒で返す**（`releaseIdleViews`。また使うときに作り直す）。
- **車輪のレイの相手の姿勢は、車両 1 台の `model.step` の直前に 1 回集める**（`rayTargets_`。ステップを
  またいで使わない。前の車両が当てた力の後の状態を読む時点は従来どおり）。
- **ボディを休ませるときは `StaticPairs` から先に外す**（`onBodyCollisionRemoving`。Bullet 側の実体が解放され、
  同じアドレスを使い回した別のボディが固定物と見なされて床をすり抜けうる）。
- **gltfio の TextureProvider は呼び出し側が壊す**（ResourceLoader の後。`unique_ptr` を先に宣言する）。
- **外から来る大きさに上限を置く**: HTTP の応答（`HttpOptions::maxResponseBytes` = 32 MiB）、フォントの字の箱
  （置き場より大きい字は豆腐）、WAV の float への展開（`makeClip` が使う長さまで）。

## 直していない候補（効果か手間の見積もりが要るもの）

- 描画へ渡す車輪 / ノードの写しをパスの終わりだけにする: 補間しないフレーム（Reset・置き直しの直後）は
  RENDER がパスの途中の値も読むので、ワールド座標の粒子が車体とずれる。入れ物の使い回しだけ済み。
- `runEventGraph` の接触の map / set（`byPhys`・`now`・`next`・`active`）: 同じ physId が重なったときの
  後勝ちなど、順序を保ったまま置き換えられるか未確認。
- 固定のボディを休ませてから戻したとき、`StaticPairs` の固定物の集合へ入れ直していない（固定どうしの
  狭域判定が走り続けるだけ。入れ直すとペアの並びが変わり、反復ソルバの結果がビット単位で動きうる）。
- 休ませている間に `setBodyFixed(id, false)` が来ると、当たり判定の無いまま動くボディになる（直すと挙動が変わる）。
- ジョイントの軸を正規化せずに使う所がある（`axis="0 0 2"` のような文書の結果が変わるので未着手）。
- `AudioClipCache::load` がファイル全体を読む（上限を足すと長い正常なファイルを断ることになる）。
- ソフトタイヤの `softMesh`（RENDER と共有する `shared_ptr`）の毎ステップの確保。
- `VideoStreamer::pushFrame` の確保とコピー（ロックは持っていないので、外へ出すものは無い）。
