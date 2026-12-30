# 流体（`<water>` + `<fluid>`。`src/fluid/` + `components/FluidComponent` + `physics/FluidParticles`）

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
