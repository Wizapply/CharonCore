#include <algorithm>
#include <filesystem>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "formula/FormulaText.h"

// 数式の書き方の仕様（Markdown）。LLM に渡す・人が読む一覧で、/camN/formula/spec と
// ブラウザの数式エディタの「📖 仕様」「🤖 LLM 用にコピー」が使う。
//   * 文法とよくある間違いはここに書いた文（FormulaText.h の書式と同じ内容）
//   * 組み込み関数は下の表（kBuiltins）。FormulaText.cpp の関数表と名前が揃っているかを
//     作るたびに確かめ、表に無い名前は「(説明なし)」で出す（足し忘れが一覧で見える）
//   * 標準ライブラリ（assets/formulas/lib/std.fml）と関数ファイル（lib/*.fml）は、def の直前の
//     「# 」の行と「# ---- 」の見出しから（ファイルを直せば一覧も変わる）
namespace wizengine {
namespace formula {

namespace {

struct BuiltinDoc {
    const char* name;
    const char* signature;
    const char* text;
};

// 組み込み関数（ノードの種類そのもの）。係数（定数でなければならない引数）は
// 「定数」と書く。
const std::vector<BuiltinDoc>& builtinDocs() {
    static const std::vector<BuiltinDoc> t = {
        {"sin", "sin(x)", "正弦（x は rad）"},
        {"cos", "cos(x)", "余弦"},
        {"tan", "tan(x)", "正接"},
        {"atan", "atan(x)", "逆正接（-pi/2..pi/2）"},
        {"atan2", "atan2(y, x)", "逆正接（-pi..pi、象限つき）"},
        {"exp", "exp(x)", "e^x"},
        {"log", "log(x)", "自然対数"},
        {"sqrt", "sqrt(x)", "平方根"},
        {"abs", "abs(x)", "絶対値"},
        {"sign", "sign(x)", "符号（-1 / 0 / 1）"},
        {"neg", "neg(x)", "-x（ふつうは単項の - を書く）"},
        {"min", "min(a, b)", "小さい方"},
        {"max", "max(a, b)", "大きい方"},
        {"pow", "pow(a, b)", "a^b（a ^ b と同じ）"},
        {"add", "add(a, b)", "a + b"},
        {"sub", "sub(a, b)", "a - b"},
        {"mul", "mul(a, b)", "a * b"},
        {"div", "div(a, b)", "a / b"},
        {"gt", "gt(a, b)", "a > b なら 1、それ以外 0"},
        {"lt", "lt(a, b)", "a < b なら 1、それ以外 0"},
        {"clamp", "clamp(x, lo, hi)", "lo..hi に収める（範囲は信号でよい）"},
        {"lerp", "lerp(a, b, t)", "a + (b - a) t"},
        {"select", "select(c, a, b)", "c > 0.5 なら a、それ以外 b"},
        {"if", "if(c, a, b)", "select と同じ"},
        {"lag", "lag(x, tau)", "一次遅れ（y += (x - y) min(1, dt / tau)、tau は信号でよい）。状態あり"},
        {"derivative", "derivative(x)", "(x - 前回の x) / dt（最初は 0）。状態あり"},
        {"integrate", "integrate(x[, lo, hi])",
         "積分（前進オイラー。出力は今の状態 = 直達しないので輪を切れる）。lo hi は定数の範囲"},
        {"delay", "delay(x[, init])",
         "単位遅延 z^-1（出力は前回の入力、最初は定数 init）。直達しないので輪を切れる"},
        {"gain", "gain(x, k)", "k x（k は定数）"},
        {"saturate", "saturate(x, lo, hi)", "範囲に収める（lo hi は定数）"},
        {"deadzone", "deadzone(x, lo, hi)", "lo..hi は 0、外は境界からの差（定数）"},
        {"ratelimit", "ratelimit(x, rise, fall)",
         "変化率を 1 秒あたり rise / fall に制限（定数、0 以下 = 制限なし）。状態あり"},
        {"pid", "pid(e, kp[, ki, kd, lo, hi, tf])",
         "並列形 PID（係数は定数。lo < hi で出力制限 + アンチワインドアップ、tf > 0 で微分の一次フィルタ）。状態あり"},
        {"curve", "curve(x, x0, y0, x1, y1, ...)", "折れ線（点は定数、x の昇順。端の外は端の値）"},
        {"time", "time", "制御器の実行開始からの時間 (s)（最初の評価で 0）"},
        {"floor", "floor(x)", "切り捨て"},
        {"ceil", "ceil(x)", "切り上げ"},
        {"round", "round(x)", "四捨五入（.5 は 0 から遠い方）"},
        {"mod", "mod(a, b)", "剰余 a - b floor(a / b)（b と同じ符号）"},
        {"movavg", "movavg(x, n)", "直近 n 回の評価の平均（n は定数の整数 1..4096。埋まるまでは来た分の平均）。状態あり"},
        {"rand", "rand([seed])", "0..1 の一様乱数（評価ごとに次の値。seed は定数の整数、既定 1）。状態あり"},
        {"dt", "dt", "前回の評価からの時間 (s)"},
    };
    return t;
}

const char* kSyntax = R"MD(# 計算式（Charon Core の制御器）の書き方

物理のステップごとに評価する数式。1 行 1 文（`;` で区切れば 1 行に複数）、`#` 以降はコメント。
全部スカラー（double）。単位は SI、角度は rad。

## 文
- `e = ref - y` … 変数（途中の値に名前を付ける。同じ名前に 2 回代入しない）
- `kp = 40` … 定数を入れた変数は**名前付きの定数**（ブロックの係数にも使える）
- `out u = 式` … 出力（名前 u）
- `joint:arm.target = 式` … 信号への出力（`:` を含む名前はそのまま。`-` などを含む名前は `"…"` で囲む）
- 代入しない名前は**入力**: 信号名（`joint:arm.angle`、`body:box.y`）か、呼び手が渡す名前。
  `time` `dt` `pi` は予約語
- 変数は後で代入するものも参照できる（フィードバック）。ただし輪の中に `delay` か `integrate` が
  無いとエラー（代数ループ）
- 演算子: `+ - * / ^`（べき・右結合）、単項 `-`、比較 `> <`（1 / 0）、括弧

## 関数（def）
```
def sq(x) = x * x                 # 1 行（値 1 つ）
def lowpass1(x, T) -> y           # 複数行（end まで）
  y = integrate((x - y) / T)
end
def polar(x, y) -> (r, th)        # 値 2 つ以上
  r = sqrt(x * x + y * y)
  th = atan2(y, x)
end
r1, _ = polar(a, b)               # 複数の値は左辺に並べる（要らない値は _、信号名も書ける）
```
- 使う所より後に書いてよい。本体で読めるのは引数・本体の変数・一番外の名前付きの定数・time / dt / pi
- 本体から出力・信号へは書けない（値を返して外で書く）。再帰は不可
- 状態を持つブロック（lag / delay / integrate / pid …）は呼び出しごとに別の状態
- 定数を渡した引数はブロックの係数（pid のゲインなど）にも使える
- 標準ライブラリ（下）と同じ名前を def で書く・変数に代入すると、その式では自分の方が勝つ

## 関数ファイル（use）
- `use "lib/kinematics"` … `assets/formulas/lib/kinematics.fml` の def を読む（一番外にだけ書ける。
  使う所より後でもよい）。シーンをまたいで同じ関数を使い回すためのファイル
- ファイルに書けるのは `def` と名前付きの定数（`g = 9.81`）だけ。本体が読めるのは引数・本体の変数・
  そのファイルの定数・time / dt / pi、呼べるのはそのファイルと標準ライブラリの関数
- 2 つのファイル・ファイルとこの式の def で同じ関数名は不可（エラー）。ファイルが標準ライブラリと
  同じ名前を書けば、そのファイルの関数が勝つ

## よくある間違い
- ブロックの係数（pid のゲイン、saturate の範囲、curve の点、integrate の範囲、delay の初期値）は
  **定数**。信号を渡すとエラー（範囲を信号で変えたいなら clamp）
- フィードバックの輪には `delay(…)` か `integrate(…)` が要る
- 関数の本体は信号を直接読めない（引数で渡す）
- 代入していない素の名前は入力になる（打ち間違いは警告。`speed` を `sped` と書くなど）
- 状態の初期化: `delay(x)` の最初の値は 0（`delay(x, 1)` で指定）。開始時の値を保つなら `initial(x)`
)MD";

const char* kRun = R"MD(
## 検査と試し回し（HTTP。どのカメラのページの <prefix> でも）
- `POST <prefix>/formula/check`（本文 = 数式のテキスト）→ JSON
  `{ok, errors:[{line, col, message}], warnings:[...], inputs, outputs, nodes, calls}`。保存しない
- `POST <prefix>/formula/run`（本文 = JSON `{text, dt, steps, inputs:{名前: 数 | [値の列]}}`）→
  `{ok, time:[...], outputs:{名前:[...]}}`。シーンを使わずに C++ のインタプリタで回す（入力の列が
  短ければ最後の値を保つ、渡さない入力は 0）
- `GET <prefix>/formula/spec` … この文書
)MD";

struct LibFunc {
    std::string section, signature, text;
};

// .fml の本文から: 「# ---- 見出し」・def の直前の「# 説明」の行・def の行。
std::vector<LibFunc> libraryDocs(const std::string& text) {
    std::vector<LibFunc> out;
    std::istringstream in(text);
    std::string line, section, comment;
    while (std::getline(in, line)) {
        if (line.rfind("# ---- ", 0) == 0) {
            section = line.substr(7);
            comment.clear();
            continue;
        }
        if (line.rfind("# ", 0) == 0) {
            comment += (comment.empty() ? "" : " ") + line.substr(2);
            continue;
        }
        if (line.rfind("def ", 0) == 0) {
            std::string sig = line.substr(4);
            const std::size_t eq = sig.find(" = ");
            if (eq != std::string::npos) sig = sig.substr(0, eq);  // 1 行の def は本体を出さない
            const std::size_t hash = sig.find("  #");
            if (hash != std::string::npos) sig = sig.substr(0, hash);
            out.push_back(LibFunc{section, sig, comment});
        }
        comment.clear();
    }
    return out;
}

}  // namespace

