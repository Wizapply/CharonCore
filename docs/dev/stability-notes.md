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
- **落ちた瞬間のスタックの取り方**: Release に `/Zi` と `/DEBUG` を足した別ビルド（`build-dbg`）を
  デバッガ API で起動する小さな見張りの下で回す（cdb が無い環境。`build-dbg/crashhunt/` の
  `catcher.cpp`・`hunt.sh`・`symb.cpp`。ビルドフォルダは版管理の外）。

## 直していない候補（効果か手間の見積もりが要るもの）

- `/scene` の組み立てのうち一覧を読まない節（audio・formulas・events・library）をロックの外へ。
  main の「文字列 → 解析 → 足す → 文字列」の二重処理（`hierarchyJson` が json を返す口を足す）。
- `snapshot` の毎ステップの下書き（poses / soft / hidden / cables）をメンバにして使い回す。
- `applyToRenderer` が毎フレーム写すジョイント / ケーブルの一覧を版で持つ。
- `runEventGraph` の毎ステップの数え直し（`wantContacts`・実体ごとの文字列キーの検索）。
- 車輪のレイ 1 本ごとに全オブジェクトの姿勢を引き直す（`VehicleComponent` の `GroundQuery`）。
- 制御器の `applyOutputs` の map 3 つ、センサ 1 量ごとの `bodyState`、`param:` / `var:` の文字列引き。
- 描画へ渡す車輪 / ノードの写しをサブステップごとに作っている（パスの終わりだけでよい）。
- `PrefabComponent::onRender` の毎フレームのキーの組み立て。
- 粒子・水面・液体の頂点の二重コピー、`setLineBatch` の全容量の転送。
- スプラットが見えなくなったビューの描画先（1080p で 1 ビュー約 41 MB）を返す。
- `pushFrame` の 8 MB の確保とコピーを `pipelineMutex_` の外へ。
- Core で固定のボディを休ませるとき `StaticPairs` に知らせていない（要確認）。
- ジョイントの軸を正規化せずに使う所がある（`axis="0 0 2"` のような文書の結果が変わるので未着手）。
- glTF の TextureProvider 3 個を delete していない（gltfio の所有権の約束を確かめてから）。
- LLM / Meshy の応答の大きさの上限、細工したフォントの字の大きさの検査、WAV の全量展開。
- `Powertrain::tick` / `AtDriveline::apply` / 三角メッシュの浮力の毎回の vector。
