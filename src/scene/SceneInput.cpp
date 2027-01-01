// キーボード・ゲームパッド・HMD のコントローラのボタンの受け渡しと、それを使うイベントのノード。
//
//   * postKey / postPad（INPUT）… `key` / `pad` コマンドを、押した・離したの並びと、いまの状態にする。
//   * collectStepInput（PHYSICS）… 物理のステップの頭で 1 回だけ取り出す。
//   * runInputVars（PHYSICS）… 続けて、キー・パッド・HMD のトリガーから繋いだ「計算式へ送る」（SetVar）だけを
//     動かす。制御器はこの後に走るので、押したそのステップで var: に届く。計算式は入力を直接読まない。
//     ほかのアクションは、物理の後の runEventGraph が同じ入力で動かす。
//   * runIdleInput（PHYSICS）… ステップの無いパス（一時停止・スローモーションの合間）では、物理を触らない
//     アクション（再開・Reset・カメラ）だけをここで動かす。押し離しは並びに残り、次のステップで
//     ほかのアクションと計算式が受ける。
//
// 押したままの状態には期限がある（送り手は 300 ms までの間隔で送り直す）。通信が切れて「離した」が
// 届かなくても、押しっぱなしにならない。
#include "scene/Scene.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include "core/Clock.h"
#include "core/Log.h"

namespace ed = wizengine::editor;
namespace pad = wizengine::pad;

namespace {
constexpr auto kHeldFor = std::chrono::milliseconds(800);
constexpr std::size_t kMaxEdges = 128;  // 溜める押した・離したの上限（一時停止の間など）

template <class T>
void pushEdge(std::vector<T>& list, T edge) {
    if (list.size() >= kMaxEdges) list.erase(list.begin());
    list.push_back(std::move(edge));
}
}  // namespace

bool Scene::postKey(const std::string& name, std::size_t camera, KeyAction action) {
    if (name.empty() || editor_.isEditor()) return false;
    std::lock_guard<std::mutex> lk(postMutex_);
    rollInputEpoch();
    if (action != KeyAction::Tap) {
        const auto id = std::make_pair(camera, name);
        if (action == KeyAction::Up) {
            if (heldKeys_.erase(id)) pushEdge(postedKeys_, KeyEdge{name, false, camera});
            return true;
        }
        // 切断して離した通知が来ない場合にも止める。Reset 後に更新だけで再発進させない。
        const auto now = std::chrono::steady_clock::now();
        const auto until = now + kHeldFor;
        auto it = heldKeys_.find(id);
        if (action == KeyAction::Refresh) {
            if (it != heldKeys_.end() && it->second > now) it->second = until;
            return true;
        }
        if (it != heldKeys_.end() && it->second > now) return true;
        if (heldKeys_.size() >= 64) return false;
        heldKeys_[id] = until;
    }
    pushEdge(postedKeys_, KeyEdge{name, true, camera});
    return true;
}

bool Scene::postPad(int index, std::size_t camera, wizengine::pad::State state) {
    if (index < 0 || index >= wizengine::pad::kSlots) return false;
    std::lock_guard<std::mutex> lk(postMutex_);
    rollInputEpoch();
    const auto now = std::chrono::steady_clock::now();
    auto it = pads_.find({camera, index});
    if (it == pads_.end()) {
        if (!state.connected) return true;
        it = pads_.emplace(std::make_pair(camera, index), PadSource{}).first;
    }
    PadSource& p = it->second;
    if (p.until <= now) releasePad(p);
    wizengine::pad::tidy(state, p.raw);
    p.raw = state.buttons;
    p.ignored &= p.raw;
    // エディタの間に押していたボタンは、シミュレートを始めても離すまで押したことにしない。
    if (editor_.isEditor()) p.ignored = p.raw;
    p.now = state;
    p.now.buttons &= ~p.ignored;
    p.until = now + kHeldFor;
    updatePad(index, camera);
    return !editor_.isEditor();
}

void Scene::releasePad(PadSource& p) {
    p.ignored = p.raw;
    p.now = wizengine::pad::State{};
}

