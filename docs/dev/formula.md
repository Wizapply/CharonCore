# 計算式（ノード式。`src/formula/` + LuaJIT）

研究者が計算式をノードかテキストで組むための**汎用の部品**（特定の用途には
依らない。以前は車両のタイヤ式・空気圧式の差し替え口だったが、それは廃止し、
いまの使い手は制御器 = 下の章）。ユーザーは Lua を見ない: ノード → Lua
ソース → LuaJIT、はエンジンの中で閉じている。名前空間は `wizengine::formula`。

- **型は 3 つ**: `FormulaGraphDesc`（文書の値 = ノード + ワイヤー + 元の
  テキスト `source`）、`FormulaProgram`（検証・整列済みの線形命令列。入出力は
  名前で結び、状態を持つノードに状態スロットを割る）、`FormulaInstance`
  （1 実体の実行口）。実行口は **C++ の参照インタプリタ**
  （`FormulaProgram::interpret`）と **LuaJIT**（`LuaFormula.h`）の 2 つで、
  同じ命令列から作るので結果は一致する（差 0 を確認）。LuaJIT の無いビルド
  （`WIZ_HAVE_LUAJIT` 未定義）はインタプリタに落ちる（遅いが同じ結果）。
- **語彙は全部スカラー**（`Formula.h` の冒頭に一覧）。in / out / const / dt、
  四則と min max pow atan2 gt lt、単項の neg abs sqrt sin cos tan atan exp log
  sign、clamp / lerp / select、折れ線 curve、lag / integrate、**制御ブロック**
  （time / gain / saturate / deadzone / delay / derivative / ratelimit / pid。
  係数は params、既定値は `Formula.cpp` の `paramDefaults`）。未接続の入力は
  0（警告）、循環はエラー。ただし **delay（単位遅延 z⁻¹）と integrate を
  挟んだ輪は組める**: どちらも直達しない（出力は今の状態、入力の取り込み
  `DelayStore` / `IntegrateStore` は命令列の最後）ので、整列はこの 2 つへ入る
  線を数えない（`formulaBreaksFeedback`。ブラウザの線の循環検査
  `EditorState::addFormulaWire` も同じ規則）。**integrate は前進オイラー**
  （以前は入力をその場で足して出す直達型だった）= Simulink の積分器と同じく
  連続系 x' = f(x) を輪のまま組める。車両専用だった magic / ellipse は廃止。
- **数式の再帰には上限がある**（`FormulaText.cpp`）: 読み手は入れ子（括弧・関数の
  引数・単項 -・^）400 段と式木の深さ 400（`a + b + …` の項の数）まで、超えたら
  行番号付きのエラー。グラフ → テキストは 1 回だけ使う値の埋め込みを 64 段で切って
  変数にする（XML に手で書いた数千ノードの直列でも `/scene` が落ちない。切った式は
  必ず読み戻せる）。どれも再帰がスタックを使い切ってプロセスごと落ちるのを防ぐため。
