# フォトリアル描画（`<visual>` と材質）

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
