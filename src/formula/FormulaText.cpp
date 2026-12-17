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

struct Lexer {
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

    static bool identStart(char c) {
        return std::isalpha(static_cast<unsigned char>(c)) || c == '_';
    }
    static bool identChar(char c) {
        return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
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
                while (i < s.size() && s[i] != '\n') ++i;
                continue;
            }
            if (std::isdigit(static_cast<unsigned char>(c)) ||
                (c == '.' && i + 1 < s.size() &&
                 std::isdigit(static_cast<unsigned char>(s[i + 1])))) {
                const char* begin = s.c_str() + i;
                char* end = nullptr;
                const double v = std::strtod(begin, &end);
                i += std::size_t(end - begin);
                out.push_back(Token{Tok::Number, "", v, line, col});
                continue;
            }
            if (identStart(c)) {
                const std::size_t b = i;
                while (i < s.size() && identChar(s[i])) ++i;
                // 名前の直後に : が来たら信号名（"joint:arm.angle"）。: と . を含む
                // 続きまで 1 語として読む（- は引き算と区別できないので " " で囲む）。
                if (i < s.size() && s[i] == ':') {
                    while (i < s.size() && (identChar(s[i]) || s[i] == ':' || s[i] == '.')) ++i;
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
            if (std::string("+-*/^(),=<>").find(c) != std::string::npos) {
                out.push_back(Token{Tok::Op, std::string(1, c), 0.0, line, col});
                ++i;
                continue;
            }
            error = where(line, col) + ": unexpected character '" + std::string(1, c) + "'";
            return false;
        }
        out.push_back(Token{Tok::Newline, "", 0.0, line, colOf(i)});
        out.push_back(Token{Tok::End, "", 0.0, line, colOf(i)});
        return true;
    }
};

// ---- 構文木 -------------------------------------------------------------------
struct Expr {
    // UCall = ユーザー定義関数（def）の呼び出し。展開（Expander）で消える。
    enum Kind { Num, Name, Input, Call, UCall } kind = Num;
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

// 代入の左辺 1 つ（a, b = f(...) の各項）。"_" は捨てる。
struct Target {
    bool isOutput = false;
    std::string name;
};

struct Statement {
    bool isOutput = false;
    std::string target;  // 変数名 or 出力名
    ExprP value;
    int line = 1;
    std::vector<Target> multi;  // a, b = f(...)（2 つ以上の左辺）。空なら target
    // 展開で付く: どの関数呼び出しから来た文か（"cyl#3/wrap#7"、空 = 一番外）と、
    // エラーに添える文脈（" (in cyl, called from line 12)"）。
    std::string group;
    std::string ctx;
};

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
    std::map<std::string, const FuncDef*> table;  // 本体から見える関数（同じファイル + 標準ライブラリ）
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

    explicit Parser(const std::vector<Token>& tokens) : t(tokens) {}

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