- **数式のテキスト ⇄ グラフ**（`FormulaText.{h,cpp}`）: `e = ref - y` /
  `out u = pid(e, kp, ki, kd, -50, 50)` / `joint:arm.target = u` のような
  1 行 1 文のテキストを再帰下降で読み、ノードのグラフに起こす
  （`formulaFromText`。代入しない名前・信号名・"…" は入力、`out 名前` と信号名・
  "…" の左辺は出力、`kp = 40` のような定数の変数は係数に使える名前付き定数、
  後で代入する変数も参照できる = フィードバック。起こしたグラフは compile まで
  通して確かめる = 壊れた式はアセットに入らない。エラーは行番号付きの英語）。
  逆にどんなグラフもテキストに起こせる（`formulaToText`。1 回だけ使う値は
  式へ埋め込み、何度も使う値と輪で後から参照される値は変数 v<id>、括弧は
  優先順位で必要なところだけ）。**読み戻すと同じ計算**（差 0 を確認）。
  **テキストで作った式はテキストが正**（`source`。XML では `<formula>` の中の
  `<source line="…"/>` を行ごとに書き、`<node>` / `<wire>` は書かない = 読み込みで
  起こし直す。LLM や人が `<source>` を直せばそのまま効く）。以前は保存にノードも
  書き、読み込みはノードを使っていたので、`<source>` を直しても効かなかった。
  ノード / ワイヤーを編集したらテキストを捨てて、その式はノードが正になる（位置だけの
  移動は保つ）。ブラウザはテキストの式（/scene の `fromText`）をノードで直そうと
  すると確かめる（ノードエディタの下に注意 `#ndTextNote`、app.js の `fEditAllowed`）。
  /scene の formulas.assets[].text は source があればそれ、無ければ formulaToText。
  ノードで組んだ式の係数は読み戻すと同じ値になる桁数で書く（以前は 10 桁に丸めて
  いて、保存のたびに pi が 3.141592654 になった）。
  **起こしたグラフの配置は自動**（`FormulaText.cpp` の `layout`、Sugiyama 風の
  簡易版）: 列 = 依存の深さ（delay / integrate へ入る線は数えない）、入力・定数は
  使う先のいちばん左の列のすぐ左へ寄せ（全部を左端に積むと線がキャンバスを
  横断する）、出力は右端の列。列の中はつながる相手の高さの平均で並べ、ノードの
  高さの見積もり（`nodeHeight`、app.js の `fNodeHtml` と同じ作り）で重ならない
  ように積む。**ノードエディタのキャンバスはノードの範囲に合わせて広がる**
  （app.js の `ndFitCanvas`。CSS の 2000 × 1400 は最小。以前は固定で、外に出た
  ノードの線が SVG に切られて描かれなかった）。数百ノードの式（V6 の combustion
  = 約 800 ノード）はノードで追うより 📝 数式で読む方が速い。
  **ノードエディタ（⚡ / 🧮 共用）の表示はスクロールバーの無い作業面**（app.js の
  `ndApplyView`）: 中身（`#ndZoom` = ノードと線）を `transform: translate() scale()` で動かし、
  **ホイール = カーソルの位置を中心に拡縮**（5〜300%、1 刻み約 14%、タッチパッドのピンチ =
  Ctrl 付きのホイールも）、**中ボタンのドラッグ（どこでも）か何もない所の左ドラッグ = 移動**、
  何もない所のダブルクリック = 全体を表示（`ndFitView`、100% まで）、見出しの倍率ボタン =
  100% に戻す。ノードと線の座標は拡縮前の値のまま（サーバーへ送る位置も同じ）で、画面の点 →
  キャンバスの座標は `canvasPos` の 1 か所（移動を引いて倍率で割る）。ドットの下地は
  `#ndCanvas` 自身に描いて大きさと位置を合わせる。以前のスクロールでは左上より先へ動かせず、
  縮めるとカーソルの下の点が左上へ逃げた。中ボタンの既定の動き（Windows の自動スクロール）は
  mousedown で止める。倍率と移動はページだけの表示の状態（保存しない）。
- **関数（def。`FormulaText.cpp` の `Expander`）**: 数式のテキストに `def sq(x) = x * x`
  （1 行）・`def f(x, T) -> y` … `end`・`def g(x) -> (a, b)` … `end`（値 2 つ以上は
  `p, q = g(u)`、要らない値は `_`、左辺に信号名も書ける）を書ける。使う所より後に書いて
  よい。本体で読めるのは引数・本体の変数・一番外の名前付きの定数・time / dt / pi だけ
  （信号や変わる値は引数で渡す = 何を読むかが呼び出しの行で見える。展開した後に定数で
  なければエラー）、本体から出力・信号へは書けない、再帰は不可。**実装はコンパイル時の
  展開**: 呼び出しごとに本体の変数を `f#3.名前` に付け替えて平らな文の並びへ開く（引数は
  `f#3.a = 実引数` の文。`#` は数式に書けない字）。だから状態を持つブロックは呼び出し
  ごとに別、定数を渡した引数は名前付きの定数になってブロックの係数にも使え、実行は
  今までどおりのグラフ = C++ と LuaJIT の結果が一致する。起こしたノードには呼び出しの id
  （`FormulaNodeDesc::group`、入力・定数・time / dt は共有なので空）と呼び出しの一覧
  （`FormulaGraphDesc::groups` = id・関数名・外側の呼び出し・行・引数と出力の名前）が付く
  （ノードエディタで呼び出しを 1 つの箱にまとめるため。文書には書かない）。エラーは
  `line 12 (in cylinder, called from line 140): …`。確認: 展開した式と手で開いた式の出力がビット一致・LuaJIT と
  一致・グラフ → テキスト → グラフの往復も一致（1 行 / 複数行 / 複数の値 / 呼び出しごとの
  状態 / 係数への定数 / 本体の中の輪 / 入れ子 / curve）、エラーの文（信号・定数でない名前・
  再帰・引数の数・end 抜け・ライブラリとの衝突）。V6 の combustion をバンク・気筒の関数で
  書き直して（243 → 201 行、28 か所の繰り返しが消えた）元の式と出力がビット一致。
- **同梱シーンの式は関数でまとめてある**（どれも書き直す前と出力がビット一致 = C++ / LuaJIT の両方・
  テキストの往復も。比べたのは HEAD の式）: V6 の combustion・valvetrain（計算は
  `lib/vr30`）と dyno（`dynamometer`・
  `freerun`・`car`）、at_jr913e の driver（`program_pedals`・`engine_torque`）、planetary_gear
  （標準ライブラリの `rpm` / `radps` / `planet_carrier`）、double_wishbone の rig（`timer` / `initial` +
  `lib/kinematics`）、地震の quake（`samples/earthquake/quake.txt`: `washout_axis`・`room_force`・
  `hold_angle` + `increased` / `timer` / `initial`）。小さい式（cloth・control_arm・shm_demo・vehicle の
  cruise・at_jr913e の anim）は繰り返しが無いのでそのまま。**標準ライブラリの関数を使うので、
  assets/formulas/lib/std.fml が無いとこれらの式は起こせない**（警告が出て式が空になる）。
