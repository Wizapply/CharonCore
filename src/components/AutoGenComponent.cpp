#include "components/AutoGenComponent.h"

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <thread>
#include <cmath>
#include <cstdio>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "autogen/SceneDigest.h"
#include "autogen/SceneHistory.h"
#include "core/Log.h"
#include "core/MathConstants.h"
#include "core/Utf8.h"
#include "document/SceneDocument.h"
#include "render/Renderer.h"
#include "scene/EditorState.h"
#include "scene/Scene.h"

namespace ag = wizengine::autogen;

namespace {

// 依頼文の上限（文字数ではなくバイト。日本語で 1300 字ほど）。LLM への
// 1 往復で済む長さに抑える。
constexpr std::size_t kMaxPromptBytes = 4000;

// 見直しの撮影: 適用の Op を積んでから撮るまでの最短の待ち。物理スレッドが Op を
// 適用し（次のパス）、RENDER スレッドがレンダラブルを作り、glTF を読み込み、
// 環境マップを差し替えるまで。積み残しの Op がある間はさらに待つ。
constexpr auto kSettle = std::chrono::milliseconds(1500);
// ワーカーが撮影を待つ上限（描画が止まっている = 視聴者がいない間など）。
constexpr auto kSnapshotWait = std::chrono::seconds(20);

using wizengine::kPi;

// 視点（オービット）→ 目の位置。CameraObject と同じ式
// （azimuth は Y 軸まわり、0 で +Z の側から見る。elevation は水平から上向き）。
wizengine::Vec3d orbitEye(const wizengine::Vec3d& target, double azimuth,
                          double elevation, double radius) {
    return {target.x + radius * std::cos(elevation) * std::sin(azimuth),
            target.y + radius * std::sin(elevation),
            target.z + radius * std::cos(elevation) * std::cos(azimuth)};
}

struct ShotPlan {
    std::string view;  // LLM へ渡す説明（英語）
    wizengine::Vec3d eye, target;
};

// 撮る視点を決める: エディタカメラ（ユーザーが見ている絵）と、シーンの物を
// 囲む球に合わせた正面・横・上。物が 1 つも無ければ原点付近を見る。
std::vector<ShotPlan> planShots(const wizengine::editor::SceneDocument& doc,
                                std::size_t editorCam) {
    namespace ed = wizengine::editor;
    using wizengine::Vec3d;
    // 物の外接球（各物の中心 + 大きさの半分の対角）。
    Vec3d lo{1e30, 1e30, 1e30}, hi{-1e30, -1e30, -1e30};
    int count = 0;
    for (const auto& b : doc.bodies) {
        const double r =
            b.shape == ed::ShapeKind::Box
                ? 0.5 * std::sqrt(b.size.x * b.size.x + b.size.y * b.size.y +
                                  b.size.z * b.size.z)
                : 0.5 * std::max(b.size.x, 0.1);
        lo = {std::min(lo.x, b.position.x - r), std::min(lo.y, b.position.y - r),
              std::min(lo.z, b.position.z - r)};
        hi = {std::max(hi.x, b.position.x + r), std::max(hi.y, b.position.y + r),
              std::max(hi.z, b.position.z + r)};
        ++count;
    }
    Vec3d center{0.0, 0.5, 0.0};
    double radius = 2.0;
    if (count > 0) {
        center = {(lo.x + hi.x) * 0.5, (lo.y + hi.y) * 0.5, (lo.z + hi.z) * 0.5};
        const double dx = hi.x - lo.x, dy = hi.y - lo.y, dz = hi.z - lo.z;
        radius = std::max(0.5 * std::sqrt(dx * dx + dy * dy + dz * dz), 0.5);
    }
    // 縦の画角 45°（Renderer::kFovDegrees）で球が収まる距離 = r / sin(22.5°) ≒ 2.61 r。
    const double dist = std::max(radius * 2.7, 1.5);
    const double deg = kPi / 180.0;

    std::vector<ShotPlan> plans;
    {
        ed::CameraPose cam;
        if (editorCam < doc.cameras.size()) cam = doc.cameras[editorCam];
        else if (!doc.cameras.empty()) cam = doc.cameras.front();
        plans.push_back({"the editor camera (the view the user sees first)",
                         orbitEye(cam.target, cam.azimuth, cam.elevation, cam.radius),
                         cam.target});
    }
    plans.push_back({"front, from +Z looking toward -Z (image right = +X, image up = +Y)",
                     orbitEye(center, 0.0, 15.0 * deg, dist), center});
    plans.push_back({"right side, from +X looking toward -X (image right = -Z, image up = +Y)",
                     orbitEye(center, 90.0 * deg, 15.0 * deg, dist), center});
    plans.push_back({"top, from above looking down (image up = -Z, image right = +X)",
                     orbitEye(center, 0.0, 80.0 * deg, dist), center});
    return plans;
}

}  // namespace

