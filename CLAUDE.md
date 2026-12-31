# CLAUDE.md

Claude Code 向けのプロジェクト前提メモ。作業開始時にまず読むこと。
**このファイルは短く保つ**（毎回コンテキストに載るため）。領域ごとの詳しい説明は
`docs/dev/*.md` に分けてある - 下の索引から、**触る領域の章だけ**を読む。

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

Charon プロジェクトでは、天体の中心から表層へ向かう順に
**Core → Rocky → Mantle → Crust → Surface** と各層を呼ぶ。
最も外側の **Charon Surface**（表層）は、ユーザーが作る最終成果物を表す。
このリポジトリの **Charon Core** は、プロジェクト全体を支える技術基盤にあたるため、
Core（核）と名付けた。詳細は [README.md](README.md) の「Charon プロジェクトについて」を参照。

**Charon Core**（内部コードネーム **WizEngine** = 名前空間 `wizengine`・シーン文書の
ルート要素 `<wizengine>`。表示名は `src/core/Versions.h` の `kProductName`、実行ファイルは
`CharonCore.exe`）は、サーバー側で **Chrono**（物理）＋ **Filament**（描画）を回し、
オフスクリーンで描いたフレームを **GStreamer** で H.264 にして配信するプロトタイプ。
ブラウザ（WebRTC、`web/`）がエディタと視聴の画面。Window / OpenXR / バッチの各モードもある。

言語は C++17 / CMake。Windows（VS 2026 / Vulkan バックエンド）でビルド・動作確認済み。
依存を足したら `THIRD_PARTY_NOTICES.md` に 1 行足す。

## データの流れ

```
PhysicsWorld.step(dt)
  -> 箱の姿勢 (BodyTransform)
  -> toFilament()  [MathBridge.h]  四元数/位置 -> mat4f
  -> Renderer.setCubeTransform()
  -> Renderer.renderFrame()  Filamentで描画 + readPixels でRGBA取得
  -> VideoStreamer.pushFrame()  appsrc -> x264enc -> rtph264pay -> udpsink
```

## 崩してはいけない約束（要点。詳細は各章）

- **Chrono を触ってよいのは物理スレッドだけ、Filament を触ってよいのは RENDER スレッドだけ**。
  ブラウザからの編集は INPUT スレッドが `EditorState::Op` を積み、物理スレッドが drain して
  実行する。描画の実体（レンダラブル・ライト）の生成と破棄は RENDER の `sync*`。
- **ロック順は objects → editor → poses の一方向**。`applyToRenderer` は一覧のロックを
  持ったまま `onRender` を呼ぶ（中で取り直さない）。
- **設計値（desc）と実体を分ける**。シミュレートを止める・Reset で設計値へ戻る。
  イベント・制御器の効果は実行時の上書きで、desc を書き換えない。
- **削除しても番号は詰めない**（`alive = false`）。番号をキーに状態を持つ係は
  `onObjectsCleared` / `objectsEpoch` で捨てる。
- **シーンの中身は文書（XML）が正**。読み込みは必ず既定値付き、黙って別の意味になる
  内容は warnings へ。`/input` は誰でも叩けるので型を信じない（`core/Json.h`）。
- **アセットの読み込み失敗は読む側が `AssetError` を投げる**（チェックリストを持たない）。
- `src/vehicle` `fluid` `formula` `nodebeam` `splat` `audio` `terrain` `ui` `xr` `shm`
  `transmission` `control` `autogen` は Chrono も Filament も知らない純粋な層。境界の
  係（`components/`・`scene/`）だけが詰め替える。

## ビルドの要点（詳細は `docs/dev/build.md`）

- **Release でビルド・実行する**（Chrono が Release のみ。CRT は全体で /MD）。
- `src/` が include のルート（`#include "core/Log.h"`。同じフォルダでも省略しない）。
- ソースを足したら `cmake/CharonSources.cmake` に 1 行（本体と XR ビューアが共用）。
- MSVC では Filament のヘッダを含む TU（`src/render/`・`src/openxr/`）だけ C++20。
- 物理・式・車両を触ったら**頭の無いバッチ実行**（`CharonCore batch <シーン>`）で
  変更前後の CSV が一致することを確かめる（`docs/dev/control.md` の「頭の無いバッチ実行」）。

## コンテキストを節約する読み方

- `docs/dev/*.md` を全部読まない。索引で当たりを付けて、その章を Grep してから必要な
  範囲だけ読む。
- 大きいファイル（`web/app.js` 330 KB・`document/EditorTypes.h`・`formula/FormulaText.cpp`・
  `document/SceneDocument.cpp`・`scene/Scene.h`・`scene/Scene.cpp`・`main.cpp`）は丸ごと
  読まず、Grep で場所を決めて offset / limit で読む。
- 広い調査はサブエージェントに任せ、結論だけ受け取る。
- **機能を足したら、説明は該当する `docs/dev/` の章へ書く**（無ければ章を足して索引に
  1 行）。このファイルには索引の 1 行と、全体に効く約束だけを書く。

## 索引（`docs/dev/`）