- **名前・コメント・見出し（ノードに出る）**: 変数名と `#` コメントは起こすときに捨てず、値を出すノードの
  `FormulaNodeDesc::label` / `note`（行の右か、文のすぐ上の行のコメント）、`section`（`# ---- 見出し`。`: ` `：` `（` の
  前まで）、`line` に入る。呼び出し（`FormulaGroupDesc`）には受け取る変数 `label`・`note`・def の上の説明 `doc`。計算と
  signature には無関係。/scene では文を `notes` の配列にまとめ、番号で持つ。名前には日本語・ギリシャ文字も使える
  （`core/Utf8.h` の `isNameCodepoint`。全角の英数字・記号・空白は不可で、エラーに半角の字を添える）。見出しが 2 つ以上
  ある式は、formulaview.js の `fvSectioned` が一番外を**見出しごとの箱 ▦** にまとめる（箱の入出力 = 見出しをまたぐ値）。
  ノードで組んだ式は右クリックの「🏷 名前を付ける」「💬 コメントを付ける」（`edit.fnode.set {label, note}`、XML は
  `<node label note>`、テキストに起こすと変数名と `# コメント`）、テキストの式は「📝 数式のこの行を開く」。数式エディタに
  「≡ 見出しへ移動」。
- **語の繰り返し**: `for w in fl, fr, rl, rr … end`、変数 2 つ以上は `for w, a in fl f, fr f, rl r, rr r`（項ごとに空白で
  並べる）。`WordLoops` が字句の段階で名前・信号名・文字列の中の `{w}` を置き換えて並べる（数の語は `{i}` だけで値にも
  なる）。車輪 4 本・前後の軸・気筒のように名前だけ違う式を 1 回で書くためのもの。関数の本体の中でも `a, b = f(…)` と
  複数の値を受けられる。
- **車とエンジンの式は関数ファイルにまとめてある**: `lib/vehicle`（ペダル・舵・車速の PI・スリップ比と滑りの絞り・ABS・
  横滑り防止・空転側のブレーキ・スタビライザ・空気抵抗・姿勢と加速度）、`lib/vr30`（V6 の諸元と吸気・燃焼・排気・
  ターボ・ECU・動弁）、`lib/edrive`（ワンペダル・電池と限界・モーター・前後の配分・駆動ユニット）、`lib/tire`、
  `lib/kinematics`。シーンの式はそれをつなぐ流れだけ（コード行: V6 combustion 155 → 62、RZ34 の 4 本で 413 → 220、
  Model 3 の 3 本で 301 → 211）。書き直しは C++ のインタプリタで全出力がビット一致。**LuaJIT では最後の桁が変わる
  ことがある**（最適化の仕方が式の形で変わる）: RZ34 の全開加速は 4 秒まで一致、その後 1e-8 の差が育って 6 秒で車速
  0.004 km/h。
- **関数ファイル（`use "lib/名前"`）**: 一番外に `use "lib/kinematics"` と書くと
  `assets/formulas/lib/kinematics.fml` の def を読む（シーンをまたいで関数を使い回す。名前は
  英数字と _ - を / でつないだ assets/formulas/ からのパス、拡張子なし）。ファイルに書けるのは
  def と名前付きの定数（`g = 9.81`）と別のファイルの `use`（読めるのは直接書いたファイルの関数だけ）。本体が読めるのは
  引数・本体の変数・そのファイルの定数（展開では `@lib/x.名前` の変数）・time / dt / pi、
  呼べるのはそのファイルと標準ライブラリの関数（`ModuleDef::table`）。2 つのファイル・
  ファイルとこの式の def で同じ関数名はエラー、標準ライブラリと同じ名前はファイルが勝つ。
  読み手は `setFormulaModuleResolver`（既定 = カレントの assets/formulas/<名前>.fml を読む、
  テストが差し替える）。ノードエディタの箱は 📦 と黄土色。見本は `kinematics.fml`
  （`rotate_euler` = R = Rz Ry Rx でベクトルを回す、`camber_toe`）で、double_wishbone の rig が
  使う（元の式とビット一致）。グローバルの計算式アセット（`formulas/*.xml`）とは別物
  （あちらは式全体、こちらは関数の部品）。
- **丸め・剰余・移動平均・乱数**（組み込みのブロック。`Formula.cpp` のインタプリタと
  `luaSource` に同じ式・同じ順で）: `floor` `ceil` `round`（.5 は 0 から遠い方 = x >= 0 なら
  floor(x + 0.5)、std::round ではなく両方この式）`mod(a, b)` = a - b floor(a / b)、`movavg(x, n)`
  = 直近 n 回（定数の整数 1..4096）の評価の平均（状態 2 + n = 書く席・埋まった数・輪。和は席の
  順に足す = 両方で同じ丸め。状態の数が params で決まる唯一のブロック = compile が数える）、
  `rand([seed])` = 0..1 の一様乱数（Park-Miller 16807 / 2^31 - 1 を double で厳密に。reset で種から）。
  時間の窓の移動平均は評価の周期 × n（`<controller period>` で決まる）。