std::string formulaSpecText() {
    std::ostringstream o;
    o << kSyntax;
    o << "\n## 組み込み関数\n| 関数 | 説明 |\n|---|---|\n";
    std::map<std::string, const BuiltinDoc*> docs;
    for (const BuiltinDoc& d : builtinDocs()) docs[d.name] = &d;
    for (const std::string& name : formulaBuiltinFunctions()) {
        const auto it = docs.find(name);
        if (it == docs.end()) {
            o << "| `" << name << "(...)` | (説明なし) |\n";
            continue;
        }
        o << "| `" << it->second->signature << "` | " << it->second->text << " |\n";
    }
    auto table = [&o](const std::string& text, const char* level) {
        std::string section = "\x01";
        for (const LibFunc& f : libraryDocs(text)) {
            if (f.section != section) {
                section = f.section;
                o << "\n" << level << " " << (section.empty() ? std::string("関数") : section)
                  << "\n| 関数 | 説明 |\n|---|---|\n";
            }
            o << "| `" << f.signature << "` | " << (f.text.empty() ? "(説明なし)" : f.text) << " |\n";
        }
    };
    o << "\n## 標準ライブラリ（assets/formulas/lib/std.fml。use なしでそのまま呼べる。"
         "実行中に直してよい = 直すとテキストの計算式は自動で起こし直される）\n";
    const std::string status = formulaLibraryStatus();
    if (!status.empty()) o << "\n> 注意: " << status << "\n";
    table(formulaLibraryText(), "###");
    // use で読む関数ファイル（assets/formulas/lib/*.fml の std 以外）。
    std::vector<std::string> files;
    std::error_code ec;
    for (std::filesystem::directory_iterator it("assets/formulas/lib", ec), end; !ec && it != end;
         it.increment(ec)) {
        const auto& p = it->path();
        if (p.extension() == ".fml" && p.stem() != "std") files.push_back(p.stem().string());
    }
    std::sort(files.begin(), files.end());
    if (!files.empty()) {
        o << "\n## 関数ファイル（assets/formulas/lib/。式の一番外に use \"lib/名前\" と書いて読む）\n";
        for (const auto& f : files) {
            std::string text, reason;
            o << "\n### use \"lib/" << f << "\"\n";
            if (!formulaReadLibraryFile("lib/" + f, text, reason)) {
                o << "（読めません: " << reason << "）\n";
                continue;
            }
            table(text, "####");
        }
    }
    o << kRun;
    return o.str();
}

}  // namespace formula
}  // namespace wizengine