// 同じ番号のパッドを読んでいる所（ブラウザのページ・窓）を 1 つに重ね、変わったボタンを並びへ積む。
// 2 つのページが同じパッドを読んでいても、押したのは 1 回。
void Scene::updatePad(int index, std::size_t camera) {
    wizengine::pad::State merged;
    for (const auto& kv : pads_) {
        if (kv.first.second == index) wizengine::pad::merge(merged, kv.second.now);
    }
    PadSlot& slot = padSlots_[std::size_t(index)];
    const std::uint32_t changed = merged.buttons ^ slot.state.buttons;
    for (int b = 0; b < wizengine::pad::kButtons; ++b) {
        if (!(changed & (1u << b))) continue;
        pushEdge(postedPads_, PadEdge{index, b, (merged.buttons & (1u << b)) != 0, camera});
    }
    if (changed) slot.camera = camera;
    slot.state = merged;
}

// モードの世代が変わっていたら、前の走行の入力を捨てる（postMutex_ の下）。
void Scene::rollInputEpoch() {
    const std::uint64_t epoch = editor_.modeEpoch();
    if (inputEpoch_ == epoch) return;
    inputEpoch_ = epoch;
    clearInput();
}

void Scene::clearInput() {
    postedKeys_.clear();
    heldKeys_.clear();
    postedPads_.clear();
    // 押したままのボタンは、いちど離すまで押したことにしない（ボタンで Reset するシーンが、
    // 押している間ずっと Reset を繰り返さない）。スティックとトリガーの量はそのまま続く。
    for (auto& kv : pads_) {
        kv.second.ignored = kv.second.raw;
        kv.second.now.buttons = 0;
    }
    for (PadSlot& s : padSlots_) s.state.buttons = 0;
}

void Scene::resetInput() {
    std::lock_guard<std::mutex> lk(postMutex_);
    clearInput();
    stepInput_ = StepInput{};
}

void Scene::collectStepInput() {
    StepInput& in = stepInput_;
    in.keys.clear();
    in.heldKeys.clear();
    in.pads.clear();
    std::lock_guard<std::mutex> lk(postMutex_);
    rollInputEpoch();
    expireInput();
    readHeldInput(in);
    in.keys.swap(postedKeys_);
    in.pads.swap(postedPads_);
}

void Scene::expireInput() {
    const auto now = std::chrono::steady_clock::now();
    for (auto it = heldKeys_.begin(); it != heldKeys_.end();) {
        if (it->second > now) {
            ++it;
            continue;
        }
        pushEdge(postedKeys_, KeyEdge{it->first.second, false, it->first.first});
        it = heldKeys_.erase(it);
    }
    for (auto it = pads_.begin(); it != pads_.end(); ++it) {
        if (it->second.until > now || !it->second.now.connected) continue;
        releasePad(it->second);
        updatePad(it->first.second, it->first.first);
    }
}

void Scene::readHeldInput(StepInput& in) {
    const double now = wizengine::steadyNowSeconds();
    in.wallDt = std::min(0.1, std::max(0.0, now - inputReadAt_));  // 止まっていたぶんは数えない
    inputReadAt_ = now;
    for (const auto& kv : heldKeys_) in.heldKeys.emplace(kv.first.second, kv.first.first);
    in.pad = padSlots_;
}

// ---- イベントのノード（PHYSICS）-------------------------------------------------