- **Simulink の基本ブロックに当たる組み込み**（2026-12-18。`Formula.h` の冒頭が正。どれもインタプリタと
  `luaSource` に同じ式・同じ順で書き、LuaJIT とビット一致を確かめた）:
  * 数学 `asin acos sinh cosh tanh log10`、比較 `ge le eq ne`（テキストは `>= <= == !=`）、論理
    `and or xor not`（0.5 より大きい = 真、結果は 1 / 0。テキストは `a and b` `a or b` `not a`。優先順位は
    低い順に or < and < not < 比較 < + - < * / < 単項 - < ^。比較は連ねられない）。字句は `>= <= == !=` を
    2 文字の演算子として読む（`->` は今までどおり `-` と `>`）。`and or not` は予約語。
  * `randn([seed])` = 標準正規の乱数（Park-Miller を 1 評価に 2 歩 + Box-Muller）。
  * `tdelay(x, T[, init, n])` = 時間遅れ（T は信号、記録の間は直線補間、記録の前は init、記録 n 回 =
    2..65536・既定 1024 が足りなければ一番古い値。状態 3 + 2n）。直達する。
  * **列 `[a, b, …]`**（`Expr::List`）: 係数に列を持つブロックだけに書ける（要素は定数、名前付きの定数
    `num = [1, 2]` にもでき、def の引数でも渡せる）。ノードの params は「列の長さ（列の数だけ）+ 列の
    中身 + 数」で、形はノードの種類の `FormulaKindInfo::shape`（'L' = 列、'N' = 数）、分けるのは
    `formulaShapeSplit` / `formulaShapeJoin`。テキストへ起こすと列の形で書く。
  * `poly(x, [c])`（Horner）・`lookup2(x, y, [xs], [ys], [z])`（2 次元の表。z は x の行ごと、双線形補間、
    外は端の値）・`tf(u, [b], [a])`（連続の伝達関数、s の高次から）・`dtf(u, [b], [a])`（z^-1 の昇順 =
    MATLAB の filter）・`ss(u, [A], [B], [C], D)`。tf / dtf / ss は可制御正準形の状態空間にして
    （`formulaLinearSystem`、次数 16 まで）、**連続は評価の dt で厳密に離散化**（零次ホールド =
    [[A, B], [0, 0]] dt の指数関数をスケーリングと 2 乗 + 18 項のテイラーで。dt が変わったときだけ
    計算し直して状態に持つ）= 硬い系・粗い刻みでも安定。どれも**直達しない**（出力 = C x、更新は
    命令列の最後の TfStore）= integrate と同じく輪を切れる（`formulaBreaksFeedback`、formulaview.js も）。
    直達項 D はノードに持てないので、数式のテキストは `tf(u, …) + D * u` に分けて起こす
    （`formulaSplitDirect`。分子の先頭はちょうど 0）。ノードエディタで直達のある係数を書くと compile の
    エラー。作業領域（離散化の行列）は実体ごとに 1 つ（`FormulaProgram::workSize`）。
  * std.fml に足した関数: `integrator(x, x0, lo, hi, reset)`（範囲とリセットのある積分、直達しない）・
    `trapz`・`difference`・`quantize`・`backlash`・`coulomb`・`wrapto`・`whitenoise(psd, seed)`・`relay`・
    `zoh(x, T)`・`dcmotor(V, w, R, L, ke, kt) -> (torque, i)`（電流は厳密な一次の解 = L / R が刻みより短くても安定）。
  * 確認: スクラッチの検査で全部の新しいブロックを 1 つの式に入れて C++ / LuaJIT / テキストの往復が
    一致、値（tf の 1 次のステップが 1 - e^-1 に 1e-12、時定数 1 ms を 0.1 s 刻みで回しても 1、
    無減衰の振動の ss が (1 - cos wt) / w^2 に 1e-11、(s + 1)/(s + 2) のステップ、dtf の FIR と IIR、
    tdelay の正弦・初期値・補間、lookup2 の角・双線形・範囲外、poly、randn の平均と標準偏差、論理の
    優先順位、integrator の頭打ちとリセット、backlash、dcmotor の拘束電流）、エラーの文（列を信号に使う・
    分子の次数が高い・表の数の不足・定数でない列・比較の連ね）。同梱の全シーンが従来どおり一致。
    実機（web モード）で /formula/check・/formula/run と、シーンの制御器で tf・tdelay・lookup2・論理が
    理論値どおり。