| 章 | 中身 |
|---|---|
| `modes-editor-simulate.md` | エディタ / シミュレートの 2 モード、編集のキュー、削除と番号、ライト / カメラの編集、ブラウザのタブと Inspector、アセットパネルの操作列 |
| `scene-document.md` | シーン文書（MuJoCo 風の XML）、`core/Xml`、`/scene.xml`、節・属性の増やし方 |
| `assets-panel.md` | アセットパネル（フォルダの木・ローカル / グローバル）、取込（アップロード）、ライブラリの共通化 |
| `events.md` | イベントアセット（ノードエディタ、トリガー / アクション、掴み、カメラ操作、シーンの切り替えとフェード） |
| `formula.md` | 計算式（ノード式・数式テキスト・def / use / for / when / machine・標準ライブラリ・LuaJIT・検査の口） |
| `control.md` | 制御器（信号名の一覧、パラメータ、変数、時系列の表、制御盤、スコープ、V6 の見本、バッチ実行） |
| `chrono-joints-materials.md` | ジョイント 16 種、可動範囲・モータ・ばね・破断、接触物性、衝突レイヤ、重力場、物理プラグインの約束 v2〜v33 |
| `chrono-b-backend.md` | Core / Multicore の自動切替、FEA ケーブル、ChLoad、直接法、SMC、モーダル、取込 |
| `wheels.md` | 車輪の部品（`<wheel>` / `<powertrain>`、レイキャスト式、ソフトタイヤ） |
| `softtire.md` | 車輪の剛体のソフトタイヤ（`<softtire>`） |
| `at-transmission.md` | 遊星歯車式 AT（Chrono の 1D シャフト網、TCU、JR913E） |
| `softbody.md` | 粒子のソフトボディ（質点ばね） |
| `nodebeam.md` | ノード＆ビーム構造（汎用のソフトボディ、構造編集、ソフトボディ車の雛形） |
| `cloth.md` | 布（`<cloth>`、Chrono の FEA のシェル） |
| `fluid.md` | 水面・流体粒子・空気（浮力、抗力、気象条件） |
| `particles.md` | パーティクル（`<emitter>`） |
| `audio.md` | オーディオ（AudioSource / Listener、ミキサー、WebRTC の音声、Window / OpenXR の音） |
| `photoreal.md` | フォトリアル描画（`<visual>`、材質、環境光、背景のパノラマ） |
| `gaussian-splatting.md` | ガウシアンスプラッティング（3DGS の .ply） |
| `prefab.md` | プレハブ（見た目の部品、collide、編集モード） |
| `gizmo.md` | ギズモ（移動 / 回転 / 拡縮、線バッチ、グリッド）、画面の目印（World タブの「表示」、重心・接触点・当たり判定の枠） |
| `ui-canvas.md` | UI（Canvas、3D の板、手のレイ。書式は `docs/ui-xml.md`） |
| `xr-camera.md` | XR カメラ（一人称のリグ）、OpenXR モード、手、コントローラのモデル |
| `xr-viewer.md` | XR ビューア（Steam Frame / Linux ARM64、Quest / Pico / Android、画面モード） |
| `config.md` | 起動設定（config.json）、Window モード、物理プラグイン |
| `rocky-link.md` | Charon Rocky（部品の設計。別のプログラム）との接続（`/link`・`/append`・ETag、結果を待つ編集） |
| `shared-memory.md` | 共有メモリ（チャンネル、スナップショット、フレーム） |
| `ai-autogen.md` | AI によるシーン自動構築と、シミュレート中の操作 AI |
| `double-wishbone.md` `rz34.md` `model3.md` `hexapod.md` `simvr-massive.md` `earthquake.md` | 見本シーン（サスペンション試験台・RZ34・Model 3・ヘキサポッド・SIMVR MASSIVE・地震体験） |
| `magnet-loader.md` | 電磁石ローダー（Chrono の直動ジョイントと計算式の磁力で鉄片を吸着・搬送する見本） |
| `rz34-twin.md` | RZ34 のデジタルツイン試験（実車の OBD の記録とモデルを比べる `samples/rz34/twin.py`。手順・`result.json`・差の読み方・記録の扱い） |
| `files.md` | フォルダ構成と、ファイルごとの注記（PhysicsWorld・Renderer・GltfLoader・HttpServer・補間・アセットの置き場ほか） |
| `packaging.md` | お客様へ渡す exe のフォルダを作る道具（`tools/package/package_app.py`、`package.toml`、アイコン、渡す前の確認） |
| `build.md` | ビルドと実行、Filament の版上げ、Chrono / Multicore / LuaJIT の設定 |
| `pitfalls.md` | 既知の詰まりどころ（バージョン依存） |
| `status.md` | 実装済み / 未実装 |
| `stability-notes.md` | 安定性と性能の約束（作り直しで捨てる記録、スレッドの受け皿、ホットパスの使い回し）と、直していない候補 |

他に `docs/photorealism.md`・`docs/fluid.md`（調査の経緯）・`docs/ui-xml.md`（UI の書式）。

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