void Scene::collectInputTriggers(const ed::NodeDesc& n, const GraphContext& base, const StepInput& in,
                                 std::vector<GraphContext>& fires) const {
    const bool hold = n.prop == "hold";
    const auto fire = [&](std::size_t camera, bool seen) {
        GraphContext c = base;
        c.camera = camera;
        c.idleSeen = seen;
        if (hold) {
            c.continuous = true;
            c.amount = in.wallDt;
        }
        fires.push_back(c);
    };
    // hold は、1 ステップより短く押して離したときも、そのステップだけは押していたことにする。
    if (n.kind == ed::NodeKind::OnKey) {
        if (hold) {
            const auto it = n.element.empty() ? in.heldKeys.begin() : in.heldKeys.find(n.element);
            if (it != in.heldKeys.end()) return fire(it->second, false);
            for (const KeyEdge& k : in.keys) {
                if (k.down && (n.element.empty() || n.element == k.name)) return fire(k.camera, k.seen);
            }
            return;
        }
        for (const KeyEdge& k : in.keys) {
            if (k.down != (n.prop == "press")) continue;
            if (n.element.empty() || n.element == k.name) fire(k.camera, k.seen);
        }
        return;
    }
    // パッドは「どれでも」か 1 台、HMD は「どちらの手でも」か片手。
    const bool hand = n.kind == ed::NodeKind::OnHand;
    const int button = hand ? pad::indexOf(pad::handButtons(), n.element)
                            : pad::indexOf(pad::buttonNames(), n.element);
    const auto wanted = [&](int slot) {
        if (hand != (slot >= pad::kPads)) return false;
        if (hand) return n.text.empty() || n.text == (slot == pad::kPads ? "left" : "right");
        return n.value == 0.0 || int(n.value) - 1 == slot;
    };
    const int axis = ed::nodeAxis(n);
    if (axis >= 0) {
        // スティックなどの量: 0 でない間、毎ステップ（量 = いちばん大きく倒した物）。
        const PadSlot* most = nullptr;
        for (int slot = 0; slot < pad::kSlots; ++slot) {
            const PadSlot& s = in.pad[std::size_t(slot)];
            const double v = std::abs(s.state.axis[std::size_t(axis)]);
            if (!wanted(slot) || v == 0.0) continue;
            if (!most || v > std::abs(most->state.axis[std::size_t(axis)])) most = &s;
        }
        if (!most) return;
        fire(most->camera, false);
        fires.back().value = most->state.axis[std::size_t(axis)];
        fires.back().amount *= fires.back().value;
        return;
    }
    if (hold) {
        const std::uint32_t mask = button < 0 ? ~0u : 1u << button;
        for (int slot = 0; slot < pad::kSlots; ++slot) {
            const PadSlot& s = in.pad[std::size_t(slot)];
            if (!wanted(slot) || !(s.state.buttons & mask)) continue;
            fire(s.camera, false);
            return;
        }
        for (const PadEdge& p : in.pads) {
            if (p.down && wanted(p.pad) && (button < 0 || button == p.button)) return fire(p.camera, p.seen);
        }
        return;
    }
    for (const PadEdge& p : in.pads) {
        if (p.down != (n.prop == "press") || !wanted(p.pad)) continue;
        if (button < 0 || button == p.button) fire(p.camera, p.seen);
    }
}

void Scene::runInputVars() {
    refreshGraph();
    std::vector<GraphContext> fires;
    for (const auto& inst : graphRt_.instances) {
        const ed::EventAssetDesc& asset = graphRt_.assets[inst.asset];
        for (const auto& n : asset.nodes) {
            if (!ed::nodeIsButton(n.kind)) continue;
            GraphContext base;
            base.self = inst.owner;
            fires.clear();
            collectInputTriggers(n, base, stepInput_, fires);
            if (fires.empty()) continue;
            for (const auto& w : asset.wires) {
                if (w.from != n.id) continue;
                for (const auto& an : asset.nodes) {
                    if (an.id != w.to) continue;
                    if (an.kind != ed::NodeKind::SetVar) break;
                    editor_.noteNodeFired(asset.name, an.id);
                    for (const auto& ctx : fires) sendVar(an, ctx);
                    break;
                }
            }
        }
    }
    // 送り方 while の変数: 前のステップの後（触れた・UI のボタン）と、いま集めたぶんの合計。無ければ 0。
    for (auto& kv : graphRt_.whileVars) {
        for (auto& c : components_) c->onEventVar(*this, kv.first, kv.second, false);
        kv.second = 0.0;
    }
}

void Scene::sendVar(const ed::NodeDesc& n, const GraphContext& ctx) {
    if (n.element.empty()) return;
    const double v = n.value * ctx.value;
    if (n.prop == "while") {
        graphRt_.whileVars[n.element] += v;
        return;
    }
    for (auto& c : components_) c->onEventVar(*this, n.element, v, n.prop == "add");
}