- **繰り返し・列・有効ブロック・状態機械**（2026-12-18。`FormulaText.cpp`。書き方は FormulaSpec.cpp の
  「繰り返し・列・有効ブロック・状態機械」）。どれもテキストの段階で普通の文に開くだけ = グラフと実行系は
  無変更（C++ と LuaJIT の一致・テキストの往復もそのまま）:
  * **`for i = a, b[, step] … end`**: **読み込みの時点で開く**（`Parser::unroll`。中の文を変数 = 数にして
    並べる）。関数の展開より前なので、中の関数の呼び出しは繰り返しごとに別の状態になる。中の for は外の
    for を開くときに開く（中の範囲に外の変数を使える）。範囲は数か、それより前に書いた一番外の名前付きの
    定数（`Parser::knownConsts`）。関数の本体の中も書ける（範囲は同じ規則 = 引数は使えない）。10000 回まで。
  * **添字つきの名前 `p[i]`**（`Expr::Index`、左辺は `Statement::targetIndex`）: 展開で添字を定数の整数に
    畳んで `"p[3]"` という名前の変数にする（`Expander::indexName`、定数は一番外の名前付きの定数を数に畳んだ
    表 `topConsts`）。関数の本体の局所の名前は元の名前で見る（`baseName`）。
  * **信号名への差し込み `body:piston{i}.fy`**（字句は信号名の中の `{…}` を読む。`"…{N}…"` も）: for を
    開くとき（と一番外の文の読み込みの直後）に `{}` の中を式として畳んで整数を入れる（`Parser::interpolate`）。
    畳めない `{}` は展開でエラー。
  * 添字・範囲・`{}` で畳める計算に `mod floor ceil round abs min max` を足した（`constValue`。実行時の
    ブロックと同じ式）。
  * **列 `v = [a, b, c]`**: 要素の文 `v[1]` … を出す（`Expander::push`。列の長さは `listLens`）。集計
    `sum prod mean minof maxof len dot norm` は展開で足し算などに開く（`listCall`。引数は列の名前か `[..]`。
    同じ名前の def・use の関数があればそちらが勝つ）。
  * **有効ブロック `when 条件 … end` / `on 条件 … end`**（on = `when rising(条件)`）: 中の文（中で呼んだ
    関数の文も）に条件の変数（`when#N`、入れ子は外 and 中）の印を付け、展開の後で `gateStatements` が
    「無効な間は前の値を保つ」形に直す: `x = select(g, 式, delay(x))`、中の integrate / pid は入力を 0、
    lag は時定数を 1e300、delay / ratelimit は入力を自分の前の値、derivative は入力を保持、dt は 0。
    rand randn movavg tdelay tf dtf ss は止められないのでエラー。time は全体の時刻。キーワード
    （for when on machine）は文の頭で続きが代入でないときだけ = 変数の名前としても使える（std.fml の
    `timer(on)` のように）。
  * **状態機械 `machine M = 最初の状態` / `元 -> 先 when 条件` / `元 -> 先 after 秒` / `end`**（一番外だけ）:
    `desugarMachines` が `M#prev = delay(M, 0)`・`M#tp`（前の状態に入ってからの時間）・`M`（前の状態ごとに
    遷移を書いた順に見て最初に真の行き先）・`M#tin` の文に開く。式の中の `M:状態` は `(M == 番号)`、
    `M:time` は今の状態に入ってからの時間（遷移の条件の中では前の評価の値 = 輪にならない）。状態の番号は
    書いた順（最初の状態が 0）。
  * **見本**: V6 の valvetrain のバルブ 12 行を `for i = 1, 6` と列（`ci` `ce` `camIn` `camEx`）・
    `joint:in{i}.target` で書き直した（元の式とビット一致）。
  * 確認: スクラッチの検査（展開と手で開いた式の一致・LuaJIT と一致・往復: for と添字・入れ子の for と
    繰り返しごとの状態・集計・列の要素・def に列を渡す・when で積分 / delay / 出力 / lag が止まる・入れ子の
    when・on で立ち上がりを数える・状態機械の遷移の順・信号名の差し込み、エラーの文）、同梱の全シーンと
    書き直した式が従来どおり一致。
- **数式テキストの往復の不具合を直した**: `formulaToText` が `a + (b - c)` / `a * (b / c)` の
  右の括弧を外していて（数学では同じだが浮動小数点の丸めの順が違う）、読み戻すと末尾の桁が
  ずれた。右が同じ優先順位なら + と * でも括弧を残す。
