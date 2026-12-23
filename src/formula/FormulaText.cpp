#include "formula/FormulaText.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <sstream>

#include "core/MathConstants.h"
#include "core/NearestName.h"
#include "core/Utf8.h"

namespace wizengine {
namespace formula {

namespace {

// ---- 字句 ---------------------------------------------------------------------
enum class Tok { End, Newline, Number, Ident, Signal, String, Op };

struct Token {
    Tok kind = Tok::End;
    std::string text;  // Ident / Signal / String / Op
    double number = 0.0;
    int line = 1;
    int col = 1;  // 行の中の何文字目か（1 から。UTF-8 は 1 文字 = 1）
};

// エラーの場所: "line 3, col 12"（列が分からなければ "line 3"）。
std::string where(int line, int col) {
    std::string w = "line " + std::to_string(line);
    if (col > 0) w += ", col " + std::to_string(col);
    return w;
}

// 「もしかして」: cands のうち name に近い名前（編集距離 2 以内、3 文字以下は 1 以内。
// 大文字小文字だけの違いは 0）があれば " (did you mean \"x\"?)"、無ければ空。
std::string didYouMean(const std::string& name, const std::vector<std::string>& cands) {
    if (name.empty()) return "";
    const std::size_t maxD = name.size() <= 3 ? 1 : 2;
    std::string best;
    std::size_t bestD = maxD + 1;
    for (const std::string& c : cands) {
        if (c == name || c.empty() || c.find('#') != std::string::npos) continue;
        const std::size_t d = editDistanceIcase(name, c);
        if (d < bestD) {
            bestD = d;
            best = c;
        }
    }
    return best.empty() ? std::string() : " (did you mean \"" + best + "\"?)";
}

// # コメント（行ごとに 1 つ）。own = その行にはコメントだけ。
struct Comment {
    std::string text;
    bool own = false;
};
struct Comments : std::map<int, Comment> {
    // for w in … で作った名前 → 元の書き方（p1 → p{i}）。使わない変数の警告を語ごとに出さないため
    std::map<std::string, std::string> loopNames;
};

// 見出しのコメント（# ---- 見出し）なら見出しの文（説明の始まり = : ： （ の前まで）。違えば空。
std::string headingOf(const std::string& comment) {
    if (comment.rfind("----", 0) != 0) return "";
    std::size_t b = comment.find_first_not_of("- ");
    if (b == std::string::npos) return "";
    std::string h = comment.substr(b);
    for (const char* sep : {": ", "\xEF\xBC\x9A", "\xEF\xBC\x88"}) {
        const std::size_t k = h.find(sep);
        if (k != std::string::npos && k > 0) h = h.substr(0, k);
    }
    while (!h.empty() && (h.back() == ' ' || h.back() == '-')) h.pop_back();
    return h.substr(0, utf8PrefixLength(h, 120));
}
// line 行目より上で最後の見出し。
std::string sectionAt(const Comments& c, int line) {
    for (auto it = c.lower_bound(line); it != c.begin();) {
        --it;
        if (!it->second.own) continue;
        const std::string h = headingOf(it->second.text);
        if (!h.empty()) return h;
    }
    return "";
}
// 文に付いたコメント: すぐ上に続くコメントだけの行 + 同じ行の右のコメント。
std::string noteAt(const Comments& c, int line) {
    std::string note;
    int first = line;
    for (;;) {
        const auto it = c.find(first - 1);
        if (it == c.end() || !it->second.own || it->second.text.rfind("----", 0) == 0) break;
        --first;
    }
    const auto add = [&note](const std::string& t) {
        if (t.empty()) return;
        // 日本語の行の続きは詰めて、英数字どうしは空白でつなぐ。
        if (!note.empty() && (static_cast<unsigned char>(note.back()) < 0x80 ||
                              static_cast<unsigned char>(t.front()) < 0x80)) note += ' ';
        note += t;
    };
    for (int k = first; k < line; ++k) add(c.at(k).text);
    const auto same = c.find(line);
    if (same != c.end() && !same->second.own) add(same->second.text);
    return note.substr(0, utf8PrefixLength(note, 400));
}

struct Lexer {
    Comments comments;
    const std::string& s;
    std::size_t i = 0;
    int line = 1;
    std::size_t lineStart = 0;  // いまの行の先頭（列を数える起点）
    std::string error;

    explicit Lexer(const std::string& text) : s(text) {}

    int colOf(std::size_t pos) const {
        int c = 1;
        for (std::size_t k = lineStart; k < pos && k < s.size(); ++k) {
            if ((static_cast<unsigned char>(s[k]) & 0xC0) != 0x80) ++c;
        }
        return c;
    }

    // s の i バイト目が名前の字なら、その字のバイト数（違えば 0）。名前は英数字と _ と、
    // かな・漢字など（isNameCodepoint）。start = 名前の最初の字（数字は不可）。
    static std::size_t identLen(const std::string& s, std::size_t i, bool start = false) {
        if (i >= s.size()) return 0;
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (c < 0x80) return (start ? std::isalpha(c) : std::isalnum(c)) || c == '_' ? 1 : 0;
        std::size_t next = i;
        return isNameCodepoint(nextCodepoint(s, next)) ? next - i : 0;
    }
    // {…}（for の語・番号の差し込み）を読み飛ばす。i は '{' の位置。
    bool skipBraces(int col) {
        while (i < s.size() && s[i] != '}' && s[i] != '\n') ++i;
        if (i >= s.size() || s[i] != '}') {
            error = where(line, col) + ": '{' without '}' in a name";
            return false;
        }
        ++i;
        return true;
    }

    bool run(std::vector<Token>& out) {
        while (i < s.size()) {
            const char c = s[i];
            const int col = colOf(i);
            if (c == '\n' || c == ';') {
                out.push_back(Token{Tok::Newline, "", 0.0, line, col});
                if (c == '\n') {
                    ++line;
                    lineStart = i + 1;
                }
                ++i;
                continue;
            }
            if (c == ' ' || c == '\t' || c == '\r') {
                ++i;
                continue;
            }
            if (c == '#' || (c == '/' && i + 1 < s.size() && s[i + 1] == '/')) {
                std::size_t b = i + (c == '#' ? 1 : 2);
                while (i < s.size() && s[i] != '\n') ++i;
                std::size_t e = i;
                const auto blank = [this](std::size_t k) {
                    return s[k] == ' ' || s[k] == '\t' || s[k] == '\r';
                };
                while (b < e && blank(b)) ++b;
                while (e > b && blank(e - 1)) --e;
                Comment cm;
                cm.text = s.substr(b, e - b);
                cm.own = out.empty() || out.back().line != line || out.back().kind == Tok::Newline;
                comments[line] = std::move(cm);
                continue;
            }
            if (std::isdigit(static_cast<unsigned char>(c)) ||
                (c == '.' && i + 1 < s.size() &&
                 std::isdigit(static_cast<unsigned char>(s[i + 1])))) {
                const char* begin = s.c_str() + i;
                char* end = nullptr;
                const double v = std::strtod(begin, &end);
                out.push_back(Token{Tok::Number, s.substr(i, std::size_t(end - begin)), v, line, col});
                i += std::size_t(end - begin);
                continue;
            }
            if (identLen(s, i, true) || c == '{') {
                const std::size_t b = i;
                // {語} は for w in … の語の差し込み（Fz_{w}。expandWordLoops が置き換える）。
                for (;;) {
                    if (const std::size_t k = identLen(s, i)) {
                        i += k;
                    } else if (i < s.size() && s[i] == '{') {
                        if (!skipBraces(col)) return false;
                    } else {
                        break;
                    }
                }
                // 名前の直後に : が来たら信号名（"joint:arm.angle"）。: と . を含む
                // 続きまで 1 語として読む（- は引き算と区別できないので " " で囲む）。
                if (i < s.size() && s[i] == ':') {
                    // {式} は番号の差し込み（body:piston{i}.fy。for の変数・名前付きの定数）。
                    for (;;) {
                        if (const std::size_t k = identLen(s, i)) {
                            i += k;
                        } else if (i < s.size() && (s[i] == ':' || s[i] == '.')) {
                            ++i;
                        } else if (i < s.size() && s[i] == '{') {
                            if (!skipBraces(col)) return false;
                        } else {
                            break;
                        }
                    }
                    out.push_back(Token{Tok::Signal, s.substr(b, i - b), 0.0, line, col});
                } else {
                    out.push_back(Token{Tok::Ident, s.substr(b, i - b), 0.0, line, col});
                }
                continue;
            }
            if (c == '"') {
                const std::size_t b = ++i;
                while (i < s.size() && s[i] != '"' && s[i] != '\n') ++i;
                if (i >= s.size() || s[i] != '"') {
                    error = where(line, col) + ": unterminated string";
                    return false;
                }
                out.push_back(Token{Tok::String, s.substr(b, i - b), 0.0, line, col});
                ++i;
                continue;
            }
            // 2 文字の比較（>= <= == !=）。'->'（def の出力）は '-' と '>' のまま。
            if ((c == '>' || c == '<' || c == '=' || c == '!') && i + 1 < s.size() && s[i + 1] == '=') {
                out.push_back(Token{Tok::Op, s.substr(i, 2), 0.0, line, col});
                i += 2;
                continue;
            }
            if (std::string("+-*/^(),=<>[]").find(c) != std::string::npos) {
                out.push_back(Token{Tok::Op, std::string(1, c), 0.0, line, col});
                ++i;
                continue;
            }
            {  // 全角の記号・空白は見落としやすいので、半角の字を添える
                std::size_t next = i;
                const char32_t cp = nextCodepoint(s, next);
                error = where(line, col) + ": unexpected character '" + s.substr(i, next - i) + "'";
                if (cp == 0x3000) {
                    error += " (a full-width space - use a normal space)";
                } else if (cp >= 0xFF01 && cp <= 0xFF5E) {
                    error += std::string(" (a full-width character - use '") + char(cp - 0xFEE0) + "')";
                }
            }
            return false;
        }
        out.push_back(Token{Tok::Newline, "", 0.0, line, colOf(i)});
        out.push_back(Token{Tok::End, "", 0.0, line, colOf(i)});
        return true;
    }
};

// ---- 語の繰り返し（for w in fl, fr … end）-----------------------------------------
// 構文解析の前に字句の並びのまま開く: 中の字句を語ごとに並べ、名前の中の {w} を語に置き換える
// （Fz_{w} → Fz_fl、body:wheel_{w}.x → body:wheel_fl.x）。変数を 2 つ以上書けば、項ごとに
// 語を並べる: for w, a in fl f, fr f, rl r, rr r。名前を付け替えて並べるだけなので、中の
// 関数の呼び出しは語ごとに別の状態。どの文も書ける（関数の本体・for・when の中も）。
struct WordLoops {
    const std::vector<Token>& t;
    std::vector<Token>& out;
    std::map<std::string, std::string>& loopNames;
    std::string error;
    using Env = std::map<std::string, std::string>;