void Scene::runIdleInput() {
    StepInput in;
    {
        std::lock_guard<std::mutex> lk(postMutex_);
        rollInputEpoch();
        expireInput();
        readHeldInput(in);
        for (KeyEdge& k : postedKeys_) {
            if (!k.seen) in.keys.push_back(k);
            k.seen = true;
        }
        for (PadEdge& p : postedPads_) {
            if (!p.seen) in.pads.push_back(p);
            p.seen = true;
        }
    }
    const bool held = !in.heldKeys.empty() ||
                      std::any_of(in.pad.begin(), in.pad.end(),
                                  [](const PadSlot& s) {
                                      const auto& a = s.state.axis;
                                      return s.state.buttons != 0 ||
                                             std::any_of(a.begin(), a.end(), [](double v) { return v != 0.0; });
                                  });
    if (!held && in.keys.empty() && in.pads.empty()) return;
    refreshGraph();
    std::vector<GraphContext> fires;
    for (const auto& inst : graphRt_.instances) {
        const ed::EventAssetDesc& asset = graphRt_.assets[inst.asset];
        for (const auto& n : asset.nodes) {
            if (!ed::nodeIsButton(n.kind)) continue;
            GraphContext base;
            base.self = inst.owner;
            fires.clear();
            collectInputTriggers(n, base, in, fires);
            if (fires.empty()) continue;
            bool ran = false;
            for (const auto& w : asset.wires) {
                if (w.from != n.id) continue;
                for (const auto& an : asset.nodes) {
                    if (an.id != w.to) continue;
                    if (!ed::nodeRunsIdle(an.kind)) break;
                    ran = true;
                    editor_.noteNodeFired(asset.name, an.id);
                    for (const auto& ctx : fires) runGraphAction(an, ctx, 0.0);
                    break;
                }
            }
            if (ran) editor_.noteNodeFired(asset.name, n.id);
        }
    }
}

// アプリの操作（一時停止・Reset・速さなど）。どれも「頼む」だけで、効くのはこのステップの外。
void Scene::runAppControl(const ed::NodeDesc& n, const GraphContext& ctx) {
    if (ctx.continuous || ctx.idleSeen) return;  // 押している間に何度も切り替えない
    if (n.prop == "pause") {
        postCommand(ctx.camera, {{"cmd", "pause"}});
    } else if (n.prop == "reset") {
        requestReset();
    } else if (n.prop == "slower" || n.prop == "faster") {
        postCommand(ctx.camera, {{"cmd", "timescale"}, {"step", n.prop == "slower" ? -1 : 1}});
    } else if (n.prop == "mute") {
        const bool muted = !audioMuted_.load();
        audioMuted_.store(muted);
        LOGI("audio", "%s by the scene", muted ? "muted" : "unmuted");
    } else if (n.prop == "opentable") {
        requestTableDialog(n.element.empty() ? "*" : n.element);
    } else if (n.prop == "quit") {
        requestQuit();
    }
}

// キーやボタンでカメラを動かす（マウスの量で動かすのは runInputEvents）。step の x = 右、y = 上。
void Scene::runCameraStep(const ed::NodeDesc& n, const GraphContext& ctx) {
    if (ctx.idleSeen) return;
    const std::size_t index = n.target >= 0 ? std::size_t(n.target) : ctx.camera;
    if (index >= cameras_.size()) return;
    CameraObject& cam = camera(index);
    const double x = n.vec.x * ctx.amount, y = n.vec.y * ctx.amount;
    if (n.kind == ed::NodeKind::CameraRotate) {
        constexpr double kRad = 3.14159265358979323846 / 180.0;
        if (cam.isXr()) cam.xrLook(-x * kRad, y * kRad);  // 右を向く・上を向く
        else cam.orbit(x * kRad, y * kRad);
    } else if (cam.isXr()) {
        return;  // 一人称のリグは歩いて動く
    } else if (n.kind == ed::NodeKind::CameraPan) {
        cam.pan(-x, y);
    } else {
        cam.dolly(-x * ed::kInputZoomPerNotch);  // + = 寄る
    }
}