#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "formula/Formula.h"

// 数式のテキスト ⇄ ノードの計算式（FormulaGraphDesc）。
//
// 研究者はノードを並べる代わりに数式を書ける。書いた式はノードのグラフに
// 起こされ（formulaFromText）、ノードエディタでそのまま見える・直せる。
// 逆にどんなグラフもテキストに起こせる（formulaToText）ので、ノードで組んだ
// 式をテキストで直すこともできる。実行は従来どおりグラフ（C++ / LuaJIT）。
//
// ---- 書式 ---------------------------------------------------------------------
//   # コメント（// も可）。1 行に 1 文、; で区切れば 1 行に複数。
//   e = ref - y                     … 変数（名前を付けた途中の値）
//   out u = pid(e, 2, 1, 0.1)       … 出力（名前 u の out ノード）
//   joint:arm.target = u            … 出力（信号名。: を含む名前はそのまま書ける）
//   "my-box.fy" = u                 … 出力（" " で囲めばどんな名前でも）
//
//   * 定数を代入した変数は**名前付きの定数**（kp = 40）。係数の引数にも使える
//     （pid(e, kp, ki, kd)）。グラフでは数に畳まれる（テキストに起こし直すと
//     数で出る）。
//   * 代入されない名前は**入力**（in ノード）: ref、joint:arm.angle、"x-1" など。
//     time / dt / pi は予約語（時刻・刻み・円周率）。
//   * 変数は後で代入するものも参照できる（フィードバック）。ただし輪の中に
//     delay か integrate が無いとエラー（代数ループ）。
//   * 演算子: + - * / ^（べき）、単項 -、比較 > < >= <= == !=（1 / 0）、論理 and or not
//     （0.5 より大きい = 真）、括弧。優先順位は低い順に or < and < not < 比較 < + - < * / <
//     単項 - < ^。
//   * 列 [1, 2, 3] は poly / lookup2 / tf / dtf / ss の係数と名前付きの列（v = [a, b] → v[1] v[2]）。
//     集計 sum prod mean minof maxof len dot norm（展開で足し算などに開く。同じ名前の def が勝つ）。
//   * for i = 1, N … end（読み込みで開く）、添字つきの名前 p[i]、信号名への差し込み body:piston{i}.fy、
//     when 条件 … end / on 条件 … end（有効ブロック = gateStatements）、machine 名前 = 最初の状態 … end
//     （状態機械 = desugarMachines）。書き方は FormulaSpec.cpp の「繰り返し・列・有効ブロック・状態機械」。
//     定数どうしの計算はその場で畳む（-40 は定数 1 個）。
//   * for w in fl, fr … end（語の繰り返し。WordLoops が字句の段階で名前の中の {w} を置き換えて並べる。
//     変数を 2 つ以上書けば for w, a in fl f, fr f）。
//   * 名前には日本語も使える（isNameCodepoint）。変数の名前・右と上の行のコメント・見出し（# ---- 見出し）は
//     ノードの label / note / section になり、ノードエディタに出る（計算には関係しない）。
//   * 関数（右の数字の引数は**定数**でなければならない = ノードの係数）:
//       sin cos tan atan exp log sqrt abs sign(x)   min max pow atan2(a, b)
//       clamp(x, lo, hi)  lerp(a, b, t)  select(c, a, b) = if(c, a, b)
//       lag(x, tau)  derivative(x)  integrate(x[, lo, hi])  delay(x[, init])
//       gain(x, k)  saturate(x, lo, hi)  deadzone(x, lo, hi)
//       ratelimit(x, rise, fall)  pid(e, kp[, ki, kd, lo, hi, tf])
//       curve(x, x0, y0, x1, y1, ...)
//       floor(x)  ceil(x)  round(x)  mod(a, b)  movavg(x, n)  rand([seed])
//       asin acos sinh cosh tanh log10(x)  xor(a, b)  randn([seed])  tdelay(x, T[, init, n])
//       poly(x, [c])  lookup2(x, y, [xs], [ys], [z])  tf(u, [b], [a])  dtf(u, [b], [a])
//       ss(u, [A], [B], [C], D)（tf / dtf / ss の直達項は kind(…) + D * u に分けて起こす）
//     （clamp と saturate の違い: clamp の範囲は信号でよい、saturate は定数）
//
//   * 関数（def）。同じ形の式を何度も書かずに済む。使う所より後に書いてもよい:
//       def wrap2(a) = 2 * atan2(sin(a / 2), cos(a / 2))      … 1 行（値 1 つ）
//       def lowpass1(x, T) -> y                                … 複数行（end まで）
//         y = integrate((x - y) / T)
//       end
//       def polar(x, y) -> (r, th)                             … 値 2 つ以上
//         r = sqrt(x * x + y * y)
//         th = atan2(y, x)
//       end
//       r1, th1 = polar(a, b)        … 複数の値は左辺に並べる（要らない値は _）
//     本体で読めるのは引数・本体の変数・一番外の名前付きの定数・time / dt / pi だけ
//     （信号や変わる値は引数で渡す）。本体から出力・信号へは書けない（値を返して外で
//     書く）。再帰は不可。定数を渡した引数はブロックの係数（pid のゲインなど）にも使える。
//     本体の中でも a, b = f(…) と受けられる。
//     状態を持つブロック（lag / delay / integrate / pid …）は呼び出しごとに別。
//     実装は**展開**（呼び出しごとに本体を名前を付け替えて平らに開く）なので、実行は
//     今までどおりのグラフ = C++ と LuaJIT の結果が一致する。起こしたノードには呼び出しの
//     id（FormulaNodeDesc::group）と呼び出しの一覧（FormulaGraphDesc::groups）が付く。
//     標準ライブラリ（assets/formulas/lib/std.fml）の関数も同じ書式。同じ名前を def で書く・
//     変数に代入すると、その式では自分の方が勝つ。
//
// 起こしたグラフは compile まで通して確かめる（循環や未知の関数はここで
// エラー = 壊れた式をアセットに入れない）。位置は依存の深さで左から並べる。
namespace wizengine {
namespace formula {

// テキスト → グラフ。構文エラー・実行できないグラフなら false で error に
// "line N: ..."（英語）。warnings は動くけれど怪しい内容（使われない変数など）。
bool formulaFromText(const std::string& text, const std::string& name,
                     FormulaGraphDesc& out, std::string& error,
                     std::vector<std::string>* warnings = nullptr);

// use "lib/name" の関数ファイルの読み手（名前 → テキスト。失敗なら false と理由）。
// 既定（null）は assets/formulas/<名前>.fml を読む。テストが差し替える。
using FormulaModuleResolver =
    std::function<bool(const std::string& name, std::string& text, std::string& reason)>;
void setFormulaModuleResolver(FormulaModuleResolver resolver);

// 標準ライブラリ（どの式からも呼べる def の並び）は assets/formulas/lib/std.fml（C++ に
// 焼き込まない = 実行中にユーザー・LLM が直せる）。式を起こすたびに更新時刻を見て読み直し、
// 壊れていたら前に読めた中身のまま続ける。今の中身のテキスト（仕様の一覧もここから作る）:
std::string formulaLibraryText();
// 標準ライブラリを読んだときの問題（空 = 無し。壊れている・読めない・前の中身で続けている）。
std::string formulaLibraryStatus();
// 標準ライブラリと、これまでに use で読んだ関数ファイルの更新時刻 + 大きさの要約。変わったら
// テキストの計算式を起こし直す（ControlComponent が 1 秒ごとに見る）。
std::uint64_t formulaFilesStamp();
// 既定の読み手（assets/formulas/<名前>.fml）。差し替えた読み手から既定へ回すのに使う。
bool formulaReadLibraryFile(const std::string& name, std::string& text, std::string& reason);
// 関数ファイルの名前（"lib/std"、"lib/kinematics"）として正しいか / そのファイルのパス。
bool formulaLibraryNameOk(const std::string& name);
std::string formulaLibraryPath(const std::string& name);
// 関数ファイルのテキストを書く前に確かめる（"lib/std" は標準ライブラリ = def だけ、他は def と
// 名前付きの定数）。読めれば true と関数の数。
bool formulaCheckLibraryText(const std::string& name, const std::string& text, std::string& error,
                             int* functions = nullptr);

// 組み込みの関数名の一覧（sin … curve、time / dt、別名の if も）。仕様の一覧と検査が使う。
std::vector<std::string> formulaBuiltinFunctions();

// 数式の書き方の仕様（Markdown。文法・組み込み関数・標準ライブラリ = def の直前の説明から
// 作る）。LLM に渡す・人が読む一覧（FormulaSpec.cpp）。信号名は制御器の側
// （control/ControlSpec.h）が足す。
std::string formulaSpecText();

// グラフ → テキスト。1 回しか使われない値は式の中へ埋め込み、何度も使う値・
// フィードバックで後から参照される値は変数（v<id>）にする。formulaFromText で
// 読み戻すと同じ計算になる（ノードの id と位置は変わる）。
std::string formulaToText(const FormulaGraphDesc& graph);

}  // namespace formula
}  // namespace wizengine