    bool op(std::size_t p, const char* s) const {
        return p < t.size() && t[p].kind == Tok::Op && t[p].text == s;
    }
    bool ident(std::size_t p, const char* s = nullptr) const {
        return p < t.size() && t[p].kind == Tok::Ident && (!s || t[p].text == s);
    }
    bool lineStart(std::size_t p) const { return p == 0 || t[p - 1].kind == Tok::Newline; }
    // for 名前[, 名前…] in か。
    bool wordLoop(std::size_t p) const {
        if (!lineStart(p) || !ident(p, "for") || !ident(p + 1)) return false;
        std::size_t k = p + 2;
        while (op(k, ",") && ident(k + 1)) k += 2;
        return ident(k, "in");
    }
    // end で終わるブロックの始まりか。
    bool opens(std::size_t p) const {
        if (!lineStart(p)) return false;
        if (wordLoop(p)) return true;
        if ((ident(p, "for") || ident(p, "machine")) && ident(p + 1) && op(p + 2, "=")) return true;
        if (ident(p, "when") || ident(p, "on")) return !op(p + 1, "=") && !op(p + 1, ",") && !op(p + 1, "[");
        if (ident(p, "def")) {
            for (std::size_t k = p; k < t.size() && t[k].kind != Tok::Newline; ++k) {
                if (op(k, "=")) return false;  // 1 行の def
                if (op(k, "-") && op(k + 1, ">")) return true;
            }
        }
        return false;
    }
    bool fail(std::size_t p, const std::string& msg) {
        error = where(t[p].line, t[p].col) + ": " + msg;
        return false;
    }
    std::string fill(const std::string& name, const Env& env) const {
        if (name.find('{') == std::string::npos) return name;
        std::string s;
        for (std::size_t i = 0; i < name.size();) {
            const std::size_t close = name[i] == '{' ? name.find('}', i) : std::string::npos;
            const auto w = close == std::string::npos ? env.end() : env.find(name.substr(i + 1, close - i - 1));
            if (w == env.end()) {
                s += name[i++];
            } else {
                s += w->second;
                i = close + 1;
            }
        }
        return s;
    }
    bool run(std::size_t b, std::size_t e, const Env& env) {
        for (std::size_t p = b; p < e; ++p) {
            if (!wordLoop(p)) {
                Token k = t[p];
                if (k.kind == Tok::Ident || k.kind == Tok::Signal || k.kind == Tok::String) {
                    k.text = fill(k.text, env);
                    if (k.kind == Tok::Ident && k.text != t[p].text) loopNames[k.text] = t[p].text;
                    // 数の語はそのまま値にもなる（ofs[{i}]、10 * {i}）
                    char* rest = nullptr;
                    const double v = std::strtod(k.text.c_str(), &rest);
                    if (k.kind == Tok::Ident && std::isdigit(static_cast<unsigned char>(k.text[0]))) {
                        if (*rest) return fail(p, "\"" + k.text + "\" is not a name (a name cannot start with a digit)");
                        k.kind = Tok::Number;
                        k.number = v;
                    }
                    if (k.kind == Tok::Ident && k.text.find('{') != std::string::npos) {
                        return fail(p, "the {...} in \"" + k.text + "\" is not a word of an enclosing "
                                       "'for w in a, b' (for a loop over numbers write name[i])");
                    }
                }
                out.push_back(std::move(k));
                if (out.size() > 2000000) return fail(p, "the loops make too many statements");
                continue;
            }
            const std::size_t head = p;
            std::vector<std::string> vars{t[++p].text};
            for (++p; op(p, ","); p += 2) vars.push_back(t[p + 1].text);
            ++p;  // in
            std::vector<std::vector<std::string>> items(1);
            for (; t[p].kind != Tok::Newline; ++p) {
                if (op(p, ",")) {
                    items.emplace_back();
                } else if (t[p].kind == Tok::Ident || t[p].kind == Tok::Number) {
                    items.back().push_back(fill(t[p].text, env));
                } else {
                    return fail(p, "expected words after 'in' (for w in fl, fr, rl, rr)");
                }
            }
            for (const auto& it : items) {
                if (it.size() != vars.size()) {
                    return fail(head, "each item of this 'for' needs " + std::to_string(vars.size()) +
                                      " word" + (vars.size() > 1 ? "s" : "") + ", got " + std::to_string(it.size()));
                }
            }
            const std::size_t body = p + 1;
            std::size_t q = body;
            for (int depth = 1; q < e; ++q) {
                if (lineStart(q) && ident(q, "end") && --depth == 0) break;
                if (opens(q)) ++depth;
            }
            if (q >= e) return fail(head, "'end' is missing for this 'for'");
            for (const auto& it : items) {
                Env env2 = env;
                for (std::size_t k = 0; k < vars.size(); ++k) env2[vars[k]] = it[k];
                if (!run(body, q, env2)) return false;
            }
            p = q;  // end（後ろの改行は次の周で出す）
        }
        return true;
    }
};

// テキスト → 字句（語の繰り返しを開いたもの）とコメント。
bool tokenize(const std::string& text, std::vector<Token>& tokens, Comments& comments,
              std::string& error) {
    std::vector<Token> raw;
    Lexer lex(text);
    if (!lex.run(raw)) {
        error = lex.error;
        return false;
    }
    comments = std::move(lex.comments);
    WordLoops loops{raw, tokens, comments.loopNames, {}};
    if (!loops.run(0, raw.size(), {})) {
        error = loops.error;
        return false;
    }
    return true;
}

// 展開した名前（"f#3.y"）の、書いたままの名前。内部の変数（when#2・gate#1・_ret）は空。
std::string shownName(const std::string& name) {
    const std::size_t hash = name.rfind('#');
    std::string n = name;
    if (hash != std::string::npos) {
        const std::size_t dot = name.find('.', hash);
        if (dot == std::string::npos) return "";
        n = name.substr(dot + 1);
    }
    return n == "_ret" ? std::string() : n;
}

// ---- 構文木 -------------------------------------------------------------------
struct Expr {
    // UCall = ユーザー定義関数（def）の呼び出し。展開（Expander）で消える。
    // List = 列 [a, b, …]（poly / lookup2 / tf / dtf / ss の係数・名前付きの列。要素の名前は v[1] …）。
    // Index = 添字つきの名前 name[式]（args[0] = 添字。展開で定数の整数に畳んで "name[k]" の Name になる）。
    enum Kind { Num, Name, Input, Call, UCall, List, Index } kind = Num;
    double number = 0.0;
    std::string name;  // Name: 変数名 / Input: 入力名 / Call: 関数名（ノードの種類）
    std::vector<std::unique_ptr<Expr>> args;
    int line = 1;
    int col = 0;    // 式が始まる列（0 = 不明）
    int depth = 1;  // この式木の深さ（葉 = 1）。Parser が上限を見る
};
using ExprP = std::unique_ptr<Expr>;

ExprP clone(const Expr& e) {
    auto c = std::make_unique<Expr>();
    c->kind = e.kind;
    c->number = e.number;
    c->name = e.name;
    c->line = e.line;
    c->col = e.col;
    c->depth = e.depth;
    for (const auto& a : e.args) c->args.push_back(clone(*a));
    return c;
}

// 代入の左辺 1 つ（a, b = f(...) の各項）。"_" は捨てる。index は name[式] の添字（無ければ null）。
struct Target {
    bool isOutput = false;
    std::string name;
    ExprP index;
};

struct Block;

struct Statement {
    bool isOutput = false;
    std::string target;  // 変数名 or 出力名
    ExprP targetIndex;   // target[式]（添字つきの名前に代入。null = 添字なし）
    ExprP value;
    int line = 1;
    std::vector<Target> multi;  // a, b = f(...)（2 つ以上の左辺）。空なら target
    // ブロック（for / when）。あれば代入の文ではない（value は null）。for は読み込みの時点で
    // 開く（一番外の for だけが残り、中の for は外の for を開くときに開く）。
    std::unique_ptr<Block> block;
    // 展開で付く: どの関数呼び出しから来た文か（"cyl#3/wrap#7"、空 = 一番外）と、
    // エラーに添える文脈（" (in cyl, called from line 12)"）。
    std::string group;
    std::string ctx;
    // when ブロックの中の文: 有効の条件の変数（"when#3"）。展開の後で、この文の値を
    // 「有効な間だけ進み、無効な間は前の値を保つ」形に直す（gateStatements）。
    std::string gate;
    // 人が読むためのもの（ノードの label / note / section になる）。
    std::string note;
    std::string section;
};

// for i = a, b[, step] … end（Loop）/ when 条件 … end（When）。
struct Block {
    enum Kind { Loop, When } kind = Loop;
    std::string var;          // Loop の変数
    ExprP from, to, step;     // Loop の範囲（step は null = 1）
    ExprP cond;               // When の条件
    std::vector<Statement> body;
    int line = 1;
};

Statement cloneStatement(const Statement& st) {
    Statement c;
    c.isOutput = st.isOutput;
    c.target = st.target;
    if (st.targetIndex) c.targetIndex = clone(*st.targetIndex);
    if (st.value) c.value = clone(*st.value);
    c.line = st.line;
    for (const Target& t : st.multi) {
        Target n;
        n.isOutput = t.isOutput;
        n.name = t.name;
        if (t.index) n.index = clone(*t.index);
        c.multi.push_back(std::move(n));
    }
    if (st.block) {
        auto b = std::make_unique<Block>();
        b->kind = st.block->kind;
        b->var = st.block->var;
        if (st.block->from) b->from = clone(*st.block->from);
        if (st.block->to) b->to = clone(*st.block->to);
        if (st.block->step) b->step = clone(*st.block->step);
        if (st.block->cond) b->cond = clone(*st.block->cond);
        for (const Statement& x : st.block->body) b->body.push_back(cloneStatement(x));
        b->line = st.block->line;
        c.block = std::move(b);
    }
    c.group = st.group;
    c.ctx = st.ctx;
    c.gate = st.gate;
    c.note = st.note;
    c.section = st.section;
    return c;
}

// 状態機械（一番外の machine 名前 = 最初の状態 … end）。読み込みの後で普通の文に開く
// （desugarMachines）。
struct Transition {
    std::string from, to;
    ExprP guard;
    int line = 1;
};
struct Machine {
    std::string name;
    std::vector<std::string> states;  // 番号の順（最初の状態が 0 番）
    std::vector<Transition> transitions;
    int line = 1, col = 1;
    std::string note, section;
};

// 定数だけでできた式を畳む（Parser が for の範囲を読むのにも使う。定義は下）。
using ConstVars = std::map<std::string, const Expr*>;
bool constValue(const Expr& e, double& out, const ConstVars* vars, int depth);

// ユーザー定義関数（とライブラリの関数）。
//   def f(a, b) = 式                       … 値 1 つ（出力の名前は内部で "_ret"）
//   def f(a, b) -> y        … end          … 値 1 つ、本体は複数行
//   def f(a, b) -> (y, z)   … end          … 値 2 つ以上: y, z = f(...)
struct FuncDef {
    std::string name;
    std::vector<std::string> params;
    std::vector<std::string> outs;
    std::vector<Statement> body;
    int line = 1;
    std::string doc;  // def の上（と右）のコメント
    bool library = false;
    // use で読んだ関数ファイル（"lib/kinematics"）。空 = この式の def か標準ライブラリ。
    std::string module;
};

// use で読んだ関数ファイル 1 つ: 中の def と、ファイルの一番外の名前付きの定数
// （本体から読める。展開では "@lib/x.名前" の変数になる。'@' は数式に書けない字）。
struct ModuleDef {
    std::string name;
    std::vector<FuncDef> defs;
    std::vector<Statement> consts;
    // 本体から見える関数（同じファイル + そのファイルが use で読むファイル + 標準ライブラリ）
    std::map<std::string, const FuncDef*> table;
    struct Use {
        std::string name;
        int line, col;
    };
    std::vector<Use> uses;  // このファイルの use
    std::set<std::string> constNames;
};

// 関数名 → ノードの種類・信号の引数の数・係数の数（最小 / 最大）。
struct FuncInfo {
    const char* name;
    const char* kind;
    int inputs;      // 先頭から信号として配線する引数の数
    int minParams;   // その後ろの定数の引数（ノードの params）
    int maxParams;   // -1 = 偶数個いくらでも（curve）
};
const std::vector<FuncInfo>& funcTable() {
    static const std::vector<FuncInfo> t = {
        {"sin", "sin", 1, 0, 0},           {"cos", "cos", 1, 0, 0},
        {"tan", "tan", 1, 0, 0},           {"atan", "atan", 1, 0, 0},
        {"exp", "exp", 1, 0, 0},           {"log", "log", 1, 0, 0},
        {"sqrt", "sqrt", 1, 0, 0},         {"abs", "abs", 1, 0, 0},
        {"sign", "sign", 1, 0, 0},         {"neg", "neg", 1, 0, 0},
        {"min", "min", 2, 0, 0},           {"max", "max", 2, 0, 0},
        {"pow", "pow", 2, 0, 0},           {"atan2", "atan2", 2, 0, 0},
        {"add", "add", 2, 0, 0},           {"sub", "sub", 2, 0, 0},
        {"mul", "mul", 2, 0, 0},           {"div", "div", 2, 0, 0},
        {"gt", "gt", 2, 0, 0},             {"lt", "lt", 2, 0, 0},
        {"clamp", "clamp", 3, 0, 0},       {"lerp", "lerp", 3, 0, 0},
        {"select", "select", 3, 0, 0},     {"if", "select", 3, 0, 0},
        {"lag", "lag", 2, 0, 0},           {"derivative", "derivative", 1, 0, 0},
        {"integrate", "integrate", 1, 0, 2}, {"delay", "delay", 1, 0, 1},
        {"gain", "gain", 1, 1, 1},         {"saturate", "saturate", 1, 2, 2},
        {"deadzone", "deadzone", 1, 2, 2}, {"ratelimit", "ratelimit", 1, 2, 2},
        {"pid", "pid", 1, 0, 6},           {"curve", "curve", 1, 2, -1},
        {"time", "time", 0, 0, 0},         {"dt", "dt", 0, 0, 0},
        {"floor", "floor", 1, 0, 0},       {"ceil", "ceil", 1, 0, 0},
        {"round", "round", 1, 0, 0},       {"mod", "mod", 2, 0, 0},
        {"movavg", "movavg", 1, 1, 1},     {"rand", "rand", 0, 0, 1},
        {"asin", "asin", 1, 0, 0},         {"acos", "acos", 1, 0, 0},
        {"sinh", "sinh", 1, 0, 0},         {"cosh", "cosh", 1, 0, 0},
        {"tanh", "tanh", 1, 0, 0},         {"log10", "log10", 1, 0, 0},
        {"ge", "ge", 2, 0, 0},             {"le", "le", 2, 0, 0},
        {"eq", "eq", 2, 0, 0},             {"ne", "ne", 2, 0, 0},
        {"and", "and", 2, 0, 0},           {"or", "or", 2, 0, 0},
        {"xor", "xor", 2, 0, 0},           {"not", "not", 1, 0, 0},
        {"randn", "randn", 0, 0, 1},       {"tdelay", "tdelay", 2, 0, 2},
        // 列 [..] の係数（形はノードの種類の shape = formula/Formula.h）
        {"poly", "poly", 1, 1, 1},         {"lookup2", "lookup2", 2, 3, 3},
        {"tf", "tf", 1, 2, 2},             {"dtf", "dtf", 1, 2, 2},
        {"ss", "ss", 1, 4, 4},
    };
    return t;
}
const FuncInfo* findFunc(const std::string& name) {
    for (const FuncInfo& f : funcTable()) {
        if (name == f.name) return &f;
    }
    return nullptr;
}
// ノードの種類 → テキストに書くときの関数名（if は select の別名なので除く）。
const FuncInfo* funcForKind(const std::string& kind) {
    for (const FuncInfo& f : funcTable()) {
        if (kind == f.kind && std::string(f.name) != "if") return &f;
    }
    return nullptr;
}

bool reserved(const std::string& name) {
    return name == "time" || name == "dt" || name == "pi" || name == "out" || name == "def" ||
           name == "end" || name == "use" || name == "_" || findFunc(name) != nullptr;
}

// use の名前（assets/formulas/ からのパス、拡張子なし）: 英数字と _ - の段を / でつなぐ。
bool moduleNameOk(const std::string& n) {
    if (n.empty() || n.size() > 128 || n.front() == '/' || n.back() == '/') return false;
    char prev = '/';
    for (char c : n) {
        const bool ok = std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-' || c == '/';
        if (!ok || (c == '/' && prev == '/')) return false;
        prev = c;
    }
    return true;
}

// ---- 構文解析（再帰下降）------------------------------------------------------
struct Parser {
    const std::vector<Token>& t;
    std::size_t p = 0;
    std::string error;

    // 再帰の深さの上限。式は再帰下降で読み、できた式木も再帰で辿る（emit・破棄）ので、
    // "((((…" や "----…"、"1+1+1+…" を 256 KB ぶん並べた式でスタックを使い切って
    // プロセスごと落ちる。ふつうの式は数段〜数十段。
    static constexpr int kMaxNest = 400;   // 括弧・関数の引数・単項 - ・^ の入れ子
    static constexpr int kMaxDepth = 400;  // 式木の深さ（a + b + c + … の項の数）
    int nest = 0;
    struct Nest {
        int& n;
        explicit Nest(int& v) : n(v) { ++n; }
        ~Nest() { --n; }
    };
    bool tooNested() {
        if (nest <= kMaxNest) return false;
        fail("the expression is nested too deeply");
        return true;
    }
    // 式木が深くなりすぎたら失敗にして nullptr（呼び手はそのまま return する）。
    ExprP capped(ExprP e) {
        if (e && e->depth > kMaxDepth) {
            fail("the expression is too long (split it into several statements)");
            return nullptr;
        }
        return e;
    }

    explicit Parser(const std::vector<Token>& tokens, const Comments* c = nullptr)
        : t(tokens), comments(c) {}
    const Comments* comments = nullptr;
    std::string noteOf(int line) const { return comments ? noteAt(*comments, line) : std::string(); }
    std::string sectionOf(int line) const {
        return comments ? sectionAt(*comments, line) : std::string();
    }

    // 一番外の文ごとのエラー（1 つの文で止めずに続けて読み、全部を返す = 直す人・LLM が
    // 1 回で全部を見られる）。多すぎる時は打ち切る。
    std::vector<std::string> errors;
    static constexpr std::size_t kMaxErrors = 20;
    bool inBlockDef = false;  // いま読んでいる def が複数行（-> … end）か
    struct Use {
        std::string name;
        int line, col;
    };
    std::vector<Use> uses;  // 一番外の use "lib/x"
    std::vector<Machine> machines;  // 一番外の machine（formulaFromText が普通の文に開く）
    // 一番外の名前付きの定数（それより前に書いたもの）。for の範囲を読むのに使う。
    ConstVars knownConsts;
    int loopDepth = 0;    // いま読んでいる for の入れ子（0 = 外 = 読み終えたら開く）
    int blockDepth = 0;   // for / when の入れ子
    int pendingEnds = 0;  // 失敗した for / when / machine の数（立て直しで end を読み飛ばす）

    // エラーの後の立て直し: 行の終わりまで（複数行の def なら end の行まで）読み飛ばす。
    void recover() {
        // for / when / machine の中で失敗したら、その数だけ行頭の end まで読み飛ばす。
        while (pendingEnds > 0 && peek().kind != Tok::End) {
            const bool lineStart = p > 0 && t[p - 1].kind == Tok::Newline;
            if (lineStart && peek().kind == Tok::Ident && peek().text == "end") --pendingEnds;
            ++p;
        }
        pendingEnds = 0;
        if (inBlockDef) {
            while (peek().kind != Tok::End) {
                const bool lineStart = p > 0 && t[p - 1].kind == Tok::Newline;
                if (lineStart && peek().kind == Tok::Ident && peek().text == "end") break;
                ++p;
            }
            inBlockDef = false;
        }
        while (peek().kind != Tok::End && peek().kind != Tok::Newline) ++p;
    }
    bool record() {
        errors.push_back(error);
        error.clear();
        recover();
        return errors.size() < kMaxErrors;
    }

    const Token& peek() const { return t[p]; }
    bool isOp(const char* op) const { return peek().kind == Tok::Op && peek().text == op; }
    bool fail(const std::string& msg) {
        if (error.empty()) error = where(peek().line, peek().col) + ": " + msg;
        return false;
    }

    bool isKeyword(const char* w) const {
        return peek().kind == Tok::Ident && peek().text == w;
    }

    // 左辺 1 項: out 名前 / 信号名 / "名前" / 変数名 / _（捨てる）
    bool target(Target& tg, bool inFunc) {
        if (peek().kind == Tok::Ident && peek().text == "out" && p + 1 < t.size() &&
            (t[p + 1].kind == Tok::Ident || t[p + 1].kind == Tok::Signal ||
             t[p + 1].kind == Tok::String)) {
            if (inFunc) {
                return fail("a function body cannot write outputs (return a value instead; or is "
                            "'end' missing?)");
            }
            ++p;
            tg.isOutput = true;
            tg.name = peek().text;
            ++p;
        } else if (peek().kind == Tok::Signal || peek().kind == Tok::String) {
            if (inFunc) {
                return fail("a function body cannot write the signal \"" + peek().text +
                            "\" (return a value and write it outside; or is 'end' missing?)");
            }
            tg.isOutput = true;
            tg.name = peek().text;
            ++p;
        } else if (peek().kind == Tok::Ident) {
            tg.name = peek().text;
            if (tg.name != "_" && reserved(tg.name)) {
                return fail("\"" + tg.name + "\" is a reserved name and cannot be assigned");
            }
            ++p;
            if (isOp("[")) {  // 添字つきの名前 v[i]（添字は定数の整数に畳める式）
                if (tg.name == "_") return fail("'_' cannot have an index");
                ++p;
                tg.index = expr();
                if (!tg.index) return false;
                if (!isOp("]")) return fail("expected ']' after the index of \"" + tg.name + "\"");
                ++p;
            }
        } else {
            return fail("expected a name to assign to (e.g. 'u = ...')");
        }
        if (tg.name.empty()) return fail("the name to assign to is empty");
        return true;
    }

    // 文の並び。inFunc = def の本体。untilEnd = end で終わる（def の本体・for・when の中）。
    // defs は一番外でだけ使う。
    bool statements(std::vector<Statement>& out, std::vector<FuncDef>* defs, bool inFunc = false,
                    bool untilEnd = false) {
        const bool top = !inFunc && !untilEnd;
        while (peek().kind != Tok::End) {
            if (peek().kind == Tok::Newline) {
                ++p;
                continue;
            }
            if (isKeyword("end")) {
                if (untilEnd) return true;
                fail("'end' without 'def', 'for', 'when' or 'machine'");
                if (!record()) return false;
                continue;
            }
            if (isKeyword("use")) {
                if (!top || !defs) return fail("'use' can only be written at the top level");
                Use u{"", peek().line, peek().col};
                ++p;
                if (peek().kind == Tok::String || peek().kind == Tok::Ident) {
                    u.name = peek().text;
                    ++p;
                }
                if (u.name.empty() || peek().kind != Tok::Newline) {
                    fail("expected a library name after 'use' (use \"lib/name\" reads "
                         "assets/formulas/lib/name.fml)");
                    if (!record()) return false;
                    continue;
                }
                uses.push_back(u);
                continue;
            }
            if (isKeyword("def")) {
                if (!top || !defs) {
                    return fail("a function cannot be defined inside another function (is 'end' "
                                "missing?)");
                }
                FuncDef f;
                if (!funcDef(f)) {
                    if (!record()) return false;
                    continue;
                }
                defs->push_back(std::move(f));
                continue;
            }
            if (top) {  // 一番外の文: エラーでも次の行から読み続ける
                const std::size_t before = out.size();
                if (!statement(out, false)) {
                    if (!record()) return false;
                    continue;
                }
                // ループの外の {名前付きの定数} を差し込む。
                for (std::size_t i = before; i < out.size(); ++i) substituteInto(out[i], {});
                // 名前付きの定数を覚える（後の for の範囲・添字に使える）。
                for (std::size_t i = before; i < out.size(); ++i) {
                    const Statement& x = out[i];
                    if (!x.block && x.multi.empty() && !x.targetIndex && x.value && !x.isOutput) {
                        knownConsts[x.target] = x.value.get();
                    }
                }
                continue;
            }
            if (!statement(out, inFunc)) return false;
        }
        if (untilEnd) return fail(inFunc && blockDepth == 0 ? "the function is missing 'end'" : "'end' is missing");
        return errors.empty();
    }

    const Token& peekAt(std::size_t k) const { return t[std::min(p + k, t.size() - 1)]; }
    bool opAt(std::size_t k, const char* op) const {
        return peekAt(k).kind == Tok::Op && peekAt(k).text == op;
    }

    // ---- ブロック ----
    // for 変数 = 始め, 終わり[, 刻み] … end。範囲は定数（数か、それより前に書いた名前付きの
    // 定数）で、読み込みの時点で開く（中の文を変数 = 数にして並べる）。外の for を開くときに
    // 中の for も開く = 中の範囲に外の変数を使える。
    bool loopStatement(std::vector<Statement>& out, bool inFunc) {
        Statement st;
        st.line = peek().line;
        auto b = std::make_unique<Block>();
        b->kind = Block::Loop;
        b->line = peek().line;
        ++p;  // for
        b->var = peek().text;
        if (reserved(b->var) || b->var == "_") {
            ++pendingEnds;
            return fail("\"" + b->var + "\" cannot be a loop variable");
        }
        p += 2;  // 名前 =
        b->from = expr();
        if (!b->from) return ++pendingEnds, false;
        if (!isOp(",")) return ++pendingEnds, fail("expected ', end' in 'for " + b->var + " = start, end'");
        ++p;
        b->to = expr();
        if (!b->to) return ++pendingEnds, false;
        if (isOp(",")) {
            ++p;
            b->step = expr();
            if (!b->step) return ++pendingEnds, false;
        }
        if (peek().kind != Tok::Newline) return ++pendingEnds, fail("expected a new line after 'for ...'");
        ++loopDepth;
        ++blockDepth;
        const bool ok = statements(b->body, nullptr, inFunc, true);
        --loopDepth;
        --blockDepth;
        if (!ok) return ++pendingEnds, false;
        ++p;  // end
        if (peek().kind != Tok::Newline) return fail("unexpected '" + peek().text + "' after 'end'");
        st.block = std::move(b);
        if (loopDepth > 0) {  // 外の for を開くときに開く
            out.push_back(std::move(st));
            return true;
        }
        return unroll(st, {}, out);
    }

