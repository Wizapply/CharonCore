#include "formula/Formula.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <set>
#include <sstream>

namespace wizengine {
namespace formula {

namespace {

// 語彙表。順番は UI のメニュー順でもある。
const std::vector<FormulaKindInfo>& kindTable() {
    static const std::vector<FormulaKindInfo> table = {
        {"in", 0, 1, 0},       {"out", 1, 0, 0},      {"const", 0, 1, 0},
        {"dt", 0, 1, 0},       {"add", 2, 1, 0},      {"sub", 2, 1, 0},
        {"mul", 2, 1, 0},      {"div", 2, 1, 0},      {"min", 2, 1, 0},
        {"max", 2, 1, 0},      {"pow", 2, 1, 0},      {"atan2", 2, 1, 0},
        {"gt", 2, 1, 0},       {"lt", 2, 1, 0},       {"neg", 1, 1, 0},
        {"abs", 1, 1, 0},      {"sqrt", 1, 1, 0},     {"sin", 1, 1, 0},
        {"cos", 1, 1, 0},      {"tan", 1, 1, 0},      {"atan", 1, 1, 0},
        {"exp", 1, 1, 0},      {"log", 1, 1, 0},      {"sign", 1, 1, 0},
        {"clamp", 3, 1, 0},    {"lerp", 3, 1, 0},     {"select", 3, 1, 0},
        {"curve", 1, 1, 0},    {"lag", 2, 1, 1},      {"integrate", 1, 1, 1},
        // 制御ブロック（Formula.h の「制御ブロック」）
        {"time", 0, 1, 1},     {"gain", 1, 1, 0},     {"saturate", 1, 1, 0},
        {"deadzone", 1, 1, 0}, {"delay", 1, 1, 2},    {"derivative", 1, 1, 2},
        {"ratelimit", 1, 1, 2}, {"pid", 1, 1, 4},
        // 丸め・剰余・移動平均・乱数（states は movavg だけ params の窓で決まる = compile）
        {"floor", 1, 1, 0},    {"ceil", 1, 1, 0},     {"round", 1, 1, 0},
        {"mod", 2, 1, 0},      {"movavg", 1, 1, 0},   {"rand", 0, 1, 1},
        // 数学・比較・論理
        {"asin", 1, 1, 0},     {"acos", 1, 1, 0},     {"sinh", 1, 1, 0},
        {"cosh", 1, 1, 0},     {"tanh", 1, 1, 0},     {"log10", 1, 1, 0},
        {"ge", 2, 1, 0},       {"le", 2, 1, 0},       {"eq", 2, 1, 0},
        {"ne", 2, 1, 0},       {"and", 2, 1, 0},      {"or", 2, 1, 0},
        {"xor", 2, 1, 0},      {"not", 1, 1, 0},
        // 雑音・時間遅れ・表・多項式・線形系（tdelay と tf の状態は params で決まる = compile）
        {"randn", 0, 1, 1},    {"tdelay", 2, 1, 0},
        {"poly", 1, 1, 0, "L"},  {"lookup2", 2, 1, 0, "LLL"},
        {"tf", 1, 1, 0, "LL"},   {"dtf", 1, 1, 0, "LL"},  {"ss", 1, 1, 0, "LLLN"},
    };
    return table;
}

FormulaOp opFor(const std::string& kind) {
    static const std::map<std::string, FormulaOp> ops = {
        {"in", FormulaOp::In},         {"out", FormulaOp::Out},
        {"const", FormulaOp::Const},   {"dt", FormulaOp::Dt},
        {"add", FormulaOp::Add},       {"sub", FormulaOp::Sub},
        {"mul", FormulaOp::Mul},       {"div", FormulaOp::Div},
        {"min", FormulaOp::Min},       {"max", FormulaOp::Max},
        {"pow", FormulaOp::Pow},       {"atan2", FormulaOp::Atan2},
        {"gt", FormulaOp::Gt},         {"lt", FormulaOp::Lt},
        {"neg", FormulaOp::Neg},       {"abs", FormulaOp::Abs},
        {"sqrt", FormulaOp::Sqrt},     {"sin", FormulaOp::Sin},
        {"cos", FormulaOp::Cos},       {"tan", FormulaOp::Tan},
        {"atan", FormulaOp::Atan},     {"exp", FormulaOp::Exp},
        {"log", FormulaOp::Log},       {"sign", FormulaOp::Sign},
        {"clamp", FormulaOp::Clamp},   {"lerp", FormulaOp::Lerp},
        {"select", FormulaOp::Select}, {"curve", FormulaOp::Curve},
        {"lag", FormulaOp::Lag},       {"integrate", FormulaOp::Integrate},
        {"time", FormulaOp::Time},     {"gain", FormulaOp::Gain},
        {"saturate", FormulaOp::Saturate}, {"deadzone", FormulaOp::Deadzone},
        {"delay", FormulaOp::Delay},   {"derivative", FormulaOp::Derivative},
        {"ratelimit", FormulaOp::RateLimit}, {"pid", FormulaOp::Pid},
        {"floor", FormulaOp::Floor},   {"ceil", FormulaOp::Ceil},
        {"round", FormulaOp::Round},   {"mod", FormulaOp::Mod},
        {"movavg", FormulaOp::MovAvg}, {"rand", FormulaOp::Rand},
        {"asin", FormulaOp::Asin},     {"acos", FormulaOp::Acos},
        {"sinh", FormulaOp::Sinh},     {"cosh", FormulaOp::Cosh},
        {"tanh", FormulaOp::Tanh},     {"log10", FormulaOp::Log10},
        {"ge", FormulaOp::Ge},         {"le", FormulaOp::Le},
        {"eq", FormulaOp::Eq},         {"ne", FormulaOp::Ne},
        {"and", FormulaOp::And},       {"or", FormulaOp::Or},
        {"xor", FormulaOp::Xor},       {"not", FormulaOp::Not},
        {"randn", FormulaOp::Randn},   {"tdelay", FormulaOp::TDelay},
        {"poly", FormulaOp::Poly},     {"lookup2", FormulaOp::Lookup2},
        {"tf", FormulaOp::Tf},         {"dtf", FormulaOp::Tf},
        {"ss", FormulaOp::Tf},
    };
    return ops.at(kind);
}

// 制御ブロックの係数の既定値（params の先頭から上書きする）。係数を持たない
// 種類は空。並びは Formula.h の説明と同じ。
const std::vector<double>* paramDefaults(FormulaOp op) {
    static const std::vector<double> gain = {1.0};
    static const std::vector<double> saturate = {-1.0, 1.0};
    static const std::vector<double> deadzone = {-0.1, 0.1};
    static const std::vector<double> delay = {0.0};
    static const std::vector<double> ratelimit = {1.0, 1.0};
    static const std::vector<double> pid = {1.0, 0.0, 0.0, 0.0, 0.0, 0.0};
    static const std::vector<double> movavg = {8.0};  // 窓（評価の回数）
    static const std::vector<double> rand = {1.0};    // 種
    static const std::vector<double> tdelay = {0.0, 1024.0};  // 初期値・記録する評価の数
    switch (op) {
        case FormulaOp::Gain: return &gain;
        case FormulaOp::Saturate: return &saturate;
        case FormulaOp::Deadzone: return &deadzone;
        case FormulaOp::Delay: return &delay;
        case FormulaOp::RateLimit: return &ratelimit;
        case FormulaOp::Pid: return &pid;
        case FormulaOp::MovAvg: return &movavg;
        case FormulaOp::Rand: return &rand;
        case FormulaOp::Randn: return &rand;
        case FormulaOp::TDelay: return &tdelay;
        default: return nullptr;
    }
}

// ---- 列を持つブロックの計算（luaSource の Lua の関数と 1 対 1。演算の順序も同じ）----
// K = 命令の係数の先頭。poly: [n, c...]、lookup2: [nx, ny, xs, ys, z]、
// tf: [disc, n, A(n*n), B(n), C(n)]。
double polyEval(const double* K, double x) {
    const double n = K[0];
    if (n <= 0.0) return 0.0;
    double y = K[1];
    for (int i = 2; double(i) <= n; ++i) y = y * x + K[i];
    return y;
}

// 区切り K[o..o+n) の中で v の区間と割合（範囲の外は端 = 割合 0）。
void lookupSeg(const double* K, int o, int n, double v, int& seg, double& f) {
    seg = 0;
    f = 0.0;
    if (n <= 1 || v <= K[o]) return;
    if (v >= K[o + n - 1]) {
        seg = n - 1;
        return;
    }
    for (int i = 0; i <= n - 2; ++i) {
        const double x1 = K[o + i + 1];
        if (v <= x1) {
            const double x0 = K[o + i];
            const double span = x1 - x0;
            if (span > 1e-12) f = (v - x0) / span;
            seg = i;
            return;
        }
    }
    seg = n - 1;
}

double lookup2Eval(const double* K, double x, double y) {
    const int nx = int(K[0]), ny = int(K[1]);
    int i = 0, j = 0;
    double fx = 0.0, fy = 0.0;
    lookupSeg(K, 2, nx, x, i, fx);
    lookupSeg(K, 2 + nx, ny, y, j, fy);
    const int i1 = std::min(i + 1, nx - 1), j1 = std::min(j + 1, ny - 1);
    const double* z = K + 2 + nx + ny;
    const double z00 = z[i * ny + j], z01 = z[i * ny + j1];
    const double z10 = z[i1 * ny + j], z11 = z[i1 * ny + j1];
    const double za = z00 + (z01 - z00) * fy;
    const double zb = z10 + (z11 - z10) * fy;
    return za + (zb - za) * fx;
}

// 零次ホールドの離散化: [[A, B], [0, 0]] h の指数関数（スケーリングと 2 乗 + 18 項のテイラー）。
// Phi = 左上 n x n、Gam = 右の列。W は 4 (n + 1)^2。
void tfZoh(const double* K, int n, double h, double* Phi, double* Gam, double* W) {
    const int m = n + 1, mm = m * m;
    double* M = W;
    double* T = W + mm;
    double* E = W + 2 * mm;
    double* N = W + 3 * mm;
    const double* A = K + 2;
    const double* B = K + 2 + n * n;
    for (int i = 0; i < m; ++i) {
        for (int j = 0; j < m; ++j) {
            double v = 0.0;
            if (i < n) v = j < n ? A[i * n + j] * h : B[i] * h;
            M[i * m + j] = v;
        }
    }
    double norm = 0.0;
    for (int i = 0; i < m; ++i) {
        double r = 0.0;
        for (int j = 0; j < m; ++j) r = r + std::fabs(M[i * m + j]);
        if (r > norm) norm = r;
    }
    int s = 0;
    double scale = 1.0;
    while (norm > 0.5 && s < 64) {
        norm = norm * 0.5;
        scale = scale * 0.5;
        ++s;
    }
    for (int q = 0; q < mm; ++q) M[q] = M[q] * scale;
    for (int i = 0; i < m; ++i) {
        for (int j = 0; j < m; ++j) {
            const double e = i == j ? 1.0 : 0.0;
            T[i * m + j] = e;
            E[i * m + j] = e;
        }
    }
    for (int k = 1; k <= 18; ++k) {
        for (int i = 0; i < m; ++i) {
            for (int j = 0; j < m; ++j) {
                double acc = 0.0;
                for (int l = 0; l < m; ++l) acc = acc + T[i * m + l] * M[l * m + j];
                N[i * m + j] = acc / double(k);
            }
        }
        for (int q = 0; q < mm; ++q) {
            T[q] = N[q];
            E[q] = E[q] + T[q];
        }
    }
    for (int r = 1; r <= s; ++r) {
        for (int i = 0; i < m; ++i) {
            for (int j = 0; j < m; ++j) {
                double acc = 0.0;
                for (int l = 0; l < m; ++l) acc = acc + E[i * m + l] * E[l * m + j];
                N[i * m + j] = acc;
            }
        }
        for (int q = 0; q < mm; ++q) E[q] = N[q];
    }
    for (int i = 0; i < n; ++i) {
        for (int j = 0; j < n; ++j) Phi[i * n + j] = E[i * m + j];
        Gam[i] = E[i * m + n];
    }
}

double tfOut(const double* K, const double* S) {
    const int n = int(K[1]);
    const double* C = K + 2 + n * n + n;
    double y = 0.0;
    for (int i = 0; i < n; ++i) y = y + C[i] * S[i];
    return y;
}

// 状態 S = [x(n), (連続なら) 計算済みの印, dt, Phi(n*n), Gam(n)]。
void tfStep(const double* K, double* S, double u, double dt, double* W) {
    const int n = int(K[1]);
    if (n <= 0) return;
    const double* P = K + 2;
    const double* G = K + 2 + n * n;
    if (!(K[0] > 0.5)) {
        if (!(S[n] > 0.5 && S[n + 1] == dt)) {
            tfZoh(K, n, dt, S + n + 2, S + n + 2 + n * n, W);
            S[n] = 1.0;
            S[n + 1] = dt;
        }
        P = S + n + 2;
        G = S + n + 2 + n * n;
    }
    for (int i = 0; i < n; ++i) {
        double acc = 0.0;
        for (int j = 0; j < n; ++j) acc = acc + P[i * n + j] * S[j];
        acc = acc + G[i] * u;
        W[i] = acc;
    }
    for (int i = 0; i < n; ++i) S[i] = W[i];
}

// 時間遅れ。S = [t, 次に書く席, 埋まった数, 時刻(n), 値(n)]。
double tdelayEval(double* S, double n, double x, double T, double init, double dt) {
    const double t = S[0];
    double w = S[1];
    S[std::size_t(3.0 + w)] = t;
    S[std::size_t(3.0 + n + w)] = x;
    w = w + 1.0;
    if (w >= n) w = 0.0;
    S[1] = w;
    double c = S[2];
    if (c < n) {
        c = c + 1.0;
        S[2] = c;
    }
    S[0] = t + dt;
    if (!(T > 0.0)) return x;
    const double target = t - T;
    double idx = w - 1.0;
    if (idx < 0.0) idx = idx + n;
    for (double k = 0.0; k <= c - 1.0; k = k + 1.0) {
        double j = idx - k;
        if (j < 0.0) j = j + n;
        const double tj = S[std::size_t(3.0 + j)];
        if (tj <= target) {
            if (k == 0.0) return S[std::size_t(3.0 + n + j)];
            double jn = j + 1.0;
            if (jn >= n) jn = 0.0;
            const double t1 = S[std::size_t(3.0 + jn)];
            const double v0 = S[std::size_t(3.0 + n + j)];
            const double span = t1 - tj;
            double f = 0.0;
            if (span > 0.0) f = (target - tj) / span;
            return v0 + (S[std::size_t(3.0 + n + jn)] - v0) * f;
        }
    }
    if (target < 0.0) return init;
    double o = idx - (c - 1.0);
    if (o < 0.0) o = o + n;
    return S[std::size_t(3.0 + n + o)];
}

// Park-Miller の 1 歩（rand / randn。double で厳密）。
double parkMiller(double x) {
    const double m = 2147483647.0;
    x = x * 16807.0;
    x = x - m * std::floor(x / m);
    if (x < 0.0) x = x + m;
    if (x >= m) x = x - m;
    return x;
}

// ---- 参照インタプリタ --------------------------------------------------------
class Interpreter : public FormulaInstance {
public:
    // プログラムは共有所有。参照で持つと、コンパイルした側のローカルが消えた
    // あとに実行して落ちる（VehicleModel の生成で実際に起きた）。
    explicit Interpreter(std::shared_ptr<const FormulaProgram> p)
        : owner_(std::move(p)), program_(*owner_) {
        slots_.assign(std::size_t(std::max(program_.slotCount(), 1)), 0.0);
        state_.assign(std::size_t(std::max(program_.stateCount(), 1)), 0.0);
        work_.assign(std::size_t(std::max(program_.workSize(), 1)), 0.0);
    }
    void reset() override { std::fill(state_.begin(), state_.end(), 0.0); }
    const char* backend() const override { return "interpreter"; }
    double* stateData() override { return state_.data(); }
    const double* slotData() const override { return slots_.data(); }

