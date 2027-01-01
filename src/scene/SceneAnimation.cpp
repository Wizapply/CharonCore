// glTF のモーションの切り替え（イベントの PlayAnim / OnAnimEnd）の物理の側。PHYSICS スレッド。
//
// ここが決めるのは「いつ、どのクリップへ切り替えたか」と「いつ終わったか」だけで、姿勢と
// つなぎは描画（PrefabComponent → render/GltfPlayback）が作る。終わりはシミュレーションの時計と
// クリップの長さで決める: 描画はバッチ実行では動かず、fps も揺れるので、描画に聞くと onAnimEnd
// の発火するステップが走らせるたびに変わる。長さは glTF から直接読む（core/GltfClips）。
#include "scene/SceneInternal.h"

#include "splat/SplatCloud.h"

using namespace scene_detail;

namespace {

// 描画がまだ当てていないかもしれない切り替えを残す時間と、並びの上限（onUpdate から restart で
// 毎ステップ切り替えるシーンや、視聴者がいなくて描画が休んでいる間に溜め続けない）。
constexpr double kMotionKeepSeconds = 1.0;
constexpr std::size_t kMaxMotionSwitches = 32;

}  // namespace

bool Scene::motionClip(int object, const std::string& name, std::string& clip, double& duration) {
    clip.clear();
    duration = 0.0;
    const std::string& prefabName = boxes_[std::size_t(object)].desc.prefab;
    if (prefabName.empty() || name.empty()) return false;
    if (graphRt_.prefabVersion != editor_.prefabVersion()) {
        graphRt_.prefabVersion = editor_.prefabVersion();
        graphRt_.prefabs = editor_.prefabAssets();
    }
    for (const ed::PrefabDesc& prefab : graphRt_.prefabs) {
        if (prefab.name != prefabName) continue;
        for (const ed::PartDesc& p : prefab.parts) {
            const int mesh = p.kind == ed::PartKind::Mesh && p.visible ? meshIndexFor(p.mesh) : -1;
            if (mesh < 0) continue;
            const std::string path = wizengine::assetPath(meshes_[std::size_t(mesh)].desc.file);
            auto it = motionFiles_.find(path);
            if (it == motionFiles_.end()) {
                wizengine::GltfClipFile file;
                std::string reason;
                // スプラット（.ply）にクリップは無い。読めないファイルは描画の側が知らせる。
                if (!wizengine::splat::isSplatFileName(path)) {
                    wizengine::readGltfClips(path, file, reason);
                }
                for (auto& c : file.clips) {  // 使うのは名前と長さだけ
                    c.tracks.clear();
                    c.steps.clear();
                    c.morphs.clear();
                }
                it = motionFiles_.emplace(path, std::move(file.clips)).first;
            }
            const int found = wizengine::findGltfClip(it->second, name);
            if (found < 0) continue;
            const wizengine::GltfClip& c = it->second[std::size_t(found)];
            if (clip.empty()) clip = c.name;
            duration = std::max(duration, c.duration);
        }
    }
    return !clip.empty();
}

void Scene::prepareMotions() {
    bool used = false;
    for (const auto& inst : graphRt_.instances) {
        for (const auto& n : graphRt_.assets[inst.asset].nodes) {
            used = used || n.kind == ed::NodeKind::PlayAnim;
        }
    }
    if (!used) return;
    // ファイルは 1 回だけ読む（motionFiles_）ので、名前は何でもよい。
    std::string clip;
    double duration = 0.0;
    for (std::size_t i = 0; i < boxes_.size(); ++i) {
        if (boxes_[i].alive) motionClip(int(i), "-", clip, duration);
    }
}

void Scene::beginMotionStep(double now) {
    graphRt_.motionEnds.clear();
    for (auto it = graphRt_.motions.begin(); it != graphRt_.motions.end();) {
        if (std::size_t(it->first) >= boxes_.size() || !boxes_[std::size_t(it->first)].alive) {
            it = graphRt_.motions.erase(it);
            continue;
        }
        GraphRuntime::MotionPlay& m = it->second;
        // 時計は dt を足し込んだ値なので、ちょうど終わりのステップを丸め誤差で逃さない。
        if (m.mode != "loop" && !m.done && now >= m.end - 1e-9) {
            m.done = true;
            graphRt_.motionEnds.emplace_back(it->first, m.clip);
        }
        ++it;
    }
}

void Scene::finishMotionStep(double now) {
    for (const auto& end : graphRt_.motionEnds) {
        const auto it = graphRt_.motions.find(end.first);
        if (it == graphRt_.motions.end() || !it->second.done || it->second.mode != "once") continue;
        pushMotion(end.first, std::string(), true, now, it->second.fade);
        graphRt_.motions.erase(it);
    }
}

bool Scene::motionEndMatches(const ed::NodeDesc& n, int owner, int object,
                             const std::string& clip) {
    const int want = n.target >= 0 ? n.target : owner;
    if (want >= 0 && object != want) return false;
    if (n.text.empty()) return true;
    // 名前は PlayAnim と同じ決まりで、そのモデルの実際のつづりに直してから比べる。
    std::string wanted;
    double duration = 0.0;
    return motionClip(object, n.text, wanted, duration) && wanted == clip;
}

void Scene::playMotion(const ed::NodeDesc& n, int object, double now) {
    const auto playing = graphRt_.motions.find(object);
    if (n.text.empty()) {  // 設計のモーションへ戻す
        if (playing == graphRt_.motions.end()) return;
        graphRt_.motions.erase(playing);
        pushMotion(object, std::string(), true, now, n.seconds);
        return;
    }
    std::string clip;
    double duration = 0.0;
    if (!motionClip(object, n.text, clip, duration)) {
        const std::string& prefab = boxes_[std::size_t(object)].desc.prefab;
        if (graphRt_.motionWarned.emplace(prefab, n.text).second) {
            LOGW("events",
                 "playAnim: no glTF part of object %d (prefab '%s') has a playable animation '%s' - "
                 "ignored",
                 object, prefab.c_str(), n.text.c_str());
        }
        return;
    }
    if (playing != graphRt_.motions.end() && n.value == 0.0) {
        const GraphRuntime::MotionPlay& m = playing->second;
        // 同じ動きを流している間は何もしない（hold で止まっている間も。このステップで終わった
        // once は、もう流していない）。
        if (m.clip == clip && m.mode == n.prop && !(m.done && m.mode == "once")) return;
    }
    GraphRuntime::MotionPlay m;
    m.clip = clip;
    m.mode = n.prop;
    m.end = now + duration;
    m.fade = n.seconds;
    graphRt_.motions[object] = std::move(m);
    pushMotion(object, clip, n.prop == "loop", now, n.seconds);
}

void Scene::pushMotion(int object, const std::string& clip, bool loop, double now, double fade) {
    std::lock_guard<std::mutex> lk(objectsMutex_);
    auto& list = boxes_[std::size_t(object)].motions;
    // 同じステップの切り替えは、後の物が勝つ。
    while (!list.empty() && list.back().start >= now) list.pop_back();
    while (list.size() >= 2 &&
           (list.size() >= kMaxMotionSwitches || list[1].start < now - kMotionKeepSeconds)) {
        list.erase(list.begin());
    }
    GameObject::MotionSwitch s;
    s.serial = ++motionSerial_;
    s.clip = clip;
    s.loop = loop;
    s.start = now;
    s.fade = fade;
    list.push_back(std::move(s));
}