    // エラーの後の立て直し: 行の終わりまで（複数行の def なら end の行まで）読み飛ばす。
    void recover() {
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
        } else {
            return fail("expected a name to assign to (e.g. 'u = ...')");
        }
        if (tg.name.empty()) return fail("the name to assign to is empty");
        return true;
    }

    // 文の並び。inFunc = def の本体（end で終わる）。defs は一番外でだけ使う。
    bool statements(std::vector<Statement>& out, std::vector<FuncDef>* defs, bool inFunc = false) {
        while (peek().kind != Tok::End) {
            if (peek().kind == Tok::Newline) {
                ++p;
                continue;
            }
            if (isKeyword("end")) {
                if (inFunc) return true;
                fail("'end' without 'def'");
                if (!record()) return false;
                continue;
            }
            if (isKeyword("use")) {
                if (inFunc || !defs) return fail("'use' can only be written at the top level");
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
                if (inFunc || !defs) {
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
            if (!inFunc) {  // 一番外の文: エラーでも次の行から読み続ける
                if (!statement(out, false)) {
                    if (!record()) return false;
                }
                continue;
            }
            if (!statement(out, true)) return false;
        }
        if (inFunc) return fail("the function is missing 'end'");
        return errors.empty();
    }

    // 代入の文 1 つ。
    bool statement(std::vector<Statement>& out, bool inFunc) {
        {
            Statement st;
            st.line = peek().line;
            Target first;
            if (!target(first, inFunc)) return false;
            if (isOp(",")) {
                st.multi.push_back(first);
                while (isOp(",")) {
                    ++p;
                    Target more;
                    if (!target(more, inFunc)) return false;
                    st.multi.push_back(more);
                }
            } else {
                if (first.name == "_") return fail("'_' can only be used in 'a, _ = f(...)'");
                st.isOutput = first.isOutput;
                st.target = first.name;
            }
            if (!isOp("=")) {
                return fail("expected '=' after \"" + (st.multi.empty() ? st.target : first.name) +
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
        if (!statements(f.body, nullptr, true)) return false;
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

    ExprP expr() {
        Nest guard(nest);
        if (tooNested()) return nullptr;
        ExprP a = additive();
        if (!a) return nullptr;
        if (isOp(">") || isOp("<")) {
            const std::string op = peek().text;
            ++p;
            ExprP b = additive();
            if (!b) return nullptr;
            return call(op == ">" ? "gt" : "lt", std::move(a), std::move(b));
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
using ConstVars = std::map<std::string, const Expr*>;
bool constValue(const Expr& e, double& out, const ConstVars* vars = nullptr, int depth = 0) {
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
    else return false;
    return std::isfinite(out);
}

// ---- グラフへ起こす ------------------------------------------------------------
struct Value {
    int node = -1;     // 出力元のノード（-1 = まだ = var か定数）
    std::string var;   // 後で決まる変数
    bool isConst = false;
    double number = 0.0;
};

struct Builder {
    FormulaGraphDesc& g;
    std::string error;
    int next = 1;
    std::map<std::string, int> inputs;  // 入力名 → in ノード
    std::map<double, int> consts;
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
        if (kind != "in" && kind != "const" && kind != "time" && kind != "dt") n.group = group;
        g.nodes.push_back(n);
        return n.id;
    }
    int constNode(double v) {
        const auto it = consts.find(v);
        if (it != consts.end()) return it->second;
        return consts[v] = node("const", "", {v});
    }
    void wire(const Value& v, int to, int port, int line) {
        if (!v.var.empty()) {
            pending.push_back(Pending{to, port, v.var, line});
            return;
        }
        const int from = v.isConst ? constNode(v.number) : v.node;
        g.wires.push_back(FormulaWireDesc{from, 0, to, port});
    }

    bool emit(const Expr& e, Value& out) {
        double c = 0.0;
        if (constValue(e, c, constVars)) {
            out = Value{};
            out.isConst = true;
            out.number = c;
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

    bool rewrite(ExprP& e, const Scope& sc) {
        switch (e->kind) {
            case Expr::Num: return true;
            case Expr::Name:
                if (!sc.def) {
                    if (funcs.count(e->name)) {
                        return fail(e->line, e->col, sc.ctx, "\"" + e->name + "\" is a function - write " +
                                                         e->name + "(...)");
                    }
                    return true;
                }
                if (sc.locals.count(e->name)) {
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
                if (sc.def) {
                    return fail(e->line, e->col, sc.ctx, "function " + sc.def->name + " cannot read the signal \"" +
                                                     e->name + "\" - pass it as an argument");
                }
                return true;
            case Expr::Call:
                for (auto& a : e->args) {
                    if (!rewrite(a, sc)) return false;
                }
                return true;
            case Expr::UCall: {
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
        for (const auto& st : f.body) sc.locals.insert(st.target);
        FormulaGroupDesc gd;
        gd.id = gid;
        gd.func = f.name;
        gd.parent = caller.group;
        gd.line = call.line;
        gd.library = f.library;
        gd.module = f.module;
        gd.params = f.params;
        gd.outputs = f.outs;
        groups.push_back(gd);

        stack.push_back(f.name);
        for (std::size_t i = 0; i < f.params.size(); ++i) {
            Statement st;
            st.target = sc.prefix + f.params[i];
            st.value = std::move(call.args[i]);
            st.line = call.line;
            st.group = gid;
            st.ctx = sc.ctx;
            out.push_back(std::move(st));
        }
        for (const auto& b : f.body) {
            Statement st;
            st.target = sc.prefix + b.target;
            st.value = clone(*b.value);
            st.line = b.line;
            st.group = gid;
            st.ctx = sc.ctx;
            if (!rewrite(st.value, sc)) return false;
            out.push_back(std::move(st));
            if (out.size() > statementLimit) {
                return fail(call.line, call.col, caller.ctx, "the functions expand to too many statements");
            }
        }
        stack.pop_back();
        outs.clear();
        for (const auto& o : f.outs) outs.push_back(sc.prefix + o);
        return true;
    }

    // 一番外の文を開く。
    bool top(Statement& st) {
        Scope sc;
        if (st.multi.empty()) {
            if (!rewrite(st.value, sc)) return false;
            out.push_back(std::move(st));
            return true;
        }
        std::vector<std::string> outs;
        if (!expandCall(*st.value, sc, outs)) return false;
        if (outs.size() != st.multi.size()) {
            const auto it = table(sc).find(st.value->name);
            return fail(st.line, "", st.value->name + "() returns " + std::to_string(outs.size()) +
                                         " values (" + joinOuts(*it->second) + "), but " +
                                         std::to_string(st.multi.size()) + " names are on the left");
        }
        for (std::size_t i = 0; i < outs.size(); ++i) {
            const Target& tg = st.multi[i];
            if (tg.name == "_") continue;
            Statement a;
            a.isOutput = tg.isOutput;
            a.target = tg.name;
            a.line = st.line;
            a.value = std::make_unique<Expr>();
            a.value->kind = Expr::Name;
            a.value->name = outs[i];
            a.value->line = st.line;
            out.push_back(std::move(a));
        }
        return true;
    }
};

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
        for (const Statement& st : f.body) {
            if (std::find(f.params.begin(), f.params.end(), st.target) != f.params.end()) {
                error = "line " + std::to_string(st.line) + ": parameter \"" + st.target +
                        "\" of " + f.name + " cannot be assigned";
                return false;
            }
            if (!assigned.insert(st.target).second) {
                error = "line " + std::to_string(st.line) + ": \"" + st.target +
                        "\" is assigned twice in " + f.name;
                return false;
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
    return 34.0 + 18.0 * rows + 8.0 + (withField.count(n.kind) ? 42.0 : 0.0);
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
    if (s.empty() || !Lexer::identStart(s[0])) return false;
    for (char c : s) {
        if (!Lexer::identChar(c)) return false;
    }
    return true;
}
bool plainSignal(const std::string& s) {
    const std::size_t colon = s.find(':');
    if (colon == std::string::npos || colon == 0 || !Lexer::identStart(s[0])) return false;
    for (std::size_t i = 0; i < colon; ++i) {
        if (!Lexer::identChar(s[i])) return false;
    }
    for (std::size_t i = colon; i < s.size(); ++i) {
        const char c = s[i];
        if (!Lexer::identChar(c) && c != ':' && c != '.') return false;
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
    Lexer lex(text);
    if (!lex.run(tokens)) {
        error = lex.error;
        return false;
    }
    Parser parser(tokens);
    std::vector<Statement> stray;
    if (!parser.statements(stray, &snap.defs)) {
        error = parser.errors.empty() ? parser.error : parser.errors.front();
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
    Lexer lex(text);
    if (!lex.run(tokens)) {
        error = in + lex.error;
        return false;
    }
    Parser parser(tokens);
    std::vector<Statement> stmts;
    if (!parser.statements(stmts, &m.defs)) {
        std::vector<std::string> all = parser.errors;
        if (!parser.error.empty()) all.push_back(parser.error);
        error = in + (all.empty() ? std::string("cannot be read") : all.front());
        return false;
    }
    if (!parser.uses.empty()) {
        error = in + where(parser.uses.front().line, parser.uses.front().col) +
                ": a library file cannot use another library";
        return false;
    }
    // 一番外は名前付きの定数だけ（変わる値や出力は書けない = どの式から読んでも同じ意味）。
    ConstVars cv;
    for (const Statement& st : stmts) {
        if (!st.multi.empty() || st.isOutput) {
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
    Lexer lex(text);
    if (!lex.run(tokens)) {
        error = lex.error;
        return false;
    }
    std::vector<Statement> parsed;
    std::vector<FuncDef> defs;
    Parser parser(tokens);
    if (!parser.statements(parsed, &defs)) {
        std::vector<std::string> all = parser.errors;
        if (!parser.error.empty()) all.push_back(parser.error);
        error.clear();
        for (const auto& e : all) error += (error.empty() ? "" : "\n") + e;
        return false;
    }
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
        // 見える関数の衝突: 2 つのファイル・ファイルとこの式の def で同じ名前は不可。
        std::map<std::string, std::string> owner;
        for (const auto& kv : userFuncs) owner[kv.first] = "this formula";
        for (auto& mv : modules) {
            for (const FuncDef& f : mv.second.defs) {
                const auto o = owner.find(f.name);
                if (o != owner.end()) {
                    useErrors.push_back("function \"" + f.name + "\" is defined in both \"" + mv.first +
                                        "\" and " + (o->second == "this formula" ? o->second
                                                                                  : "\"" + o->second + "\""));
                    continue;
                }
                owner[f.name] = mv.first;
            }
            // 本体から見える関数 = 同じファイル + 標準ライブラリ（同じ名前はファイルが勝つ）。
            for (const FuncDef& f : mv.second.defs) mv.second.table[f.name] = &f;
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
                renameModuleConsts(*st.value, mv.second);
                stmts.push_back(std::move(st));
            }
        }
    }
    std::map<std::string, const FuncDef*> funcTable = userFuncs;
    for (const auto& mv : modules) {
        for (const FuncDef& f : mv.second.defs) funcTable.insert({f.name, &f});
    }
    for (const auto& kv : libTable) {
        if (!funcTable.count(kv.first) && !topNames.count(kv.first)) funcTable.insert(kv);
    }
    std::vector<FormulaGroupDesc> groups;
    Expander expander(funcTable, libTable, stmts, groups);
    expander.modules = &modules;
    std::vector<std::string> expandErrors;
    for (Statement& st : parsed) {
        if (!expander.top(st)) {  // 文ごとに集めて続ける
            expandErrors.push_back(expander.error);
            expander.error.clear();
            expander.stack.clear();
            if (expandErrors.size() >= 20) break;
        }
    }
    if (!expandErrors.empty()) {
        error.clear();
        for (const auto& e : expandErrors) error += (error.empty() ? "" : "\n") + e;
        return false;
    }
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
    std::map<std::string, Value> varValue;
    for (const Statement& st : stmts) {
        Value v;
        b.group = st.group;
        b.ctx = st.ctx;
        if (!b.emit(*st.value, v)) {
            error = b.error;
            return false;
        }
        if (st.isOutput) {
            const int o = b.node("out", st.target);
            b.wire(v, o, 0, st.line);
        } else {
            varValue[st.target] = v;
        }
    }
    // 変数の参照をつなぐ（別名 a = b は辿る。辿って輪になるのは代数ループ）。
    std::set<std::string> used;
    for (const auto& pnd : b.pending) {
        std::string cur = pnd.var;
        std::set<std::string> seen;
        Value v = varValue[cur];
        used.insert(cur);
        while (!v.var.empty()) {
            if (!seen.insert(cur).second) {
                error = "line " + std::to_string(pnd.line) + ": \"" + pnd.var +
                        "\" is defined in terms of itself (algebraic loop)";
                return false;
            }
            cur = v.var;
            used.insert(cur);
            v = varValue[cur];
        }
        const int from = v.isConst ? b.constNode(v.number) : v.node;
        g.wires.push_back(FormulaWireDesc{from, 0, pnd.to, pnd.port});
    }
    if (warnings) {
        for (const auto& kv : assignedAt) {
            double cv = 0.0;
            const Expr* ex = constVars[kv.first];
            if (ex && constValue(*ex, cv, &constVars)) continue;  // 名前付きの定数
            if (kv.first.find('#') != std::string::npos) continue;  // 関数の中（展開した名前）
            if (kv.first.find('@') != std::string::npos) continue;  // use のファイルの定数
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
            const auto c = b.consts.find(it->second.number);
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
    auto nameOf = [&](int id) {
        auto it = varName.find(id);
        if (it != varName.end()) return it->second;
        std::string n = "v" + std::to_string(id);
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
        if (n.kind == "out" || inlineLeaf(n)) return false;
        return uses[id] != 1 || feedsBreaker[id] || forced.count(id) > 0;
    };

    // 式の文字列と優先順位（括弧を必要なところだけに付けるため）:
    //   0 = 比較、1 = + -、2 = * /、3 = 単項 -、4 = ^、5 = 名前・数・関数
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
        const FuncInfo* f = funcForKind(n.kind);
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
            o << lhs << " = " << rhs << "\n";
        } else if (named(id)) {
            written.insert(id);
            o << nameOf(id) << " = " << body(id).s << "\n";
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