- **LLM で直しやすくする口（仕様・検査・試し回し）**:
  * **仕様の文書** `GET <prefix>/formula/spec`（Markdown を text/plain で）= 文法とよくある間違い・
    組み込み関数の表（`FormulaSpec.cpp` の `builtinDocs`。`formulaBuiltinFunctions` と名前を
    突き合わせ、説明の無い関数は「(説明なし)」で出る）・標準ライブラリと関数ファイル（`lib/*.fml` の
    def の直前の `# ` 行と `# ---- ` の見出しから = ファイルを直せば一覧も変わる）・信号の一覧（`control/ControlSpec.cpp`。量の名前は
    ControlSignals の表から）。中身は `control::formulaSpecMarkdown`。
  * **エラー**: 場所は `line 3, col 12`（列は文字単位）、一番外の文ごとに読み続けて**全部**を返す
    （20 件まで。複数行の def で壊れたら end まで飛ばして続ける）、展開のエラー（知らない関数・
    引数の数など）も文ごとに全部。知らない関数・関数の本体の知らない名前には「did you mean」
    （`core/NearestName.h` の編集距離）。代入していない 4 文字以上の素の名前が代入した変数に
    近ければ警告（`"sped" is never assigned, so it is read as an input (did you mean "speed"?)`）。
  * **検査** `POST <prefix>/formula/check`（本文 = テキスト）→ `{ok, errors:[{line, col, message}],
    warnings, inputs, outputs, nodes, calls}`、**試し回し** `POST <prefix>/formula/run`（本文 = JSON
    `{text, dt, steps, inputs:{名前: 数 | [列]}}`）→ `{ok, time, outputs:{名前:[...]}}`（C++ の
    インタプリタ。シーンを使わない、10 万ステップ・200 万値まで、NaN は null）。どれも保存も
    シーンの書き換えもしないので、どのカメラのページからでも（`HttpServer::setFormulaTools`、
    中身は `control/FormulaTools.cpp`、Window モードの /cam0 にもある）。
  * **数式エディタ**（`#fxEd`、control.js）: 打つたびに 0.6 秒待って検査し、エラーと警告を
    全部並べる（`#fxDiag`、クリックでその場所へ）。「📖 仕様」、「🤖 LLM 用にコピー」= 仕様 +
    このシーンの名前（body / joint / param と範囲 / table）+ 今の式 + 検査結果 + 「直した全文を
    返して」の指示を 1 つの文章にしてクリップボードへ（外のチャットで直して貼り戻す）。
  * 確認: 列・全件（parse と展開）・もしかして・打ち間違いの警告の単体テスト、仕様に説明の
    抜けが無い、実機の web モードで spec / check / run を curl、ブラウザで打つたびの検査・
    クリックでその場所へ・LLM 用のコピー（22,000 文字）。
- **ノードの中にノード（`web/formulaview.js`）**: 関数を使った計算式（/scene の計算式に
  `groups` がある = テキストから起こしたもの）は、ノードエディタで階層として見せる:
  いま見ている階層（一番外か呼び出しの id）のノードはそのまま、そこから呼んだ関数は
  **1 つの箱**（左に引数・右に出力のポート、見出しに関数名と呼んだ行、標準ライブラリは緑）、
  ダブルクリック（か「▸ 開く」・右クリック）で中へ入り、中では左端に引数のピン ▶（値の出どころ =
  定数・入力の名前）、右端に出力のピン ◀、共有の入力・定数・time / dt は破線の写し。
  見出しの下のパンくず（`#fvCrumbs`）で上の階層へ戻る。サーバーは平らなグラフにノードごとの
  `group`（呼び出しの id、`FormulaNodeDesc::group`）と呼び出しの一覧（`groups` = id・関数名・
  親・行・引数と出力の名前・**引数 / 出力の値を出すノードの id** `paramNodes` / `outputNodes`）を
  付けるだけで、見え方（どのノードがどの箱・ピンに当たるか、線をどのポートへ引くか）と並べ方は
  formulaview.js が階層ごとに組む（サーバーの layout と同じ考え方の簡易版。ドラッグした位置は
  このページだけが覚える = テキストが正なので保存しない）。階層の見え方では線を引いて直せない
  （直すなら 📝 数式で）。ノードを直接直すとテキストと一緒に呼び出しの境目も捨てる
  （EditorState の `detachFormulaText`）= 平らな表示に戻る。確認（Windows 実機・ブラウザ・V6）:
  一番外が 797 → 433 項目（箱 8 個）、cylinder の中は 57 項目（中の箱 3 個・ピン 17 個）、
  volume の中へ入ってパンくずで戻る、全部の箱の入力ポートに線があり、使わない出力（`_`）だけ
  線が無い、関数の無い計算式は従来の表示。
