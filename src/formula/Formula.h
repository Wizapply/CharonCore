#pragma once

#include <memory>
#include <string>
#include <vector>

// ノード式（計算式アセット。研究者が数式をノードで組む、スカラーの
// データフローグラフ）。特定の用途（車両など）には依存しない汎用の部品で、
// いまの使い手は制御器（control/ + ControlComponent）。
//
// 「ノードを Lua に変換して LuaJIT で回す」の中核で、ここには Lua も Chrono も
// 出てこない。持っているのは:
//   FormulaGraphDesc … 文書の値（ノード + ワイヤー）。<asset> の <formula>
//   FormulaProgram   … 検証と整列を済ませた線形の命令列。入力・出力は名前で
//                      結び（"joint:arm.angle" → I[0] のように）、状態を持つ
//                      ノードには状態スロットを割り当てる
//   FormulaInstance  … 1 実体の実行口。参照インタプリタ（C++）と LuaJIT
//                      （LuaFormula.h）の 2 通りがあり、同じ命令列から作るので
//                      結果は一致する（テストで確認）
// 数式のテキスト（"u = pid(ref - y, 2, 1, 0)"）との相互変換は FormulaText.h。
//
// ---- ノードの語彙 ------------------------------------------------------------
// 全部スカラー。ポートは入力 0..2、出力 0..1 の番号で、ワイヤーは
// (from, fromPort) → (to, port)。未接続の入力は 0（警告）。
//   in name=…        … 入力（名前は使う側が決める。制御器なら信号名）
//   out name=…       … 出力
//   const params=v   … 定数
//   dt               … ティックの dt
//   add sub mul div min max pow atan2 gt lt   … 2 入力
//   neg abs sqrt sin cos tan atan exp log sign … 1 入力
//   clamp(x, lo, hi)  lerp(a, b, t)  select(cond, a, b)
//   curve params="x0 y0 x1 y1 …"   … 折れ線（x 昇順）
//   lag(x, tau)       … 一次遅れ y += (x - y) * min(1, dt / tau)。状態 1
//   integrate(x) params="lo hi"（省略可）… 積分（前進オイラー: 出力はいまの
//                     状態、x dt の取り込みは命令列の最後）。**直達しない**ので
//                     delay と同じくフィードバックの輪を切れる（Simulink の
//                     積分器と同じ = 連続系 x' = f(x) を輪のまま組める）。状態 1
//
// ---- 制御ブロック（Simulink の基本ブロック相当。control/ が使う）-------------
// 係数は params（空白区切り、省略した値は既定）。状態は reset で 0 に戻る。
//   time               … 実行開始からの経過時間（最初の評価で 0）。状態 1
//   gain(x) params="k"                 … k x（既定 1）
//   saturate(x) params="lo hi"         … 範囲に収める（既定 -1 1）
//   deadzone(x) params="lo hi"         … lo..hi は 0、外は境界からの差（既定 -0.1 0.1）
//   delay(x) params="init"             … 単位遅延 z^-1。出力は前回の入力
//                                         （最初は init）。**直達しない**ので
//                                         フィードバックの輪はここで切れる
//                                         （循環の検査は delay の入力側を辿らない）
//   derivative(x)                      … (x - 前回の x) / dt（最初は 0）。状態 2
//   ratelimit(x) params="rise fall"    … 変化率を 1 秒あたり rise / fall に制限
//                                         （0 以下 = その向きは制限なし）。状態 2
//   pid(e) params="kp ki kd lo hi tf"  … 並列形 PID（既定 1 0 0 0 0 0）。
//                                         u = kp e + ∫ki e dt + kd de/dt。
//                                         lo < hi なら出力を制限し、飽和中は
//                                         飽和を深める向きの積分を止める
//                                         （アンチワインドアップ）。tf > 0 なら
//                                         微分に時定数 tf の一次フィルタ。状態 4
//   floor(x) ceil(x)                   … 切り捨て / 切り上げ
//   round(x)                           … 四捨五入（.5 は 0 から遠い方。x >= 0 なら floor(x + 0.5)）
//   mod(a, b)                          … a - b floor(a / b)（b と同じ符号。b = 0 は NaN）
//   movavg(x) params="n"               … 直近 n 回の評価の平均（n は 1..4096 の整数、既定 8。
//                                         埋まるまでは来た分の平均）。状態 2 + n
//   rand params="seed"                 … 0..1 の一様乱数（Park-Miller。種は 1..2^31-2 の整数、
//                                         既定 1。評価ごとに次の値、reset で種から）。状態 1
//
// ---- 数学・比較・論理（真 = 0.5 より大きい、結果は 1 / 0）---------------------
//   asin acos sinh cosh tanh log10      … 1 入力
//   ge le eq ne                         … a >= b、a <= b、a == b、a != b
//   and or xor                          … 2 入力の論理
//   not                                 … 1 入力の論理
//
// ---- 雑音・時間遅れ・表・多項式 ------------------------------------------------
//   randn params="seed"                … 標準正規分布の乱数（rand と同じ Park-Miller を 1 評価に
//                                         2 回進めて Box-Muller）。状態 1
//   tdelay(x, T) params="init n"       … 時間遅れ: T 秒前の x（記録した点の間は直線で補間）。
//                                         T <= 0 は x そのまま、記録を始める前（t - T < 0）は init、
//                                         記録が足りない（T が n 回の評価より長い）ときは一番古い
//                                         値。n = 記録する評価の数（2..65536、既定 1024）。
//                                         状態 3 + 2n。直達する（輪は delay で切る）
//
// ---- 列の係数を持つブロック（shape。params = 列の長さ（列の数だけ）+ 列の中身 + 数）----
//   poly(x) shape="L"                  … 多項式 c0 x^(n-1) + … + c(n-1)（Horner。列 = 係数、高次から）
//   lookup2(x, y) shape="LLL"          … 2 次元の表（列 = x の区切り・y の区切り・値 z。z は
//                                         x の行ごとに y の並び = z[i * ny + j]）。双線形補間、範囲の
//                                         外は端の値
//   tf(u) shape="LL"                   … 連続の伝達関数（分子・分母の係数、s の高次から）
//   dtf(u) shape="LL"                  … 離散の伝達関数（分子・分母の係数、z^-1 の昇順 = MATLAB の
//                                         filter(b, a)）。1 評価 = 1 サンプル
//   ss(u) shape="LLLN"                 … 連続の状態空間（A は行ごと n x n、B、C、D）
//   どれも直達しない（出力 = いまの状態から C x、状態の更新は命令列の最後）= integrate と
//   同じくフィードバックの輪を切れる。**直達項 D（分子と分母が同じ次数・ss の D）はノードに
//   持てない**: 数式のテキストは tf(u, …) + D * u に分けて起こす（formulaSplitDirect）。
//   連続の系は評価の dt で厳密に離散化する（零次ホールド = 行列の指数関数。dt が変わったときだけ
//   計算し直す）= 硬い系でも刻みが粗くても安定。次数は 16 まで。状態 n（連続は + 2 + n^2 + n）
namespace wizengine {
namespace formula {

struct FormulaNodeDesc {
    int id = 0;
    std::string kind;
    std::string name;            // in / out の名前
    std::vector<double> params;  // const の値、curve の点列、integrate の範囲
    double x = 0.0, y = 0.0;     // ノードエディタ上の位置（実行には無関係）
    // 数式の関数（def）を展開して作ったノードなら、その呼び出しの id
    // （FormulaGroupDesc::id、入れ子は内側）。空 = 一番外。実行には無関係で、文書にも
    // 書かない（テキストから起こすたびに付く）。ノードエディタが呼び出しを 1 つの箱に
    // まとめるのに使う。
    std::string group;
    // 名前とコメント（人が読むためのもの。実行には無関係で、formulaSignature にも入らない）。
    // テキストから起こした式では、label = その値を代入した変数の名前、note = 文に付けた
    // # コメント（起こすたびに付く）。ノードで組んだ式ではノードエディタで付け、文書の
    // <node label note> に残る（formulaToText はその名前の変数とコメントで書き出す）。
    std::string label;
    std::string note;
    // テキストの中の場所（テキストから起こしたときだけ。文書には書かない）: 見出し
    // （# ---- 見出し）と行。一番外の文のノードだけ（関数の中のノードは空と 0）。
    std::string section;
    int line = 0;
};

// 関数の呼び出し 1 回ぶん（数式のテキストの def を展開したもの）。テキストから起こした
// グラフだけが持つ派生物（文書には書かない）。
struct FormulaGroupDesc {
    std::string id;       // "cylinder#3"（呼び出しごとに一意）
    std::string func;     // 関数名
    std::string parent;   // 外側の呼び出しの id（空 = 一番外から呼んだ）
    int line = 0;         // 呼び出しを書いた行（数式のテキストの行）
    bool library = false; // 標準ライブラリの関数
    std::string module;   // use で読んだ関数ファイル（"lib/kinematics"）の関数ならその名前
    std::string label;    // 値を受け取る変数の名前（"T, wm, react"。式の途中の呼び出しなら空）
    std::string note;     // 呼び出しの文に付けたコメント
    std::string doc;      // 関数の説明（def の上のコメント）
    std::string section;  // 一番外から呼んだときの見出し（# ---- 見出し）
    std::vector<std::string> params;
    std::vector<std::string> outputs;
    // 引数 i / 出力 j の値を出すノードの id（-1 = 無い = 使われていない定数など）。箱へ入る
    // 線は paramNodes[i] から、箱から出る線は outputNodes[j] から引く。
    std::vector<int> paramNodes;
    std::vector<int> outputNodes;
};

struct FormulaWireDesc {
    int from = 0;
    int fromPort = 0;
    int to = 0;
    int port = 0;
};

struct FormulaGraphDesc {
    std::string name;
    std::vector<FormulaNodeDesc> nodes;
    std::vector<FormulaWireDesc> wires;
    // 関数の呼び出し（テキストから起こしたときだけ。FormulaNodeDesc::group が指す）。
    std::vector<FormulaGroupDesc> groups;
    // 数式のテキスト（FormulaText.h）。**空でなければテキストが正**で、nodes / wires は
    // そこから起こした派生物（実行はグラフ）。文書にはテキストだけを書き、読み込みで
    // 起こし直す（FormulaXml.h）。ノード / ワイヤーを直接編集したら空にする（グラフと
    // ずれたテキストを残さないため。位置だけの移動は保つ）= その式はノードが正になる。
    // 空なら式エディタは formulaToText で起こし直したテキストを見せる。
    std::string source;
    // グローバル（ライブラリ）の計算式なら assets/ 相対のファイル名
    // （"formulas/<名前>.xml"）。シーンの XML は <formula name file/> の参照だけを
    // 書き、中身はファイルが持つ（読込側の Scene が入れる）。空 = このシーン専用。
    std::string file;
};

// ノード語彙の定義（名前・入出力の数・状態の有無）。未知の名前は nullptr。
struct FormulaKindInfo {
    const char* name;
    int inputs;
    int outputs;
    int states;
    // 係数に列を持つブロック（poly / lookup2 / tf / dtf / ss）の引数の形: 'L' = 列、'N' = 数。
    // nullptr = 係数は数の並び（params をそのまま）。列を持つ種類の params は
    // 「列の長さ（列の数だけ）+ 列の中身を順に + 数」（formulaShapeSplit が分ける）。
    const char* shape = nullptr;
};
const FormulaKindInfo* formulaKind(const std::string& kind);
// 入力が出力へ直達しないノード（delay / integrate）。ワイヤーの循環検査と整列は、
// このノードへ入る線を「同じティックの依存」として数えない。
bool formulaBreaksFeedback(const std::string& kind);
// 列を持つ種類の params を列と数に分ける（形が合わなければ false と理由）。
bool formulaShapeSplit(const char* shape, const std::vector<double>& params,
                       std::vector<std::vector<double>>& lists, std::vector<double>& numbers,
                       std::string& error);
// 列と数から params を作る（formulaShapeSplit の逆）。
std::vector<double> formulaShapeJoin(const std::vector<std::vector<double>>& lists,
                                     const std::vector<double>& numbers);
// tf / dtf / ss の係数を状態空間 x' = A x + B u（dtf は x[k+1] = …）、y = C x + D u に直す
// （可制御正準形。A は行ごと）。n = 0 は直達だけの系。
bool formulaLinearSystem(const std::string& kind, const std::vector<double>& params, int& n,
                         std::vector<double>& A, std::vector<double>& B, std::vector<double>& C,
                         double& D, std::string& error);
// 直達項 D を除いた係数（tf / dtf は分子 - D 分母、先頭はちょうど 0。ss は D = 0）。
std::vector<double> formulaSplitDirect(const std::string& kind, const std::vector<double>& params,
                                       double D);
// 語彙の一覧（UI の追加メニュー用）。
const std::vector<FormulaKindInfo>& formulaKinds();

// ---- 命令列 ------------------------------------------------------------------
enum class FormulaOp {
    In, Out, Const, Dt,
    Add, Sub, Mul, Div, Min, Max, Pow, Atan2, Gt, Lt,
    Neg, Abs, Sqrt, Sin, Cos, Tan, Atan, Exp, Log, Sign,
    Clamp, Lerp, Select, Curve, Lag, Integrate,
    // 制御ブロック
    Time, Gain, Saturate, Deadzone, Delay, Derivative, RateLimit, Pid,
    // 丸め・剰余・移動平均・乱数
    Floor, Ceil, Round, Mod, MovAvg, Rand,
    // 数学・比較・論理
    Asin, Acos, Sinh, Cosh, Tanh, Log10, Ge, Le, Eq, Ne, And, Or, Xor, Not,
    // 雑音・時間遅れ・表・多項式・線形系
    Randn, TDelay, Lookup2, Poly, Tf,
    // delay / integrate / tf の取り込み（命令列の最後。in[0] = 入力、index = 状態の先頭）
    DelayStore, IntegrateStore, TfStore,
};

struct FormulaInstr {
    FormulaOp op = FormulaOp::Const;
    int nodeId = 0;
    int in[3] = {-1, -1, -1};   // 値スロット（-1 = 未接続 → 0）
    int out[2] = {-1, -1};      // 値スロット
    int index = -1;             // In / Out: 入出力の番号。状態を持つノード: 状態の先頭
    int paramBegin = 0;         // params_ の範囲（Const / Curve / Integrate / 制御ブロック）
    int paramCount = 0;
};

class FormulaInstance {
public:
    virtual ~FormulaInstance() = default;
    // in は inputs 個、out は outputs 個。失敗（実行時エラー）で false。
    virtual bool eval(const double* in, double* out, double dt) = 0;
    virtual void reset() = 0;
    virtual const char* backend() const = 0;
    // 状態の配列（stateCount 個。インタプリタと LuaJIT で並びが同じ = 写せば同じ続きになる。
    // 制御器がノードの値を見せる間だけインタプリタへ差し替えるのに使う）。
    virtual double* stateData() = 0;
    // 最後の評価の値スロット（slotCount 個 = ノードの値）。インタプリタだけ、LuaJIT は nullptr
    // （値は Lua の局所変数にあって読めない）。
    virtual const double* slotData() const { return nullptr; }
};

// 実体（インタプリタ / LuaJIT）はプログラムを shared_ptr で持つ。必ず
// compile() で作る（make_shared 経由 = shared_from_this が使える）。
class FormulaProgram : public std::enable_shared_from_this<FormulaProgram> {
public:
    // 検証と整列。errors が空でなければ実行できない（循環・未知のノード）。
    // warnings は「動くけれど意図と違うかもしれない」内容（未接続・未知の
    // 入出力名）。inputs / outputs は使う側が決める名前の並び。
    static std::shared_ptr<FormulaProgram> compile(
        const FormulaGraphDesc& graph, const std::vector<std::string>& inputs,
        const std::vector<std::string>& outputs, std::vector<std::string>& errors,
        std::vector<std::string>& warnings);

