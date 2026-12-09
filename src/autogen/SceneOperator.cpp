#include "autogen/SceneOperator.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <thread>

#include "autogen/AiClients.h"
#include "autogen/SceneHistory.h"  // historyTimestamp
#include "core/Log.h"
#include "core/SafeName.h"
#include "core/Utf8.h"

namespace wizengine {
namespace autogen {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

namespace {

constexpr std::size_t kMaxActions = 32;
constexpr double kMaxHoldSeconds = 30.0;    // 1 つの wait / drive
constexpr double kMaxTotalSeconds = 120.0;  // 1 回の依頼の wait + drive の合計
constexpr std::size_t kMaxHistory = 30;     // シーンごとに覚える依頼の数
constexpr std::size_t kMaxLog = 60;

std::string fmt(double v) {
    char buf[64];
    std::snprintf(buf, sizeof buf, "%.4g", v);
    return buf;
}

double clampd(double v, double lo, double hi) {
    if (!std::isfinite(v)) return lo;
    return std::min(std::max(v, lo), hi);
}

// JSON の数（文字列で書かれた数も受ける - LLM はときどき "0.5" と書く）。
bool numberOf(const nlohmann::json& j, const char* key, double& out) {
    const auto it = j.find(key);
    if (it == j.end()) return false;
    if (it->is_number()) {
        out = it->get<double>();
        return std::isfinite(out);
    }
    if (it->is_string()) {
        try {
            std::size_t used = 0;
            const std::string s = it->get<std::string>();
            out = std::stod(s, &used);
            return used > 0 && std::isfinite(out);
        } catch (...) {
            return false;
        }
    }
    return false;
}

std::string stringOf(const nlohmann::json& j, const char* key) {
    const auto it = j.find(key);
    return (it != j.end() && it->is_string()) ? it->get<std::string>() : std::string();
}

// 返答から JSON の本体を取り出す（```json の囲み・前後の文は捨てる）。
std::string jsonBody(const std::string& text) {
    const std::size_t a = text.find('{');
    const std::size_t b = text.rfind('}');
    if (a == std::string::npos || b == std::string::npos || b < a) return std::string();
    return text.substr(a, b - a + 1);
}

std::string outcomeJa(const std::string& o) {
    if (o == "done") return "実行しました";
    if (o == "stopped") return "シミュレートが止まったので中断しました";
    if (o == "cancelled") return "キャンセルしました";
    return "失敗しました";
}

}  // namespace

// ---- 読み取りと確かめ ----------------------------------------------------------

bool parseOperatorReply(const std::string& text, const OperatorSurface& s, OperatorPlan& out,
                        std::string& error) {
    out = OperatorPlan{};
    const std::string body = jsonBody(text);
    if (body.empty()) {
        error = "the reply has no JSON object - reply with one JSON object only";
        return false;
    }
    const nlohmann::json j = nlohmann::json::parse(body, nullptr, false);
    if (j.is_discarded() || !j.is_object()) {
        error = "the reply is not valid JSON - reply with one JSON object only";
        return false;
    }
    out.reply = stringOf(j, "reply");
    const auto acts = j.find("actions");
    if (acts == j.end() || acts->is_null()) return true;  // 答えるだけ
    if (!acts->is_array()) {
        error = "\"actions\" must be an array";
        return false;
    }
    if (acts->size() > kMaxActions) {
        error = "too many actions (" + std::to_string(acts->size()) + "; at most " +
                std::to_string(kMaxActions) + ")";
        return false;
    }
    std::vector<std::string> problems;
    double total = 0.0;
    std::size_t index = 0;
    for (const auto& a : *acts) {
        ++index;
        const std::string where = "action " + std::to_string(index);
        if (!a.is_object()) {
            problems.push_back(where + " is not an object");
            continue;
        }
        const std::string kind = stringOf(a, "do");
        OpAction op;
        if (kind == "param") {
            op.kind = OpAction::Kind::Param;
            op.name = stringOf(a, "name");
            const auto p = std::find_if(s.params.begin(), s.params.end(),
                                        [&](const OperatorSurface::Param& x) {
                                            return x.name == op.name;
                                        });
            if (p == s.params.end()) {
                problems.push_back(where + ": there is no parameter \"" + op.name + "\"");
                continue;
            }
            double v = 0.0;
            const std::string option = stringOf(a, "option");
            if (!option.empty() && !p->options.empty()) {
                const auto o = std::find(p->options.begin(), p->options.end(), option);
                if (o == p->options.end()) {
                    problems.push_back(where + ": parameter \"" + op.name +
                                       "\" has no option \"" + option + "\"");
                    continue;
                }
                v = double(o - p->options.begin());
            } else if (!numberOf(a, "value", v)) {
                problems.push_back(where + ": parameter \"" + op.name + "\" needs a numeric \"value\"");
                continue;
            }
            op.value = clampd(v, p->min, p->max);
        } else if (kind == "drive") {
            if (!s.drivable) {
                problems.push_back(where + ": there is no vehicle to drive in this scene");
                continue;
            }
            op.kind = OpAction::Kind::Drive;
            numberOf(a, "throttle", op.throttle);
            numberOf(a, "brake", op.brake);
            numberOf(a, "steer", op.steer);
            numberOf(a, "handbrake", op.handbrake);
            op.throttle = clampd(op.throttle, 0.0, 1.0);
            op.brake = clampd(op.brake, 0.0, 1.0);
            op.steer = clampd(op.steer, -1.0, 1.0);
            op.handbrake = clampd(op.handbrake, 0.0, 1.0);
            op.seconds = 2.0;
            numberOf(a, "seconds", op.seconds);
            op.seconds = clampd(op.seconds, 0.1, kMaxHoldSeconds);
            total += op.seconds;
        } else if (kind == "message") {
            op.kind = OpAction::Kind::Message;
            op.name = stringOf(a, "name");
            if (op.name.empty() || sanitizeSafeName(op.name) != op.name) {
                problems.push_back(where + ": a message name uses only letters, digits, _ and -");
                continue;
            }
            if (!s.anyMessage &&
                std::find(s.messages.begin(), s.messages.end(), op.name) == s.messages.end()) {
                problems.push_back(where + ": no event graph listens for the message \"" +
                                   op.name + "\"");
                continue;
            }
        } else if (kind == "click") {
            op.kind = OpAction::Kind::Click;
            op.canvas = stringOf(a, "canvas");
            op.element = stringOf(a, "element");
            const bool known = std::any_of(s.buttons.begin(), s.buttons.end(),
                                           [&](const OperatorSurface::Button& b) {
                                               return b.canvas == op.canvas &&
                                                      b.element == op.element;
                                           });
            if (!known) {
                problems.push_back(where + ": there is no clickable button \"" + op.canvas + "/" +
                                   op.element + "\"");
                continue;
            }
        } else if (kind == "wait") {
            op.kind = OpAction::Kind::Wait;
            op.value = 1.0;
            numberOf(a, "seconds", op.value);
            op.value = clampd(op.value, 0.0, kMaxHoldSeconds);
            total += op.value;
        } else if (kind == "pause") {
            op.kind = OpAction::Kind::Pause;
        } else if (kind == "resume") {
            op.kind = OpAction::Kind::Resume;
        } else if (kind == "reset") {
            op.kind = OpAction::Kind::Reset;
        } else if (kind == "speed") {
            op.kind = OpAction::Kind::Speed;
            op.value = 1.0;
            if (!numberOf(a, "scale", op.value)) numberOf(a, "value", op.value);
            op.value = clampd(op.value, 0.01, 1.0);
        } else {
            problems.push_back(where + ": unknown \"do\": \"" + kind +
                               "\" (use param, drive, message, click, wait, pause, resume, "
                               "reset or speed)");
            continue;
        }
        out.actions.push_back(op);
    }
    if (total > kMaxTotalSeconds) {
        problems.push_back("waits and drive seconds add up to " + fmt(total) + " s (at most " +
                           fmt(kMaxTotalSeconds) + " s)");
    }
    if (!problems.empty()) {
        error.clear();
        for (const auto& p : problems) error += (error.empty() ? "" : "; ") + p;
        return false;
    }
    return true;
}

std::string describeAction(const OpAction& a) {
    switch (a.kind) {
        case OpAction::Kind::Param: return "パラメータ " + a.name + " = " + fmt(a.value);
        case OpAction::Kind::Drive: {
            std::string t = "運転 " + fmt(a.seconds) + " 秒（";
            std::string parts;
            auto add = [&](const char* label, double v) {
                if (v == 0.0) return;
                parts += (parts.empty() ? "" : "・") + std::string(label) + " " + fmt(v);
            };
            add("アクセル", a.throttle);
            add("ブレーキ", a.brake);
            add("ハンドル", a.steer);
            add("サイド", a.handbrake);
            return t + (parts.empty() ? "何も踏まない" : parts) + "）";
        }
        case OpAction::Kind::Message: return "メッセージ " + a.name + " を送る";
        case OpAction::Kind::Click: return "ボタン " + a.canvas + "/" + a.element + " を押す";
        case OpAction::Kind::Wait: return fmt(a.value) + " 秒待つ";
        case OpAction::Kind::Pause: return "一時停止";
        case OpAction::Kind::Resume: return "再開";
        case OpAction::Kind::Reset: return "最初から（Reset）";
        case OpAction::Kind::Speed: return "時間の速さ " + fmt(a.value) + "x";
    }
    return "?";
}

// ---- 指示文 --------------------------------------------------------------------

std::string operatorSystemPrompt() {
    return R"(You operate a physics simulation that is RUNNING in the Charon engine (Chrono physics, rendered and streamed to the user's browser). The user watches it and talks to you.

You can NOT change the scene: you cannot add, remove, move, resize or recolor objects, or change joints, lights, cameras, materials, controllers, formulas or event graphs. Scene editing is done in the editor mode with a different assistant. If the user asks for such a change, do not attempt it with actions; say in "reply" that they should stop the simulation (switch to the editor) and ask the editor AI.

What you CAN do is listed below. Use only the parameter names, message names and buttons that appear in the user's message.

Reply with ONE JSON object and nothing else:
{"reply": "<short answer to the user, in the user's language>", "actions": [ ... ]}

ACTIONS (objects in "actions", run one after another):
  {"do":"param","name":"<parameter>","value":<number>}
      set a control-panel parameter. The value is clamped to its range. For a parameter with
      options the value is the option index, or write "option":"<label>" instead of "value".
      A switch is 0 = off, 1 = on.
  {"do":"drive","throttle":0..1,"brake":0..1,"steer":-1..1,"handbrake":0..1,"seconds":0.1..30}
      hold the driving input for that many seconds, then release it (steer -1 = left,
      +1 = right). Only when the user's message says driving is available.
  {"do":"message","name":"<message>"}
      send a named message; event graphs with an onMessage node for that name react.
  {"do":"click","canvas":"<canvas>","element":"<button>"}
      press a UI button.
  {"do":"wait","seconds":0..30}
      wait (real time) before the next action.
  {"do":"pause"} / {"do":"resume"}
      pause / resume the simulation.
  {"do":"reset"}
      restart the simulation from the designed state.
  {"do":"speed","scale":0.01..1}
      time scale (1 = real time, 0.1 = ten times slower).

RULES
- At most 32 actions; all waits and drive seconds together at most 120 s.
- "actions" may be empty, for example when the user only asks about the current state.
- Numbers are plain JSON numbers without units, in the units the state shows.
- Answer questions about what is happening from the CURRENT STATE only; never invent values.
- Keep "reply" short (one to three sentences) and say what you did or why you could not.)";
}

std::string operatorUserPrompt(const OperatorSurface& s, const std::string& history,
                               const std::string& request) {
    std::string t;
    t += "CURRENT STATE\n";
    t += s.stateText.empty() ? std::string("(nothing measured)\n") : s.stateText;
    if (!t.empty() && t.back() != '\n') t += '\n';

    t += "\nCONTROL PANEL PARAMETERS\n";
    if (s.params.empty()) t += "(none)\n";
    for (const auto& p : s.params) {
        t += "- " + p.name;
        if (!p.label.empty() && p.label != p.name) t += " (\"" + p.label + "\")";
        t += ": value " + fmt(p.value);
        if (!p.options.empty()) {
            t += ", options";
            for (std::size_t i = 0; i < p.options.size(); ++i) {
                t += (i ? ", " : " ") + std::to_string(i) + " = \"" + p.options[i] + "\"";
            }
        } else if (p.isSwitch) {
            t += ", switch (0 = off, 1 = on)";
        } else {
            t += ", range " + fmt(p.min) + " .. " + fmt(p.max);
            if (p.step > 0.0) t += ", step " + fmt(p.step);
        }
        t += "\n";
    }

    t += "\nMESSAGES the event graphs listen for: ";
    if (s.anyMessage) t += "any name";
    if (!s.messages.empty()) {
        t += s.anyMessage ? ", including " : "";
        for (std::size_t i = 0; i < s.messages.size(); ++i) t += (i ? ", " : "") + s.messages[i];
    }
    if (!s.anyMessage && s.messages.empty()) t += "(none)";
    t += "\n";

    t += "UI BUTTONS (canvas/element): ";
    if (s.buttons.empty()) t += "(none)";
    for (std::size_t i = 0; i < s.buttons.size(); ++i) {
        t += (i ? ", " : "") + s.buttons[i].canvas + "/" + s.buttons[i].element;
    }
    t += "\n";
    t += std::string("DRIVING: ") + (s.drivable ? "available" : "not available (no vehicle)") +
         "\n";

    if (!history.empty()) {
        t += "\nEARLIER REQUESTS IN THIS SCENE (oldest first)\n" + history;
        if (t.back() != '\n') t += '\n';
    }
    t += "\nREQUEST\n" + request + "\n";
    return t;
}

// ---- 実行係 --------------------------------------------------------------------

struct SceneOperator::Shared {
    mutable std::mutex m;
    // exec の関数（Scene を触る）を呼んでいる間だけ持つ。shutdown はこれを取ってから
    // 戻る = 呼び手が Scene を壊す前に、走っている操作が終わっている。
    std::mutex execM;
    bool alive = true;
    bool busy = false;
    std::atomic<bool> cancel{false};
    std::string stage;
    double progress = 0.0;
    std::deque<std::string> log;
    int seq = 0;
    bool lastOk = false;
    std::string lastMessage;
    std::map<std::string, std::deque<OperatorEntry>> history;  // シーン名 → 依頼