    // when 条件 … end（有効の間だけ進む）/ on 条件 … end（= when rising(条件)、立ち上がりの評価だけ）。
    bool whenStatement(std::vector<Statement>& out, bool inFunc) {
        Statement st;
        st.line = peek().line;
        st.note = noteOf(st.line);
        if (!inFunc) st.section = sectionOf(st.line);
        auto b = std::make_unique<Block>();
        b->kind = Block::When;
        b->line = peek().line;
        const bool on = isKeyword("on");
        const int line = peek().line, col = peek().col;
        ++p;
        b->cond = expr();
        if (!b->cond) return ++pendingEnds, false;
        if (on) {
            auto r = make(Expr::UCall, line, col);
            r->name = "rising";
            r->depth = b->cond->depth + 1;
            r->args.push_back(std::move(b->cond));
            b->cond = std::move(r);
        }
        if (peek().kind != Tok::Newline) {
            return ++pendingEnds, fail(std::string("expected a new line after '") + (on ? "on" : "when") + " ...'");
        }
        ++blockDepth;
        const bool ok = statements(b->body, nullptr, inFunc, true);
        --blockDepth;
        if (!ok) return ++pendingEnds, false;
        ++p;  // end
        if (peek().kind != Tok::Newline) return fail("unexpected '" + peek().text + "' after 'end'");
        st.block = std::move(b);
        out.push_back(std::move(st));
        return true;
    }

    // machine 名前 = 最初の状態 / 遷移の行（元 -> 先 when 条件 / 元 -> 先 after 秒）… end。
    bool machineStatement() {
        Machine m;
        m.line = peek().line;
        m.col = peek().col;
        m.note = noteOf(m.line);
        m.section = sectionOf(m.line);
        ++p;  // machine
        m.name = peek().text;
        if (reserved(m.name) || m.name == "_") {
            ++pendingEnds;
            return fail("\"" + m.name + "\" cannot be the name of a state machine");
        }
        p += 2;  // 名前 =
        if (peek().kind != Tok::Ident) return ++pendingEnds, fail("expected the first state after 'machine " + m.name + " ='");
        m.states.push_back(peek().text);
        ++p;
        if (peek().kind != Tok::Newline) return ++pendingEnds, fail("expected a new line after 'machine " + m.name + " = " + m.states[0] + "'");
        auto addState = [&](const std::string& n) {
            if (std::find(m.states.begin(), m.states.end(), n) == m.states.end()) m.states.push_back(n);
        };
        for (;;) {
            while (peek().kind == Tok::Newline) ++p;
            if (peek().kind == Tok::End) return ++pendingEnds, fail("the state machine " + m.name + " is missing 'end'");
            if (isKeyword("end")) break;
            Transition tr;
            tr.line = peek().line;
            if (peek().kind != Tok::Ident) return ++pendingEnds, fail("expected a transition 'from -> to when condition'");
            tr.from = peek().text;
            ++p;
            if (!(isOp("-") && opAt(1, ">"))) return ++pendingEnds, fail("expected '->' after the state \"" + tr.from + "\"");
            p += 2;
            if (peek().kind != Tok::Ident) return ++pendingEnds, fail("expected the next state after '->'");
            tr.to = peek().text;
            ++p;
            for (const std::string* n : {&tr.from, &tr.to}) {
                if (*n == "time" || reserved(*n)) return ++pendingEnds, fail("\"" + *n + "\" cannot be a state name");
            }
            if (isKeyword("when")) {
                ++p;
                tr.guard = expr();
                if (!tr.guard) return ++pendingEnds, false;
            } else if (isKeyword("after")) {  // after 秒 = 今の状態に入ってからの時間が秒以上
                const int line = peek().line, col = peek().col;
                ++p;
                ExprP secs = expr();
                if (!secs) return ++pendingEnds, false;
                auto in = make(Expr::Input, line, col);
                in->name = m.name + ":time";
                tr.guard = call("ge", std::move(in), std::move(secs));
            } else {
                return ++pendingEnds, fail("expected 'when condition' or 'after seconds' after '" + tr.from + " -> " + tr.to + "'");
            }
            if (peek().kind != Tok::Newline) return ++pendingEnds, fail("unexpected '" + peek().text + "' after the transition");
            addState(tr.from);
            addState(tr.to);
            m.transitions.push_back(std::move(tr));
        }
        ++p;  // end
        if (peek().kind != Tok::Newline) return fail("unexpected '" + peek().text + "' after 'end'");
        for (const Machine& o : machines) {
            if (o.name == m.name) return fail("the state machine \"" + m.name + "\" is defined twice");
        }
        machines.push_back(std::move(m));
        return true;
    }

    // ---- 名前への番号の差し込み（"body:piston{i}.fy" → "body:piston3.fy"）----
    // {} の中は式で、for の変数（env）と名前付きの定数で整数に畳む。畳めない {} は残す
    // （展開のときにもう一度試してだめならエラー）。
    bool interpolate(std::string& name, const std::map<std::string, double>& env) {
        std::string outName;
        std::size_t i = 0;
        while (i < name.size()) {
            if (name[i] != '{') {
                outName += name[i++];
                continue;
            }
            const std::size_t close = name.find('}', i);
            if (close == std::string::npos) return false;
            const std::string text = name.substr(i + 1, close - i - 1);
            double v = 0.0;
            if (!evalText(text, env, v)) {
                outName += name.substr(i, close - i + 1);
            } else {
                outName += std::to_string(static_cast<long long>(v));
            }
            i = close + 1;
        }
        name = outName;
        return true;
    }
    bool evalText(const std::string& text, const std::map<std::string, double>& env, double& v) {
        std::vector<Token> toks;
        Lexer lx(text);
        if (!lx.run(toks)) return false;
        Parser sub(toks);
        ExprP e = sub.expr();
        if (!e || sub.peek().kind != Tok::Newline) return false;
        substitute(e, env);
        return constValue(*e, v, &knownConsts, 0) && std::isfinite(v) && v == std::floor(v) && std::fabs(v) < 1e9;
    }

    // ---- for を開く ----
    void substituteExpr(ExprP& e, const std::map<std::string, double>& env) {
        if (e->kind == Expr::Input && e->name.find('{') != std::string::npos) interpolate(e->name, env);
        substitute(e, env);
        for (auto& a : e->args) substituteSignals(a, env);
    }
    void substituteSignals(ExprP& e, const std::map<std::string, double>& env) {
        if (e->kind == Expr::Input && e->name.find('{') != std::string::npos) interpolate(e->name, env);
        for (auto& a : e->args) substituteSignals(a, env);
    }
    static void substitute(ExprP& e, const std::map<std::string, double>& env) {
        if (e->kind == Expr::Name) {
            const auto it = env.find(e->name);
            if (it != env.end()) {
                const int line = e->line, col = e->col;
                e = std::make_unique<Expr>();
                e->kind = Expr::Num;
                e->number = it->second;
                e->line = line;
                e->col = col;
                return;
            }
        }
        for (auto& a : e->args) substitute(a, env);
    }
    bool constWith(const Expr& e, const std::map<std::string, double>& env, double& v) {
        ExprP c = clone(e);
        substitute(c, env);
        return constValue(*c, v, &knownConsts, 0);
    }
    // 文の中のループ変数を数に置き換え、中の for を開く（when の中も）。
    bool substituteInto(Statement& st, const std::map<std::string, double>& env) {
        if (st.value) substituteExpr(st.value, env);
        if (st.targetIndex) substitute(st.targetIndex, env);
        if (st.isOutput && st.target.find('{') != std::string::npos) interpolate(st.target, env);
        for (Target& tg : st.multi) {
            if (tg.index) substitute(tg.index, env);
            if (tg.isOutput && tg.name.find('{') != std::string::npos) interpolate(tg.name, env);
        }
        if (st.block && st.block->kind == Block::When) {
            substituteExpr(st.block->cond, env);
            std::vector<Statement> body;
            for (const Statement& x : st.block->body) {
                if (x.block && x.block->kind == Block::Loop) {
                    if (!unroll(x, env, body)) return false;
                    continue;
                }
                Statement c = cloneStatement(x);
                if (!substituteInto(c, env)) return false;
                body.push_back(std::move(c));
            }
            st.block->body = std::move(body);
        }
        return true;
    }
    bool unroll(const Statement& st, const std::map<std::string, double>& env, std::vector<Statement>& out) {
        const Block& b = *st.block;
        double from = 0.0, to = 0.0, step = 1.0;
        const std::string head = "line " + std::to_string(b.line) + ": 'for " + b.var + "': ";
        if (!constWith(*b.from, env, from) || !constWith(*b.to, env, to) ||
            (b.step && !constWith(*b.step, env, step))) {
            error = head + "the range must be constant (numbers, or named constants written above)";
            return false;
        }
        if (from != std::floor(from) || to != std::floor(to) || step != std::floor(step) || step == 0.0) {
            error = head + "the range must be whole numbers and the step must not be 0";
            return false;
        }
        const double count = std::floor((to - from) / step) + 1.0;
        if (count > 10000.0) {
            error = head + "the loop runs more than 10000 times";
            return false;
        }
        for (double v = from; count > 0 && (step > 0 ? v <= to : v >= to); v += step) {
            std::map<std::string, double> env2 = env;
            env2[b.var] = v;
            for (const Statement& x : b.body) {
                if (x.block && x.block->kind == Block::Loop) {
                    if (!unroll(x, env2, out)) return false;
                    continue;
                }
                Statement c = cloneStatement(x);
                if (!substituteInto(c, env2)) return false;
                out.push_back(std::move(c));
                if (out.size() > 200000) {
                    error = head + "the loops make too many statements";
                    return false;
                }
            }
        }
        return true;
    }

    // 代入の文 1 つ（か、for / when / on / machine のブロック）。キーワードは文の頭で、続きが
    // 代入でないときだけ（"on = 1" のような変数の名前としても使える）。
    bool statement(std::vector<Statement>& out, bool inFunc) {
        const bool assignNext = opAt(1, "=") || opAt(1, ",") || opAt(1, "[");
        if (isKeyword("for") && peekAt(1).kind == Tok::Ident && opAt(2, "=")) {
            return loopStatement(out, inFunc);
        }
        if ((isKeyword("when") || isKeyword("on")) && !assignNext) return whenStatement(out, inFunc);
        if (isKeyword("machine") && peekAt(1).kind == Tok::Ident && opAt(2, "=")) {
            if (inFunc || blockDepth > 0) return fail("a state machine can only be written at the top level");
            return machineStatement();
        }
        {
            Statement st;
            st.line = peek().line;
            st.note = noteOf(st.line);
            if (!inFunc) st.section = sectionOf(st.line);
            Target first;
            if (!target(first, inFunc)) return false;
            const std::string firstName = first.name;
            if (isOp(",")) {
                st.multi.push_back(std::move(first));
                while (isOp(",")) {
                    ++p;
                    Target more;
                    if (!target(more, inFunc)) return false;
                    st.multi.push_back(std::move(more));
                }
            } else {
                if (first.name == "_") return fail("'_' can only be used in 'a, _ = f(...)'");
                st.isOutput = first.isOutput;
                st.target = first.name;
                st.targetIndex = std::move(first.index);
            }
            if (!isOp("=")) {
                return fail("expected '=' after \"" + (st.multi.empty() ? st.target : firstName) +
                            "\"");
            }
            ++p;
            st.value = expr();
            if (!st.value) return false;
            if (!st.multi.empty() && st.value->kind != Expr::UCall) {
                return fail("several names on the left need a function that returns several values "
                            "(a, b = f(...))");
            }
            if (peek().kind != Tok::Newline) {
                return fail("unexpected '" + (peek().text.empty() ? std::string("?") : peek().text) +
                            "' after the expression");
            }
            out.push_back(std::move(st));
        }
        return true;
    }

    // def 名前(引数, …) = 式  /  def 名前(引数, …) -> 出力 | (出力, …) 改行 … end
    bool funcDef(FuncDef& f) {
        f.line = peek().line;
        f.doc = noteOf(f.line);
        ++p;  // def
        if (peek().kind != Tok::Ident) return fail("expected a function name after 'def'");
        f.name = peek().text;
        if (reserved(f.name)) {
            return fail("\"" + f.name + "\" is a built-in name - choose another function name");
        }
        ++p;
        if (!isOp("(")) return fail("expected '(' after def " + f.name);
        ++p;
        if (!isOp(")")) {
            for (;;) {
                if (peek().kind != Tok::Ident || reserved(peek().text)) {
                    return fail("expected a parameter name in def " + f.name);
                }
                const std::string pn = peek().text;
                if (std::find(f.params.begin(), f.params.end(), pn) != f.params.end()) {
                    return fail("parameter \"" + pn + "\" appears twice in def " + f.name);
                }
                f.params.push_back(pn);
                ++p;
                if (isOp(",")) {
                    ++p;
                    continue;
                }
                break;
            }
        }
        if (!isOp(")")) return fail("expected ')' or ',' in def " + f.name);
        ++p;
        if (isOp("=")) {  // 1 行の def
            ++p;
            Statement st;
            st.line = peek().line;
            st.target = "_ret";
            st.value = expr();
            if (!st.value) return false;
            if (peek().kind != Tok::Newline) {
                return fail("unexpected '" + (peek().text.empty() ? std::string("?") : peek().text) +
                            "' after the expression");
            }
            f.outs = {"_ret"};
            f.body.push_back(std::move(st));
            return true;
        }
        if (!(isOp("-") && p + 1 < t.size() && t[p + 1].kind == Tok::Op && t[p + 1].text == ">")) {
            return fail("expected '= expression' or '-> output' after def " + f.name + "(...)");
        }
        p += 2;
        inBlockDef = true;
        const bool paren = isOp("(");
        if (paren) ++p;
        for (;;) {
            if (peek().kind != Tok::Ident || reserved(peek().text)) {
                return fail("expected an output name in def " + f.name);
            }
            const std::string on = peek().text;
            if (std::find(f.outs.begin(), f.outs.end(), on) != f.outs.end() ||
                std::find(f.params.begin(), f.params.end(), on) != f.params.end()) {
                return fail("output \"" + on + "\" of def " + f.name +
                            " repeats an output or a parameter name");
            }
            f.outs.push_back(on);
            ++p;
            if (paren && isOp(",")) {
                ++p;
                continue;
            }
            break;
        }
        if (paren) {
            if (!isOp(")")) return fail("expected ')' after the outputs of def " + f.name);
            ++p;
        }
        if (peek().kind != Tok::Newline) return fail("expected a new line after def " + f.name + "(...) -> ...");
        if (!statements(f.body, nullptr, true, true)) return false;
        ++p;  // end
        inBlockDef = false;
        if (peek().kind != Tok::Newline) return fail("unexpected '" + peek().text + "' after 'end'");
        return true;
    }

    ExprP make(Expr::Kind k, int line, int col = 0) {
        auto e = std::make_unique<Expr>();
        e->kind = k;
        e->line = line;
        e->col = col;
        return e;
    }
    ExprP call(const char* fn, ExprP a, ExprP b = nullptr) {
        auto e = make(Expr::Call, a->line, a->col);
        e->name = fn;
        e->depth = 1 + std::max(a->depth, b ? b->depth : 0);
        e->args.push_back(std::move(a));
        if (b) e->args.push_back(std::move(b));
        return e;
    }