    const std::string& name() const { return name_; }
    const std::vector<FormulaInstr>& instructions() const { return instrs_; }
    const std::vector<double>& params() const { return params_; }
    int inputCount() const { return inputs_; }
    int outputCount() const { return outputs_; }
    int slotCount() const { return slots_; }
    int stateCount() const { return states_; }
    int workSize() const { return work_; }

    // C++ の参照インタプリタで実体を作る。
    std::unique_ptr<FormulaInstance> interpret() const;
    // Lua ソース（チャンクは function(I, O, S, dt) を返す）。LuaFormula が使う。
    std::string luaSource() const;

private:
    std::string name_;
    std::vector<FormulaInstr> instrs_;
    std::vector<double> params_;
    int inputs_ = 0;
    int outputs_ = 0;
    int slots_ = 0;
    int states_ = 0;
    int work_ = 0;  // tf / dtf / ss の作業領域（実体ごと 1 つ、ブロックの間で使い回す）
};

// 実行に効く中身（ノードの種類・名前・係数とワイヤー）の要約。ノードの
// 表示位置は含まない = ノードエディタでノードを動かしただけでは変わらない。
// 実行側（車両・制御器）が「作り直しが要るか」をこれで判定する（作り直すと
// 状態 = PID の積分や車の走行状態がリセットされるため）。
std::string formulaSignature(const FormulaGraphDesc& graph);

// 折れ線の補間（curve ノードと同じ定義。Lua 側も同じ式で書く）。
double formulaCurve(const double* xy, int count, double x);

}  // namespace formula
}  // namespace wizengine