    bool eval(const double* in, double* out, double dt) override {
        const auto& params = program_.params();
        for (int i = 0; i < program_.outputCount(); ++i) out[i] = 0.0;
        auto v = [&](int slot) { return slot >= 0 ? slots_[std::size_t(slot)] : 0.0; };
        for (const FormulaInstr& k : program_.instructions()) {
            double r = 0.0;
            const double a = v(k.in[0]), b = v(k.in[1]), c = v(k.in[2]);
            switch (k.op) {
                case FormulaOp::In: r = in[k.index]; break;
                case FormulaOp::Out: out[k.index] = a; continue;
                case FormulaOp::Const: r = params[std::size_t(k.paramBegin)]; break;
                case FormulaOp::Dt: r = dt; break;
                case FormulaOp::Add: r = a + b; break;
                case FormulaOp::Sub: r = a - b; break;
                case FormulaOp::Mul: r = a * b; break;
                case FormulaOp::Div: r = a / b; break;
                case FormulaOp::Min: r = std::min(a, b); break;
                case FormulaOp::Max: r = std::max(a, b); break;
                case FormulaOp::Pow: r = std::pow(a, b); break;
                case FormulaOp::Atan2: r = std::atan2(a, b); break;
                case FormulaOp::Gt: r = a > b ? 1.0 : 0.0; break;
                case FormulaOp::Lt: r = a < b ? 1.0 : 0.0; break;
                case FormulaOp::Neg: r = -a; break;
                case FormulaOp::Abs: r = std::fabs(a); break;
                case FormulaOp::Sqrt: r = std::sqrt(a); break;
                case FormulaOp::Sin: r = std::sin(a); break;
                case FormulaOp::Cos: r = std::cos(a); break;
                case FormulaOp::Tan: r = std::tan(a); break;
                case FormulaOp::Atan: r = std::atan(a); break;
                case FormulaOp::Exp: r = std::exp(a); break;
                case FormulaOp::Log: r = std::log(a); break;
                case FormulaOp::Sign: r = a < 0.0 ? -1.0 : (a > 0.0 ? 1.0 : 0.0); break;
                case FormulaOp::Clamp: r = a < b ? b : (a > c ? c : a); break;
                case FormulaOp::Lerp: r = a + (b - a) * c; break;
                case FormulaOp::Select: r = a > 0.5 ? b : c; break;
                case FormulaOp::Curve:
                    r = formulaCurve(params.data() + k.paramBegin, k.paramCount / 2, a);
                    break;
                case FormulaOp::Lag: {
                    double& y = state_[std::size_t(k.index)];
                    const double alpha = b > 0.0 ? std::min(1.0, dt / b) : 1.0;
                    y += (a - y) * alpha;
                    r = y;
                    break;
                }
                // 積分は直達しない（出力 = いまの状態、取り込みは最後の
                // IntegrateStore）= 前進オイラー。輪を切れる（delay と同じ）。
                case FormulaOp::Integrate: r = state_[std::size_t(k.index)]; break;
                case FormulaOp::IntegrateStore: {
                    double& y = state_[std::size_t(k.index)];
                    y += a * dt;
                    if (k.paramCount >= 2) {
                        const double lo = params[std::size_t(k.paramBegin)];
                        const double hi = params[std::size_t(k.paramBegin) + 1];
                        y = y < lo ? lo : (y > hi ? hi : y);
                    }
                    continue;
                }
                // ---- 制御ブロック。式の並びは luaSource と 1 対 1（結果を
                // ビット単位で揃えるため、演算の順序も変えない）----
                case FormulaOp::Time: {
                    double& t = state_[std::size_t(k.index)];
                    r = t;
                    t = r + dt;
                    break;
                }
                case FormulaOp::Gain: r = params[std::size_t(k.paramBegin)] * a; break;
                case FormulaOp::Saturate: {
                    const double lo = params[std::size_t(k.paramBegin)];
                    const double hi = params[std::size_t(k.paramBegin) + 1];
                    r = a < lo ? lo : (a > hi ? hi : a);
                    break;
                }
                case FormulaOp::Deadzone: {
                    const double lo = params[std::size_t(k.paramBegin)];
                    const double hi = params[std::size_t(k.paramBegin) + 1];
                    r = a < lo ? a - lo : (a > hi ? a - hi : 0.0);
                    break;
                }
                case FormulaOp::Delay: {
                    const double* s = &state_[std::size_t(k.index)];
                    r = s[1] > 0.5 ? s[0] : params[std::size_t(k.paramBegin)];
                    break;
                }
                case FormulaOp::DelayStore: {
                    double* s = &state_[std::size_t(k.index)];
                    s[0] = a;
                    s[1] = 1.0;
                    continue;
                }
                // ---- 丸め・剰余・移動平均・乱数。式は luaSource と同じ並び ----
                case FormulaOp::Floor: r = std::floor(a); break;
                case FormulaOp::Ceil: r = std::ceil(a); break;
                case FormulaOp::Round: r = a >= 0.0 ? std::floor(a + 0.5) : -std::floor(-a + 0.5); break;
                case FormulaOp::Mod: r = a - b * std::floor(a / b); break;
                case FormulaOp::MovAvg: {
                    // s[0] = 次に書く席、s[1] = 埋まった数、s[2..2+n) = 輪の値。平均は席の順に足す。
                    double* s = &state_[std::size_t(k.index)];
                    const double n = params[std::size_t(k.paramBegin)];
                    s[2 + std::size_t(s[0])] = a;
                    s[0] = s[0] + 1.0;
                    if (s[0] >= n) s[0] = 0.0;
                    if (s[1] < n) s[1] = s[1] + 1.0;
                    double sum = 0.0;
                    for (std::size_t j = 0; double(j) < s[1]; ++j) sum = sum + s[2 + j];
                    r = sum / s[1];
                    break;
                }
                case FormulaOp::Rand: {
                    // Park-Miller（16807、2^31 - 1）。double で厳密（積は 2^46 未満）。
                    double& st = state_[std::size_t(k.index)];
                    const double m = 2147483647.0;
                    double x = st > 0.5 ? st : params[std::size_t(k.paramBegin)];
                    x = x * 16807.0;
                    x = x - m * std::floor(x / m);
                    if (x < 0.0) x = x + m;
                    if (x >= m) x = x - m;
                    st = x;
                    r = x / m;
                    break;
                }
                // ---- 数学・比較・論理（luaSource と同じ式）----
                case FormulaOp::Asin: r = std::asin(a); break;
                case FormulaOp::Acos: r = std::acos(a); break;
                case FormulaOp::Sinh: r = std::sinh(a); break;
                case FormulaOp::Cosh: r = std::cosh(a); break;
                case FormulaOp::Tanh: r = std::tanh(a); break;
                case FormulaOp::Log10: r = std::log10(a); break;
                case FormulaOp::Ge: r = a >= b ? 1.0 : 0.0; break;
                case FormulaOp::Le: r = a <= b ? 1.0 : 0.0; break;
                case FormulaOp::Eq: r = a == b ? 1.0 : 0.0; break;
                case FormulaOp::Ne: r = a != b ? 1.0 : 0.0; break;
                case FormulaOp::And: r = (a > 0.5 && b > 0.5) ? 1.0 : 0.0; break;
                case FormulaOp::Or: r = (a > 0.5 || b > 0.5) ? 1.0 : 0.0; break;
                case FormulaOp::Xor: r = ((a > 0.5) != (b > 0.5)) ? 1.0 : 0.0; break;
                case FormulaOp::Not: r = a > 0.5 ? 0.0 : 1.0; break;
                // ---- 雑音・時間遅れ・表・多項式・線形系 ----
                case FormulaOp::Randn: {
                    double& st = state_[std::size_t(k.index)];
                    const double m = 2147483647.0;
                    double x = st > 0.5 ? st : params[std::size_t(k.paramBegin)];
                    x = parkMiller(x);
                    const double u1 = x / m;
                    x = parkMiller(x);
                    st = x;
                    const double u2 = x / m;
                    r = std::sqrt(-2.0 * std::log(u1)) * std::cos(6.283185307179586 * u2);
                    break;
                }
                case FormulaOp::TDelay:
                    r = tdelayEval(&state_[std::size_t(k.index)], params[std::size_t(k.paramBegin) + 1],
                                   a, b, params[std::size_t(k.paramBegin)], dt);
                    break;
                case FormulaOp::Poly: r = polyEval(params.data() + k.paramBegin, a); break;
                case FormulaOp::Lookup2: r = lookup2Eval(params.data() + k.paramBegin, a, b); break;
                case FormulaOp::Tf:
                    r = tfOut(params.data() + k.paramBegin, &state_[std::size_t(k.index)]);
                    break;
                case FormulaOp::TfStore:
                    tfStep(params.data() + k.paramBegin, &state_[std::size_t(k.index)], a, dt,
                           work_.data());
                    continue;
                case FormulaOp::Derivative: {
                    double* s = &state_[std::size_t(k.index)];
                    r = 0.0;
                    if (s[1] > 0.5 && dt > 0.0) r = (a - s[0]) / dt;
                    s[0] = a;
                    s[1] = 1.0;
                    break;
                }
                case FormulaOp::RateLimit: {
                    const double rise = params[std::size_t(k.paramBegin)];
                    const double fall = params[std::size_t(k.paramBegin) + 1];
                    double* s = &state_[std::size_t(k.index)];
                    double y = a;
                    if (s[1] > 0.5) {
                        const double d = a - s[0];
                        if (rise > 0.0 && d > rise * dt) y = s[0] + rise * dt;
                        else if (fall > 0.0 && d < -(fall * dt)) y = s[0] - fall * dt;
                    }
                    s[0] = y;
                    s[1] = 1.0;
                    r = y;
                    break;
                }
                case FormulaOp::Pid: {
                    const double* P = &params[std::size_t(k.paramBegin)];  // kp ki kd lo hi tf
                    double* s = &state_[std::size_t(k.index)];             // I e_prev d flag
                    const double e = a;
                    double draw = 0.0;
                    if (s[3] > 0.5 && dt > 0.0) draw = (e - s[1]) / dt;
                    double d = draw;
                    if (P[5] > 0.0) d = s[2] + (draw - s[2]) * (dt / (P[5] + dt));
                    double integ = s[0] + P[1] * e * dt;
                    double u = P[0] * e + integ + P[2] * d;
                    if (P[3] < P[4]) {
                        if (u > P[4]) {
                            u = P[4];
                            if (P[1] * e > 0.0) integ = s[0];
                        } else if (u < P[3]) {
                            u = P[3];
                            if (P[1] * e < 0.0) integ = s[0];
                        }
                    }
                    s[0] = integ;
                    s[1] = e;
                    s[2] = d;
                    s[3] = 1.0;
                    r = u;
                    break;
                }
            }
            if (k.out[0] >= 0) slots_[std::size_t(k.out[0])] = r;
        }
        for (int i = 0; i < program_.outputCount(); ++i) {
            if (!std::isfinite(out[i])) return false;
        }
        return true;
    }

private:
    std::shared_ptr<const FormulaProgram> owner_;
    const FormulaProgram& program_;
    std::vector<double> slots_;
    std::vector<double> state_;
    std::vector<double> work_;  // tf の離散化の作業領域
};

std::string fmtDouble(double v) {
    char buf[64];
    if (std::isnan(v)) return "(0/0)";
    if (std::isinf(v)) return v > 0 ? "math.huge" : "(-math.huge)";
    std::snprintf(buf, sizeof(buf), "%.17g", v);
    std::string s(buf);
    // "1e+20" のような指数表記は Lua でもそのまま読める。整数に見える値には
    // ".0" を付けて実数であることを明示する（LuaJIT の型推論の揺れを避ける）。
    if (s.find_first_of(".eEn") == std::string::npos) s += ".0";
    return s;
}

}  // namespace

const FormulaKindInfo* formulaKind(const std::string& kind) {
    for (const FormulaKindInfo& k : kindTable()) {
        if (kind == k.name) return &k;
    }
    return nullptr;
}

const std::vector<FormulaKindInfo>& formulaKinds() { return kindTable(); }

bool formulaBreaksFeedback(const std::string& kind) {
    return kind == "delay" || kind == "integrate" || kind == "tf" || kind == "dtf" || kind == "ss";
}

bool formulaShapeSplit(const char* shape, const std::vector<double>& params,
                       std::vector<std::vector<double>>& lists, std::vector<double>& numbers,
                       std::string& error) {
    lists.clear();
    numbers.clear();
    const std::string sh = shape ? shape : "";
    std::size_t nl = 0, nn = 0;
    for (char c : sh) (c == 'L' ? nl : nn) += 1;
    if (params.size() < nl) {
        error = "the parameters do not start with the lengths of the " + std::to_string(nl) + " lists";
        return false;
    }
    std::size_t total = nl + nn;
    std::vector<std::size_t> lens;
    for (std::size_t i = 0; i < nl; ++i) {
        const double v = params[i];
        if (!(v >= 0.0) || v > 1e6 || v != std::floor(v)) {
            error = "list length " + std::to_string(i + 1) + " is not a whole number";
            return false;
        }
        lens.push_back(std::size_t(v));
        total += std::size_t(v);
    }
    if (params.size() != total) {
        error = "expected " + std::to_string(total) + " parameter values (lengths + lists + numbers), got " +
                std::to_string(params.size());
        return false;
    }
    std::size_t at = nl;
    for (std::size_t i = 0; i < nl; ++i) {
        lists.emplace_back(params.begin() + std::ptrdiff_t(at), params.begin() + std::ptrdiff_t(at + lens[i]));
        at += lens[i];
    }
    numbers.assign(params.begin() + std::ptrdiff_t(at), params.end());
    return true;
}

std::vector<double> formulaShapeJoin(const std::vector<std::vector<double>>& lists,
                                     const std::vector<double>& numbers) {
    std::vector<double> p;
    for (const auto& l : lists) p.push_back(double(l.size()));
    for (const auto& l : lists) p.insert(p.end(), l.begin(), l.end());
    p.insert(p.end(), numbers.begin(), numbers.end());
    return p;
}

namespace {
constexpr int kMaxSystemOrder = 16;

// tf / dtf の分子・分母を同じ長さ n + 1 にそろえる（tf は高次から = 前を 0 で、dtf は
// z^-1 の昇順 = 後ろを 0 で埋める）。
bool alignTf(bool discrete, std::vector<double> b, std::vector<double> a, std::vector<double>& bo,
             std::vector<double>& ao, std::string& error) {
    for (double v : b) {
        if (!std::isfinite(v)) { error = "the numerator has a value that is not a finite number"; return false; }
    }
    for (double v : a) {
        if (!std::isfinite(v)) { error = "the denominator has a value that is not a finite number"; return false; }
    }
    if (!discrete) {
        while (!a.empty() && a.front() == 0.0) a.erase(a.begin());
        if (a.empty()) { error = "the denominator is zero"; return false; }
        while (b.size() > a.size() && b.front() == 0.0) b.erase(b.begin());
        if (b.size() > a.size()) {
            error = "the numerator has a higher order than the denominator (the system is not proper)";
            return false;
        }
        while (b.size() < a.size()) b.insert(b.begin(), 0.0);
    } else {
        if (a.empty() || a.front() == 0.0) {
            error = "the first denominator coefficient (a0) must not be 0";
            return false;
        }
        const std::size_t len = std::max(a.size(), b.size());
        a.resize(len, 0.0);
        b.resize(len, 0.0);
    }
    if (int(a.size()) - 1 > kMaxSystemOrder) {
        error = "the order " + std::to_string(a.size() - 1) + " is higher than " +
                std::to_string(kMaxSystemOrder);
        return false;
    }
    bo = std::move(b);
    ao = std::move(a);
    return true;
}
}  // namespace

bool formulaLinearSystem(const std::string& kind, const std::vector<double>& params, int& n,
                         std::vector<double>& A, std::vector<double>& B, std::vector<double>& C,
                         double& D, std::string& error) {
    const FormulaKindInfo* info = formulaKind(kind);
    std::vector<std::vector<double>> L;
    std::vector<double> N;
    if (!info || !info->shape || !formulaShapeSplit(info->shape, params, L, N, error)) {
        if (error.empty()) error = "\"" + kind + "\" is not a linear system block";
        return false;
    }
    A.clear();
    B.clear();
    C.clear();
    D = 0.0;
    if (kind == "ss") {
        n = int(L[1].size());
        if (n < 1 || n > kMaxSystemOrder) {
            error = "B must have 1 to " + std::to_string(kMaxSystemOrder) + " values (the number of states)";
            return false;
        }
        if (L[0].size() != std::size_t(n) * std::size_t(n)) {
            error = "A must have n x n = " + std::to_string(n * n) + " values (row by row), got " +
                    std::to_string(L[0].size());
            return false;
        }
        if (L[2].size() != std::size_t(n)) {
            error = "C must have " + std::to_string(n) + " values (the same as B), got " +
                    std::to_string(L[2].size());
            return false;
        }
        A = L[0];
        B = L[1];
        C = L[2];
        D = N.empty() ? 0.0 : N[0];
        for (const auto* v : {&A, &B, &C}) {
            for (double x : *v) {
                if (!std::isfinite(x)) { error = "the matrices have a value that is not a finite number"; return false; }
            }
        }
        if (!std::isfinite(D)) { error = "D is not a finite number"; return false; }
        return true;
    }
    std::vector<double> b, a;
    if (!alignTf(kind == "dtf", L[0], L[1], b, a, error)) return false;
    n = int(a.size()) - 1;
    const double a0 = a[0];
    D = b[0] / a0;
    A.assign(std::size_t(n) * std::size_t(n), 0.0);
    B.assign(std::size_t(n), 0.0);
    C.assign(std::size_t(n), 0.0);
    for (int i = 1; i <= n; ++i) {
        A[std::size_t(i - 1)] = -(a[std::size_t(i)] / a0);
        C[std::size_t(i - 1)] = b[std::size_t(i)] / a0 - D * (a[std::size_t(i)] / a0);
    }
    for (int r = 1; r < n; ++r) A[std::size_t(r) * std::size_t(n) + std::size_t(r - 1)] = 1.0;
    if (n > 0) B[0] = 1.0;
    return true;
}

std::vector<double> formulaSplitDirect(const std::string& kind, const std::vector<double>& params,
                                       double D) {
    const FormulaKindInfo* info = formulaKind(kind);
    std::vector<std::vector<double>> L;
    std::vector<double> N;
    std::string error;
    if (!info || !info->shape || !formulaShapeSplit(info->shape, params, L, N, error)) return params;
    if (kind == "ss") {
        if (!N.empty()) N[0] = 0.0;
        return formulaShapeJoin(L, N);
    }
    std::vector<double> b, a;
    if (!alignTf(kind == "dtf", L[0], L[1], b, a, error)) return params;
    b[0] = 0.0;
    for (std::size_t i = 1; i < b.size(); ++i) b[i] = b[i] - D * a[i];
    return formulaShapeJoin({b, a}, N);
}

std::string formulaSignature(const FormulaGraphDesc& graph) {
    std::ostringstream o;
    o << graph.name << '|';
    for (const FormulaNodeDesc& n : graph.nodes) {
        o << n.id << ':' << n.kind << ':' << n.name << ':';
        for (double p : n.params) o << fmtDouble(p) << ',';
        o << ';';
    }
    o << '|';
    for (const FormulaWireDesc& w : graph.wires) {
        o << w.from << '.' << w.fromPort << '>' << w.to << '.' << w.port << ';';
    }
    return o.str();
}

double formulaCurve(const double* xy, int count, double x) {
    if (count <= 0) return 0.0;
    if (x <= xy[0]) return xy[1];
    if (x >= xy[(count - 1) * 2]) return xy[(count - 1) * 2 + 1];
    for (int i = 1; i < count; ++i) {
        const double x0 = xy[(i - 1) * 2], y0 = xy[(i - 1) * 2 + 1];
        const double x1 = xy[i * 2], y1 = xy[i * 2 + 1];
        if (x <= x1) {
            const double span = x1 - x0;
            const double t = span > 1e-12 ? (x - x0) / span : 0.0;
            return y0 + (y1 - y0) * t;
        }
    }
    return xy[(count - 1) * 2 + 1];
}

std::shared_ptr<FormulaProgram> FormulaProgram::compile(
    const FormulaGraphDesc& graph, const std::vector<std::string>& inputs,
    const std::vector<std::string>& outputs, std::vector<std::string>& errors,
    std::vector<std::string>& warnings) {
    auto prog = std::make_shared<FormulaProgram>();
    prog->name_ = graph.name;
    prog->inputs_ = int(inputs.size());
    prog->outputs_ = int(outputs.size());
    const std::string label = "formula \"" + graph.name + "\"";

    // ---- ノードの検査 ----
    std::map<int, const FormulaNodeDesc*> byId;
    for (const FormulaNodeDesc& n : graph.nodes) {
        if (byId.count(n.id)) {
            errors.push_back(label + ": node id " + std::to_string(n.id) + " is used twice");
            continue;
        }
        if (!formulaKind(n.kind)) {
            errors.push_back(label + ": node " + std::to_string(n.id) + " has unknown type \"" +
                             n.kind + "\"");
            continue;
        }
        byId[n.id] = &n;
    }
    if (!errors.empty()) return nullptr;

    // ---- 入力ポートの接続表: (to, port) → (from, fromPort) ----
    std::map<std::pair<int, int>, std::pair<int, int>> conn;
    for (const FormulaWireDesc& w : graph.wires) {
        const auto from = byId.find(w.from);
        const auto to = byId.find(w.to);
        if (from == byId.end() || to == byId.end()) {
            warnings.push_back(label + ": wire " + std::to_string(w.from) + " -> " +
                               std::to_string(w.to) + " refers to a missing node - ignored");
            continue;
        }
        const FormulaKindInfo* fk = formulaKind(from->second->kind);
        const FormulaKindInfo* tk = formulaKind(to->second->kind);
        if (w.fromPort < 0 || w.fromPort >= fk->outputs || w.port < 0 || w.port >= tk->inputs) {
            warnings.push_back(label + ": wire " + std::to_string(w.from) + " -> " +
                               std::to_string(w.to) + " uses a port that does not exist - ignored");
            continue;
        }
        const auto key = std::make_pair(w.to, w.port);
        if (conn.count(key)) {
            warnings.push_back(label + ": input " + std::to_string(w.port) + " of node " +
                               std::to_string(w.to) + " has two wires - using the first");
            continue;
        }
        conn[key] = std::make_pair(w.from, w.fromPort);
    }

    // ---- 整列（Kahn 法）。残ったノードは循環 ----
    std::map<int, int> indeg;
    std::map<int, std::vector<int>> succ;
    for (const auto& kv : byId) indeg[kv.first] = 0;
    for (const auto& kv : conn) {
        // delay の入力は「次のティック」の依存なので並びを縛らない（取り込みは
        // 命令列の最後の DelayStore）。これでフィードバックの輪を組める。
        if (formulaBreaksFeedback(byId[kv.first.first]->kind)) continue;
        indeg[kv.first.first] += 1;
        succ[kv.second.first].push_back(kv.first.first);
    }
    std::vector<int> order;
    std::vector<int> ready;
    for (const auto& kv : indeg) {
        if (kv.second == 0) ready.push_back(kv.first);
    }
    while (!ready.empty()) {
        std::sort(ready.begin(), ready.end());  // 決定的な順序
        const int id = ready.front();
        ready.erase(ready.begin());
        order.push_back(id);
        for (int s : succ[id]) {
            if (--indeg[s] == 0) ready.push_back(s);
        }
    }
    if (order.size() != byId.size()) {
        std::string cyc;
        for (const auto& kv : indeg) {
            if (kv.second > 0) cyc += (cyc.empty() ? "" : ", ") + std::to_string(kv.first);
        }
        errors.push_back(label + ": the graph has a cycle through nodes " + cyc +
                         " (put a delay or integrate node in the loop to break feedback)");
        return nullptr;
    }

    // ---- 命令列 ----
    std::map<std::pair<int, int>, int> slotOf;  // (node, outPort) → スロット
    int slots = 0, states = 0;
    std::set<std::string> outputsSeen;
    std::vector<FormulaInstr> delays;  // 取り込みを最後に回すノード（delay / integrate）
    for (int id : order) {
        const FormulaNodeDesc& n = *byId[id];
        const FormulaKindInfo* info = formulaKind(n.kind);
        FormulaInstr k;
        k.op = opFor(n.kind);
        k.nodeId = id;
        auto inputSlot = [&](int port) -> int {
            const auto c = conn.find(std::make_pair(id, port));
            if (c == conn.end()) {
                warnings.push_back(label + ": input " + std::to_string(port) + " of node " +
                                   std::to_string(id) + " (" + n.kind + ") is not connected - using 0");
                return -1;
            }
            return slotOf[c->second];
        };
        // delay / integrate の入力は最後（DelayStore / IntegrateStore）で解決
        // する: 入力元がまだ並んでいない（輪の中にいる）ことがあるため。
        if (!formulaBreaksFeedback(n.kind)) {
            for (int p = 0; p < std::min(info->inputs, 3); ++p) k.in[p] = inputSlot(p);
        }
        for (int p = 0; p < info->outputs; ++p) {
            k.out[p] = slots++;
            slotOf[std::make_pair(id, p)] = k.out[p];
        }
        if (k.op == FormulaOp::In) {
            const auto it = std::find(inputs.begin(), inputs.end(), n.name);
            if (it == inputs.end()) {
                warnings.push_back(label + ": input \"" + n.name + "\" is not provided by the "
                                   "caller - using 0");
                k.op = FormulaOp::Const;
                k.paramBegin = int(prog->params_.size());
                k.paramCount = 1;
                prog->params_.push_back(0.0);
            } else {
                k.index = int(it - inputs.begin());
            }
        } else if (k.op == FormulaOp::Out) {
            const auto it = std::find(outputs.begin(), outputs.end(), n.name);
            if (it == outputs.end()) {
                warnings.push_back(label + ": output \"" + n.name + "\" is not used by the "
                                   "caller - ignored");
                continue;
            }
            if (!outputsSeen.insert(n.name).second) {
                warnings.push_back(label + ": output \"" + n.name + "\" is written twice - "
                                   "using the first");
                continue;
            }
            k.index = int(it - outputs.begin());
        } else if (k.op == FormulaOp::Const) {
            k.paramBegin = int(prog->params_.size());
            k.paramCount = 1;
            prog->params_.push_back(n.params.empty() ? 0.0 : n.params[0]);
        } else if (k.op == FormulaOp::Curve) {
            const int count = int(n.params.size() / 2);
            if (count < 1) {
                warnings.push_back(label + ": curve node " + std::to_string(id) +
                                   " has no points - outputs 0");
            }
            bool sorted = true;
            for (int i = 1; i < count; ++i) {
                if (n.params[std::size_t(i) * 2] < n.params[std::size_t(i - 1) * 2]) sorted = false;
            }
            if (!sorted) {
                warnings.push_back(label + ": curve node " + std::to_string(id) +
                                   " points are not sorted by x - results are undefined");
            }
            k.paramBegin = int(prog->params_.size());
            k.paramCount = count * 2;
            prog->params_.insert(prog->params_.end(), n.params.begin(),
                                 n.params.begin() + count * 2);
        } else if (k.op == FormulaOp::Poly || k.op == FormulaOp::Lookup2 || k.op == FormulaOp::Tf) {
            std::vector<std::vector<double>> L;
            std::vector<double> N;
            std::string why;
            const std::string what = label + ": " + n.kind + " node " + std::to_string(id);
            if (!formulaShapeSplit(info->shape, n.params, L, N, why)) {
                errors.push_back(what + ": " + why);
                return nullptr;
            }
            std::vector<double> P;
            if (k.op == FormulaOp::Poly) {
                if (L[0].empty()) warnings.push_back(what + " has no coefficients - outputs 0");
                P.push_back(double(L[0].size()));
                P.insert(P.end(), L[0].begin(), L[0].end());
            } else if (k.op == FormulaOp::Lookup2) {
                const std::size_t nx = L[0].size(), ny = L[1].size();
                if (nx < 1 || ny < 1 || L[2].size() != nx * ny) {
                    errors.push_back(what + ": the table needs at least 1 x and 1 y breakpoint and nx * ny = " +
                                     std::to_string(nx * ny) + " values, got " + std::to_string(L[2].size()));
                    return nullptr;
                }
                for (int d = 0; d < 2; ++d) {
                    for (std::size_t i = 1; i < L[std::size_t(d)].size(); ++i) {
                        if (L[std::size_t(d)][i] < L[std::size_t(d)][i - 1]) {
                            warnings.push_back(what + std::string(d ? ": y" : ": x") +
                                               " breakpoints are not sorted - results are undefined");
                            break;
                        }
                    }
                }
                P = {double(nx), double(ny)};
                for (const auto& l : L) P.insert(P.end(), l.begin(), l.end());
            } else {
                int order = 0;
                std::vector<double> A, B, C;
                double D = 0.0;
                if (!formulaLinearSystem(n.kind, n.params, order, A, B, C, D, why)) {
                    errors.push_back(what + ": " + why);
                    return nullptr;
                }
                if (D != 0.0) {
                    errors.push_back(what + " has a direct term D = " + std::to_string(D) +
                                     " - a " + n.kind + " node must not pass the input straight through "
                                     "(write it in the formula text, which splits it into " + n.kind +
                                     "(...) + D * u, or lower the numerator order)");
                    return nullptr;
                }
                const bool discrete = n.kind == "dtf";
                P = {discrete ? 1.0 : 0.0, double(order)};
                P.insert(P.end(), A.begin(), A.end());
                P.insert(P.end(), B.begin(), B.end());
                P.insert(P.end(), C.begin(), C.end());
                k.index = states;
                states += order + (discrete ? 0 : 2 + order * order + order);
                const int m = order + 1;
                prog->work_ = std::max(prog->work_, std::max(4 * m * m, order));
            }
            k.paramBegin = int(prog->params_.size());
            k.paramCount = int(P.size());
            prog->params_.insert(prog->params_.end(), P.begin(), P.end());
        } else if (k.op == FormulaOp::Integrate) {
            k.index = states;
            states += info->states;
            if (n.params.size() >= 2) {
                k.paramBegin = int(prog->params_.size());
                k.paramCount = 2;
                prog->params_.push_back(std::min(n.params[0], n.params[1]));
                prog->params_.push_back(std::max(n.params[0], n.params[1]));
            }
        } else if (info->states > 0) {
            // lag と制御ブロック: 状態の先頭を割り当てる。
            k.index = states;
            states += info->states;
        }
        if (const std::vector<double>* defs = paramDefaults(k.op)) {
            // 係数: 既定値を params の先頭から上書き。範囲の 2 つは小さい順に。
            std::vector<double> v = *defs;
            for (std::size_t i = 0; i < v.size() && i < n.params.size(); ++i) {
                if (std::isfinite(n.params[i])) v[i] = n.params[i];
            }
            if ((k.op == FormulaOp::Saturate || k.op == FormulaOp::Deadzone) && v[0] > v[1]) {
                std::swap(v[0], v[1]);
            }
            if (n.params.size() > v.size()) {
                warnings.push_back(label + ": " + n.kind + " node " + std::to_string(id) +
                                   " has more params than it uses (" +
                                   std::to_string(v.size()) + ") - extra values ignored");
            }
            if (k.op == FormulaOp::MovAvg) {
                // 窓 = 評価の回数（整数、1..4096）。状態 = 書く席 + 埋まった数 + 輪の n 個。
                v[0] = std::min(4096.0, std::max(1.0, std::floor(v[0] + 0.5)));
                k.index = states;
                states += 2 + int(v[0]);
            } else if (k.op == FormulaOp::Rand || k.op == FormulaOp::Randn) {
                v[0] = std::min(2147483646.0, std::max(1.0, std::floor(std::fabs(v[0]) + 0.5)));
            } else if (k.op == FormulaOp::TDelay) {
                // 記録する評価の数（整数、2..65536）。状態 = 時刻 + 書く席 + 埋まった数 + 時刻と値の輪。
                v[1] = std::min(65536.0, std::max(2.0, std::floor(v[1] + 0.5)));
                k.index = states;
                states += 3 + 2 * int(v[1]);
            }
            k.paramBegin = int(prog->params_.size());
            k.paramCount = int(v.size());
            prog->params_.insert(prog->params_.end(), v.begin(), v.end());
        }
        if (formulaBreaksFeedback(n.kind)) delays.push_back(k);
        prog->instrs_.push_back(k);
    }
    // delay / integrate の取り込みは全部の値が出そろった最後に。
    for (const FormulaInstr& d : delays) {
        FormulaInstr st = d;
        st.op = d.op == FormulaOp::Delay       ? FormulaOp::DelayStore
                : d.op == FormulaOp::Tf        ? FormulaOp::TfStore
                                               : FormulaOp::IntegrateStore;
        st.out[0] = -1;
        const auto c = conn.find(std::make_pair(d.nodeId, 0));
        if (c == conn.end()) {
            warnings.push_back(label + ": input 0 of node " + std::to_string(d.nodeId) + " (" +
                               byId[d.nodeId]->kind + ") is not connected - using 0");
        } else {
            st.in[0] = slotOf[c->second];
        }
        prog->instrs_.push_back(st);
    }
    for (const std::string& o : outputs) {
        if (!outputsSeen.count(o)) {
            warnings.push_back(label + ": output \"" + o + "\" is never written - stays 0");
        }
    }
    prog->slots_ = slots;
    prog->states_ = states;
    return prog;
}

std::unique_ptr<FormulaInstance> FormulaProgram::interpret() const {
    return std::make_unique<Interpreter>(shared_from_this());
}

std::string FormulaProgram::luaSource() const {
    std::ostringstream o;
    o << "-- generated from formula \"" << name_ << "\" (do not edit)\n"
         "local ffi = require(\"ffi\")\n"
         "local sin, cos, tan, atan, atan2, sqrt, exp, log, abs, min, max, pow =\n"
         "  math.sin, math.cos, math.tan, math.atan, math.atan2 or math.atan, math.sqrt,\n"
         "  math.exp, math.log, math.abs, math.min, math.max, math.pow or function(a, b) "
         "return a ^ b end\n"
         "local floor, ceil = math.floor, math.ceil\n"
         "local asin, acos, sinh, cosh, tanh, log10 = math.asin, math.acos, math.sinh, math.cosh,\n"
         "  math.tanh, math.log10\n"
         "local function curve(t, n, x)\n"
         "  if n <= 0 then return 0.0 end\n"
         "  if x <= t[0] then return t[1] end\n"
         "  if x >= t[(n - 1) * 2] then return t[(n - 1) * 2 + 1] end\n"
         "  for i = 1, n - 1 do\n"
         "    local x1 = t[i * 2]\n"
         "    if x <= x1 then\n"
         "      local x0, y0, y1 = t[(i - 1) * 2], t[(i - 1) * 2 + 1], t[i * 2 + 1]\n"
         "      local span = x1 - x0\n"
         "      local f = 0.0\n"
         "      if span > 1e-12 then f = (x - x0) / span end\n"
         "      return y0 + (y1 - y0) * f\n"
         "    end\n"
         "  end\n"
         "  return t[(n - 1) * 2 + 1]\n"
         "end\n";
    // 折れ線の点列はチャンクの読み込み時に 1 回だけ作る。同じ点列は 1 本にまとめる
    // （関数の展開で同じ表が何度も出る）。関数が参照できる上位値（upvalue）は 60 個
    // までなので、本数が多いときは 1 つの表 CV に入れて CV[n] で引く。
    // 列の係数を持つブロック（poly / lookup2 / tf）の係数も同じ扱い。
    std::map<int, std::string> curveRef;  // ノード id → 点列（係数の列）を読む式
    bool usesPoly = false, usesLookup2 = false, usesTf = false, usesTDelay = false;
    for (const FormulaInstr& k : instrs_) {
        usesPoly = usesPoly || k.op == FormulaOp::Poly;
        usesLookup2 = usesLookup2 || k.op == FormulaOp::Lookup2;
        usesTf = usesTf || k.op == FormulaOp::Tf;
        usesTDelay = usesTDelay || k.op == FormulaOp::TDelay;
    }
    if (usesPoly) {
        o << "local function poly(K, x)\n"
             "  local n = K[0]\n"
             "  if n <= 0 then return 0.0 end\n"
             "  local y = K[1]\n"
             "  for i = 2, n do y = y * x + K[i] end\n"
             "  return y\n"
             "end\n";
    }
    if (usesLookup2) {
        o << "local function seg(K, o, n, v)\n"
             "  if n <= 1 or v <= K[o] then return 0, 0.0 end\n"
             "  if v >= K[o + n - 1] then return n - 1, 0.0 end\n"
             "  for i = 0, n - 2 do\n"
             "    local x1 = K[o + i + 1]\n"
             "    if v <= x1 then\n"
             "      local x0 = K[o + i]\n"
             "      local span = x1 - x0\n"
             "      local f = 0.0\n"
             "      if span > 1e-12 then f = (v - x0) / span end\n"
             "      return i, f\n"
             "    end\n"
             "  end\n"
             "  return n - 1, 0.0\n"
             "end\n"
             "local function lookup2(K, x, y)\n"
             "  local nx, ny = K[0], K[1]\n"
             "  local i, fx = seg(K, 2, nx, x)\n"
             "  local j, fy = seg(K, 2 + nx, ny, y)\n"
             "  local i1, j1 = min(i + 1, nx - 1), min(j + 1, ny - 1)\n"
             "  local zo = 2 + nx + ny\n"
             "  local z00, z01 = K[zo + i * ny + j], K[zo + i * ny + j1]\n"
             "  local z10, z11 = K[zo + i1 * ny + j], K[zo + i1 * ny + j1]\n"
             "  local za = z00 + (z01 - z00) * fy\n"
             "  local zb = z10 + (z11 - z10) * fy\n"
             "  return za + (zb - za) * fx\n"
             "end\n";
    }
    if (usesTDelay) {
        o << "local function tdelay(S, b, n, x, T, init, dt)\n"
             "  local t = S[b]\n"
             "  local w = S[b + 1]\n"
             "  S[b + 3 + w] = t; S[b + 3 + n + w] = x\n"
             "  w = w + 1.0; if w >= n then w = 0.0 end; S[b + 1] = w\n"
             "  local c = S[b + 2]; if c < n then c = c + 1.0; S[b + 2] = c end\n"
             "  S[b] = t + dt\n"
             "  if not (T > 0.0) then return x end\n"
             "  local target = t - T\n"
             "  local idx = w - 1.0; if idx < 0.0 then idx = idx + n end\n"
             "  local k = 0.0\n"
             "  while k <= c - 1.0 do\n"
             "    local j = idx - k; if j < 0.0 then j = j + n end\n"
             "    local tj = S[b + 3 + j]\n"
             "    if tj <= target then\n"
             "      if k == 0.0 then return S[b + 3 + n + j] end\n"
             "      local jn = j + 1.0; if jn >= n then jn = 0.0 end\n"
             "      local t1 = S[b + 3 + jn]\n"
             "      local v0 = S[b + 3 + n + j]\n"
             "      local span = t1 - tj\n"
             "      local f = 0.0\n"
             "      if span > 0.0 then f = (target - tj) / span end\n"
             "      return v0 + (S[b + 3 + n + jn] - v0) * f\n"
             "    end\n"
             "    k = k + 1.0\n"
             "  end\n"
             "  if target < 0.0 then return init end\n"
             "  local q = idx - (c - 1.0); if q < 0.0 then q = q + n end\n"
             "  return S[b + 3 + n + q]\n"
             "end\n";
    }
    if (usesTf) {
        o << "local W = ffi.new(\"double[?]\", " << std::max(work_, 1) << ")\n"
             "local function tf_out(K, S, b)\n"
             "  local n = K[1]\n"
             "  local co = 2 + n * n + n\n"
             "  local y = 0.0\n"
             "  for i = 0, n - 1 do y = y + K[co + i] * S[b + i] end\n"
             "  return y\n"
             "end\n"
             "local function tf_zoh(K, n, h, S, po)\n"
             "  local m = n + 1\n"
             "  local mm = m * m\n"
             "  local Mo, To, Eo, No = 0, mm, 2 * mm, 3 * mm\n"
             "  local Ao, Bo = 2, 2 + n * n\n"
             "  for i = 0, m - 1 do\n"
             "    for j = 0, m - 1 do\n"
             "      local v = 0.0\n"
             "      if i < n then if j < n then v = K[Ao + i * n + j] * h else v = K[Bo + i] * h end end\n"
             "      W[Mo + i * m + j] = v\n"
             "    end\n"
             "  end\n"
             "  local norm = 0.0\n"
             "  for i = 0, m - 1 do\n"
             "    local r = 0.0\n"
             "    for j = 0, m - 1 do r = r + abs(W[Mo + i * m + j]) end\n"
             "    if r > norm then norm = r end\n"
             "  end\n"
             "  local s, scale = 0, 1.0\n"
             "  while norm > 0.5 and s < 64 do norm = norm * 0.5; scale = scale * 0.5; s = s + 1 end\n"
             "  for q = 0, mm - 1 do W[Mo + q] = W[Mo + q] * scale end\n"
             "  for i = 0, m - 1 do\n"
             "    for j = 0, m - 1 do\n"
             "      local e = 0.0; if i == j then e = 1.0 end\n"
             "      W[To + i * m + j] = e; W[Eo + i * m + j] = e\n"
             "    end\n"
             "  end\n"
             "  for k = 1, 18 do\n"
             "    for i = 0, m - 1 do\n"
             "      for j = 0, m - 1 do\n"
             "        local acc = 0.0\n"
             "        for l = 0, m - 1 do acc = acc + W[To + i * m + l] * W[Mo + l * m + j] end\n"
             "        W[No + i * m + j] = acc / k\n"
             "      end\n"
             "    end\n"
             "    for q = 0, mm - 1 do W[To + q] = W[No + q]; W[Eo + q] = W[Eo + q] + W[To + q] end\n"
             "  end\n"
             "  for r = 1, s do\n"
             "    for i = 0, m - 1 do\n"
             "      for j = 0, m - 1 do\n"
             "        local acc = 0.0\n"
             "        for l = 0, m - 1 do acc = acc + W[Eo + i * m + l] * W[Eo + l * m + j] end\n"
             "        W[No + i * m + j] = acc\n"
             "      end\n"
             "    end\n"
             "    for q = 0, mm - 1 do W[Eo + q] = W[No + q] end\n"
             "  end\n"
             "  for i = 0, n - 1 do\n"
             "    for j = 0, n - 1 do S[po + i * n + j] = W[Eo + i * m + j] end\n"
             "    S[po + n * n + i] = W[Eo + i * m + n]\n"
             "  end\n"
             "end\n"
             "local function tf_step(K, S, b, u, dt)\n"
             "  local n = K[1]\n"
             "  if n <= 0 then return end\n"
             "  local P, Po, G, Go = K, 2, K, 2 + n * n\n"
             "  if not (K[0] > 0.5) then\n"
             "    if not (S[b + n] > 0.5 and S[b + n + 1] == dt) then\n"
             "      tf_zoh(K, n, dt, S, b + n + 2)\n"
             "      S[b + n] = 1.0; S[b + n + 1] = dt\n"
             "    end\n"
             "    P, Po, G, Go = S, b + n + 2, S, b + n + 2 + n * n\n"
             "  end\n"
             "  for i = 0, n - 1 do\n"
             "    local acc = 0.0\n"
             "    for j = 0, n - 1 do acc = acc + P[Po + i * n + j] * S[b + j] end\n"
             "    acc = acc + G[Go + i] * u\n"
             "    W[i] = acc\n"
             "  end\n"
             "  for i = 0, n - 1 do S[b + i] = W[i] end\n"
             "end\n";
    }
    {
        std::map<std::vector<double>, std::string> seen;
        std::vector<std::pair<std::string, std::vector<double>>> arrays;
        for (const FormulaInstr& k : instrs_) {
            if (k.op != FormulaOp::Curve && k.op != FormulaOp::Poly && k.op != FormulaOp::Lookup2 &&
                k.op != FormulaOp::Tf) {
                continue;
            }
            std::vector<double> pts(params_.begin() + k.paramBegin,
                                    params_.begin() + k.paramBegin + k.paramCount);
            auto it = seen.find(pts);
            if (it == seen.end()) {
                it = seen.emplace(pts, std::to_string(arrays.size() + 1)).first;
                arrays.emplace_back(it->second, pts);
            }
            curveRef[k.nodeId] = it->second;
        }
        const bool table = arrays.size() > 24;
        if (table) o << "local CV = {}\n";
        for (const auto& a : arrays) {
            o << (table ? "CV[" + a.first + "]" : "local curve_" + a.first)
              << " = ffi.new(\"double[?]\", " << std::max<std::size_t>(a.second.size(), 1) << ", {";
            for (std::size_t i = 0; i < a.second.size(); ++i) {
                if (i) o << ", ";
                o << fmtDouble(a.second[i]);
            }
            o << "})\n";
        }
        for (auto& kv : curveRef) kv.second = table ? "CV[" + kv.second + "]" : "curve_" + kv.second;
    }
    // ---- 値スロット → Lua の変数（レジスタの割り当て）----
    // Lua の関数が持てる局所変数は 200 個まで（LuaJIT も同じ）。命令ごとに local を
    // 作ると数百ノードの式（V6 の燃焼モデル・地震の式）で上限を超え、instantiate が
    // 失敗してインタプリタへ落ちていた。そこで:
    //   * 定数と入力は変数にせず、使う所へ直接書く（数・I[k]）
    //   * 残りのスロットは生存区間（定義 → 最後に読む命令）で変数を使い回す
    //   * それでも同時に生きる値が kMaxRegs を超えたぶんはチャンクの作業配列 X[k]
    // 値は同じ（同じ式を同じ順で計算し、入れる場所が違うだけ）。
    constexpr int kMaxRegs = 180;  // 引数 4 個と do ブロック内の局所変数の余裕を残す
    const int nInstr = int(instrs_.size());
    std::vector<std::string> expr(std::size_t(std::max(slots_, 1)));  // スロット → 読む式
    std::vector<int> lastUse(std::size_t(std::max(slots_, 1)), -1);
    for (int i = 0; i < nInstr; ++i) {
        for (int s : instrs_[std::size_t(i)].in) {
            if (s >= 0) lastUse[std::size_t(s)] = std::max(lastUse[std::size_t(s)], i);
        }
    }
    int regCount = 0, spillCount = 0;
    {
        std::vector<int> freeRegs, freeSpills;     // 空いた変数 / 配列の席
        std::vector<std::pair<int, int>> live;     // (最後に読む命令, 席: >= 0 変数, < 0 配列)
        for (int i = 0; i < nInstr; ++i) {
            const FormulaInstr& k = instrs_[std::size_t(i)];
            // この命令より前で読み終わった値の席を返す（この命令が読む値は返さない =
            // 出力を書いた後で入力を読む命令 = derivative などでも壊れない）。
            for (std::size_t j = 0; j < live.size();) {
                if (live[j].first < i) {
                    (live[j].second >= 0 ? freeRegs : freeSpills).push_back(live[j].second);
                    live[j] = live.back();
                    live.pop_back();
                } else {
                    ++j;
                }
            }
            for (int s : k.out) {
                if (s < 0) continue;
                if (k.op == FormulaOp::Const) {
                    const double c = params_[std::size_t(k.paramBegin)];
                    const std::string t = fmtDouble(c);
                    expr[std::size_t(s)] = (c < 0.0 || t[0] == '-') ? "(" + t + ")" : t;
                    continue;
                }
                if (k.op == FormulaOp::In) {
                    expr[std::size_t(s)] = "I[" + std::to_string(k.index) + "]";
                    continue;
                }
                int seat;
                if (!freeRegs.empty()) {
                    seat = freeRegs.back();
                    freeRegs.pop_back();
                } else if (regCount < kMaxRegs) {
                    seat = regCount++;
                } else if (!freeSpills.empty()) {
                    seat = freeSpills.back();
                    freeSpills.pop_back();
                } else {
                    seat = -1 - spillCount++;
                }
                expr[std::size_t(s)] = seat >= 0 ? "v" + std::to_string(seat)
                                                 : "X[" + std::to_string(-1 - seat) + "]";
                live.emplace_back(std::max(lastUse[std::size_t(s)], i), seat);
            }
        }
    }
    if (spillCount > 1024) {
        // 全組み合わせを展開した大きな式は JIT のトレースに収まらず、FFI の添字操作が
        // 1 回ずつ呼び出しになる。数値の表を最初に確保し、評価中は使い回す。
        o << "local X = {}\nfor i = 0, " << spillCount - 1 << " do X[i] = 0.0 end\n";
    } else if (spillCount > 0) {
        o << "local X = ffi.new(\"double[?]\", " << spillCount << ")\n";
    }
    o << "return function(I, O, S, dt)\n";
    for (int i = 0; i < regCount; i += 16) {
        o << "  local ";
        for (int j = i; j < std::min(regCount, i + 16); ++j) o << (j > i ? ", " : "") << "v" << j;
        o << "\n";
    }
    auto v = [&](int slot) { return slot >= 0 ? expr[std::size_t(slot)] : std::string("0.0"); };
    for (const FormulaInstr& k : instrs_) {
        if (k.op == FormulaOp::Const || k.op == FormulaOp::In) continue;  // 使う所へ直接書く
        const std::string a = v(k.in[0]), b = v(k.in[1]), c = v(k.in[2]);
        // 係数 i（インライン化した定数）と状態 i の添字。
        auto P = [&](int i) { return fmtDouble(params_[std::size_t(k.paramBegin + i)]); };
        auto S = [&](int i) { return std::to_string(k.index + i); };
        const std::string y0 = k.out[0] >= 0 ? v(k.out[0]) : std::string();
        const std::string r = k.out[0] >= 0 ? "  " + y0 + " = " : "  ";
        switch (k.op) {
            case FormulaOp::In: break;     // 使う所へ直接書く（上で飛ばしている）
            case FormulaOp::Const: break;
            case FormulaOp::Out: o << "  O[" << k.index << "] = " << a << "\n"; break;
            case FormulaOp::Dt: o << r << "dt\n"; break;
            case FormulaOp::Add: o << r << a << " + " << b << "\n"; break;
            case FormulaOp::Sub: o << r << a << " - " << b << "\n"; break;
            case FormulaOp::Mul: o << r << a << " * " << b << "\n"; break;
            case FormulaOp::Div: o << r << a << " / " << b << "\n"; break;
            case FormulaOp::Min: o << r << "min(" << a << ", " << b << ")\n"; break;
            case FormulaOp::Max: o << r << "max(" << a << ", " << b << ")\n"; break;
            case FormulaOp::Pow: o << r << "pow(" << a << ", " << b << ")\n"; break;
            case FormulaOp::Atan2: o << r << "atan2(" << a << ", " << b << ")\n"; break;
            case FormulaOp::Gt: o << r << "(" << a << " > " << b << ") and 1.0 or 0.0\n"; break;
            case FormulaOp::Lt: o << r << "(" << a << " < " << b << ") and 1.0 or 0.0\n"; break;
            case FormulaOp::Neg: o << r << "-" << a << "\n"; break;
            case FormulaOp::Abs: o << r << "abs(" << a << ")\n"; break;
            case FormulaOp::Sqrt: o << r << "sqrt(" << a << ")\n"; break;
            case FormulaOp::Sin: o << r << "sin(" << a << ")\n"; break;
            case FormulaOp::Cos: o << r << "cos(" << a << ")\n"; break;
            case FormulaOp::Tan: o << r << "tan(" << a << ")\n"; break;
            case FormulaOp::Atan: o << r << "atan(" << a << ")\n"; break;
            case FormulaOp::Exp: o << r << "exp(" << a << ")\n"; break;
            case FormulaOp::Log: o << r << "log(" << a << ")\n"; break;
            case FormulaOp::Sign:
                o << r << "(" << a << " < 0.0) and -1.0 or ((" << a << " > 0.0) and 1.0 or 0.0)\n";
                break;
            case FormulaOp::Clamp:
                o << r << "(" << a << " < " << b << ") and " << b << " or ((" << a << " > " << c
                  << ") and " << c << " or " << a << ")\n";
                break;
            case FormulaOp::Lerp: o << r << a << " + (" << b << " - " << a << ") * " << c << "\n"; break;
            case FormulaOp::Select: o << r << "(" << a << " > 0.5) and " << b << " or " << c << "\n"; break;
            case FormulaOp::Curve:
                o << r << "curve(" << curveRef[k.nodeId] << ", " << (k.paramCount / 2) << ", " << a << ")\n";
                break;
            case FormulaOp::Lag:
                o << "  do local y = S[" << k.index << "]; local al = 1.0; if " << b
                  << " > 0.0 then al = min(1.0, dt / " << b << ") end; y = y + (" << a
                  << " - y) * al; S[" << k.index << "] = y end\n"
                  << r << "S[" << k.index << "]\n";
                break;
            case FormulaOp::Integrate:
                o << r << "S[" << k.index << "]\n";
                break;
            case FormulaOp::IntegrateStore:
                o << "  do local y = S[" << k.index << "] + " << a << " * dt";
                if (k.paramCount >= 2) {
                    const std::string lo = fmtDouble(params_[std::size_t(k.paramBegin)]);
                    const std::string hi = fmtDouble(params_[std::size_t(k.paramBegin) + 1]);
                    o << "; if y < " << lo << " then y = " << lo << " elseif y > " << hi
                      << " then y = " << hi << " end";
                }
                o << "; S[" << k.index << "] = y end\n";
                break;
            // ---- 制御ブロック（インタプリタと同じ式・同じ順序）----
            case FormulaOp::Time:
                o << r << "S[" << k.index << "]\n"
                  << "  S[" << k.index << "] = " << y0 << " + dt\n";
                break;
            case FormulaOp::Gain:
                o << r << P(0) << " * " << a << "\n";
                break;
            case FormulaOp::Saturate:
                o << r << "(" << a << " < " << P(0) << ") and " << P(0) << " or ((" << a << " > "
                  << P(1) << ") and " << P(1) << " or " << a << ")\n";
                break;
            case FormulaOp::Deadzone:
                o << r << "(" << a << " < " << P(0) << ") and (" << a << " - " << P(0) << ") or (("
                  << a << " > " << P(1) << ") and (" << a << " - " << P(1) << ") or 0.0)\n";
                break;
            case FormulaOp::Delay:
                o << r << "(S[" << S(1) << "] > 0.5) and S[" << S(0) << "] or " << P(0) << "\n";
                break;
            case FormulaOp::DelayStore:
                o << "  S[" << S(0) << "] = " << a << "; S[" << S(1) << "] = 1.0\n";
                break;
            case FormulaOp::Floor: o << r << "floor(" << a << ")\n"; break;
            case FormulaOp::Ceil: o << r << "ceil(" << a << ")\n"; break;
            case FormulaOp::Round:
                o << r << "(" << a << " >= 0.0) and floor(" << a << " + 0.5) or -floor(-" << a
                  << " + 0.5)\n";
                break;
            case FormulaOp::Mod: o << r << a << " - " << b << " * floor(" << a << " / " << b << ")\n"; break;
            case FormulaOp::MovAvg:
                o << "  do local i = S[" << S(0) << "]; S[" << S(2) << " + i] = " << a
                  << "; i = i + 1.0; if i >= " << P(0) << " then i = 0.0 end; S[" << S(0)
                  << "] = i\n"
                  << "    local c = S[" << S(1) << "]; if c < " << P(0) << " then c = c + 1.0; S["
                  << S(1) << "] = c end\n"
                  << "    local sum = 0.0; for j = 0, c - 1 do sum = sum + S[" << S(2)
                  << " + j] end\n"
                  << "  " << y0 << " = sum / c end\n";
                break;
            case FormulaOp::Rand:
                o << "  do local x = S[" << S(0) << "]; if not (x > 0.5) then x = " << P(0)
                  << " end; x = x * 16807.0; x = x - 2147483647.0 * floor(x / 2147483647.0)\n"
                  << "    if x < 0.0 then x = x + 2147483647.0 end; if x >= 2147483647.0 then x = x - "
                     "2147483647.0 end\n"
                  << "    S[" << S(0) << "] = x; " << y0 << " = x / 2147483647.0 end\n";
                break;
            case FormulaOp::Asin: o << r << "asin(" << a << ")\n"; break;
            case FormulaOp::Acos: o << r << "acos(" << a << ")\n"; break;
            case FormulaOp::Sinh: o << r << "sinh(" << a << ")\n"; break;
            case FormulaOp::Cosh: o << r << "cosh(" << a << ")\n"; break;
            case FormulaOp::Tanh: o << r << "tanh(" << a << ")\n"; break;
            case FormulaOp::Log10: o << r << "log10(" << a << ")\n"; break;
            case FormulaOp::Ge: o << r << "(" << a << " >= " << b << ") and 1.0 or 0.0\n"; break;
            case FormulaOp::Le: o << r << "(" << a << " <= " << b << ") and 1.0 or 0.0\n"; break;
            case FormulaOp::Eq: o << r << "(" << a << " == " << b << ") and 1.0 or 0.0\n"; break;
            case FormulaOp::Ne: o << r << "(" << a << " ~= " << b << ") and 1.0 or 0.0\n"; break;
            case FormulaOp::And:
                o << r << "(" << a << " > 0.5 and " << b << " > 0.5) and 1.0 or 0.0\n";
                break;
            case FormulaOp::Or:
                o << r << "(" << a << " > 0.5 or " << b << " > 0.5) and 1.0 or 0.0\n";
                break;
            case FormulaOp::Xor:
                o << r << "((" << a << " > 0.5) ~= (" << b << " > 0.5)) and 1.0 or 0.0\n";
                break;
            case FormulaOp::Not: o << r << "(" << a << " > 0.5) and 0.0 or 1.0\n"; break;
            case FormulaOp::Randn:
                o << "  do local x = S[" << S(0) << "]; if not (x > 0.5) then x = " << P(0) << " end\n"
                  << "    x = x * 16807.0; x = x - 2147483647.0 * floor(x / 2147483647.0)\n"
                  << "    if x < 0.0 then x = x + 2147483647.0 end; if x >= 2147483647.0 then x = x - "
                     "2147483647.0 end\n"
                  << "    local u1 = x / 2147483647.0\n"
                  << "    x = x * 16807.0; x = x - 2147483647.0 * floor(x / 2147483647.0)\n"
                  << "    if x < 0.0 then x = x + 2147483647.0 end; if x >= 2147483647.0 then x = x - "
                     "2147483647.0 end\n"
                  << "    S[" << S(0) << "] = x; local u2 = x / 2147483647.0\n"
                  << "  " << y0 << " = sqrt(-2.0 * log(u1)) * cos(6.283185307179586 * u2) end\n";
                break;
            case FormulaOp::TDelay:
                o << r << "tdelay(S, " << k.index << ", " << P(1) << ", " << a << ", " << b << ", "
                  << P(0) << ", dt)\n";
                break;
            case FormulaOp::Poly: o << r << "poly(" << curveRef[k.nodeId] << ", " << a << ")\n"; break;
            case FormulaOp::Lookup2:
                o << r << "lookup2(" << curveRef[k.nodeId] << ", " << a << ", " << b << ")\n";
                break;
            case FormulaOp::Tf:
                o << r << "tf_out(" << curveRef[k.nodeId] << ", S, " << k.index << ")\n";
                break;
            case FormulaOp::TfStore:
                o << "  tf_step(" << curveRef[k.nodeId] << ", S, " << k.index << ", " << a << ", dt)\n";
                break;
            case FormulaOp::Derivative:
                o << r << "0.0\n"
                  << "  if S[" << S(1) << "] > 0.5 and dt > 0.0 then " << y0 << " = ("
                  << a << " - S[" << S(0) << "]) / dt end\n"
                  << "  S[" << S(0) << "] = " << a << "; S[" << S(1) << "] = 1.0\n";
                break;
            case FormulaOp::RateLimit: {
                const std::string& y = y0;
                const double rise = params_[std::size_t(k.paramBegin)];
                const double fall = params_[std::size_t(k.paramBegin) + 1];
                o << r << a << "\n"
                  << "  if S[" << S(1) << "] > 0.5 then local d = " << a << " - S[" << S(0)
                  << "]; ";
                // 0 以下の向きは制限なし（インタプリタは実行時に見るが、定数
                // なのでここで畳む - 結果は同じ）。
                if (rise > 0.0) {
                    o << "if d > " << P(0) << " * dt then " << y << " = S[" << S(0) << "] + "
                      << P(0) << " * dt";
                    if (fall > 0.0) o << " else";
                    else o << " end";
                }
                if (fall > 0.0) {
                    o << "if d < -(" << P(1) << " * dt) then " << y << " = S[" << S(0) << "] - "
                      << P(1) << " * dt end";
                }
                o << " end\n"
                  << "  S[" << S(0) << "] = " << y << "; S[" << S(1) << "] = 1.0\n";
                break;
            }
            case FormulaOp::Pid: {
                const std::string& u = y0;
                const double tf = params_[std::size_t(k.paramBegin) + 5];
                const double lo = params_[std::size_t(k.paramBegin) + 3];
                const double hi = params_[std::size_t(k.paramBegin) + 4];
                o << "  do\n"
                  << "    local e = " << a << "\n"
                  << "    local draw = 0.0\n"
                  << "    if S[" << S(3) << "] > 0.5 and dt > 0.0 then draw = (e - S[" << S(1)
                  << "]) / dt end\n"
                  << "    local d = draw\n";
                if (tf > 0.0) {
                    o << "    d = S[" << S(2) << "] + (draw - S[" << S(2) << "]) * (dt / (" << P(5)
                      << " + dt))\n";
                }
                o << "    local integ = S[" << S(0) << "] + " << P(1) << " * e * dt\n"
                  << "    local u = " << P(0) << " * e + integ + " << P(2) << " * d\n";
                if (lo < hi) {
                    o << "    if u > " << P(4) << " then u = " << P(4) << "; if " << P(1)
                      << " * e > 0.0 then integ = S[" << S(0) << "] end\n"
                      << "    elseif u < " << P(3) << " then u = " << P(3) << "; if " << P(1)
                      << " * e < 0.0 then integ = S[" << S(0) << "] end end\n";
                }
                o << "    S[" << S(0) << "] = integ; S[" << S(1) << "] = e; S[" << S(2)
                  << "] = d; S[" << S(3) << "] = 1.0\n"
                  << "    " << u << " = u\n"
                  << "  end\n";
                break;
            }
        }
    }
    o << "end\n";
    return o.str();
}

}  // namespace formula
}  // namespace wizengine
