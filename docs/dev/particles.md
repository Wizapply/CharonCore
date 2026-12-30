# パーティクル（`<emitter>` + `components/EffectsComponent` + `Renderer::setParticles`）

炎・火花のような**見た目だけの粒子**（物理には何も返さない）。文書は `<worldbody>` の
`<emitter name body pos euler radius height rate life size grow speed inherit rgba
rgba2 intensity light lightrange max>`（`ed::EmitterDesc`、`EditorState::emitters()` /
`emitterVersion()`、/scene の `emitters`）。付け先（body、world = -1）のローカルの範囲
（+Y を軸にした円柱、height 0 なら球）で生まれ、その瞬間の付け先の速度
（`inherit` 倍、ω × r 込み）にばらつき（`speed`）を足して**等速で飛ぶだけ**（力も
衝突も無い）。`life` 秒で `size` → `size × grow`、色は `rgba` → `rgba2`、明るさは
`intensity` 倍（1 を超えると光って見える = ブルームが拾う）。量は `rate`（粒子 /
秒）か、**制御器のアクチュエータ `emitter:<名前>.rate`**（書いたステップはそちらが
勝つ = 燃焼の式が燃えている間だけ出す、など）。見本は `v6_engine.xml` の炎。

- **2 つのスレッドに分ける**。PHYSICS（`onPhysicsStep`、**制御器より後に登録** =
  そのステップの量を読む）が端数を持ち越しながら粒子を生み（付け先の姿勢と
  速度はそのステップの物理から。生まれる時刻はステップの中で均等にばらす =
  高い回転数でも 1 か所に固まらない）、mutex の下の溜まりへ渡す。RENDER
  （`onRender`）が受け取って**描くフレームのシミュレーション時刻**
  （`Scene::renderSimTime`、補間した姿勢と同じ時刻）で年齢を数える =
  実時間より遅く回るシーンでも炎の長さ（クランク角）が変わらず、まだ描く
  フレームに届いていない粒子（年齢が負）は待つ。シミュレートの開始・停止・
  Reset（`runGeneration`）で全部消える。
- **描画は加算合成**（`assets/materials/particle.mat`、unlit・`blending : add`・
  奥行きは書かない）。粒子 1 個 = **直交する 3 枚の円盤**（中心の頂点だけ色、縁は
  黒 = 補間がそのまま柔らかい減衰。テクスチャ不要、どの向きから見ても玉）。
  `Renderer::addParticleMesh(最大数)` は 1 回、`setParticles` は毎フレームで、
  転送は「今の数と前回の数の大きい方」だけ、残りの席は面積 0（線バッチと同じ =
  実行中にプリミティブ数を変える版依存の API を使わない）。全ビューに映る。
- **点光源**（`light` > 0）: 範囲の中心に置き、生きている粒子の明るさの重みの
  合計（6 で最大）で明るさを揺らす。影は落とさない（壁越しにも照らす）。
- **未**: 力（重力・浮力・抵抗）、当たり判定、テクスチャ付きの粒子、カメラに
  向く板（ビューが共有なので 3 枚の円盤で代える）、エディタでの配置 UI
  （いまは 📄 XML で書く）。