    // 優先順位（低い順）: or < and < not < 比較（> < >= <= == !=、連ねられない）< + - < * / <
    // 単項 - < ^。論理の値は 0.5 より大きい = 真で、結果は 1 / 0（Lua と同じ書き方）。
    ExprP expr() {
        Nest guard(nest);
        if (tooNested()) return nullptr;
        ExprP a = andExpr();
        if (!a) return nullptr;
        while (isKeyword("or")) {
            ++p;
            ExprP b = andExpr();
            if (!b) return nullptr;
            a = capped(call("or", std::move(a), std::move(b)));
            if (!a) return nullptr;
        }
        return a;
    }
    ExprP andExpr() {
        ExprP a = notExpr();
        if (!a) return nullptr;
        while (isKeyword("and")) {
            ++p;
            ExprP b = notExpr();
            if (!b) return nullptr;
            a = capped(call("and", std::move(a), std::move(b)));
            if (!a) return nullptr;
        }
        return a;
    }
    ExprP notExpr() {
        Nest guard(nest);
        if (tooNested()) return nullptr;
        if (isKeyword("not")) {
            ++p;
            ExprP a = notExpr();
            if (!a) return nullptr;
            return call("not", std::move(a));
        }
        return comparison();
    }
    ExprP comparison() {
        ExprP a = additive();
        if (!a) return nullptr;
        static const std::pair<const char*, const char*> ops[] = {
            {">", "gt"}, {"<", "lt"}, {">=", "ge"}, {"<=", "le"}, {"==", "eq"}, {"!=", "ne"}};
        for (const auto& op : ops) {
            if (!isOp(op.first)) continue;
            ++p;
            ExprP b = additive();
            if (!b) return nullptr;
            return call(op.second, std::move(a), std::move(b));
        }
        return a;
    }
    ExprP additive() {
        ExprP a = term();
        if (!a) return nullptr;
        while (isOp("+") || isOp("-")) {
            const std::string op = peek().text;
            ++p;
            ExprP b = term();
            if (!b) return nullptr;
            a = capped(call(op == "+" ? "add" : "sub", std::move(a), std::move(b)));
            if (!a) return nullptr;
        }
        return a;
    }
    ExprP term() {
        ExprP a = unary();
        if (!a) return nullptr;
        while (isOp("*") || isOp("/")) {
            const std::string op = peek().text;
            ++p;
            ExprP b = unary();
            if (!b) return nullptr;
            a = capped(call(op == "*" ? "mul" : "div", std::move(a), std::move(b)));
            if (!a) return nullptr;
        }
        return a;
    }
    ExprP unary() {
        Nest guard(nest);
        if (tooNested()) return nullptr;
        if (isOp("-")) {
            ++p;
            ExprP a = unary();
            if (!a) return nullptr;
            return call("neg", std::move(a));
        }
        if (isOp("+")) {
            ++p;
            return unary();
        }
        return power();
    }
    ExprP power() {
        ExprP a = primary();
        if (!a) return nullptr;
        if (isOp("^")) {
            ++p;
            ExprP b = unary();  // 右結合（2^3^2 = 2^(3^2)）、指数に単項 - を許す
            if (!b) return nullptr;
            return call("pow", std::move(a), std::move(b));
        }
        return a;
    }
    ExprP primary() {
        const Token& k = peek();
        if (k.kind == Tok::Number) {
            ++p;
            auto e = make(Expr::Num, k.line, k.col);
            e->number = k.number;
            return e;
        }
        if (k.kind == Tok::Signal || k.kind == Tok::String) {
            ++p;
            auto e = make(Expr::Input, k.line, k.col);
            e->name = k.text;
            return e;
        }
        if (isOp("(")) {
            ++p;
            ExprP e = expr();
            if (!e) return nullptr;
            if (!isOp(")")) {
                fail("expected ')'");
                return nullptr;
            }
            ++p;
            return e;
        }
        if (isOp("[")) {  // 列 [a, b, …]（空の [] も可）
            auto e = make(Expr::List, k.line, k.col);
            ++p;
            if (!isOp("]")) {
                for (;;) {
                    ExprP a = expr();
                    if (!a) return nullptr;
                    e->depth = std::max(e->depth, 1 + a->depth);
                    e->args.push_back(std::move(a));
                    if (e->args.size() > 100000) {
                        fail("the list is too long");
                        return nullptr;
                    }
                    if (isOp(",")) {
                        ++p;
                        continue;
                    }
                    break;
                }
            }
            if (!isOp("]")) {
                fail("expected ']' or ',' in the list");
                return nullptr;
            }
            ++p;
            return e;
        }
        if (k.kind == Tok::Ident) {
            const std::string name = k.text;
            const int line = k.line;
            const int col = k.col;
            ++p;
            if (isOp("(")) {
                ++p;
                // 組み込みでない名前はユーザー定義関数（def）の呼び出し。有無と引数の数は
                // 展開（Expander）で確かめる（def は使う所より後に書いてもよい）。
                auto e = make(findFunc(name) ? Expr::Call : Expr::UCall, line, col);
                e->name = name;
                if (!isOp(")")) {
                    for (;;) {
                        ExprP a = expr();
                        if (!a) return nullptr;
                        e->depth = std::max(e->depth, 1 + a->depth);
                        e->args.push_back(std::move(a));
                        if (isOp(",")) {
                            ++p;
                            continue;
                        }
                        break;
                    }
                }
                if (!isOp(")")) {
                    fail("expected ')' or ',' in the call to " + name);
                    return nullptr;
                }
                ++p;
                return e;
            }
            if (name == "pi") {
                auto e = make(Expr::Num, line, col);
                e->number = kPi;
                return e;
            }
            if (name == "time" || name == "dt") {
                auto e = make(Expr::Call, line, col);
                e->name = name;
                return e;
            }
            if (findFunc(name)) {
                fail("\"" + name + "\" is a function - write " + name + "(...)");
                return nullptr;
            }
            if (isOp("[")) {  // 添字つきの名前 v[i]
                ++p;
                ExprP idx = expr();
                if (!idx) return nullptr;
                if (!isOp("]")) {
                    fail("expected ']' after the index of \"" + name + "\"");
                    return nullptr;
                }
                ++p;
                auto e = make(Expr::Index, line, col);
                e->name = name;
                e->depth = idx->depth + 1;
                e->args.push_back(std::move(idx));
                return e;
            }
            auto e = make(Expr::Name, line, col);
            e->name = name;
            return e;
        }
        fail(k.kind == Tok::Newline || k.kind == Tok::End ? "the expression is incomplete"
                                                           : "unexpected '" + k.text + "'");
        return nullptr;
    }
};

// 定数だけでできた式を畳む（数でなければ false）。変数も、その式が定数なら
// 定数として読む（kp = 40 と書いて pid(e, kp) に使える）。
bool constValue(const Expr& e, double& out, const ConstVars* vars = nullptr, int depth = 0);
bool constValue(const Expr& e, double& out, const ConstVars* vars, int depth) {
    if (depth > 64) return false;  // 変数どうしの輪（a = b; b = a）
    if (e.kind == Expr::Num) {
        out = e.number;
        return true;
    }
    if (e.kind == Expr::Name && vars) {
        const auto it = vars->find(e.name);
        return it != vars->end() && constValue(*it->second, out, vars, depth + 1);
    }
    if (e.kind != Expr::Call) return false;
    std::vector<double> v;
    for (const auto& a : e.args) {
        double x = 0.0;
        if (!constValue(*a, x, vars, depth + 1)) return false;
        v.push_back(x);
    }
    const std::string& f = e.name;
    if (f == "neg" && v.size() == 1) out = -v[0];
    else if (f == "add" && v.size() == 2) out = v[0] + v[1];
    else if (f == "sub" && v.size() == 2) out = v[0] - v[1];
    else if (f == "mul" && v.size() == 2) out = v[0] * v[1];
    else if (f == "div" && v.size() == 2) out = v[0] / v[1];
    else if (f == "pow" && v.size() == 2) out = std::pow(v[0], v[1]);
    // 添字・範囲・{} の番号に使う整数の計算（実行時のブロックと同じ式）
    else if (f == "mod" && v.size() == 2) out = v[0] - v[1] * std::floor(v[0] / v[1]);
    else if (f == "floor" && v.size() == 1) out = std::floor(v[0]);
    else if (f == "ceil" && v.size() == 1) out = std::ceil(v[0]);
    else if (f == "round" && v.size() == 1) out = v[0] >= 0.0 ? std::floor(v[0] + 0.5) : -std::floor(-v[0] + 0.5);
    else if (f == "abs" && v.size() == 1) out = std::fabs(v[0]);
    else if (f == "min" && v.size() == 2) out = std::min(v[0], v[1]);
    else if (f == "max" && v.size() == 2) out = std::max(v[0], v[1]);
    else return false;
    return std::isfinite(out);
}

// ---- グラフへ起こす ------------------------------------------------------------
struct Value {
    int node = -1;     // 出力元のノード（-1 = まだ = var か定数）
    std::string var;   // 後で決まる変数
    bool isConst = false;
    double number = 0.0;
    std::string constName;  // 名前付きの定数から来た値ならその名前（ノードに名前を付ける）
};

struct Builder {
    FormulaGraphDesc& g;
    std::string error;
    int next = 1;
    std::map<std::string, int> inputs;  // 入力名 → in ノード
    // 定数のノードは（値, 名前）ごとに 1 個 = 同じ値でも名前が違えば別（N = 9 と、ただの 9）。
    std::map<std::pair<double, std::string>, int> consts;
    const std::map<std::string, std::string>* constNotes = nullptr;  // 定数の名前 → コメント
    int timeNode = -1, dtNode = -1;
    const std::set<std::string>& vars;
    const ConstVars* constVars = nullptr;
    struct Pending {
        int to, port;
        std::string var;
        int line;
    };
    std::vector<Pending> pending;
    // 入力（in ノード）を最初に読んだ場所（打ち間違いの警告に使う）。
    std::map<std::string, std::pair<int, int>> inputAt;
    // いま起こしている文の関数呼び出し（ノードの group）とエラーの文脈。
    std::string group;
    std::string ctx;
    std::string section;  // いま起こしている文の見出しと行（一番外の文だけ）
    int line = 0;

    Builder(FormulaGraphDesc& graph, const std::set<std::string>& variables)
        : g(graph), vars(variables) {}

    int node(const std::string& kind, const std::string& name = "",
             std::vector<double> params = {}) {
        FormulaNodeDesc n;
        n.id = next++;
        n.kind = kind;
        n.name = name;
        n.params = std::move(params);
        // 入力・定数・time / dt は式全体で 1 個を使い回すので、どの呼び出しにも属さない。
        if (kind != "in" && kind != "const" && kind != "time" && kind != "dt") {
            n.group = group;
            if (group.empty()) {
                n.section = section;
                n.line = line;
            }
        }
        g.nodes.push_back(n);
        return n.id;
    }
    int constNode(double v, const std::string& name) {
        const auto key = std::make_pair(v, name);
        const auto it = consts.find(key);
        if (it != consts.end()) return it->second;
        const int id = node("const", "", {v});
        if (!name.empty()) {
            // 関数ファイルの定数は "@lib/x.名前"。
            g.nodes.back().label = name[0] == '@' ? name.substr(name.rfind('.') + 1) : name;
            if (constNotes) {
                const auto nt = constNotes->find(name);
                if (nt != constNotes->end()) g.nodes.back().note = nt->second;
            }
        }
        return consts[key] = id;
    }
    // 式が名前付きの定数そのものなら、その名前（別名 a = b は元の名前まで辿る。関数の
    // 引数 "f#3.a" は渡した側の定数の名前になり、数を直接渡したものは名前なし）。
    std::string constNameOf(const Expr& e) const {
        const Expr* cur = &e;
        std::string name;
        for (int guard = 0; cur->kind == Expr::Name && constVars && guard < 64; ++guard) {
            const auto it = constVars->find(cur->name);
            if (it == constVars->end()) break;
            name = cur->name;
            cur = it->second;
        }
        return name.find('#') == std::string::npos ? name : std::string();
    }
    void wire(const Value& v, int to, int port, int line) {
        if (!v.var.empty()) {
            pending.push_back(Pending{to, port, v.var, line});
            return;
        }
        const int from = v.isConst ? constNode(v.number, v.constName) : v.node;
        g.wires.push_back(FormulaWireDesc{from, 0, to, port});
    }

    bool emit(const Expr& e, Value& out) {
        double c = 0.0;
        if (constValue(e, c, constVars)) {
            out = Value{};
            out.isConst = true;
            out.number = c;
            out.constName = constNameOf(e);
            return true;
        }
        switch (e.kind) {
            case Expr::Num:
                out = Value{};
                out.isConst = true;
                out.number = e.number;
                return true;
            case Expr::Name:
                out = Value{};
                if (vars.count(e.name)) {
                    out.var = e.name;
                    return true;
                }
                [[fallthrough]];
            case Expr::Input: {
                out = Value{};
                auto it = inputs.find(e.name);
                if (it == inputs.end()) {
                    it = inputs.emplace(e.name, node("in", e.name)).first;
                    inputAt[e.name] = {e.line, e.col};
                }
                out.node = it->second;
                return true;
            }
            case Expr::List:
                return fail(e.line, e.col, "a list [...] can only be a parameter of poly, lookup2, tf, "
                                           "dtf or ss (or a named constant used there)");
            case Expr::Index:
                return fail(e.line, e.col, "the index of \"" + e.name + "\" could not be resolved");
            case Expr::Call: break;
        }
        const FuncInfo* f = findFunc(e.name);
        if (!f) return fail(e.line, e.col, "unknown function \"" + e.name + "\"");
        if (f->inputs == 0 && f->minParams == 0 && f->maxParams == 0) {
            // time / dt は 1 個だけ作って使い回す。
            int& slot = std::string(f->kind) == "time" ? timeNode : dtNode;
            if (slot < 0) slot = node(f->kind);
            out = Value{};
            out.node = slot;
            return true;
        }
        const int nargs = int(e.args.size());
        const int maxArgs = f->maxParams < 0 ? 1000 : f->inputs + f->maxParams;
        if (nargs < f->inputs + f->minParams || nargs > maxArgs) {
            std::string want = std::to_string(f->inputs + f->minParams);
            if (f->maxParams != f->minParams) {
                want += f->maxParams < 0 ? " or more" : " to " + std::to_string(maxArgs);
            }
            return fail(e.line, e.col, std::string(e.name) + "() takes " + want + " arguments, got " +
                                    std::to_string(nargs));
        }
        const FormulaKindInfo* kinfo = formulaKind(f->kind);
        if (kinfo && kinfo->shape) return emitShaped(e, *f, kinfo->shape, out);
        std::vector<double> params;
        for (int i = f->inputs; i < nargs; ++i) {
            double v = 0.0;
            if (!constValue(*e.args[std::size_t(i)], v, constVars)) {
                return fail(e.line, e.col, "argument " + std::to_string(i + 1) + " of " + e.name +
                                        "() must be a constant number (it becomes a "
                                        "parameter of the block)");
            }
            params.push_back(v);
        }
        if (f->maxParams < 0 && params.size() % 2 != 0) {
            return fail(e.line, e.col, std::string(e.name) + "() needs x y pairs after the input");
        }
        const int id = node(f->kind, "", params);
        for (int i = 0; i < f->inputs; ++i) {
            Value a;
            if (!emit(*e.args[std::size_t(i)], a)) return false;
            wire(a, id, i, e.line);
        }
        out = Value{};
        out.node = id;
        return true;
    }

    // 列（[..] か列の名前付きの定数）を数の並びにする。
    bool constList(const Expr& e, std::vector<double>& out, int depth = 0) {
        if (depth > 64) return false;
        if (e.kind == Expr::Name && constVars) {
            const auto it = constVars->find(e.name);
            return it != constVars->end() && constList(*it->second, out, depth + 1);
        }
        if (e.kind != Expr::List) return false;
        out.clear();
        for (const auto& a : e.args) {
            double v = 0.0;
            if (!constValue(*a, v, constVars)) return false;
            out.push_back(v);
        }
        return true;
    }

    // 列の係数を持つブロック（poly / lookup2 / tf / dtf / ss）。tf / dtf / ss の直達項 D は
    // ノードに持てない（直達しない = 輪を切れるブロックにするため）ので、kind(u, …) + D * u に
    // 分けて起こす（D = 0 なら分けない。直達しかない系は D * u だけ）。
    bool emitShaped(const Expr& e, const FuncInfo& f, const char* shape, Value& out) {
        std::vector<std::vector<double>> lists;
        std::vector<double> numbers;
        for (std::size_t s = 0; shape[s]; ++s) {
            const Expr& a = *e.args[std::size_t(f.inputs) + s];
            const std::string argNo = "argument " + std::to_string(std::size_t(f.inputs) + s + 1) + " of " +
                                      e.name + "()";
            if (shape[s] == 'L') {
                std::vector<double> l;
                if (!constList(a, l)) {
                    return fail(e.line, e.col, argNo + " must be a list of constant numbers, e.g. [1, 2, 3]");
                }
                lists.push_back(std::move(l));
            } else {
                double v = 0.0;
                if (!constValue(a, v, constVars)) {
                    return fail(e.line, e.col, argNo + " must be a constant number");
                }
                numbers.push_back(v);
            }
        }
        std::vector<double> params = formulaShapeJoin(lists, numbers);
        const std::string kind = f.kind;
        if (kind == "lookup2" &&
            (lists[0].empty() || lists[1].empty() || lists[2].size() != lists[0].size() * lists[1].size())) {
            return fail(e.line, e.col, "lookup2(): the table needs at least 1 x and 1 y breakpoint and nx * ny = " +
                                           std::to_string(lists[0].size() * lists[1].size()) + " values, got " +
                                           std::to_string(lists[2].size()));
        }
        double D = 0.0;
        int order = 0;
        if (kind == "tf" || kind == "dtf" || kind == "ss") {
            std::vector<double> A, B, C;
            std::string why;
            if (!formulaLinearSystem(kind, params, order, A, B, C, D, why)) {
                return fail(e.line, e.col, e.name + "(): " + why);
            }
            if (D != 0.0) params = formulaSplitDirect(kind, params, D);
        }
        Value u;
        if (!emit(*e.args[0], u)) return false;
        int id = -1;
        if (!(kind == "tf" || kind == "dtf" || kind == "ss") || order > 0) {
            id = node(f.kind, "", params);
            for (int i = 0; i < f.inputs; ++i) {
                Value a = u;
                if (i > 0 && !emit(*e.args[std::size_t(i)], a)) return false;
                wire(a, id, i, e.line);
            }
        }
        if (D != 0.0) {
            const int m = node("mul");
            Value dv;
            dv.isConst = true;
            dv.number = D;
            wire(dv, m, 0, e.line);
            wire(u, m, 1, e.line);
            if (id < 0) {
                id = m;
            } else {
                const int add = node("add");
                g.wires.push_back(FormulaWireDesc{id, 0, add, 0});
                g.wires.push_back(FormulaWireDesc{m, 0, add, 1});
                id = add;
            }
        }
        out = Value{};
        if (id < 0) {  // 直達もない（分子が 0）= 0
            out.isConst = true;
            out.number = 0.0;
            return true;
        }
        out.node = id;
        return true;
    }

    bool fail(int line, const std::string& msg) { return fail(line, 0, msg); }
    bool fail(int line, int col, const std::string& msg) {
        if (error.empty()) error = where(line, col) + ctx + ": " + msg;
        return false;
    }
};

// ---- 関数の展開 ----------------------------------------------------------------
// def の呼び出しを、呼び出しごとに名前を付け替えた文の並びへ平らに開く（インライン
// 展開）。呼び出し 1 回 = 引数の文（"f#3.a = 実引数"）+ 本体の文（局所変数は
// "f#3.名前"）で、値は出力の変数（"f#3._ret" / "f#3.y"）。'#' は数式に書けない
// 字なので利用者の名前と重ならない。展開した後は今までの変換（変数・名前付きの
// 定数・フィードバックの配線）がそのまま効く:
//   * 状態を持つブロック（lag / delay / integrate / pid …）は呼び出しごとに別
//   * 定数を渡した引数は名前付きの定数になり、ブロックの係数（pid のゲインなど）に使える
//   * 本体の中の輪（y = integrate(x - y)）も今までどおり
// グラフになってしまえば普通のノードなので、C++ と LuaJIT の結果が一致するのも今と同じ。
// 本体から読めるのは引数・本体の変数・一番外の名前付きの定数（展開後に定数でなければ
// エラー = 信号や変わる値は引数で渡す）・time / dt / pi。再帰は不可。
struct Expander {
    const std::map<std::string, const FuncDef*>& funcs;  // この式から見える関数
    const std::map<std::string, const FuncDef*>& lib;    // ライブラリの本体から見える関数
    std::vector<Statement>& out;
    std::vector<FormulaGroupDesc>& groups;
    std::string error;
    int counter = 0;
    std::vector<std::string> stack;  // 展開中の関数（再帰の検出）
    // 添字（name[式]）と集計関数（sum(v) …）のための表: 一番外の名前付きの定数（数の式）と、
    // 列の名前 → 要素の数（一番外は読み込んだ時点で、関数の本体の中は出てきた順に覚える）。
    const ConstVars* topConsts = nullptr;
    std::map<std::string, std::size_t> listLens;
    std::vector<std::string> gates;  // いま中にいる when の条件の変数（内側が最後）
    std::string curSection;          // いま開いている一番外の文の見出し
    // 次に開く呼び出し（文の右辺そのもの）の名前とコメント。expandCall が受け取って空にする。
    std::string callLabel, callNote;
    void nameCall(const Statement& st) {
        callLabel.clear();
        callNote.clear();
        if (!st.value || st.value->kind != Expr::UCall) return;
        if (st.multi.empty()) {
            if (st.target != "_ret") callLabel = st.target;
        } else {
            for (const Target& tg : st.multi) callLabel += (callLabel.empty() ? "" : ", ") + tg.name;
        }
        callNote = st.note;
    }

    struct GlobalUse {
        std::string name, func, ctx;
        int line, col;
        std::vector<std::string> locals;  // その本体の引数と変数（もしかしての候補）
    };
    std::vector<GlobalUse> globals;  // 本体から読んだ一番外の名前（後で定数か確かめる）
    std::size_t statementLimit = 200000;

    Expander(const std::map<std::string, const FuncDef*>& f,
             const std::map<std::string, const FuncDef*>& l, std::vector<Statement>& o,
             std::vector<FormulaGroupDesc>& g)
        : funcs(f), lib(l), out(o), groups(g) {}


    bool fail(int line, const std::string& ctx, const std::string& msg) {
        return fail(line, 0, ctx, msg);
    }
    bool fail(int line, int col, const std::string& ctx, const std::string& msg) {
        if (error.empty()) error = where(line, col) + ctx + ": " + msg;
        return false;
    }

    // 関数の本体を読んでいる間の名前の解決。
    struct Scope {
        const FuncDef* def = nullptr;  // null = 一番外
        std::string prefix;            // "f#3."
        std::string group;             // "f#3"（入れ子でも呼び出しの id）
        std::string ctx;               // エラーの文脈
        std::set<std::string> locals;  // 引数 + 本体の変数
        bool library = false;          // 標準ライブラリか use のファイルの関数の本体
        const ModuleDef* module = nullptr;  // use のファイルの関数なら、そのファイル
    };