    void addLog(const std::string& line) {
        std::lock_guard<std::mutex> lk(m);
        log.push_back(line);
        while (log.size() > kMaxLog) log.pop_front();
        ++seq;
    }
    // ワーカーが例外で抜けたときの後始末: busy を下ろして「失敗」で終える。
    void failWorker(const char* what) {
        std::lock_guard<std::mutex> lk(m);
        lastOk = false;
        lastMessage = std::string("内部エラー: ") + what;
        log.push_back(lastMessage);
        ++seq;
        busy = false;
        stage = "failed";
    }
    void setStage(const std::string& s, double p) {
        std::lock_guard<std::mutex> lk(m);
        if (stage == "cancelling") return;
        stage = s;
        progress = p;
        ++seq;
    }
};

SceneOperator::SceneOperator(AiConfig cfg)
    : cfg_(std::move(cfg)), st_(std::make_shared<Shared>()) {}

SceneOperator::~SceneOperator() { shutdown(); }

void SceneOperator::shutdown() {
    {
        std::lock_guard<std::mutex> lk(st_->m);
        st_->alive = false;
        st_->cancel.store(true);
    }
    std::lock_guard<std::mutex> wait(st_->execM);  // 走っている操作の終わりを待つ
}

void SceneOperator::cancel() {
    std::lock_guard<std::mutex> lk(st_->m);
    if (!st_->busy || st_->stage == "cancelling") return;
    st_->cancel.store(true);
    st_->stage = "cancelling";
    st_->log.push_back("キャンセルしています...");
    ++st_->seq;
}

bool SceneOperator::busy() const {
    std::lock_guard<std::mutex> lk(st_->m);
    return st_->busy;
}

void SceneOperator::clearHistory(const std::string& sceneName) {
    std::lock_guard<std::mutex> lk(st_->m);
    st_->history.erase(sceneName);
    ++st_->seq;
}

bool SceneOperator::start(const std::string& sceneName, const std::string& request,
                          OperatorSurface surface, OperatorExec exec, std::string& whyNot) {
    std::string history;
    {
        std::lock_guard<std::mutex> lk(st_->m);
        if (!st_->alive) {
            whyNot = "終了処理中です";
            return false;
        }
        if (st_->busy) {
            whyNot = "前の操作がまだ終わっていません";
            return false;
        }
        st_->busy = true;
        st_->cancel.store(false);
        st_->stage = "llm";
        st_->progress = 0.0;
        st_->log.clear();
        st_->log.push_back("依頼: " + (request.size() > 120
                                         ? request.substr(0, utf8PrefixLength(request, 120)) + "..."
                                         : request));
        st_->lastMessage.clear();
        ++st_->seq;
        // これまでの流れ（直近 historyEntries 件）。
        const auto it = st_->history.find(sceneName);
        if (it != st_->history.end() && cfg_.historyEntries > 0) {
            const auto& list = it->second;
            const std::size_t n = std::min(list.size(), std::size_t(cfg_.historyEntries));
            for (std::size_t i = list.size() - n; i < list.size(); ++i) {
                const OperatorEntry& e = list[i];
                history += "- [" + e.time + "] request: \"" + e.request + "\"; you replied: \"" +
                           e.reply + "\"; actions done: " +
                           (e.actions.empty() ? std::string("none") : std::to_string(e.actions.size())) +
                           "; outcome: " + e.outcome + "\n";
            }
        }
    }
    LOGI("ai", "operator started");
    std::shared_ptr<Shared> st = st_;
    AiConfig cfg = cfg_;
    auto worker = [st, cfg, sceneName, request, surface = std::move(surface),
                   exec = std::move(exec), history]() {
        OperatorEntry entry;
        entry.time = historyTimestamp();
        entry.request = request;
        auto cancelled = [&] { return st->cancel.load(); };
        auto alive = [&] {
            std::lock_guard<std::mutex> lk(st->m);
            return st->alive;
        };
        // Scene を触る口は execM の下で、終了処理の後は呼ばない。
        auto live = [&] {
            std::lock_guard<std::mutex> lk(st->execM);
            return alive() && exec.live();
        };
        auto run = [&](const OpAction& a, std::string& why) {
            std::lock_guard<std::mutex> lk(st->execM);
            if (!alive()) {
                why = "終了処理中";
                return false;
            }
            return exec.run(a, why);
        };

        // ---- LLM ----
        std::vector<ChatMessage> messages;
        messages.push_back({"system", operatorSystemPrompt()});
        messages.push_back({"user", operatorUserPrompt(surface, history, request)});
        OperatorPlan plan;
        std::string failure;
        std::string lastReply;
        std::vector<std::string> problems;
        for (int round = 0; round <= std::max(0, cfg.llmRepairs); ++round) {
            if (cancelled()) break;
            st->addLog(round == 0 ? "LLM に問い合わせています..."
                                  : "LLM に直させています（" + std::to_string(round) + " 回目）...");
            ChatResult r;
            try {
                r = chatComplete(cfg, messages);
            } catch (const std::exception& e) {
                r.ok = false;
                r.error = e.what();
            }
            if (!r.ok) {
                failure = "LLM に接続できませんでした: " + r.error;
                LOGW("ai", "operator: LLM request failed: %s", r.error.c_str());
                break;
            }
            lastReply = r.content;
            std::string err;
            if (parseOperatorReply(r.content, surface, plan, err)) {
                failure.clear();
                break;
            }
            problems.push_back(err);
            LOGW("ai", "operator: reply rejected: %s", err.c_str());
            st->addLog("返答に問題がありました: " + err);
            failure = "LLM の返答を使えませんでした（" + err + "）";
            messages.push_back({"assistant", r.content});
            messages.push_back({"user", "Your reply had problems: " + err +
                                            "\nReply again with the corrected JSON object only."});
        }
        // 往復を書き残す（<generatedDir>/last_operate.txt。キーは入らない）。
        {
            std::error_code ec;
            const fs::path path = fs::path(cfg.assetRoot) / cfg.generatedDir / "last_operate.txt";
            fs::create_directories(path.parent_path(), ec);
            std::ofstream f(path, std::ios::binary | std::ios::trunc);
            if (f) {
                f << "# model: " << cfg.llmModel << "\n";
                for (const auto& m : messages) {
                    f << "\n======== " << m.role << " ========\n" << m.content << "\n";
                }
                f << "\n======== assistant (last) ========\n" << lastReply << "\n";
                f << "\n======== engine check: " << problems.size() << " problem(s) ========\n";
                for (const auto& p : problems) f << "- " << p << "\n";
            }
        }

        std::string outcome;
        if (cancelled()) {
            outcome = "cancelled";
        } else if (!failure.empty()) {
            outcome = "failed: " + failure;
        } else {
            entry.reply = plan.reply;
            if (!plan.reply.empty()) st->addLog("返事: " + plan.reply);
            // ---- 実行 ----
            outcome = "done";
            const std::size_t total = plan.actions.size();
            bool driving = false;
            auto release = [&] {
                if (!driving) return;
                OpAction zero;
                zero.kind = OpAction::Kind::Drive;
                std::string why;
                run(zero, why);
                driving = false;
            };
            // wait / drive の間の待ち（0.1 秒ごとに止める条件を見る）。false = 止める。
            auto hold = [&](double seconds) {
                const auto until =
                    Clock::now() + std::chrono::milliseconds(
                                       static_cast<long long>(std::max(0.0, seconds) * 1000.0));
                while (Clock::now() < until) {
                    if (cancelled()) { outcome = "cancelled"; return false; }
                    if (!live()) { outcome = "stopped"; return false; }
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                }
                return true;
            };
            for (std::size_t i = 0; i < total; ++i) {
                if (cancelled()) { outcome = "cancelled"; break; }
                if (!live()) { outcome = "stopped"; break; }
                st->setStage("run", total ? double(i) / double(total) : 1.0);
                const OpAction& a = plan.actions[i];
                const std::string line = describeAction(a);
                st->addLog("▶ " + line);
                if (a.kind == OpAction::Kind::Wait) {
                    if (!hold(a.value)) break;
                    entry.actions.push_back(line);
                    continue;
                }
                std::string why;
                if (!run(a, why)) {
                    st->addLog("  できませんでした: " + why);
                    entry.actions.push_back(line + "（失敗: " + why + "）");
                    continue;
                }
                entry.actions.push_back(line);
                if (a.kind == OpAction::Kind::Drive) {
                    driving = true;
                    const bool ok = hold(a.seconds);
                    release();
                    if (!ok) break;
                }
            }
            release();
        }

        entry.outcome = outcome;
        std::lock_guard<std::mutex> lk(st->m);
        if (st->alive) {
            auto& list = st->history[sceneName];
            list.push_back(entry);
            while (list.size() > kMaxHistory) list.pop_front();
        }
        st->lastOk = outcome == "done";
        st->lastMessage = outcome.rfind("failed: ", 0) == 0 ? outcome.substr(8) : outcomeJa(outcome);
        st->log.push_back(st->lastMessage);
        while (st->log.size() > kMaxLog) st->log.pop_front();
        ++st->seq;
        st->busy = false;
        st->stage = st->lastOk ? "done" : "failed";
        if (st->lastOk) st->progress = 1.0;
        if (st->alive) LOGI("ai", "operator finished: %s", outcome.c_str());
    };
    // 切り離したスレッドで未捕捉の例外はプロセスごと落とす（std::terminate）。本体が
    // 自分で受けていない所（適用・撮影・画像の符号化・ファイルへの記録・メモリ不足）で
    // 投げても、その依頼だけを失敗にして続ける。
    std::thread([st, worker = std::move(worker)]() {
        try {
            worker();
        } catch (const std::exception& e) {
            LOGE("ai", "operator worker threw: %s", e.what());
            st->failWorker(e.what());
        } catch (...) {
            LOGE("ai", "operator worker threw an unknown exception");
            st->failWorker("unknown exception");
        }
    }).detach();
    return true;
}

nlohmann::json SceneOperator::statusJson(const std::string& sceneName) const {
    nlohmann::json j;
    std::lock_guard<std::mutex> lk(st_->m);
    j["busy"] = st_->busy;
    j["stage"] = st_->stage;
    j["progress"] = st_->progress;
    j["seq"] = st_->seq;
    j["log"] = nlohmann::json(std::vector<std::string>(st_->log.begin(), st_->log.end()));
    j["lastOk"] = st_->lastOk;
    j["message"] = st_->lastMessage;
    j["historyLimit"] = cfg_.historyEntries;
    j["history"] = nlohmann::json::array();
    const auto it = st_->history.find(sceneName);
    if (it != st_->history.end()) {
        for (const auto& e : it->second) {
            j["history"].push_back({{"time", e.time},
                                    {"request", e.request},
                                    {"reply", e.reply},
                                    {"actions", e.actions},
                                    {"outcome", e.outcome}});
        }
    }
    return j;
}

}  // namespace autogen
}  // namespace wizengine
