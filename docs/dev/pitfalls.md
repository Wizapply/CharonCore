# 最初に潰すべき既知の詰まりどころ（バージョン依存）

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
6. **Chrono は 10.0 以降前提**（CMake のターゲット `CHRONO_TARGETS` をつなぐ。API 名は
   9.0 以降の `ChVector3d`, `ChContactMaterialNSC`, `SetGravitationalAcceleration` など）。物理は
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
11. **Claude デスクトップアプリの内蔵ブラウザで確認していると、映像だけが前の絵のまま固まることがある**
   （2026-12-26。原因は未特定）。見たのは内蔵ブラウザ + `amfh264enc`（AMD）の組だけで、普段の使い方では
   起きたことがない = 製品の不具合とは限らない（受け取る側のデコーダの可能性がある）。シーンの読み込みと
   モードの切り替えを続けると、画面の表示・統計は新しいシーンなのに映像が前のシーンで止まる。ページを
   読み直すと直る。同じ内蔵ブラウザでも `--encoder x264enc` では 6 回とも起きなかった。自動の画面確認で
   映像が古いと思ったら、描画や編集を疑う前に `--encoder x264enc` で比べる。
12. **16 バイトの `std::array` を空の一時値と `==` で比べない**（`a == std::array<uint8_t, 16>{}`）—
   MSVC 14.52（VS 2026）は `/arch:AVX2` でこれを整列済みの読み込み（`vmovaps`）に畳み、
   置き場所が 16 の倍数でないと `0xC0000005` で落ちる（コンパイラの不具合。最小のコードで再現し、
   14.44 と `/arch:AVX` では起きない）。Chrono 10 が AVX2 を渡すようになって、テレインのある
   シーンの開始直後の異常終了として出た（`core/Guid.h` の `guidBytesEmpty`）。要素を回して比べる。
   似た落ち方をしたら、イベントログの Fault offset を `/MAP` の表と逆アセンブルで引くと早い。