    // 名前を引く表: 標準ライブラリの本体は標準ライブラリだけを、use のファイルの本体は
    // そのファイル + 標準ライブラリを見る（利用者が同じ名前の関数や変数を書いても、
    // ライブラリの中身は変わらない）。
    const std::map<std::string, const FuncDef*>& table(const Scope& sc) const {
        if (sc.module) return sc.module->table;
        return sc.library ? lib : funcs;
    }
    const std::map<std::string, ModuleDef>* modules = nullptr;

    static std::string baseName(const std::string& n) {
        const std::size_t b = n.find('[');
        return b == std::string::npos ? n : n.substr(0, b);
    }
    static ExprP mkName(const std::string& n, int line, int col = 0) {
        auto e = std::make_unique<Expr>();
        e->kind = Expr::Name;
        e->name = n;
        e->line = line;
        e->col = col;
        return e;
    }
    static ExprP mkNum(double v, int line) {
        auto e = std::make_unique<Expr>();
        e->kind = Expr::Num;
        e->number = v;
        e->line = line;
        return e;
    }
    static ExprP mkCall(const char* fn, std::vector<ExprP> args, int line) {
        auto e = std::make_unique<Expr>();
        e->kind = Expr::Call;
        e->name = fn;
        e->line = line;
        int d = 0;
        for (auto& a : args) {
            d = std::max(d, a->depth);
            e->args.push_back(std::move(a));
        }
        e->depth = d + 1;
        return e;
    }
    static ExprP mkCall2(const char* fn, ExprP a, ExprP b, int line) {
        std::vector<ExprP> v;
        v.push_back(std::move(a));
        v.push_back(std::move(b));
        return mkCall(fn, std::move(v), line);
    }

    // 添字を定数の整数に畳んで "name[k]" にする（添字は先に rewrite 済み）。
    bool indexName(const std::string& base, const Expr& idx, int line, int col, const Scope& sc,
                   std::string& full) {
        double v = 0.0;
        if (!constValue(idx, v, topConsts, 0) || !std::isfinite(v) || v != std::floor(v) ||
            std::fabs(v) > 1e6) {
            return fail(line, col, sc.ctx, "the index of \"" + base + "\" must be a constant whole number "
                                           "(a number, a loop variable or a named constant)");
        }
        full = base + "[" + std::to_string(static_cast<long long>(v)) + "]";
        return true;
    }
    // 文の左辺の添字を名前へ（target / multi）。
    bool resolveTargets(Statement& st, const Scope& sc) {
        if (st.targetIndex) {
            if (!rewrite(st.targetIndex, sc)) return false;
            std::string full;
            if (!indexName(st.target, *st.targetIndex, st.line, 0, sc, full)) return false;
            st.target = full;
            st.targetIndex.reset();
        }
        for (Target& tg : st.multi) {
            if (!tg.index) continue;
            if (!rewrite(tg.index, sc)) return false;
            std::string full;
            if (!indexName(tg.name, *tg.index, st.line, 0, sc, full)) return false;
            tg.name = full;
            tg.index.reset();
        }
        return true;
    }

    // 文を出す。when の中なら印（gate）を付ける。列の値なら要素の文 name[1] … も出す。
    void push(Statement st, bool ungated = false) {
        if (!ungated && st.gate.empty() && !gates.empty()) st.gate = gates.back();
        if (st.group.empty() && st.section.empty()) st.section = curSection;
        if (!st.isOutput && st.value && st.value->kind == Expr::List && !st.target.empty()) {
            const std::size_t n = st.value->args.size();
            listLens[st.target] = n;
            for (std::size_t k = 0; k < n; ++k) {
                Statement el;
                el.target = st.target + "[" + std::to_string(k + 1) + "]";
                el.value = clone(*st.value->args[k]);
                el.line = st.line;
                el.group = st.group;
                el.ctx = st.ctx;
                el.gate = st.gate;
                el.section = st.section;
                out.push_back(std::move(el));
            }
        }
        out.push_back(std::move(st));
    }

    // 列の集計関数（関数の展開で開く）: sum prod minof maxof mean len dot norm。
    static bool isListFunc(const std::string& n) {
        return n == "sum" || n == "prod" || n == "minof" || n == "maxof" || n == "mean" || n == "len" ||
               n == "dot" || n == "norm";
    }
    // 引数を列の要素の名前に。列の式 [..] は名前を付けて出す。
    bool listElems(ExprP& a, const Scope& sc, std::vector<std::string>& names, const std::string& fn) {
        if (!rewrite(a, sc)) return false;
        std::string base;
        if (a->kind == Expr::List) {
            base = "list#" + std::to_string(++counter);
            Statement ls;
            ls.target = base;
            ls.line = a->line;
            ls.value = std::move(a);
            ls.group = sc.group;
            ls.ctx = sc.ctx;
            push(std::move(ls));
            a = mkName(base, 0);
        } else if (a->kind == Expr::Name) {
            base = a->name;
        } else {
            return fail(a->line, a->col, sc.ctx, fn + "() needs a list: [a, b, ...] or the name of a list");
        }
        const auto it = listLens.find(base);
        if (it == listLens.end()) {
            return fail(a->line, a->col, sc.ctx, fn + "(): \"" + base + "\" is not a list (write name = [a, b, ...] above)");
        }
        names.clear();
        for (std::size_t k = 0; k < it->second; ++k) names.push_back(base + "[" + std::to_string(k + 1) + "]");
        return true;
    }
    bool listCall(ExprP& e, const Scope& sc) {
        const std::string fn = e->name;
        const int line = e->line;
        const std::size_t want = (fn == "dot") ? 2 : 1;
        if (e->args.size() != want) {
            return fail(e->line, e->col, sc.ctx, fn + "() takes " + std::to_string(want) + " list" +
                                                 (want > 1 ? "s" : ""));
        }
        std::vector<std::string> a, b;
        if (!listElems(e->args[0], sc, a, fn)) return false;
        if (want == 2 && !listElems(e->args[1], sc, b, fn)) return false;
        auto chain = [&](const char* op, std::vector<ExprP> terms, double empty) -> ExprP {
            if (terms.empty()) return mkNum(empty, line);
            ExprP acc = std::move(terms[0]);
            for (std::size_t k = 1; k < terms.size(); ++k) acc = mkCall2(op, std::move(acc), std::move(terms[k]), line);
            return acc;
        };
        auto names = [&](const std::vector<std::string>& v) {
            std::vector<ExprP> t;
            for (const auto& n : v) t.push_back(mkName(n, line));
            return t;
        };
        auto products = [&](const std::vector<std::string>& x, const std::vector<std::string>& y) {
            std::vector<ExprP> t;
            for (std::size_t k = 0; k < x.size(); ++k) t.push_back(mkCall2("mul", mkName(x[k], line), mkName(y[k], line), line));
            return t;
        };
        ExprP r;
        if (fn == "len") {
            r = mkNum(double(a.size()), line);
        } else if (fn == "sum") {
            r = chain("add", names(a), 0.0);
        } else if (fn == "prod") {
            r = chain("mul", names(a), 1.0);
        } else if (fn == "mean") {
            if (a.empty()) return fail(e->line, e->col, sc.ctx, "mean() of an empty list");
            r = mkCall2("div", chain("add", names(a), 0.0), mkNum(double(a.size()), line), line);
        } else if (fn == "minof" || fn == "maxof") {
            if (a.empty()) return fail(e->line, e->col, sc.ctx, fn + "() of an empty list");
            r = chain(fn == "minof" ? "min" : "max", names(a), 0.0);
        } else if (fn == "dot") {
            if (a.size() != b.size()) {
                return fail(e->line, e->col, sc.ctx, "dot(): the lists have different lengths (" +
                                                     std::to_string(a.size()) + " and " + std::to_string(b.size()) + ")");
            }
            r = chain("add", products(a, b), 0.0);
        } else {  // norm
            std::vector<ExprP> one;
            one.push_back(chain("add", products(a, a), 0.0));
            r = mkCall("sqrt", std::move(one), line);
        }
        e = std::move(r);
        return true;
    }

    bool rewrite(ExprP& e, const Scope& sc) {
        switch (e->kind) {
            case Expr::Num: return true;
            case Expr::Index: {
                // 添字を畳んで "name[k]" の Name にしてから、Name と同じに解決する。
                if (!rewrite(e->args[0], sc)) return false;
                std::string full;
                if (!indexName(e->name, *e->args[0], e->line, e->col, sc, full)) return false;
                e = mkName(full, e->line, e->col);
                return rewrite(e, sc);
            }
            case Expr::Name:
                if (!sc.def) {
                    if (funcs.count(e->name)) {
                        return fail(e->line, e->col, sc.ctx, "\"" + e->name + "\" is a function - write " +
                                                         e->name + "(...)");
                    }
                    return true;
                }
                if (sc.locals.count(baseName(e->name))) {
                    e->name = sc.prefix + e->name;
                    return true;
                }
                if (sc.module && sc.module->constNames.count(e->name)) {  // ファイルの定数
                    e->name = "@" + sc.module->name + "." + e->name;
                    return true;
                }
                if (sc.module) {
                    std::vector<std::string> cands(sc.locals.begin(), sc.locals.end());
                    cands.insert(cands.end(), sc.module->constNames.begin(), sc.module->constNames.end());
                    return fail(e->line, e->col, sc.ctx, "function " + sc.def->name + " reads \"" + e->name +
                                "\", which is not a parameter, a local variable or a constant of \"" +
                                sc.module->name + "\"" + didYouMean(e->name, cands));
                }
                if (sc.library) {  // ライブラリは利用者の名前に頼らない（読み手の式で意味が変わる）
                    return fail(e->line, e->col, sc.ctx, "library function " + sc.def->name +
                                                     " reads \"" + e->name + "\" (a library bug)");
                }
                if (funcs.count(e->name)) {
                    return fail(e->line, e->col, sc.ctx, "\"" + e->name + "\" is a function - write " +
                                                     e->name + "(...)");
                }
                {
                    GlobalUse gu{e->name, sc.def->name, sc.ctx, e->line, e->col, {}};
                    for (const auto& l : sc.locals) gu.locals.push_back(l);
                    globals.push_back(std::move(gu));
                }
                return true;
            case Expr::Input:
                if (e->name.find('{') != std::string::npos) {
                    return fail(e->line, e->col, sc.ctx, "the {...} in \"" + e->name + "\" must be a constant whole "
                                "number (a loop variable or a named constant written above)");
                }
                if (sc.def) {
                    return fail(e->line, e->col, sc.ctx, "function " + sc.def->name + " cannot read the signal \"" +
                                                     e->name + "\" - pass it as an argument");
                }
                return true;
            case Expr::Call:
            case Expr::List:
                for (auto& a : e->args) {
                    if (!rewrite(a, sc)) return false;
                }
                return true;
            case Expr::UCall: {
                if (!table(sc).count(e->name) && isListFunc(e->name)) return listCall(e, sc);
                std::vector<std::string> outs;
                if (!expandCall(*e, sc, outs)) return false;
                const auto it = table(sc).find(e->name);
                if (outs.size() != 1) {
                    return fail(e->line, e->col, sc.ctx, e->name + "() returns " + std::to_string(outs.size()) +
                                                     " values - write " + joinOuts(*it->second) +
                                                     " = " + e->name + "(...)");
                }
                const int line = e->line;
                e = std::make_unique<Expr>();
                e->kind = Expr::Name;
                e->name = outs[0];
                e->line = line;
                return true;
            }
        }
        return true;
    }

    static std::string joinOuts(const FuncDef& f) {
        std::string s;
        for (std::size_t i = 0; i < f.outs.size(); ++i) s += (i ? ", " : "") + f.outs[i];
        return s;
    }

    // 呼び出し call（UCall）を開いて、出力の変数名を outs に返す。
    bool expandCall(Expr& call, const Scope& caller, std::vector<std::string>& outs) {
        const std::string label = std::move(callLabel), note = std::move(callNote);
        callLabel.clear();
        callNote.clear();
        const auto& tbl = table(caller);
        const auto it = tbl.find(call.name);
        if (it == tbl.end()) {
            std::vector<std::string> cands;
            for (const FuncInfo& fi : funcTable()) cands.push_back(fi.name);
            for (const auto& kv : tbl) cands.push_back(kv.first);
            return fail(call.line, call.col, caller.ctx,
                        "unknown function \"" + call.name + "\"" + didYouMean(call.name, cands));
        }
        const FuncDef& f = *it->second;
        if (call.args.size() != f.params.size()) {
            return fail(call.line, call.col, caller.ctx,
                        f.name + "() takes " + std::to_string(f.params.size()) + " arguments, got " +
                            std::to_string(call.args.size()));
        }
        if (std::find(stack.begin(), stack.end(), f.name) != stack.end()) {
            return fail(call.line, call.col, caller.ctx, "function " + f.name + " calls itself (recursion is not allowed)");
        }
        // 引数は呼び手の名前で読む（先に開く = 引数の中の呼び出しは呼び手の側の呼び出し）。
        for (auto& a : call.args) {
            if (!rewrite(a, caller)) return false;
        }
        const std::string gid = f.name + "#" + std::to_string(++counter);
        Scope sc;
        sc.def = &f;
        sc.prefix = gid + ".";
        sc.group = gid;
        sc.library = f.library || !f.module.empty();
        if (!f.module.empty() && modules) {
            const auto m = modules->find(f.module);
            if (m != modules->end()) sc.module = &m->second;
        }
        // 文脈: " (in f, called from line 12)"。入れ子は外側の文脈を続ける。ライブラリの
        // 関数の行番号はライブラリ（use のファイル）の中の行なので、そう書く。
        sc.ctx = " (in " +
                 (f.library ? std::string("library function ")
                            : f.module.empty() ? std::string() : "\"" + f.module + "\" function ") +
                 f.name + ", called from line " + std::to_string(call.line) + caller.ctx + ")";
        for (const auto& pn : f.params) sc.locals.insert(pn);
        collectLocals(f.body, sc.locals);
        FormulaGroupDesc gd;
        gd.id = gid;
        gd.func = f.name;
        gd.parent = caller.group;
        gd.line = call.line;
        gd.library = f.library;
        gd.module = f.module;
        gd.params = f.params;
        gd.outputs = f.outs;
        gd.label = label;
        gd.note = note;
        gd.doc = f.doc;
        if (caller.group.empty()) gd.section = curSection;
        groups.push_back(gd);

        stack.push_back(f.name);
        for (std::size_t i = 0; i < f.params.size(); ++i) {
            Statement st;
            st.target = sc.prefix + f.params[i];
            st.value = std::move(call.args[i]);
            st.line = call.line;
            st.group = gid;
            st.ctx = sc.ctx;
            push(std::move(st));
        }
        if (!bodyStatements(f.body, sc, call, caller)) return false;
        stack.pop_back();
        outs.clear();
        for (const auto& o : f.outs) outs.push_back(sc.prefix + o);
        return true;
    }

    // 関数の本体の局所の名前（when の中も。添字つきの名前は元の名前）。
    static void collectLocals(const std::vector<Statement>& body, std::set<std::string>& locals) {
        for (const Statement& st : body) {
            if (st.block) {
                collectLocals(st.block->body, locals);
                continue;
            }
            if (!st.target.empty()) locals.insert(st.target);
            for (const Target& tg : st.multi) locals.insert(tg.name);
        }
    }

    // when の条件の変数を出して、それを印にする（入れ子は外の条件 and 中の条件）。
    void openGate(ExprP cond, int line, const std::string& group, const std::string& ctx) {
        const std::string g = "when#" + std::to_string(++counter);
        if (!gates.empty()) cond = mkCall2("and", mkName(gates.back(), line), std::move(cond), line);
        Statement gs;
        gs.target = g;
        gs.value = std::move(cond);
        gs.line = line;
        gs.group = group;
        gs.ctx = ctx;
        push(std::move(gs), true);
        gates.push_back(g);
    }

    // 関数の本体の文を出す（呼び出しの名前に付け替える）。
    bool bodyStatements(const std::vector<Statement>& body, const Scope& sc, const Expr& call,
                        const Scope& caller) {
        for (const auto& b : body) {
            if (b.block) {  // when（for は読み込みで開いてある）
                ExprP cond = clone(*b.block->cond);
                if (!rewrite(cond, sc)) return false;
                openGate(std::move(cond), b.line, sc.group, sc.ctx);
                const bool ok = bodyStatements(b.block->body, sc, call, caller);
                gates.pop_back();
                if (!ok) return false;
                continue;
            }
            if (!b.multi.empty()) {  // a, b = f(...)
                Statement m = cloneStatement(b);
                m.group = sc.group;
                m.ctx = sc.ctx;
                if (!resolveTargets(m, sc)) return false;
                nameCall(b);
                std::vector<std::string> outs;
                if (!expandCall(*m.value, sc, outs)) return false;
                if (!assignOuts(m, outs, sc)) return false;
                continue;
            }
            Statement st;
            st.target = b.target;
            if (b.targetIndex) st.targetIndex = clone(*b.targetIndex);
            st.line = b.line;
            st.group = sc.group;
            st.ctx = sc.ctx;
            if (!resolveTargets(st, sc)) return false;
            st.target = sc.prefix + st.target;
            st.value = clone(*b.value);
            st.note = b.note;
            nameCall(b);
            if (!rewrite(st.value, sc)) return false;
            push(std::move(st));
            if (out.size() > statementLimit) {
                return fail(call.line, call.col, caller.ctx, "the functions expand to too many statements");
            }
        }
        return true;
    }

    // a, b = f(...) の左辺へ、呼び出しの出力（outs）を配る。
    bool assignOuts(const Statement& st, const std::vector<std::string>& outs, const Scope& sc) {
        if (outs.size() != st.multi.size()) {
            const auto it = table(sc).find(st.value->name);
            return fail(st.line, sc.ctx, st.value->name + "() returns " + std::to_string(outs.size()) +
                                             " values (" + joinOuts(*it->second) + "), but " +
                                             std::to_string(st.multi.size()) + " names are on the left");
        }
        for (std::size_t i = 0; i < outs.size(); ++i) {
            const Target& tg = st.multi[i];
            if (tg.name == "_") continue;
            Statement a;
            a.isOutput = tg.isOutput;
            a.target = tg.isOutput ? tg.name : sc.prefix + tg.name;
            a.line = st.line;
            a.group = sc.group;
            a.ctx = sc.ctx;
            a.value = mkName(outs[i], st.line);
            push(std::move(a));
        }
        return true;
    }

