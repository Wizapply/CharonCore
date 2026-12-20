#pragma once

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "autogen/AiConfig.h"

// シミュレート中の AI（操作 AI）。エディタの AI（SceneGenerator = シーンの文書を書く）とは
// 別の係で、**シーンは書き換えない**。できるのは走っているシミュレーションへの操作だけ:
//
//   param   … 制御盤のパラメータの値（edit.param.set と同じ口 = 値だけ）
//   drive   … 運転の入力（drive。seconds 秒だけ保って離す）
//   message … イベントのトリガー OnMessage へ名前で合図（Scene::postMessage）
//   click   … UI のボタンを名前で押す（OnUiClick が受ける）
//   wait / pause / resume / reset / speed … 待つ・一時停止・再開・最初から・時間の速さ
//
//   依頼文 + 今の様子（OperatorSurface: 操作できる物と計測値。AutoGenComponent が集める）
//          + これまでの流れ（この係が覚えている、シーンごと・メモリだけ）
//       ──► LLM（OpenAI 互換。接続先はエディタの AI と同じ ai.llm）── JSON の操作の並び
//            │ 読めない・無い名前を指した、は理由を付けて直させる（cfg.llmRepairs 回）
//            ▼
//   切り離したスレッドが順に実行（wait / drive の間は 0.1 秒ごとにキャンセルと
//   「まだシミュレート中か」を見る。エディタへ戻ったらそこで止める）
//
// Chrono も Filament も知らない（文書層も見ない）。実際の操作は OperatorExec の関数
// （AutoGenComponent が Scene のコマンドの口へつなぐ）がする。
namespace wizengine {
namespace autogen {

// 操作できる物と今の様子（依頼のたびに今のシーンから作る）。
struct OperatorSurface {
    struct Param {
        std::string name, label;
        double value = 0.0, min = 0.0, max = 1.0, step = 0.0;
        std::vector<std::string> options;  // 選択肢（値は番号）。空 = 数値
        bool isSwitch = false;             // 0 / 1 のスイッチ
    };
    std::vector<Param> params;
    // OnMessage が受ける名前（付いているかに関わらず、イベントアセットの全部から）。
    std::vector<std::string> messages;
    bool anyMessage = false;  // 名前を問わず受けるノードがある（どの名前でも送ってよい）
    struct Button {
        std::string canvas, element;
    };
    std::vector<Button> buttons;  // 名前で押せる UI のボタン
    bool drivable = false;        // 車両（剛体の車両・ノード＆ビーム構造）がある
    // 今の様子（英語。時刻・一時停止・速さ・車の計測値・制御器の出力・変数・物の位置）。
    std::string stateText;
};

struct OpAction {
    enum class Kind { Param, Drive, Message, Click, Wait, Pause, Resume, Reset, Speed };
    Kind kind = Kind::Wait;
    std::string name;             // param / message
    std::string canvas, element;  // click
    double value = 0.0;           // param の値 / speed の倍率 / wait の秒数
    double throttle = 0.0, brake = 0.0, steer = 0.0, handbrake = 0.0;  // drive
    double seconds = 0.0;         // drive を保つ秒数
};

struct OperatorPlan {
    std::string reply;  // ユーザーへの返事（依頼の言葉で）
    std::vector<OpAction> actions;
};

// LLM の返答（JSON。コードの囲みや前後の文は許す）を読んで確かめる。だめなら false と
// 理由（英語 = そのまま LLM へ返して直させる）。値は範囲へ丸める。
bool parseOperatorReply(const std::string& text, const OperatorSurface& surface,
                        OperatorPlan& out, std::string& error);
// ブラウザに出す 1 行（日本語）。
std::string describeAction(const OpAction& a);
// 指示文（英語）。
std::string operatorSystemPrompt();
std::string operatorUserPrompt(const OperatorSurface& surface, const std::string& history,
                               const std::string& request);

// 実行の口（ワーカースレッドから呼ばれる）。
struct OperatorExec {
    // まだ操作してよいか（シミュレート中で、依頼したときと同じ走り）。false なら止める。
    std::function<bool()> live;
    // 1 つ実行する（Wait 以外。Drive は値を入れるだけ = 離すのはこの係が値 0 の Drive で）。
    // 失敗は false と理由（日本語。ログに出る）。
    std::function<bool(const OpAction&, std::string& why)> run;
};

// 1 回の依頼の記録（ブラウザの会話と、次の依頼で LLM に渡す「これまでの流れ」）。
struct OperatorEntry {
    std::string time;
    std::string request;
    std::string reply;
    std::vector<std::string> actions;  // 実行した操作（日本語の 1 行ずつ）
    std::string outcome;  // "done" / "stopped" / "cancelled" / "failed: ..."（英語）
};

class SceneOperator {
public:
    explicit SceneOperator(AiConfig cfg);
    ~SceneOperator();  // shutdown() と同じ

    SceneOperator(const SceneOperator&) = delete;
    SceneOperator& operator=(const SceneOperator&) = delete;

    // 走っていれば false（whyNot に日本語の理由）。
    bool start(const std::string& sceneName, const std::string& request,
               OperatorSurface surface, OperatorExec exec, std::string& whyNot);
    void cancel();
    // 以後 exec を呼ばない（Scene より先に呼ぶ）。走っている通信は待たない。
    void shutdown();
    bool busy() const;

    // /scene の ai.op（進み・ログ・このシーンの会話）。
    nlohmann::json statusJson(const std::string& sceneName) const;
    void clearHistory(const std::string& sceneName);

private:
    struct Shared;
    AiConfig cfg_;
    std::shared_ptr<Shared> st_;
};

}  // namespace autogen
}  // namespace wizengine