AutoGenComponent::AutoGenComponent(ag::AiConfig cfg)
    : generator_(cfg),
      operator_(cfg),
      history_(std::make_shared<ag::SceneHistoryStore>(
          (std::filesystem::path(cfg.assetRoot) / cfg.generatedDir / "history").string())) {
    const auto& c = generator_.config();
    if (c.llmConfigured()) {
        LOGI("ai", "scene generation: LLM %s (%s)", c.llmModel.c_str(), c.llmUrl.c_str());
    } else {
        LOGI("ai", "scene generation: off (set ai.llm.model in config.json to enable)");
    }
}

bool AutoGenComponent::onCommand(Scene& scene, std::size_t camIndex,
                                 const nlohmann::json& msg) {
    const std::string cmd = msg.value("cmd", "");
    if (cmd != "ai.generate" && cmd != "ai.cancel" && cmd != "ai.history.clear" &&
        cmd != "ai.operate") {
        return false;
    }
    EditorState& state = scene.editor();
    // 取り消しはどのページ・どのモードからでも（走っている方が止まる）。
    if (cmd == "ai.cancel") {
        generator_.cancel();
        operator_.cancel();
        return true;
    }
    // シミュレートの AI（操作）: シミュレート中・どのカメラのページからでも。
    if (cmd == "ai.operate") return operate(scene, camIndex, msg);
    // 会話を消す: 今のモードの AI のぶん。
    if (cmd == "ai.history.clear") {
        if (!state.isEditor()) {
            operator_.clearHistory(state.sceneFile());
            state.setStatus("AI: このシーンのシミュレートの会話を消しました");
            return true;
        }
        if (camIndex != scene.editorCamera()) return true;
        history_->clear(state.sceneFile());
        state.setStatus("AI: このシーンの履歴を消しました");
        return true;
    }
    // エディタの AI（シーンを書き換える）= エディタモード × エディタカメラのページだけ。
    if (camIndex != scene.editorCamera() || !state.isEditor()) {
        state.setStatus(state.isEditor()
                            ? "AI シーン生成はエディタモードの Editor Camera のページで使えます"
                            : "シミュレート中はシーンを生成・編集できません（エディタへ戻ってください）");
        return true;
    }

    ag::GenRequest req;
    req.prompt = (msg.contains("prompt") && msg["prompt"].is_string())
                     ? msg["prompt"].get<std::string>()
                     : std::string();
    if (req.prompt.size() > kMaxPromptBytes) {
        req.prompt.resize(wizengine::utf8PrefixLength(req.prompt, kMaxPromptBytes));
    }
    req.mode = ag::genModeFromName(
        (msg.contains("mode") && msg["mode"].is_string()) ? msg["mode"].get<std::string>()
                                                          : std::string(),
        ag::GenMode::New);
    if (req.prompt.empty()) {
        state.setStatus("AI: 依頼文が空です");
        return true;
    }
    const std::size_t editorCam = scene.editorCamera();

    // 選んでいる物（エディタカメラのページの選択）を、文書の中の番号（削除済みを
    // 詰めた番号 = document() の bodies の添字）に直す。ロックは数えるときだけ。
    int selectedDocIndex = -1;
    const bool useSelection = !(msg.contains("useSelection") &&
                                msg["useSelection"].is_boolean() &&
                                !msg["useSelection"].get<bool>());
    if (useSelection && req.mode != ag::GenMode::New) {
        const std::size_t sel = scene.boxController(editorCam).selected();
        auto lk = scene.lockObjects();
        if (scene.objectAlive(sel)) {
            int k = 0;
            for (std::size_t i = 0; i < sel; ++i) {
                if (scene.objectAlive(i)) ++k;
            }
            selectedDocIndex = k;
        }
    }

    // 今のシーン（INPUT スレッドで写す。document は自分でロックを取る）。名前の無い
    // 物には LLM が名前で指せるよう "body<番号>" を付けた写しを送る（編集モードでは
    // 返ってきた文書にそのまま残る = 適用後は名前付きになる）。
    namespace ed = wizengine::editor;
    ed::SceneDocument doc = scene.document();
    // 名前を付ける前の今のシーン（ユーザーの変更の記録と、その基準に使う）。
    const ed::SceneDocument raw = doc;
    if (req.mode != ag::GenMode::New) ag::nameUnnamedBodies(doc);

    // 依頼文の @名前 を確かめる（無い名前のまま LLM へ送ると、似た名前の別の物を
    // 黙って書き換えるか、新しく作ってしまう）。
    const ag::Mentions mentions = ag::resolveMentions(req.prompt, ag::mentionableNames(doc));
    if (req.mode == ag::GenMode::New && (!mentions.found.empty() || !mentions.unknown.empty())) {
        state.setStatus("AI: 「新規」では今のシーンの物を @ で指せません（「編集」か「追加」を選んでください）");
        return true;
    }
    if (!mentions.unknown.empty()) {
        std::string list;
        for (std::size_t i = 0; i < mentions.unknown.size() && i < 5; ++i) {
            list += (i ? "、@" : "@") + mentions.unknown[i];
        }
        state.setStatus("AI: シーンに無い名前です: " + list +
                        "（オブジェクト・ジョイント・ライトの名前を @ の後に書いてください）");
        return true;
    }
    req.editorCamera = int(editorCam);
    req.currentCameras = doc.cameras;  // 「新規」で LLM が書かなかったスロットを埋める
    if (req.mode != ag::GenMode::New) {
        req.currentXml = ed::toXmlText(doc);
        if (selectedDocIndex >= 0 && std::size_t(selectedDocIndex) < doc.bodies.size()) {
            req.focus.push_back(doc.bodies[std::size_t(selectedDocIndex)].name);
        }
    }

    // ---- これまでの流れ（SceneHistory.h）--------------------------------------
    // 前回 AI が適用し終えたシーン（基準）から今までに変わった所 = ユーザーが手で
    // 変えた所を 1 件として記録し、基準を今へ進める（同じ変更を 2 回書かない）。
    const std::string sceneName = state.sceneFile();
    {
        const std::string baseXml = history_->baseline(sceneName);
        ed::SceneDocument base;
        std::string err;
        if (!baseXml.empty() && ed::parseXml(baseXml, base, err)) {
            const std::vector<std::string> changes = ag::diffScenes(base, raw);
            if (!changes.empty()) {
                ag::HistoryEntry e;
                e.time = ag::historyTimestamp();
                e.source = "user";
                e.changes = changes;
                history_->addWithBaseline(sceneName, std::move(e), ed::toXmlText(raw));
                LOGI("ai", "history: recorded %zu hand edits for scene '%s'", changes.size(),
                     sceneName.c_str());
            }
        }
    }
    if (generator_.config().historyEntries > 0) {
        req.history = ag::formatHistory(
            history_->entries(sceneName, std::size_t(generator_.config().historyEntries)));
    }

    // 見直しの撮影（ai.vision.rounds が 0 なら渡さない = 見直さない）。ワーカー
    // スレッドから呼ばれ、RENDER スレッドが撮り終えるまで待つ。
    ag::SnapshotFn snapshot;
    if (generator_.config().visionRounds > 0) {
        auto q = snap_;
        const int w = generator_.config().visionWidth;
        const int h = std::max(2, (w * 9 / 16) & ~1);  // 16:9（偶数）
        snapshot = [q, w, h](ag::SnapshotSet& out, std::string& err) {
            std::unique_lock<std::mutex> lk(q->mutex);
            if (q->closed) {
                err = "shutting down";
                return false;
            }
            q->requested = true;
            q->done = false;
            q->error.clear();
            q->result = ag::SnapshotSet{};
            q->width = w;
            q->height = h;
            q->notBefore = std::chrono::steady_clock::now() + kSettle;
            const bool woke =
                q->cv.wait_for(lk, kSnapshotWait, [&] { return q->done || q->closed; });
            if (!woke || !q->done) {
                q->requested = false;
                err = q->closed ? "shutting down"
                                : "the render thread did not take the snapshot in time";
                return false;
            }
            q->done = false;
            if (!q->error.empty()) {
                err = q->error;
                return false;
            }
            out = std::move(q->result);
            return true;
        };
    }
    const ag::GenMode mode = req.mode;  // req は start へ渡す（move）ので先に写す

    // 終わったときの履歴の記録。AI が変えた所 = 依頼の直前のシーン（LLM に見せた
    // 写し）と、適用し終えた直後のシーン（物理スレッドが EditorState の aiBaseline に
    // 置く）の差。積んだ Op の数だけ基準の番号が進むのを待ってから読む（見直しで
    // 直したぶんも含めた最後の姿）。
    auto pushed = std::make_shared<std::atomic<int>>(0);
    const std::uint64_t seq0 = state.aiBaselineSeq();
    auto hist = history_;
    auto q = snap_;
    const std::string prompt = req.prompt;
    auto pre = std::make_shared<const ed::SceneDocument>(doc);
    ag::SceneGenerator::DoneFn done = [hist, q, &state, sceneName, mode, prompt, pre, pushed,
                                       seq0](const ag::GenOutcome& res, bool applied,
                                             int revisions) {
        ag::HistoryEntry e;
        e.time = ag::historyTimestamp();
        e.source = "ai";
        e.mode = ag::genModeName(mode);
        e.request = prompt;
        if (!applied) {
            e.outcome = res.ok ? "cancelled - nothing was applied" : "failed - nothing was applied";
            hist->add(sceneName, std::move(e));
            return;
        }
        // 適用の完了を待つ（物理スレッドが Op を drain して適用するまで。ふつうは
        // 数十 ms）。終了処理が始まったら EditorState に触らず抜ける。
        std::string after;
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        for (;;) {
            {
                std::lock_guard<std::mutex> lk(q->mutex);
                if (q->closed) return;
                if (state.aiBaselineSeq() >= seq0 + std::uint64_t(pushed->load())) {
                    after = state.aiBaseline();
                    break;
                }
            }
            if (std::chrono::steady_clock::now() > until) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        e.outcome = "applied";
        if (revisions > 0) {
            e.outcome += "; revised " + std::to_string(revisions) +
                         "x after looking at screenshots";
        }
        for (const auto& p : res.rockyParts) {
            std::string who;
            for (const auto& b : p.bodies) who += (who.empty() ? "" : ", ") + b;
            e.rocky.push_back((who.empty() ? p.name : who) + ": " + p.description);
        }
        ed::SceneDocument post;
        std::string err;
        if (after.empty() || !ed::parseXml(after, post, err)) {
            e.outcome += " (the resulting changes are unknown)";
            hist->add(sceneName, std::move(e));
            return;
        }
        e.changes = mode == ag::GenMode::New ? ag::describeNewScene(post)
                                             : ag::diffScenes(*pre, post);
        hist->addWithBaseline(sceneName, std::move(e), std::move(after));
    };

    std::string whyNot;
    const bool started = generator_.start(
        std::move(req),
        // ワーカースレッドから。物理スレッドへ Op を積むだけ（EditorState の
        // キューはスレッド安全）。適用の結果（警告の件数）は物理スレッドが
        // ステータスに出す。"ai" の印 = 適用し終えたシーンを AI の基準として
        // 覚えさせる（SceneEdit の xml / xml.append）。
        [&state, editorCam, pushed](const ag::GenOutcome& res) {
            // シミュレート中はシーンを書き換えない（生成の途中でシミュレートへ切り替えた）。
            if (!state.isEditor()) {
                state.setStatus("AI: シミュレート中なので、生成したシーンは適用しませんでした");
                return false;
            }
            EditorState::Op op;
            op.kind = res.mode == ag::GenMode::Append ? "xml.append" : "xml";
            op.args = {{"text", res.xml}, {"ai", true}};
            op.camera = editorCam;
            pushed->fetch_add(1);
            state.push(std::move(op));
            return true;
        },
        whyNot, std::move(snapshot), std::move(done));
    if (started) {
        std::string what = "AI: シーンを生成しています...";
        if (mode != ag::GenMode::New) {
            // 何を「指している」と受け取ったかを見せる（ずれていたらすぐ分かる）。
            std::string pointed;
            if (selectedDocIndex >= 0 && std::size_t(selectedDocIndex) < doc.bodies.size()) {
                pointed = "選択中 " + doc.bodies[std::size_t(selectedDocIndex)].name;
            }
            for (const auto& m : mentions.found) {
                pointed += (pointed.empty() ? "" : "、") + std::string("@") + m;
            }
            if (!pointed.empty()) what += "（" + pointed + "）";
        }
        state.setStatus(what);
    } else {
        state.setStatus("AI: " + whyNot);
    }
    return true;
}

void AutoGenComponent::onRenderUnlocked(Scene& scene) {
    // モードが変わったら、もう合わないモードの AI を取り消す（エディタの AI は
    // シミュレート中に適用しない・シミュレートの AI はエディタで操作しない）。どちらも
    // 走っていなければ何もしない。描画が止まっている間（視聴者なし）は、それぞれの
    // 係が自分で確かめる（apply の isEditor・操作の live）。
    {
        const std::uint64_t epoch = scene.editor().modeEpoch();
        if (seenModeEpoch_.exchange(epoch) != epoch) {
            if (scene.editor().isEditor()) operator_.cancel();
            else generator_.cancel();
        }
    }
    int width = 0, height = 0;
    {
        std::lock_guard<std::mutex> lk(snap_->mutex);
        if (!snap_->requested || snap_->closed) return;
        if (std::chrono::steady_clock::now() < snap_->notBefore) return;
        width = snap_->width;
        height = snap_->height;
    }
    // 適用の Op がまだ物理スレッドに積まれている = シーンが変わる前。次のフレームへ。
    if (scene.editor().hasPending()) return;

    // 撮る（この中はロックを持たない: 撮影は GPU を待つので数十 ms かかる）。
    // document() はオブジェクト一覧のロックを自分で取る（onRenderUnlocked は
    // そのロックの外 = 取ってよい）。
    namespace ed = wizengine::editor;
    ag::SnapshotSet set;
    std::string error;
    const ed::SceneDocument doc = scene.document();
    set.sceneXml = ed::toXmlText(doc);
    for (const ShotPlan& plan : planShots(doc, scene.editorCamera())) {
        ag::Snapshot shot;
        shot.view = plan.view;
        shot.width = width;
        shot.height = height;
        const bool ok = scene.renderer().captureSnapshot(
            {plan.eye.x, plan.eye.y, plan.eye.z},
            {plan.target.x, plan.target.y, plan.target.z}, width, height, shot.rgba);
        if (!ok) {
            error = "the renderer could not take the snapshot";
            break;
        }
        set.shots.push_back(std::move(shot));
    }
    LOGI("ai", "vision review: took %zu snapshot(s) at %dx%d", set.shots.size(), width,
         height);

    std::lock_guard<std::mutex> lk(snap_->mutex);
    if (!snap_->requested) return;  // 待ちきれずに諦めた（結果は捨てる）
    snap_->requested = false;
    snap_->done = true;
    snap_->error = error;
    snap_->result = std::move(set);
    snap_->cv.notify_all();
}

// ---- シミュレートの AI（操作）---------------------------------------------------

namespace {
std::string num(double v) {
    char buf[64];
    std::snprintf(buf, sizeof buf, "%.4g", std::isfinite(v) ? v : 0.0);
    return buf;
}
}  // namespace

ag::OperatorSurface AutoGenComponent::buildSurface(Scene& scene) {
    namespace ed = wizengine::editor;
    EditorState& state = scene.editor();
    ag::OperatorSurface s;
    for (const ed::ParamDesc& p : state.params()) {
        ag::OperatorSurface::Param q;
        q.name = p.name;
        q.label = p.label;
        q.value = p.value;
        q.min = p.min;
        q.max = p.max;
        q.step = p.step;
        q.options = ed::paramOptionList(p.options);
        q.isSwitch = q.options.empty() && p.min == 0.0 && p.max == 1.0 && p.step == 1.0;
        s.params.push_back(std::move(q));
    }
    // 付いているイベントアセット（シーン全体 + 生きているオブジェクト）の OnMessage。
    std::set<std::string> attached;
    for (const auto& n : state.worldEvents()) attached.insert(n);
    std::string bodies;
    int listed = 0;
    {
        auto lk = scene.lockObjects();
        for (std::size_t i = 0; i < scene.objectCount(); ++i) {
            const GameObject& o = scene.object(i);
            if (!o.alive) continue;
            for (const auto& n : o.desc.events) attached.insert(n);
            if (o.desc.hasVehicle || !o.desc.nodebeam.empty()) s.drivable = true;
            if (o.desc.name.empty() || listed >= 40) continue;
            BodyTransform t{};
            if (!scene.latestPose(i, t)) continue;
            bodies += "  " + o.desc.name + ": position (" + num(t.px) + ", " + num(t.py) + ", " +
                      num(t.pz) + ") m" + (o.desc.fixed ? ", fixed" : "") + "\n";
            ++listed;
        }
    }
    std::set<std::string> names;
    for (const auto& a : state.eventAssets()) {
        if (!attached.count(a.name)) continue;
        for (const auto& n : a.nodes) {
            if (n.kind != ed::NodeKind::OnMessage) continue;
            if (n.element.empty()) s.anyMessage = true;
            else names.insert(n.element);
        }
    }
    s.messages.assign(names.begin(), names.end());
    for (const auto& b : scene.ui().namedButtons()) s.buttons.push_back({b.canvas, b.element});

    // 今の様子（英語）。計測値は main が渡す probe から。
    std::string t;
    const nlohmann::json p = probe_ ? probe_() : nlohmann::json::object();
    auto number = [&p](const char* key, double fallback) {
        const auto it = p.find(key);
        return (it != p.end() && it->is_number()) ? it->get<double>() : fallback;
    };
    t += "simulation time: " + num(number("simTime", 0.0)) + " s";
    if (p.value("paused", false)) t += " (PAUSED)";
    t += ", time scale " + num(number("timeScale", 1.0)) + "x\n";
    for (const char* key : {"vehicle", "nodebeam"}) {
        const auto it = p.find(key);
        if (it == p.end() || !it->is_object()) continue;
        t += std::string(key) + ": ";
        bool first = true;
        for (const auto& kv : it->items()) {
            if (!kv.value().is_number()) continue;
            t += (first ? "" : ", ") + kv.key() + " " + num(kv.value().get<double>());
            first = false;
        }
        t += std::string(key) == "vehicle" ? " (speed in m/s)\n" : "\n";
    }
    const auto ctl = p.find("control");
    if (ctl != p.end() && ctl->is_object()) {
        const auto list = ctl->find("controllers");
        if (list != ctl->end() && list->is_array()) {
            for (const auto& c : *list) {
                t += "controller " + c.value("formula", std::string()) +
                     (c.value("enabled", true) ? "" : " (disabled)") + ": ";
                const auto outs = c.find("outputs");
                const auto last = c.find("last");
                if (outs != c.end() && last != c.end() && outs->is_array() && last->is_array()) {
                    for (std::size_t k = 0; k < outs->size() && k < last->size() && k < 24; ++k) {
                        if (!(*outs)[k].is_string() || !(*last)[k].is_number()) continue;
                        t += (k ? ", " : "") + (*outs)[k].get<std::string>() + " = " +
                             num((*last)[k].get<double>());
                    }
                }
                t += "\n";
            }
        }
        const auto vars = ctl->find("vars");
        if (vars != ctl->end() && vars->is_object() && !vars->empty()) {
            t += "variables: ";
            bool first = true;
            for (const auto& kv : vars->items()) {
                if (!kv.value().is_number()) continue;
                t += (first ? "" : ", ") + kv.key() + " = " + num(kv.value().get<double>());
                first = false;
            }
            t += "\n";
        }
    }
    if (!bodies.empty()) t += "objects (y is up):\n" + bodies;
    s.stateText = std::move(t);
    return s;
}

bool AutoGenComponent::operate(Scene& scene, std::size_t camIndex, const nlohmann::json& msg) {
    EditorState& state = scene.editor();
    if (state.isEditor()) {
        state.setStatus("シミュレートの AI はシミュレート中に使えます（エディタではシーンの生成・編集の AI）");
        return true;
    }
    std::string prompt = (msg.contains("prompt") && msg["prompt"].is_string())
                             ? msg["prompt"].get<std::string>()
                             : std::string();
    if (prompt.size() > kMaxPromptBytes) {
        prompt.resize(wizengine::utf8PrefixLength(prompt, kMaxPromptBytes));
    }
    if (prompt.empty()) {
        state.setStatus("AI: 依頼文が空です");
        return true;
    }
    ag::OperatorSurface surface = buildSurface(scene);
    const std::uint64_t epoch = state.modeEpoch();
    ag::OperatorExec exec;
    // まだ同じ走り（依頼したときのシミュレート）か。エディタへ戻ったら止める。
    exec.live = [&state, epoch] { return !state.isEditor() && state.modeEpoch() == epoch; };
    auto probe = probe_;
    // 操作はブラウザのコマンドと同じ口（Scene::postCommand → INPUT スレッド）へ積む。
    // メッセージと UI のボタンはスレッド安全な口へ直接。
    exec.run = [&scene, &state, camIndex, probe](const ag::OpAction& a, std::string& why) {
        using K = ag::OpAction::Kind;
        auto paused = [&probe] {
            if (!probe) return false;
            const nlohmann::json p = probe();
            return p.value("paused", false);
        };
        switch (a.kind) {
            case K::Param:
                scene.postCommand(camIndex, {{"cmd", "edit.param.set"},
                                             {"name", a.name},
                                             {"value", a.value}});
                return true;
            case K::Drive:
                scene.postCommand(camIndex, {{"cmd", "drive"},
                                             {"throttle", a.throttle},
                                             {"brake", a.brake},
                                             {"steer", a.steer},
                                             {"handbrake", a.handbrake}});
                return true;
            case K::Message:
                if (!scene.postMessage(a.name)) {
                    why = "シミュレート中ではありません";
                    return false;
                }
                return true;
            case K::Click:
                if (!scene.ui().pushNamedClick(a.canvas, a.element, state.modeEpoch(), why)) {
                    return false;
                }
                return true;
            case K::Pause:
                if (!paused()) scene.postCommand(camIndex, {{"cmd", "pause"}});
                return true;
            case K::Resume:
                if (paused()) scene.postCommand(camIndex, {{"cmd", "pause"}});
                return true;
            case K::Reset:
                scene.postCommand(camIndex, {{"cmd", "reset"}});
                return true;
            case K::Speed:
                scene.postCommand(camIndex, {{"cmd", "timescale"}, {"scale", a.value}});
                return true;
            case K::Wait:
                return true;
        }
        return false;
    };
    std::string whyNot;
    if (operator_.start(state.sceneFile(), prompt, std::move(surface), std::move(exec), whyNot)) {
        state.setStatus("AI: シミュレートを操作しています...");
    } else {
        state.setStatus("AI: " + whyNot);
    }
    return true;
}

nlohmann::json AutoGenComponent::statusJson(const std::string& sceneFile) const {
    nlohmann::json j = generator_.statusJson();
    j["op"] = operator_.statusJson(sceneFile);
    // このシーンの履歴（🤖 の画面の「これまでの流れ」）。LLM に渡すのは直近 history 件。
    const int n = generator_.config().historyEntries;
    j["historyLimit"] = n;
    j["history"] = nlohmann::json::array();
    for (const auto& e : history_->entries(sceneFile, 30)) j["history"].push_back(ag::toJson(e));
    return j;
}

void AutoGenComponent::shutdown() {
    {
        std::lock_guard<std::mutex> lk(snap_->mutex);
        snap_->closed = true;
        snap_->requested = false;
    }
    snap_->cv.notify_all();
    generator_.shutdown();
    operator_.shutdown();
}