    // 一番外の文を開く。
    bool top(Statement& st) {
        Scope sc;
        curSection = st.section;
        if (st.block) {  // when（for は読み込みで開いてある）
            if (!rewrite(st.block->cond, sc)) return false;
            openGate(std::move(st.block->cond), st.line, "", "");
            for (Statement& x : st.block->body) {
                if (!top(x)) {
                    gates.pop_back();
                    return false;
                }
            }
            gates.pop_back();
            return true;
        }
        if (!resolveTargets(st, sc)) return false;
        for (const std::string* n : {&st.target}) {
            if (st.isOutput && n->find('{') != std::string::npos) {
                return fail(st.line, sc.ctx, "the {...} in \"" + *n + "\" must be a constant whole number "
                            "(a loop variable or a named constant written above)");
            }
        }
        for (const Target& tg : st.multi) {
            if (tg.isOutput && tg.name.find('{') != std::string::npos) {
                return fail(st.line, sc.ctx, "the {...} in \"" + tg.name + "\" must be a constant whole number");
            }
        }
        nameCall(st);
        if (st.multi.empty()) {
            if (!rewrite(st.value, sc)) return false;
            push(std::move(st));
            return true;
        }
        std::vector<std::string> outs;
        if (!expandCall(*st.value, sc, outs)) return false;
        return assignOuts(st, outs, sc);
    }
};

// ---- 状態機械を普通の文に開く ----------------------------------------------------
// machine M = s0 … end は次の文になる（状態は番号 = 書いた順、最初の状態が 0）:
//   M#prev = delay(M, 0)                                 … 前の評価の状態（最初は 0 = 最初の状態）
//   M#tp   = select(time > 0, delay(M#tin) + dt, 0)      … 前の状態に入ってからの時間（この評価まで）
//   M      = 前の状態ごとに、遷移を書いた順に見て最初に条件が真の行き先（無ければそのまま）
//   M#tin  = select(M == M#prev, M#tp, 0)                … 今の状態に入ってからの時間
// 式の中の M:状態 は (M == 番号)、M:time は M#tin。遷移の条件の中では前の評価の値
// （M#prev / M#tp）を読む = 状態とその条件の間に輪ができない。
bool desugarMachines(std::vector<Machine>& ms, std::vector<Statement>& parsed, std::string& error) {
    if (ms.empty()) return true;
    using E = Expander;
    std::function<bool(ExprP&, const Machine*)> fix = [&](ExprP& e, const Machine* self) -> bool {
        if (e->kind == Expr::Input) {
            const std::size_t colon = e->name.find(':');
            if (colon != std::string::npos) {
                const std::string prefix = e->name.substr(0, colon), rest = e->name.substr(colon + 1);
                for (const Machine& m : ms) {
                    if (m.name != prefix) continue;
                    const bool selfRef = self && self->name == m.name;
                    const int line = e->line, col = e->col;
                    if (rest == "time") {
                        e = E::mkName(m.name + (selfRef ? "#tp" : "#tin"), line, col);
                        return true;
                    }
                    const auto it = std::find(m.states.begin(), m.states.end(), rest);
                    if (it == m.states.end()) {
                        error = where(line, col) + ": the state machine " + m.name + " has no state \"" + rest +
                                "\"" + didYouMean(rest, m.states);
                        return false;
                    }
                    e = E::mkCall2("eq", E::mkName(selfRef ? m.name + "#prev" : m.name, line, col),
                                   E::mkNum(double(it - m.states.begin()), line), line);
                    return true;
                }
            }
        }
        for (auto& a : e->args) {
            if (!fix(a, self)) return false;
        }
        return true;
    };
    std::function<bool(Statement&)> fixStatement = [&](Statement& st) -> bool {
        if (st.value && !fix(st.value, nullptr)) return false;
        if (st.block) {
            if (st.block->cond && !fix(st.block->cond, nullptr)) return false;
            for (Statement& x : st.block->body) {
                if (!fixStatement(x)) return false;
            }
        }
        return true;
    };
    for (Statement& st : parsed) {
        if (!fixStatement(st)) return false;
    }
    for (Machine& m : ms) {
        const int line = m.line;
        auto stmt = [&](const std::string& target, ExprP value) {
            Statement st;
            st.target = target;
            st.value = std::move(value);
            st.line = line;
            st.section = m.section;
            if (target == m.name) st.note = m.note;
            parsed.push_back(std::move(st));
        };
        auto time0 = [&]() { return E::mkCall("time", {}, line); };
        // 前の状態ごとの行き先
        std::vector<ExprP> next(m.states.size());
        for (std::size_t i = 0; i < m.states.size(); ++i) next[i] = E::mkNum(double(i), line);
        for (std::size_t k = m.transitions.size(); k-- > 0;) {
            Transition& tr = m.transitions[k];
            if (!fix(tr.guard, &m)) return false;
            const std::size_t from = std::size_t(std::find(m.states.begin(), m.states.end(), tr.from) - m.states.begin());
            const std::size_t to = std::size_t(std::find(m.states.begin(), m.states.end(), tr.to) - m.states.begin());
            std::vector<ExprP> a;
            a.push_back(std::move(tr.guard));
            a.push_back(E::mkNum(double(to), tr.line));
            a.push_back(std::move(next[from]));
            next[from] = E::mkCall("select", std::move(a), tr.line);
        }
        ExprP state = std::move(next.back());
        for (std::size_t i = m.states.size() - 1; i-- > 0;) {
            std::vector<ExprP> a;
            a.push_back(E::mkCall2("eq", E::mkName(m.name + "#prev", line), E::mkNum(double(i), line), line));
            a.push_back(std::move(next[i]));
            a.push_back(std::move(state));
            state = E::mkCall("select", std::move(a), line);
        }
        {
            std::vector<ExprP> a;
            a.push_back(E::mkName(m.name, line));
            a.push_back(E::mkNum(0.0, line));
            stmt(m.name + "#prev", E::mkCall("delay", std::move(a), line));
        }
        {
            std::vector<ExprP> d;
            d.push_back(E::mkName(m.name + "#tin", line));
            std::vector<ExprP> a;
            a.push_back(E::mkCall2("gt", time0(), E::mkNum(0.0, line), line));
            a.push_back(E::mkCall2("add", E::mkCall("delay", std::move(d), line), E::mkCall("dt", {}, line), line));
            a.push_back(E::mkNum(0.0, line));
            stmt(m.name + "#tp", E::mkCall("select", std::move(a), line));
        }
        stmt(m.name, std::move(state));
        {
            std::vector<ExprP> a;
            a.push_back(E::mkCall2("eq", E::mkName(m.name, line), E::mkName(m.name + "#prev", line), line));
            a.push_back(E::mkName(m.name + "#tp", line));
            a.push_back(E::mkNum(0.0, line));
            stmt(m.name + "#tin", E::mkCall("select", std::move(a), line));
        }
    }
    return true;
}

// ---- when ブロックの文を「有効な間だけ進む」形に直す（展開の後）-----------------------
// 印（gate = 条件の変数 g）の付いた文 x = 式 は x = select(g, 式', delay(x)) になる = 無効な間は
// 前の値を保つ（Simulink の有効サブシステムの「出力を保持」）。式' の中の状態を持つブロックは
// 無効な間は進まないように直す:
//   integrate(u) → integrate(select(g, u, 0))      lag(u, T) → lag(u, select(g, T, 1e300))
//   pid(e, …)    → pid(select(g, e, 0), …)         dt → select(g, dt, 0)
//   delay(u)     → t = delay(select(g, u, t))      ratelimit(u, …) → t = ratelimit(select(g, u, delay(t)), …)
//   derivative(u) → derivative(h)、h = select(g, u, delay(h))（無効な間は 0）
// 状態を止められないブロック（rand randn movavg tdelay tf dtf ss）はエラー。time は全体の時刻のまま。
bool gateStatements(std::vector<Statement>& stmts, std::string& error) {
    using E = Expander;
    std::vector<Statement> extra;
    int counter = 0;
    const Statement* cur = nullptr;
    auto temp = [&](const std::string& name, ExprP value) {
        Statement t;
        t.target = name;
        t.value = std::move(value);
        t.line = cur->line;
        t.section = cur->section;
        t.group = cur->group;
        t.ctx = cur->ctx;
        extra.push_back(std::move(t));
    };
    std::function<bool(ExprP&, const std::string&)> walk = [&](ExprP& e, const std::string& g) -> bool {
        for (auto& a : e->args) {
            if (!walk(a, g)) return false;
        }
        if (e->kind != Expr::Call) return true;
        const std::string f = e->name;
        const int line = e->line;
        auto sel = [&](ExprP a, ExprP b) {
            std::vector<ExprP> v;
            v.push_back(E::mkName(g, line));
            v.push_back(std::move(a));
            v.push_back(std::move(b));
            return E::mkCall("select", std::move(v), line);
        };
        auto delayOf = [&](const std::string& n) {
            std::vector<ExprP> v;
            v.push_back(E::mkName(n, line));
            return E::mkCall("delay", std::move(v), line);
        };
        if (f == "integrate" || f == "pid") {
            e->args[0] = sel(std::move(e->args[0]), E::mkNum(0.0, line));
        } else if (f == "lag") {
            e->args[1] = sel(std::move(e->args[1]), E::mkNum(1e300, line));
        } else if (f == "dt") {
            ExprP d = std::move(e);
            e = sel(std::move(d), E::mkNum(0.0, line));
        } else if (f == "delay" || f == "ratelimit") {
            const std::string t = "gate#" + std::to_string(++counter);
            e->args[0] = sel(std::move(e->args[0]), f == "delay" ? E::mkName(t, line) : delayOf(t));
            temp(t, std::move(e));
            e = E::mkName(t, line);
        } else if (f == "derivative") {
            const std::string h = "gate#" + std::to_string(++counter);
            temp(h, sel(std::move(e->args[0]), delayOf(h)));
            e->args[0] = E::mkName(h, line);
        } else if (f == "rand" || f == "randn" || f == "movavg" || f == "tdelay" || f == "tf" || f == "dtf" ||
                   f == "ss") {
            error = where(line, e->col) + cur->ctx + ": " + f +
                    "() cannot be used inside 'when' / 'on' (its state cannot be held while the block is "
                    "off) - compute it outside the block";
            return false;
        }
        return true;
    };
    for (Statement& st : stmts) {
        if (st.gate.empty() || !st.value || st.value->kind == Expr::List) continue;
        double v = 0.0;
        if (constValue(*st.value, v, nullptr, 0)) continue;  // 定数はそのまま（係数に使える）
        cur = &st;
        if (!walk(st.value, st.gate)) return false;
        const int line = st.line;
        std::vector<ExprP> a;
        a.push_back(E::mkName(st.gate, line));
        if (st.isOutput) {
            const std::string o = "gate#" + std::to_string(++counter);
            std::vector<ExprP> d;
            d.push_back(E::mkName(o, line));
            a.push_back(std::move(st.value));
            a.push_back(E::mkCall("delay", std::move(d), line));
            temp(o, E::mkCall("select", std::move(a), line));
            st.value = E::mkName(o, line);
        } else {
            std::vector<ExprP> d;
            d.push_back(E::mkName(st.target, line));
            a.push_back(std::move(st.value));
            a.push_back(E::mkCall("delay", std::move(d), line));
            st.value = E::mkCall("select", std::move(a), line);
        }
    }
    for (Statement& x : extra) stmts.push_back(std::move(x));
    return true;
}

// 標準ライブラリの関数（assets/formulas/lib/std.fml。loadLibrary は後ろの名前空間）。
struct LibSnapshot;
std::shared_ptr<const LibSnapshot> loadLibrary(std::string& warning);
bool collectFuncs(std::vector<FuncDef>& defs, std::map<std::string, const FuncDef*>& table,
                  std::string& error);

// 関数の定義を確かめて表にする（library = 標準ライブラリ）。
bool collectFuncs(std::vector<FuncDef>& defs, std::map<std::string, const FuncDef*>& table,
                  std::string& error) {
    for (const FuncDef& f : defs) {
        const auto clash = table.find(f.name);
        if (clash != table.end()) {
            error = "line " + std::to_string(f.line) + ": function \"" + f.name + "\" is " +
                    (clash->second->library ? "a library function - choose another name"
                                            : "defined twice (first on line " +
                                                  std::to_string(clash->second->line) + ")");
            return false;
        }
        // 本体: 引数を書き換えない・出力を必ず書く・同じ変数を 2 回書かない。
        std::set<std::string> assigned;
        const auto assign = [&](const std::string& target, int line) {
            if (std::find(f.params.begin(), f.params.end(), target) != f.params.end()) {
                error = "line " + std::to_string(line) + ": parameter \"" + target +
                        "\" of " + f.name + " cannot be assigned";
                return false;
            }
            if (!assigned.insert(target).second) {
                error = "line " + std::to_string(line) + ": \"" + target +
                        "\" is assigned twice in " + f.name;
                return false;
            }
            return true;
        };
        for (const Statement& st : f.body) {
            if (st.multi.empty()) {
                if (!assign(st.target, st.line)) return false;
                continue;
            }
            for (const Target& tg : st.multi) {
                if (tg.name != "_" && !tg.index && !assign(tg.name, st.line)) return false;
            }
        }
        for (const std::string& o : f.outs) {
            if (!assigned.count(o)) {
                error = "line " + std::to_string(f.line) + ": function " + f.name + " never assigns its output \"" +
                        o + "\"";
                return false;
            }
        }
        table[f.name] = &f;
    }
    return true;
}

// ノードエディタでの高さの見積もり（web/app.js の fNodeHtml と同じ作り: 見出し +
// ポートの行 + 欄のある種類は欄の 1 行）。列の中で重ならないように積むのに使う。
double nodeHeight(const FormulaNodeDesc& n) {
    static const std::set<std::string> withField = {
        "in", "out", "const", "curve", "integrate", "gain", "saturate", "deadzone",
        "delay", "ratelimit", "pid", "movavg", "rand"};
    int rows = 1;
    if (const FormulaKindInfo* k = formulaKind(n.kind)) rows = std::max({1, k->inputs, k->outputs});
    return 34.0 + 18.0 * rows + 8.0 + (withField.count(n.kind) ? 42.0 : 0.0) +
           (n.note.empty() ? 0.0 : 20.0);
}

// 自動の配置（Sugiyama 風の簡易版）。
//   列 = 依存の深さ（delay / integrate へ入る線は数えない = 輪を切る）。
//   入力・定数のように前の無いノードは「使う先のいちばん左の列」のすぐ左へ
//   寄せる（全部を左端に積むと、線がキャンバスを横断して読めなくなる）。
//   出力は一番右の列に揃える（読む人が右端を探せばよい）。
//   列の中の並びは、つながる相手の高さの平均（重心）で揃えて線を真っ直ぐに
//   近づけ、ノードの高さぶん下へずらして重ならないようにする。
void layout(FormulaGraphDesc& g) {
    const std::size_t N = g.nodes.size();
    if (N == 0) return;
    std::map<int, std::size_t> idx;
    for (std::size_t i = 0; i < N; ++i) idx[g.nodes[i].id] = i;
    std::vector<std::vector<std::size_t>> preds(N), succs(N);
    for (const auto& w : g.wires) {
        const auto a = idx.find(w.from), b = idx.find(w.to);
        if (a == idx.end() || b == idx.end() || a->second == b->second) continue;
        if (formulaBreaksFeedback(g.nodes[b->second].kind)) continue;  // 輪を切る線
        preds[b->second].push_back(a->second);
        succs[a->second].push_back(b->second);
    }
    // 深さ（最長経路）。輪は上で切ってあるが、念のため深さに上限を付ける。
    std::vector<int> depth(N, -1);
    std::function<int(std::size_t, int)> depthOf = [&](std::size_t i, int guard) -> int {
        if (depth[i] >= 0) return depth[i];
        if (guard > 4096) return 0;
        int d = 0;
        for (std::size_t p : preds[i]) d = std::max(d, depthOf(p, guard + 1) + 1);
        depth[i] = d;
        return d;
    };
    for (std::size_t i = 0; i < N; ++i) depthOf(i, 0);
    // 前の無いノードを使う先の左へ寄せる。
    for (std::size_t i = 0; i < N; ++i) {
        if (!preds[i].empty() || succs[i].empty() || g.nodes[i].kind == "out") continue;
        int m = 1 << 30;
        for (std::size_t s2 : succs[i]) m = std::min(m, depth[s2]);
        depth[i] = std::max(0, m - 1);
    }
    int maxDepth = 0;
    for (std::size_t i = 0; i < N; ++i) {
        if (g.nodes[i].kind != "out") maxDepth = std::max(maxDepth, depth[i]);
    }
    for (std::size_t i = 0; i < N; ++i) {
        if (g.nodes[i].kind == "out") depth[i] = maxDepth + 1;
    }
    std::vector<std::vector<std::size_t>> cols(std::size_t(maxDepth) + 2);
    for (std::size_t i = 0; i < N; ++i) cols[std::size_t(depth[i])].push_back(i);  // 書いた順

    constexpr double kGap = 16.0, kTop = 40.0;
    std::vector<double> y(N, 0.0);
    std::vector<bool> placed(N, false);
    // 1 列を「望む高さ」の順に並べ、上から重ならないように積む。
    auto placeColumn = [&](std::vector<std::size_t>& col, const std::vector<double>& want) {
        std::stable_sort(col.begin(), col.end(),
                         [&](std::size_t a, std::size_t b) { return want[a] < want[b]; });
        double cursor = kTop;
        for (std::size_t i : col) {
            y[i] = std::max(cursor, want[i]);
            cursor = y[i] + nodeHeight(g.nodes[i]) + kGap;
            placed[i] = true;
        }
    };
    auto mean = [&](const std::vector<std::size_t>& list, double fallback) {
        double sum = 0.0;
        int n = 0;
        for (std::size_t j : list) {
            if (!placed[j]) continue;
            sum += y[j];
            ++n;
        }
        return n ? sum / n : fallback;
    };
    std::vector<double> want(N, 0.0);
    // 左から: 前の相手の重心へ。前の無いノードは書いた順に積む（仮置き）。
    for (auto& col : cols) {
        double order = kTop;
        for (std::size_t i : col) {
            want[i] = mean(preds[i], order);
            order += nodeHeight(g.nodes[i]) + kGap;
        }
        placeColumn(col, want);
    }
    // 右から: 前の無いノード（入力・定数）を使う先の重心へ寄せ直す。
    for (std::size_t c = cols.size(); c-- > 0;) {
        for (std::size_t i : cols[c]) {
            want[i] = preds[i].empty() ? mean(succs[i], y[i]) : y[i];
        }
        placeColumn(cols[c], want);
    }
    for (std::size_t c = 0; c < cols.size(); ++c) {
        for (std::size_t i : cols[c]) {
            g.nodes[i].x = 40.0 + 230.0 * double(c);
            g.nodes[i].y = std::round(y[i]);
        }
    }
}

// ---- テキストへ起こす ----------------------------------------------------------
std::string fmtNumber(double v) {
    if (!std::isfinite(v)) return v != v ? "(0/0)" : (v > 0 ? "1e309" : "-1e309");
    char buf[40];
    for (int prec = 6; prec <= 17; ++prec) {
        std::snprintf(buf, sizeof(buf), "%.*g", prec, v);
        if (std::strtod(buf, nullptr) == v) break;
    }
    return buf;
}

bool plainIdent(const std::string& s) {
    if (!Lexer::identLen(s, 0, true)) return false;
    for (std::size_t i = 0; i < s.size();) {
        const std::size_t k = Lexer::identLen(s, i);
        if (!k) return false;
        i += k;
    }
    return true;
}
bool plainSignal(const std::string& s) {
    const std::size_t colon = s.find(':');
    if (colon == std::string::npos || colon == 0 || !Lexer::identLen(s, 0, true)) return false;
    for (std::size_t i = 0; i < s.size();) {
        std::size_t k = Lexer::identLen(s, i);
        if (!k && i >= colon && (s[i] == ':' || s[i] == '.')) k = 1;
        if (!k) return false;
        i += k;
    }
    return true;
}
// 入力名・出力名の書き方: 素の名前（予約語でない）・信号名・"…"。
std::string nameToken(const std::string& s) {
    if (plainSignal(s)) return s;
    if (plainIdent(s) && !reserved(s)) return s;
    return "\"" + s + "\"";
}

}  // namespace

namespace {

FormulaModuleResolver& moduleResolver() {
    static FormulaModuleResolver r;
    return r;
}

// 既定の読み手: assets/formulas/<名前>.fml（実行ファイルの隣の assets/）。
std::filesystem::path utf8PathLocal(const std::string& p) {
#if defined(__cpp_lib_char8_t)
    return std::filesystem::path(std::u8string(p.begin(), p.end()));
#else
    return std::filesystem::u8path(p);
#endif
}

bool readModuleFile(const std::string& name, std::string& text, std::string& reason) {
    const std::string path = std::string("assets/formulas/") + name + ".fml";
    std::ifstream f(utf8PathLocal(path), std::ios::binary);
    if (!f) {
        reason = "cannot open " + path;
        return false;
    }
    std::ostringstream ss;
    ss << f.rdbuf();
    text = ss.str();
    if (text.size() > 1024 * 1024) {
        reason = path + " is larger than 1 MB";
        return false;
    }
    return true;
}

// ---- 標準ライブラリ（assets/formulas/lib/std.fml）---------------------------------
// C++ に焼き込まず、実行中に直せるファイルにしてある。式を起こすたびに更新時刻と大きさを
// 見て、変わっていれば読み直す（同じなら前に読んだものを使う）。壊れていたら前に読めた
// 中身のまま続け、理由を警告に出す（一度も読めていなければライブラリは空 = ライブラリの
// 関数を使う式は「知らない関数」になる）。読み手を差し替えている（テスト）ときは毎回読む。
// FuncDef を指す表は、使う間 shared_ptr で中身を握っておく（読み直しで消えないように）。
constexpr const char* kStdLibraryName = "lib/std";

std::uint64_t fileStamp(const std::string& path) {
    std::error_code ec;
    const auto t = std::filesystem::last_write_time(utf8PathLocal(path), ec);
    if (ec) return 0;
    const auto size = std::filesystem::file_size(utf8PathLocal(path), ec);
    if (ec) return 0;
    const std::uint64_t ticks = std::uint64_t(t.time_since_epoch().count());
    return (ticks * 1099511628211ull) ^ (std::uint64_t(size) + 0x9E3779B97F4A7C15ull);
}

std::string moduleFilePath(const std::string& name) {
    return std::string("assets/formulas/") + name + ".fml";
}

struct LibSnapshot {
    std::vector<FuncDef> defs;
    std::map<std::string, const FuncDef*> table;
    std::string text;
};

std::mutex& libMutex() {
    static std::mutex m;
    return m;
}
struct LibState {
    std::shared_ptr<const LibSnapshot> good;  // 最後に読めた中身
    std::uint64_t stamp = 0;                  // その時の更新時刻 + 大きさ
    std::string error;                        // 最後に読んだときの問題（空 = 無し）
    std::set<std::string> modulesSeen;        // use で読んだ関数ファイル（更新の見張り）
};
LibState& libState() {
    static LibState s;
    return s;
}

bool parseLibrary(const std::string& text, LibSnapshot& snap, std::string& error) {
    std::vector<Token> tokens;
    Comments comments;
    if (!tokenize(text, tokens, comments, error)) return false;
    Parser parser(tokens, &comments);
    std::vector<Statement> stray;
    if (!parser.statements(stray, &snap.defs)) {
        error = parser.errors.empty() ? parser.error : parser.errors.front();
        return false;
    }
    if (!parser.machines.empty()) {
        error = "line " + std::to_string(parser.machines.front().line) +
                ": the standard library can only have def (no state machine)";
        return false;
    }
    if (!stray.empty()) {
        error = "line " + std::to_string(stray.front().line) +
                ": the standard library can only have def";
        return false;
    }
    for (FuncDef& f : snap.defs) f.library = true;
    if (!collectFuncs(snap.defs, snap.table, error)) return false;
    snap.text = text;
    return true;
}

std::shared_ptr<const LibSnapshot> loadLibrary(std::string& warning) {
    std::lock_guard<std::mutex> lk(libMutex());
    LibState& st = libState();
    const FormulaModuleResolver& r = moduleResolver();
    std::uint64_t stamp = 0;
    if (!r) {
        stamp = fileStamp(moduleFilePath(kStdLibraryName));
        if (stamp != 0 && st.good && stamp == st.stamp) {
            if (!st.error.empty()) warning = st.error;
            return st.good;
        }
    }
    std::string text, reason;
    const bool read = r ? r(kStdLibraryName, text, reason)
                        : readModuleFile(kStdLibraryName, text, reason);
    auto snap = std::make_shared<LibSnapshot>();
    std::string err;
    if (!read) err = "cannot read " + moduleFilePath(kStdLibraryName) + " (" + reason + ")";
    else if (!parseLibrary(text, *snap, err)) err = moduleFilePath(kStdLibraryName) + ": " + err;
    st.stamp = stamp;
    if (!err.empty()) {
        st.error = "the standard library is not loaded: " + err +
                   (st.good ? " - using the last good version" : "");
        warning = st.error;
        if (st.good) return st.good;
        return std::make_shared<LibSnapshot>();  // 空のライブラリ
    }
    st.error.clear();
    if (!r) st.good = snap;
    return snap;
}

// use のファイルの定数の参照を "@名前.定数" に付け替える（ファイルの定数どうしだけ）。
void renameModuleConsts(Expr& e, const ModuleDef& m) {
    if (e.kind == Expr::Name && m.constNames.count(e.name)) e.name = "@" + m.name + "." + e.name;
    for (auto& a : e.args) renameModuleConsts(*a, m);
}

bool parseModuleText(const std::string& name, const std::string& text, ModuleDef& m,
                     std::string& error);

// use "名前" のファイルを読んで、def と名前付きの定数に分ける。
bool loadModule(const std::string& name, ModuleDef& m, std::string& error) {
    if (!moduleNameOk(name)) {
        error = "\"" + name + "\" is not a library name (letters, digits, _ and - with / between "
                "folders, e.g. use \"lib/kinematics\")";
        return false;
    }
    {
        std::lock_guard<std::mutex> lk(libMutex());
        libState().modulesSeen.insert(name);  // 更新の見張り（formulaFilesStamp）に入れる
    }
    std::string text, reason;
    const FormulaModuleResolver& r = moduleResolver();
    const bool ok = r ? r(name, text, reason) : readModuleFile(name, text, reason);
    if (!ok) {
        error = "cannot read the library \"" + name + "\" (" + reason + ")";
        return false;
    }
    return parseModuleText(name, text, m, error);
}

// 関数ファイルのテキストを def と名前付きの定数に分ける（読み込みと、書く前の検査が使う）。
bool parseModuleText(const std::string& name, const std::string& text, ModuleDef& m,
                     std::string& error) {
    m.name = name;
    const std::string in = "in \"" + name + "\": ";
    std::vector<Token> tokens;
    Comments comments;
    if (!tokenize(text, tokens, comments, error)) {
        error = in + error;
        return false;
    }
    Parser parser(tokens, &comments);
    std::vector<Statement> stmts;
    if (!parser.statements(stmts, &m.defs)) {
        std::vector<std::string> all = parser.errors;
        if (!parser.error.empty()) all.push_back(parser.error);
        error = in + (all.empty() ? std::string("cannot be read") : all.front());
        return false;
    }
    for (const auto& u : parser.uses) {
        if (u.name == kStdLibraryName || u.name == name) {
            error = in + where(u.line, u.col) + ": \"" + u.name + "\" cannot be used here (the standard "
                    "library is always available, and a file does not use itself)";
            return false;
        }
        m.uses.push_back(ModuleDef::Use{u.name, u.line, u.col});
    }
    if (!parser.machines.empty()) {
        error = in + "line " + std::to_string(parser.machines.front().line) +
                ": a library file cannot have a state machine";
        return false;
    }
    // 一番外は名前付きの定数だけ（変わる値や出力は書けない = どの式から読んでも同じ意味）。
    ConstVars cv;
    for (const Statement& st : stmts) {
        if (!st.multi.empty() || st.isOutput || st.block || st.targetIndex) {
            error = in + "line " + std::to_string(st.line) + ": a library file can only have def and "
                    "named constants (name = number)";
            return false;
        }
        cv[st.target] = st.value.get();
    }
    for (const Statement& st : stmts) {
        double v = 0.0;
        if (!constValue(*st.value, v, &cv)) {
            error = in + "line " + std::to_string(st.line) + ": \"" + st.target +
                    "\" is not a constant (a library file can only have def and named constants)";
            return false;
        }
        m.constNames.insert(st.target);
    }
    m.consts = std::move(stmts);
    for (FuncDef& f : m.defs) f.module = name;
    std::map<std::string, const FuncDef*> own;
    if (!collectFuncs(m.defs, own, error)) {
        error = in + error;
        return false;
    }
    return true;
}

}  // namespace

void setFormulaModuleResolver(FormulaModuleResolver resolver) {
    moduleResolver() = std::move(resolver);
}

bool formulaReadLibraryFile(const std::string& name, std::string& text, std::string& reason) {
    return readModuleFile(name, text, reason);
}

bool formulaLibraryNameOk(const std::string& name) { return moduleNameOk(name); }

std::string formulaLibraryPath(const std::string& name) { return moduleFilePath(name); }

bool formulaCheckLibraryText(const std::string& name, const std::string& text, std::string& error,
                             int* functions) {
    if (!moduleNameOk(name)) {
        error = "\"" + name + "\" is not a library name";
        return false;
    }
    if (name == kStdLibraryName) {
        LibSnapshot snap;
        if (!parseLibrary(text, snap, error)) return false;
        if (functions) *functions = int(snap.defs.size());
        return true;
    }
    ModuleDef m;
    if (!parseModuleText(name, text, m, error)) return false;
    if (functions) *functions = int(m.defs.size());
    return true;
}

std::string formulaLibraryText() {
    std::string warning;
    return loadLibrary(warning)->text;
}

std::string formulaLibraryStatus() {
    std::string warning;
    loadLibrary(warning);
    return warning;
}

std::uint64_t formulaFilesStamp() {
    std::set<std::string> names;
    {
        std::lock_guard<std::mutex> lk(libMutex());
        names = libState().modulesSeen;
    }
    names.insert(kStdLibraryName);
    std::uint64_t h = 1469598103934665603ull;
    for (const auto& n : names) {
        h = (h ^ fileStamp(moduleFilePath(n))) * 1099511628211ull;
    }
    return h;
}

bool formulaFromText(const std::string& text, const std::string& name, FormulaGraphDesc& out,
                     std::string& error, std::vector<std::string>* warnings) {
    std::vector<Token> tokens;
    Comments comments;
    if (!tokenize(text, tokens, comments, error)) return false;
    std::vector<Statement> parsed;
    std::vector<FuncDef> defs;
    Parser parser(tokens, &comments);
    if (!parser.statements(parsed, &defs)) {
        std::vector<std::string> all = parser.errors;
        if (!parser.error.empty()) all.push_back(parser.error);
        error.clear();
        for (const auto& e : all) error += (error.empty() ? "" : "\n") + e;
        return false;
    }
    // 状態機械を普通の文に開く（machine の名前・M:状態 の参照）。
    if (!desugarMachines(parser.machines, parsed, error)) return false;
    // 関数: 標準ライブラリ（formulaLibraryText）+ この式の def。呼び出しを平らに開く。
    // 見える関数 = この式の def + ライブラリ。ただし、この式が同じ名前を def で書く・
    // 一番外の変数として代入するなら利用者の方が勝つ（ライブラリに後から関数を足しても、
    // 既存の式の rpm = … のような変数が壊れない）。
    std::string libWarning;
    const std::shared_ptr<const LibSnapshot> lib = loadLibrary(libWarning);  // 使う間握る
    std::map<std::string, const FuncDef*> libTable = lib->table, userFuncs;
    if (!collectFuncs(defs, userFuncs, error)) return false;
    if (!libWarning.empty() && warnings) warnings->push_back(libWarning);
    std::set<std::string> topNames;
    for (const Statement& st : parsed) {
        if (st.multi.empty()) topNames.insert(st.target);
        for (const Target& tg : st.multi) topNames.insert(tg.name);
    }
    // use で読む関数ファイル（assets/formulas/<名前>.fml）。
    std::map<std::string, ModuleDef> modules;
    std::vector<Statement> stmts;
    {
        std::vector<std::string> useErrors;
        for (const auto& u : parser.uses) {
            if (modules.count(u.name)) continue;
            ModuleDef m;
            std::string err;
            if (!loadModule(u.name, m, err)) {
                useErrors.push_back(where(u.line, u.col) + ": " + err);
                continue;
            }
            modules.emplace(u.name, std::move(m));
        }
        // 関数ファイルの use（ファイルからファイルを読む）。この式から見えるのは、この式が
        // use で書いたファイルの関数だけ（direct）。
        std::set<std::string> direct;
        for (const auto& mv : modules) direct.insert(mv.first);
        for (std::vector<std::string> todo(direct.begin(), direct.end()); !todo.empty();) {
            const std::string from = todo.back();
            todo.pop_back();
            const std::vector<ModuleDef::Use> uses = modules.at(from).uses;
            for (const auto& u : uses) {
                if (modules.count(u.name)) continue;
                ModuleDef m;
                std::string err;
                if (!loadModule(u.name, m, err)) {
                    useErrors.push_back("line 1: in \"" + from + "\": " + where(u.line, u.col) + ": " + err);
                    continue;
                }
                modules.emplace(u.name, std::move(m));
                todo.push_back(u.name);
            }
        }
        // 見える関数の衝突: 2 つのファイル・ファイルとこの式の def で同じ名前は不可。
        std::map<std::string, std::string> owner;
        for (const auto& kv : userFuncs) owner[kv.first] = "this formula";
        for (auto& mv : modules) {
            for (const FuncDef& f : mv.second.defs) {
                if (!direct.count(mv.first)) break;
                const auto o = owner.find(f.name);
                if (o != owner.end()) {
                    useErrors.push_back("function \"" + f.name + "\" is defined in both \"" + mv.first +
                                        "\" and " + (o->second == "this formula" ? o->second
                                                                                  : "\"" + o->second + "\""));
                    continue;
                }
                owner[f.name] = mv.first;
            }
            // 本体から見える関数 = 同じファイル + そのファイルの use + 標準ライブラリ（この順に勝つ）。
            for (const FuncDef& f : mv.second.defs) mv.second.table[f.name] = &f;
            for (const auto& u : mv.second.uses) {
                const auto used = modules.find(u.name);
                if (used == modules.end()) continue;
                for (const FuncDef& f : used->second.defs) mv.second.table.insert({f.name, &f});
            }
            for (const auto& kv : libTable) mv.second.table.insert(kv);
        }
        if (!useErrors.empty()) {
            error.clear();
            for (const auto& e : useErrors) error += (error.empty() ? "" : "\n") + e;
            return false;
        }
        // ファイルの名前付きの定数は "@lib/x.名前" の変数（同じファイルの定数だけを参照できる）。
        for (const auto& mv : modules) {
            for (const Statement& c : mv.second.consts) {
                Statement st;
                st.target = "@" + mv.first + "." + c.target;
                st.value = clone(*c.value);
                st.line = c.line;
                st.ctx = " (in \"" + mv.first + "\")";
                st.note = c.note;
                renameModuleConsts(*st.value, mv.second);
                stmts.push_back(std::move(st));
            }
        }
    }
    std::map<std::string, const FuncDef*> funcTable = userFuncs;
    for (const auto& u : parser.uses) {
        for (const FuncDef& f : modules.at(u.name).defs) funcTable.insert({f.name, &f});
    }
    for (const auto& kv : libTable) {
        if (!funcTable.count(kv.first) && !topNames.count(kv.first)) funcTable.insert(kv);
    }
    std::vector<FormulaGroupDesc> groups;
    Expander expander(funcTable, libTable, stmts, groups);
    expander.modules = &modules;
    // 添字と集計関数のための一番外の名前付きの定数（数に畳んだもの）と列の長さ。
    std::vector<ExprP> constStore;
    ConstVars topConsts;
    {
        ConstVars parsedTop;
        for (const Statement& st : parsed) {
            if (!st.block && st.multi.empty() && !st.targetIndex && st.value && !st.isOutput) {
                parsedTop[st.target] = st.value.get();
                if (st.value->kind == Expr::List) expander.listLens[st.target] = st.value->args.size();
            }
        }
        for (const auto& kv : parsedTop) {
            double v = 0.0;
            if (constValue(*kv.second, v, &parsedTop, 0)) {
                constStore.push_back(Expander::mkNum(v, 0));
                topConsts[kv.first] = constStore.back().get();
            }
        }
    }
    expander.topConsts = &topConsts;
    std::vector<std::string> expandErrors;
    for (Statement& st : parsed) {
        if (!expander.top(st)) {  // 文ごとに集めて続ける
            expandErrors.push_back(expander.error);
            expander.error.clear();
            expander.stack.clear();
            expander.gates.clear();
            if (expandErrors.size() >= 20) break;
        }
    }
    if (!expandErrors.empty()) {
        error.clear();
        for (const auto& e : expandErrors) error += (error.empty() ? "" : "\n") + e;
        return false;
    }
    if (!gateStatements(stmts, error)) return false;
    // 変数（左辺の名前）を先に集める = 後で代入するものも参照できる。
    std::set<std::string> vars;
    std::set<std::string> outputs;
    std::map<std::string, int> assignedAt;
    for (const Statement& st : stmts) {
        if (st.isOutput) {
            if (!outputs.insert(st.target).second) {
                error = "line " + std::to_string(st.line) + ": output \"" + st.target +
                        "\" is written twice";
                return false;
            }
            continue;
        }
        const auto fit = funcTable.find(st.target);
        if (fit != funcTable.end() && !fit->second->library) {  // この式の def か use の関数
            error = "line " + std::to_string(st.line) + ": \"" + st.target +
                    "\" is a function and cannot be assigned";
            return false;
        }
        if (assignedAt.count(st.target)) {
            error = "line " + std::to_string(st.line) + ": \"" + st.target +
                    "\" is assigned twice (first on line " +
                    std::to_string(assignedAt[st.target]) + ")";
            return false;
        }
        assignedAt[st.target] = st.line;
        vars.insert(st.target);
    }

    FormulaGraphDesc g;
    g.name = name;
    Builder b(g, vars);
    ConstVars constVars;
    for (const Statement& st : stmts) {
        if (!st.isOutput) constVars[st.target] = st.value.get();
    }
    b.constVars = &constVars;
    // 関数の本体から読んだ一番外の名前は、名前付きの定数でなければならない（信号や
    // 変わる値は引数で渡す = 関数が何を読むかを呼び出しの行で見えるようにする）。
    for (const auto& gu : expander.globals) {
        double cv = 0.0;
        const auto it = constVars.find(gu.name);
        if (it == constVars.end() || gu.name.find('#') != std::string::npos) {
            std::vector<std::string> cands = gu.locals;
            for (const auto& kv : constVars) {
                double v = 0.0;
                if (constValue(*kv.second, v, &constVars)) cands.push_back(kv.first);
            }
            error = where(gu.line, gu.col) + gu.ctx + ": function " + gu.func + " reads \"" + gu.name +
                    "\", which is not a parameter, a local variable or a named constant" +
                    didYouMean(gu.name, cands);
            return false;
        }
        if (!constValue(*it->second, cv, &constVars)) {
            error = where(gu.line, gu.col) + gu.ctx + ": function " + gu.func + " reads \"" + gu.name +
                    "\", which is not a named constant - pass it as an argument";
            return false;
        }
    }
    std::map<std::string, std::string> constNotes;
    for (const Statement& st : stmts) {
        if (!st.isOutput && !st.note.empty() && st.target.find('#') == std::string::npos) {
            constNotes[st.target] = st.note;
        }
    }
    b.constNotes = &constNotes;
    std::map<std::string, Value> varValue;
    std::set<std::string> listVars;  // 列 [..] の名前付きの定数（ブロックの係数にだけ使う）
    for (const Statement& st : stmts) {
        Value v;
        b.group = st.group;
        b.ctx = st.ctx;
        b.section = st.section;
        b.line = st.line;
        const int firstNew = b.next;
        if (!st.isOutput && st.value->kind == Expr::List) {
            listVars.insert(st.target);
            continue;
        }
        if (!b.emit(*st.value, v)) {
            error = b.error;
            return false;
        }
        if (st.isOutput) {
            const int o = b.node("out", st.target);
            g.nodes.back().note = st.note;
            b.wire(v, o, 0, st.line);
        } else {
            varValue[st.target] = v;
            // この文で作った値のノード（か、入力に付けた別名）に変数の名前とコメントを付ける。
            if (!v.isConst && v.var.empty() && v.node > 0) {
                FormulaNodeDesc& n = g.nodes[std::size_t(v.node - 1)];
                const std::string shown = shownName(st.target);
                const bool alias = n.kind == "in" && st.target.find('#') == std::string::npos;
                if ((alias || (n.kind != "in" && v.node >= firstNew)) && n.label.empty() && !shown.empty()) {
                    n.label = shown;
                    if (n.note.empty()) n.note = st.note;
                }
            }
        }
    }
    // 変数の参照をつなぐ（別名 a = b は辿る。辿って輪になるのは代数ループ）。
    std::set<std::string> used;
    for (const auto& pnd : b.pending) {
        std::string cur = pnd.var;
        std::set<std::string> seen;
        Value v = varValue[cur];
        used.insert(cur);
        while (true) {
            if (listVars.count(cur)) {
                error = "line " + std::to_string(pnd.line) + ": \"" + pnd.var +
                        "\" is a list [...] - a list can only be a parameter of poly, lookup2, tf, dtf or ss";
                return false;
            }
            if (v.var.empty()) break;
            if (!seen.insert(cur).second) {
                error = "line " + std::to_string(pnd.line) + ": \"" + pnd.var +
                        "\" is defined in terms of itself (algebraic loop)";
                return false;
            }
            cur = v.var;
            used.insert(cur);
            v = varValue[cur];
        }
        const int from = v.isConst ? b.constNode(v.number, v.constName) : v.node;
        g.wires.push_back(FormulaWireDesc{from, 0, pnd.to, pnd.port});
    }
    if (warnings) {
        // 語の繰り返しで作った名前（p{i} → p1 … p6）は、どれか 1 つを使っていれば知らせない
        std::set<std::string> usedLoops;
        for (const auto& kv : comments.loopNames) {
            if (used.count(kv.first)) usedLoops.insert(kv.second);
        }
        for (const auto& kv : assignedAt) {
            const auto loop = comments.loopNames.find(kv.first);
            if (loop != comments.loopNames.end() && usedLoops.count(loop->second)) continue;
            double cv = 0.0;
            const Expr* ex = constVars[kv.first];
            if (ex && constValue(*ex, cv, &constVars)) continue;  // 名前付きの定数
            if (kv.first.find('#') != std::string::npos) continue;  // 関数の中（展開した名前）
            if (kv.first.find('@') != std::string::npos) continue;  // use のファイルの定数
            if (listVars.count(kv.first)) continue;                  // 列の定数（係数に使う）
            if (kv.first.find('[') != std::string::npos) continue;   // 列の要素・添字つきの名前
            if (!used.count(kv.first)) {
                warnings->push_back("line " + std::to_string(kv.second) + ": \"" + kv.first +
                                    "\" is assigned but never used");
            }
        }
    }
    // 代入していない素の名前は入力として読む（制御器が知らない名前なら 0）。代入した
    // 変数に近い名前なら打ち間違いの見込みが高いので知らせる。
    if (warnings) {
        std::vector<std::string> cands;
        for (const auto& kv : assignedAt) cands.push_back(kv.first);
        for (const auto& kv : userFuncs) cands.push_back(kv.first);
        for (const auto& kv : b.inputAt) {
            const std::string& nm = kv.first;
            // 信号名（joint:… など）は制御器が確かめる。短い名前（a, u, k1）は入力として
            // 書くことが多く、近い名前もたくさんあるので言わない。
            if (!plainIdent(nm) || nm.size() < 4) continue;
            std::vector<std::string> near;
            for (const auto& c : cands) {
                if (c.size() >= 4) near.push_back(c);
            }
            const std::string dym = didYouMean(nm, near);
            if (dym.empty()) continue;
            warnings->push_back(where(kv.second.first, kv.second.second) + ": \"" + nm +
                                "\" is never assigned, so it is read as an input" + dym);
        }
    }
    if (outputs.empty() && warnings) {
        warnings->push_back("the formula has no outputs (write 'out name = ...' or a signal "
                            "name such as joint:arm.target = ...)");
    }
    // 呼び出しの境目: 引数と出力がどのノードの値か（ノードエディタが呼び出しを箱にして、
    // 箱へ入る線・出る線を引くのに使う）。変数の別名は辿る。定数の引数は定数のノード
    // （使われていなければ -1）。
    auto valueNode = [&](const std::string& name) -> int {
        auto it = varValue.find(name);
        std::set<std::string> seen;
        while (it != varValue.end() && !it->second.var.empty() && seen.insert(it->first).second) {
            it = varValue.find(it->second.var);
        }
        if (it == varValue.end()) return -1;
        if (it->second.isConst) {
            const auto c = b.consts.find(std::make_pair(it->second.number, it->second.constName));
            return c == b.consts.end() ? -1 : c->second;
        }
        return it->second.node;
    };
    for (FormulaGroupDesc& gd : groups) {
        for (const std::string& pn : gd.params) gd.paramNodes.push_back(valueNode(gd.id + "." + pn));
        for (const std::string& on : gd.outputs) gd.outputNodes.push_back(valueNode(gd.id + "." + on));
    }
    g.groups = std::move(groups);
    layout(g);

    // 実行できるか（循環・接続）をここで確かめる。入出力は書いたとおり。
    std::vector<std::string> ins, outs;
    for (const auto& n : g.nodes) {
        if (n.kind == "in") ins.push_back(n.name);
        if (n.kind == "out") outs.push_back(n.name);
    }
    std::vector<std::string> errors, warns;
    if (!FormulaProgram::compile(g, ins, outs, errors, warns)) {
        error = errors.empty() ? "the formula cannot be compiled" : errors.front();
        return false;
    }
    if (warnings) warnings->insert(warnings->end(), warns.begin(), warns.end());
    out = std::move(g);
    return true;
}

std::vector<std::string> formulaBuiltinFunctions() {
    std::vector<std::string> out;
    for (const FuncInfo& f : funcTable()) out.push_back(f.name);
    return out;
}

std::string formulaToText(const FormulaGraphDesc& graph) {
    std::map<int, const FormulaNodeDesc*> byId;
    for (const auto& n : graph.nodes) {
        if (formulaKind(n.kind)) byId[n.id] = &n;
    }
    // (to, port) → from。同じ入力に 2 本あれば最初の 1 本（compile と同じ）。
    std::map<std::pair<int, int>, int> src;
    std::map<int, int> uses;
    std::map<int, bool> feedsBreaker;
    for (const auto& w : graph.wires) {
        if (!byId.count(w.from) || !byId.count(w.to) || w.fromPort != 0) continue;
        const auto key = std::make_pair(w.to, w.port);
        if (src.count(key)) continue;
        src[key] = w.from;
        ++uses[w.from];
        if (formulaBreaksFeedback(byId[w.to]->kind)) feedsBreaker[w.from] = true;
    }
    // 変数名（入力名と重ならないように）。
    std::set<std::string> taken;
    for (const auto& kv : byId) {
        if (kv.second->kind == "in" || kv.second->kind == "out") taken.insert(kv.second->name);
    }
    std::map<int, std::string> varName;
    // 名前（label）を付けたノードはその名前の変数にする（重なったら番号を足す）。
    auto labelled = [&](const FormulaNodeDesc& n) {
        return plainIdent(n.label) && !reserved(n.label) && n.kind != "in" && n.kind != "out";
    };
    auto nameOf = [&](int id) {
        auto it = varName.find(id);
        if (it != varName.end()) return it->second;
        std::string n = labelled(*byId[id]) ? byId[id]->label : "v" + std::to_string(id);
        if (taken.count(n)) n += "_" + std::to_string(id);
        while (taken.count(n)) n += "_";
        taken.insert(n);
        return varName[id] = n;
    };
    // 変数にするノード: 2 回以上使う・delay / integrate の入力になる（後から
    // 参照される）・どこにも使われない（文として残す）。in / const / time / dt
    // は式の中に直接書く。
    auto inlineLeaf = [&](const FormulaNodeDesc& n) {
        return n.kind == "in" || n.kind == "const" || n.kind == "time" || n.kind == "dt";
    };
    // 式へ埋め込む深さの上限。1 回だけ使う値は式の中へ埋め込むが、直列に長い鎖（XML に
    // 手で書いた数千ノード）や循環（壊れたグラフ。文書としては読める）をそのまま辿ると、
    // 下の exprOf の再帰がスタックを使い切ってプロセスごと落ちる（/scene が毎回ここを通る）。
    // 上限に達した所は変数に切る（forced）。その文は下の文のループか、その後で足す。
    // 読み手（Parser::kMaxNest = 400）は 1 段の埋め込みで入れ子を 2〜3 数えるので、
    // ここで切った式は必ず読み戻せる（64 × 3 < 400）。
    constexpr int kMaxInlineDepth = 64;
    std::set<int> forced;
    int inlineDepth = 0;
    auto named = [&](int id) {
        const FormulaNodeDesc& n = *byId[id];
        if (labelled(n)) return true;
        if (n.kind == "out" || inlineLeaf(n)) return false;
        return !n.note.empty() || uses[id] != 1 || feedsBreaker[id] || forced.count(id) > 0;
    };

    // 式の文字列と優先順位（括弧を必要なところだけに付けるため）:
    //   -3 = or、-2 = and、-1 = not、0 = 比較、1 = + -、2 = * /、3 = 単項 -、4 = ^、5 = 名前・数・関数
    struct Text {
        std::string s;
        int prec = 5;
    };
    auto paren = [](const Text& t, bool need) { return need ? "(" + t.s + ")" : t.s; };
    std::function<Text(int)> exprOf;
    std::function<Text(int)> body = [&](int id) -> Text {
        const FormulaNodeDesc& n = *byId[id];
        const FormulaKindInfo* info = formulaKind(n.kind);
        auto arg = [&](int port) {
            const auto it = src.find(std::make_pair(id, port));
            return it == src.end() ? Text{"0", 5} : exprOf(it->second);
        };
        if (n.kind == "in") return Text{nameToken(n.name), 5};
        if (n.kind == "const") {
            const double v = n.params.empty() ? 0.0 : n.params[0];
            return Text{fmtNumber(v), v < 0.0 ? 3 : 5};
        }
        if (n.kind == "time") return Text{"time", 5};
        if (n.kind == "dt") return Text{"dt", 5};
        struct Infix {
            const char* op;
            int prec;
        };
        static const std::map<std::string, Infix> infix = {
            {"add", {" + ", 1}}, {"sub", {" - ", 1}}, {"mul", {" * ", 2}},
            {"div", {" / ", 2}}, {"gt", {" > ", 0}},  {"lt", {" < ", 0}},
            {"ge", {" >= ", 0}}, {"le", {" <= ", 0}}, {"eq", {" == ", 0}},
            {"ne", {" != ", 0}}, {"and", {" and ", -2}}, {"or", {" or ", -3}},
            {"pow", {" ^ ", 4}}};
        const auto op = infix.find(n.kind);
        if (op != infix.end()) {
            const int pr = op->second.prec;
            const Text l = arg(0), r = arg(1);
            bool needL = l.prec < pr, needR = r.prec < pr;
            if (pr == 4) {  // べきは右結合: 左のべき・単項 - は括弧、右は単項 - まで可
                needL = l.prec <= 4;
                needR = r.prec < 3;
            } else if (pr == 0) {  // 比較は連ねられない
                needL = l.prec <= 0;
                needR = r.prec <= 0;
            } else {
                // 右が同じ優先順位なら括弧を残す: a - (b + c)、a / (b * c) は意味が変わり、
                // a + (b - c)、a * (b / c) も浮動小数点では a + b - c と丸めの順が違う
                // （以前は + と * の右を外していて、読み戻すと末尾の桁がずれた）。
                needR = r.prec <= pr;
            }
            return Text{paren(l, needL) + op->second.op + paren(r, needR), pr};
        }
        if (n.kind == "neg") {
            const Text a0 = arg(0);
            return Text{"-" + paren(a0, a0.prec < 4), 3};
        }
        if (n.kind == "not") {
            const Text a0 = arg(0);
            return Text{"not " + paren(a0, a0.prec < -1), -1};
        }
        const FuncInfo* f = funcForKind(n.kind);
        if (info->shape) {  // 列の係数: kind(入力…, [列], …, 数)
            std::vector<std::vector<double>> lists;
            std::vector<double> numbers;
            std::string why;
            if (formulaShapeSplit(info->shape, n.params, lists, numbers, why)) {
                std::string s = std::string(f ? f->name : n.kind.c_str()) + "(";
                for (int i = 0; i < info->inputs; ++i) s += (i ? ", " : "") + arg(i).s;
                std::size_t li = 0, ni = 0;
                for (const char* c = info->shape; *c; ++c) {
                    s += ", ";
                    if (*c == 'L') {
                        s += "[";
                        const auto& l = lists[li++];
                        for (std::size_t k = 0; k < l.size(); ++k) s += (k ? ", " : "") + fmtNumber(l[k]);
                        s += "]";
                    } else {
                        s += fmtNumber(numbers[ni++]);
                    }
                }
                return Text{s + ")", 5};
            }
        }
        std::string s = std::string(f ? f->name : n.kind.c_str()) + "(";
        for (int i = 0; i < info->inputs; ++i) s += (i ? ", " : "") + arg(i).s;
        // 係数（params）。curve は全部、それ以外は表の最大数まで。
        const std::size_t maxP = f && f->maxParams >= 0 ? std::size_t(f->maxParams)
                                                        : n.params.size();
        for (std::size_t i = 0; i < n.params.size() && i < maxP; ++i) {
            s += (info->inputs > 0 || i ? ", " : "") + fmtNumber(n.params[i]);
        }
        return Text{s + ")", 5};
    };
    exprOf = [&](int id) -> Text {
        if (named(id)) return Text{nameOf(id), 5};
        if (inlineLeaf(*byId[id])) return body(id);  // 葉はそれ以上辿らない
        if (inlineDepth >= kMaxInlineDepth) {
            forced.insert(id);
            return Text{nameOf(id), 5};
        }
        ++inlineDepth;
        Text t = body(id);
        --inlineDepth;
        return t;
    };

    // 文の順: compile と同じ整列（delay / integrate へ入る線は数えない）。
    std::map<int, int> indeg;
    std::map<int, std::vector<int>> succ;
    for (const auto& kv : byId) indeg[kv.first] = 0;
    for (const auto& kv : src) {
        if (formulaBreaksFeedback(byId[kv.first.first]->kind)) continue;
        ++indeg[kv.first.first];
        succ[kv.second].push_back(kv.first.first);
    }
    std::vector<int> ready, order;
    for (const auto& kv : indeg) {
        if (kv.second == 0) ready.push_back(kv.first);
    }
    while (!ready.empty()) {
        std::sort(ready.begin(), ready.end());
        const int id = ready.front();
        ready.erase(ready.begin());
        order.push_back(id);
        for (int s : succ[id]) {
            if (--indeg[s] == 0) ready.push_back(s);
        }
    }
    for (const auto& kv : indeg) {  // 循環で残ったもの（壊れたグラフ）も落とさない
        if (std::find(order.begin(), order.end(), kv.first) == order.end()) {
            order.push_back(kv.first);
        }
    }

    // コメント（note）は文の右に。
    const auto noteText = [](const FormulaNodeDesc& n) {
        std::string s = n.note;
        std::replace(s.begin(), s.end(), '\n', ' ');
        std::replace(s.begin(), s.end(), '\r', ' ');
        return s.empty() ? s : "  # " + s;
    };
    std::ostringstream o;
    std::set<int> written;  // 変数の文を書いたノード
    o << "# " << (graph.name.empty() ? std::string("formula") : graph.name) << "\n";
    for (int id : order) {
        const FormulaNodeDesc& n = *byId[id];
        if (n.kind == "out") {
            const auto it = src.find(std::make_pair(id, 0));
            const std::string rhs = it == src.end() ? "0" : exprOf(it->second).s;
            const std::string lhs = plainIdent(n.name) && !reserved(n.name)
                                        ? "out " + n.name
                                        : nameToken(n.name);
            o << lhs << " = " << rhs << noteText(n) << "\n";
        } else if (named(id)) {
            written.insert(id);
            o << nameOf(id) << " = " << body(id).s << noteText(n) << "\n";
        }
    }
    // 埋め込みの上限で変数に切った値のうち、上のループが通り過ぎた後に切られたもの
    // （書いている間にも増える）。文の順は意味を変えない（名前で結ぶ）。
    for (;;) {
        int next = -1;
        for (int id : forced) {
            if (!written.count(id)) {
                next = id;
                break;
            }
        }
        if (next < 0) break;
        written.insert(next);
        o << nameOf(next) << " = " << body(next).s << "\n";
    }
    return o.str();
}

}  // namespace formula
}  // namespace wizengine