- **標準ライブラリは C++ に焼き込まない = `assets/formulas/lib/std.fml`**（実行中にユーザー・LLM が
  直せるように。以前は `FormulaLibrary.cpp` の文字列）。`FormulaText.cpp` の `loadLibrary` が式を
  起こすたびに更新時刻 + 大きさを見て、変わっていれば読み直す（同じなら前に読んだ中身）。
  **壊れた・消えた**ら前に読めた中身のまま続け、理由を式の警告・ステータス・ログ・仕様の文書の
  「注意」に出す（`formulaLibraryStatus`。一度も読めていなければ空 = ライブラリの関数を使う式は
  「知らない関数」）。読み直しで FuncDef が消えないよう、式を起こす間は中身を shared_ptr で握る。
  **実行中の読み直し**: ControlComponent（PHYSICS、エディタ中も）が 1 秒ごとに
  `formulaFilesStamp`（std.fml とこれまでに use で読んだ関数ファイルの更新時刻 + 大きさ）を見て、
  変わったらテキストで書いた計算式を全部起こし直し、計算が変わった式（`formulaSignature`）だけ
  `replaceFormulaAsset` で差し替える（変わらない式の制御器は作り直さない = 状態が続く。起こせない
  式は前のグラフのまま、ステータスに本数）。**ブラウザから直す**: 数式エディタの見出しの
  「📚 関数ファイル…」で std / lib/* を開いて直し ✓ で保存（打つたびに検査、新しいファイルも作れる）。
  口は `GET <prefix>/formula/lib`（一覧 = 名前・関数の数・問題）・`GET …/formula/lib?name=lib/x`
  （中身）・`POST …/formula/lib/check?name=`（検査）・`POST …/formula/lib?name=`（書く。**読めない
  テキストは書かない**、エディタカメラのページだけ = main の handler、Window モードは不可）、中身は
  `control/FormulaTools.cpp`。書く先は実行フォルダの assets/（保存したシーンと同じ = リポジトリの
  assets/ へは手で写す）。確認: 単体テスト（一時フォルダで std.fml を書き換えて読み直す・壊すと
  前の中身・消しても前の中身・直すと戻る・更新の要約が変わる）、実機で口から kinematics.fml を
  書き換えて rig が 1 秒で起こし直される・壊れたテキストは書かない・数式エディタで std を開いて検査。
- **標準ライブラリの中身**（`assets/formulas/lib/std.fml`）: 同じ書式の def の並びで、
  どの式からも呼べる（展開されて普通のノードになる = 実行系は無変更）。本体が読めるのは
  引数・本体の変数・time / dt / pi だけ、中から呼べるのはライブラリの関数だけ（利用者が
  同じ名前を書いても中身は変わらない）。**利用者の式が同じ名前を def で書く・一番外の変数に
  代入するなら、その式では利用者が勝つ**（V6 の `rpm = …` のように、関数を足しても既存の
  式が壊れない）。def の直前の `# ` の行が説明、`# ---- ` が節の見出し。状態を持つ関数は
  最初の評価（time = 0）で落ち着いた値から始まる（フィルタは入力そのまま、ハイパスは 0）。
  中身: 角度と単位（wrap wrap2pi wrapcycle deg rad rpm radps kmh mps）・数学（sq hypot norm3
  clamp01 remap smoothstep polar rotate2）・論理と時間（rising falling increased initial hold
  latch toggle hysteresis inrange timer counter pulse）・信号（stepat rampat phase sine square
  sawtooth triangle chirp）・フィルタ（smooth lowpass highpass bandpass biquad bqk lowpass2
  highpass2 bandpass2 notch ddt washout。一次は指数の厳密な離散化、二次は双一次変換 +
  プリワープの双 2 次 = 刻みが粗くても安定）・機械（piston_disp piston_vel cyl_volume
  gear_speed planet_carrier planet_ring planet_sun）・物理（spring_damper drag drag3 friction
  polytropic air_density kinetic power）。名前と引数の並びは変えない（足すのはよい）。
  確認: 全関数を 1 つの式で呼んで LuaJIT と一致・NaN 無し、値の検査（ローパスの時定数と
  最初の落ち着き、2 次の直流利得と遮断周波数で -3 dB、ハイパス / ノッチの直流、ノッチの
  中心、時計・回数・開始値、ピストンの変位と速度（数値微分と一致）、行程容積、遊星歯車の
  逆算、正弦の位相、ウォッシュアウトで変位が戻る）。double_wishbone の rig（timer / initial /
  deg）と V6 の combustion（wrapcycle）を書き換えて元の式とビット一致。
- **Lua の作法**（`LuaFormula.cpp`）: Lua ステートは使い手ごとに 1 つ（物理
  スレッド専用。ControlComponent が持つ）。1 グラフ = 1 関数
  `function(I, O, S, dt)` で、ノードは関数のローカル変数になる = トレース JIT が
  境界を消す。**Lua の関数は局所変数を 200 個までしか持てない**ので、定数と入力は
  使う所へ直接書き、残りは生存区間で変数を使い回し（`luaSource` のレジスタの割り当て、
  180 個まで）、それを超えたぶんはチャンクの作業配列 `X[k]`。通常は FFI 配列を使う。
  作業配列が 1024 要素を超える大きな式（`magnet_loader` の全鉄片対の計算など）では、
  トレースに収まらない箇所での FFI の読み書きを減らすため、初期化時に数値の表を確保して使い回す。
  同じ点列の curve は
  1 本にまとめ、25 本以上は表 `CV` に入れる（上位値は 60 個まで）。以前は命令ごとに
  local を作っていて、V6 の combustion・valvetrain と地震の quake は LuaJIT で作れず
  インタプリタに落ちていた（"has more than 200 local variables"）。入出力と状態は Lua 側で確保した FFI の double 配列で、C++ は
  そのアドレス（intptr → double で運ぶ）に直接読み書きする。**ティック内で
  テーブルも文字列も作らない**（GC を起こさない）。呼び出しは `lua_rawgeti` ×
  4 + `lua_pcall`。LuaJIT は `third_parties/luajit`（v2.1、サブモジュール）。
  `cmake/LuaJIT.cmake` がライブラリを探し、無ければ configure 時にビルドする
  （Linux は `make BUILDMODE=static`、Windows は `msvcbuild.bat static` = VS の
  開発者環境が要る）。`-DWIZ_WITH_LUAJIT=OFF` で外せる。
- **計算式はシーンのアセット**（イベントアセットと同じ扱い）。文書では
  `<asset>` の `<formula name>`（`FormulaXml.h`。`<source line>`、
  `<node id type name params pos>` と `<wire from fromPort to port>`）で、
  制御器（`<control><controller formula>`）が名前で参照する。本体は
  `EditorState::formulaAssets()`（`formulaVersion()` は式が変わるたびに進む）。
  **`<source line="…"/>` のある `<formula>` は、読み込みで数式のテキストからグラフに
  起こす**（`FormulaXml.cpp`。`<node>` も持つ古い文書もテキストを使う = ノードは
  テキストの写しだった。テキストが起こせなければ警告して、ノードがあればノード、
  無ければ空の式）。
- **雛形**（`control/ControlTemplates.{h,cpp}`、車に限らない）: 空・PID で
  ジョイントの角度を目標へ・PD + 重力補償で物体の高さを保つ・一次遅れ系の
  応答・質量-ばね-ダンパ・PI 制御 + 一次遅れプラント・信号発生器。中身は
  **数式のテキスト**（`{joint}` / `{body}` を相手の名前で置き換える）で、
  変換器を通してグラフにする = 雛形の書き損じは作成時にエラーになる。
  `edit.formula.add {name, template, target}` が雛形から作って制御器として
  付ける。一覧（id・表示名・説明・相手の種類・テキスト）は /scene の
  formulas.templates。
- **UI**: アセットパネルの **🧮 タイル**（ダブルクリックでノードエディタ、右クリックで
  開く / 📝 数式で編集 / 制御器にする / 外す / スコープ / 作成 / 削除）、
  **ノードエディタは ⚡ と共用**（見出しの選択が「⚡ イベント」「🧮 計算式」の
  2 グループ、`ndKind` で切替。計算式ノードは左に入力ポート・右に出力ポートが
  **行ごと**に並び、座標は app.js の `FPORT_Y0` / `FPORT_DY` と CSS の
  `.ndPortRow` の高さで揃える。同じ入力に繋ぐと張り替え、循環はサーバーが
  弾く。見出しの「📝 数式で編集」）、**数式エディタ**（`#fxEd`、control.js。
  名前・テキスト・雛形の差し込み・✓ 適用 = `edit.formula.text {name, text}`。
  INPUT スレッドで一度起こして検証し、壊れていれば行番号付きの理由を
  ステータスへ出して積まない。物理スレッドがもう一度起こして
  `replaceFormulaAsset` で丸ごと差し替える = ノードの id と位置は振り直し）。
  コマンドは edit.formula.add / remove / text、edit.fnode.add / set / remove、
  edit.fwire.add / remove で、すべて EditorComponent → Op → 物理スレッド
  （イベントと同じ配管）。
- **ノードの値のライブ表示**（2026-12-18）: シミュレート中にノードエディタで計算式を開いていると、
  各ノードの見出しに今の値の札（`.fVal`）が出る（app.js の `fUpdateValues`、0.25 秒ごとに
  `GET <prefix>/control/values?formula=名前` → `{formula, time, execs, values:{ノード id: 値}}`。札は DOM を
  組み直さずに書き換える）。階層の見え方（formulaview.js）では関数の箱に出力の値、中の引数 / 出力の
  ピンにその値（`fvValueIds`）。**値は LuaJIT からは読めない**（Lua の局所変数）ので、頼まれている間だけ
  ControlComponent がその式を **インタプリタへ差し替えて**回す（`swapInstance` が状態の配列を写す =
  `FormulaInstance::stateData`。両方の実行系は同じ状態の並び・ビット一致なので計算はそのまま続く）。
  3 秒頼まれなければ LuaJIT へ戻す（同じく状態を写す）。値はインタプリタの値スロット
  （`slotData`）から命令ごとに出す（`publishProbe`）。確認: 差し替えを挟んだ実行と LuaJIT だけの実行が
  ビット一致（V6 の combustion / dyno・地震の quake・rig と、tf / 時間遅れ / 乱数 / movavg / when /
  状態機械を入れた式。スクラッチの `--swap`）、実機で control_arm（19 ノード全部・見ている式だけ
  interpreter に替わり、閉じると luajit に戻る）と V6 の combustion（312 項目・箱と中のピン）。
- **未**: vec3 / 行列の信号、サブシステム（式の入れ子）。
