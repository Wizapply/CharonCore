// 触れたトリガー（イベントの OnTouch）の判定。掴みとは別: 固定の物・掴めない物にも手で触れられる。
//
// INPUT（マウス・タッチ）と RENDER（XR の手）は、指している所の標本を順に積むだけ
// （pushTouchSample）。「触れた・離れた・なでた」は PHYSICS の collectTouches が標本を 1 つずつ
// 見て決める。今の位置だけを渡すと、物理の 1 ステップより短い「触れて離れた」を取りこぼす。
// 判定が 1 か所なので、HMD が無くてもマウスで同じ動きを試せる。
//
// 当たりの形は pickVolumes（クリック・手の掴みと同じ箱 / 球）。glTF の形には当たらないので、
// 要るモデルには見えない部品（<part visible="false">）を重ねる。
#include "scene/SceneInternal.h"

using namespace scene_detail;

namespace {

// 離れたとみなす距離（触れるのは kHandNearDistance）。差を付けて、境目で触れた・離れたを
// 繰り返さないようにする。
constexpr double kHandLeaveDistance = 0.09;
// なでた長さを足す刻み（手の震えで溜まらない）。
constexpr double kStrokeStep = 0.005;
// 積んでおく標本の上限（一時停止中に溜め続けない）。
constexpr std::size_t kMaxTouchSamples = 256;

}  // namespace

void Scene::pushTouchSample(std::size_t pointer, TouchSample s) {
    if (!touchWanted_.load() || pointer >= touchQueue_.size()) return;
    s.time = wizengine::steadyNowSeconds();
    s.generation = runGeneration();
    std::lock_guard<std::mutex> lk(touchMutex_);
    TouchQueue& q = touchQueue_[pointer];
    if (q.samples.size() >= kMaxTouchSamples) {
        q.samples.pop_front();
        q.dropped = true;
    }
    q.samples.push_back(s);
}

void Scene::pushPointerTouch(std::size_t camera, bool down, double ndcX, double ndcY, bool touch) {
    if (down && editor_.isEditor()) return;
    TouchSample s;
    s.down = down;
    s.touch = touch;
    s.object = camera < controllers_.size() ? controllers_[camera]->selected() : BoxController::kNone;
    s.x = ndcX;
    s.y = ndcY;
    pushTouchSample(camera, s);
}

void Scene::clearTouches() {
    graphRt_.touchPointers.clear();
    graphRt_.touchEvents.clear();
    std::lock_guard<std::mutex> lk(touchMutex_);
    for (TouchQueue& q : touchQueue_) q = TouchQueue{};
}

const std::vector<ed::PrefabDesc>& Scene::graphPrefabs() {
    if (graphRt_.prefabVersion != editor_.prefabVersion()) {
        graphRt_.prefabVersion = editor_.prefabVersion();
        graphRt_.prefabs = editor_.prefabAssets();
    }
    return graphRt_.prefabs;
}

// 標本を 1 つ進める。触れた・離れたが起きたら true。
bool Scene::advanceTouch(std::size_t pointer, const TouchSample& s) {
    GraphRuntime::TouchPointer& p = graphRt_.touchPointers[pointer];
    const bool hand = pointer >= cameras_.size();
    const std::size_t camera = hand ? s.camera : pointer;
    // 離した知らせには指かどうかが載っていないので、押していたときの種類を使う。
    if (s.down) p.touch = s.touch;
    p.camera = camera;
    const ed::GrabSource source = hand      ? ed::GrabSource::Hand
                                  : p.touch ? ed::GrabSource::Touch
                                            : ed::GrabSource::Mouse;
    const bool rebase = p.rebase;
    p.rebase = false;
    p.lastTime = s.time;
    bool changed = false;

    const auto emit = [&](int object, ed::TouchGesture g, double before, double after) {
        graphRt_.touchEvents.push_back({object, camera, source, g, before, after});
        changed = changed || g != ed::TouchGesture::Stroke;
    };
    const auto leave = [&](int object) {
        if (p.touching.erase(object) > 0) emit(object, ed::TouchGesture::Leave, 0.0, 0.0);
    };
    const auto touchable = [&](std::size_t i) {
        return i < boxes_.size() && boxes_[i].alive && boxes_[i].physId != GameObject::kInvalidId &&
               boxes_[i].desc.nodebeam.empty() &&
               (graphRt_.touchAny || graphRt_.touchTargets.count(int(i)) > 0);
    };

    // 消えた物は、離れたことにせず忘れる。
    for (auto it = p.touching.begin(); it != p.touching.end();) {
        if (touchable(std::size_t(it->first))) ++it;
        else it = p.touching.erase(it);
    }
    if (!s.down) {
        while (!p.touching.empty()) leave(p.touching.begin()->first);
        return changed;
    }

    scenemath::Basis basis;
    scenemath::Vec3 dir = scenemath::Vec3::Zero();
    if (!hand && !cameraRay(pointer, s.x, s.y, basis, dir)) return false;
    const scenemath::Vec3 grip(s.hand[0], s.hand[1], s.hand[2]);
    const std::vector<ed::PrefabDesc>& prefabs = graphPrefabs();

    std::vector<PickVolume> volumes;
    const auto look = [&](std::size_t i) {
        const auto it = p.touching.find(int(i));
        const BodyTransform t = physics_.bodyTransform(boxes_[i].physId);
        volumes.clear();
        pickVolumes(boxes_[i].desc, t, prefabs, volumes);
        // 触れている点（手 = 握りの中心、マウス = レイの当たった点）。
        bool on = false;
        scenemath::Vec3 point = grip;
        if (hand) {
            const double limit = it != p.touching.end() ? kHandLeaveDistance : kHandNearDistance;
            for (const PickVolume& v : volumes) on = on || distanceToVolume(v, grip) <= limit;
        } else {
            double best = -1.0;
            for (const PickVolume& v : volumes) {
                const double d = v.sphere
                                     ? scenemath::rayHitsSphere(basis.eye, dir, v.pose, v.radius)
                                     : scenemath::rayHitsBox(basis.eye, dir, v.pose, v.half);
                if (d >= 0.0 && (best < 0.0 || d < best)) best = d;
            }
            on = best >= 0.0;
            point = basis.eye + dir * best;
        }
        if (!on) {
            leave(int(i));
            return;
        }
        // 物のローカルで見た移動を足す = 物と一緒に動いている間は溜まらない。
        const scenemath::Vec3 local = scenemath::Quat(t.qw, t.qx, t.qy, t.qz).conjugate() *
                                      (point - scenemath::Vec3(t.px, t.py, t.pz));
        if (it == p.touching.end()) {
            p.touching[int(i)] = {local, 0.0};
            emit(int(i), ed::TouchGesture::Enter, 0.0, 0.0);
            return;
        }
        GraphRuntime::TouchState& st = it->second;
        const double moved = (local - st.anchor).norm();
        if (rebase) {  // 間の標本を捨てた = その間の移動は数えない
            st.anchor = local;
        } else if (moved >= kStrokeStep) {
            const double before = st.length;
            st.length += moved;
            st.anchor = local;
            emit(int(i), ed::TouchGesture::Stroke, before, st.length);
        }
    };

    if (hand) {
        // 触れている物は 1 つとは限らない（台の上の物をなでる手は、台にも触れうる）ので、
        // 物ごとに別々に数える。
        if (graphRt_.touchAny) {
            for (std::size_t i = 0; i < boxes_.size(); ++i) {
                if (touchable(i)) look(i);
            }
        } else {
            for (const int i : graphRt_.touchTargets) {
                if (touchable(std::size_t(i))) look(std::size_t(i));
            }
        }
    } else {
        // マウスとタッチは、押したときに選んだ物（クリックと同じ）だけ。
        while (!p.touching.empty() && std::size_t(p.touching.begin()->first) != s.object) {
            leave(p.touching.begin()->first);
        }
        if (touchable(s.object) && boxes_[s.object].desc.grabbable) look(s.object);
        else leave(int(s.object));
    }
    return changed;
}

void Scene::collectTouches() {
    graphRt_.touchEvents.clear();
    if (!graphRt_.wantTouches) return;
    const double now = wizengine::steadyNowSeconds();
    const std::uint64_t generation = runGeneration();
    graphRt_.touchPointers.resize(touchQueue_.size());
    {
        std::lock_guard<std::mutex> lk(touchMutex_);
        for (std::size_t i = 0; i < touchQueue_.size(); ++i) {
            GraphRuntime::TouchPointer& p = graphRt_.touchPointers[i];
            TouchQueue& q = touchQueue_[i];
            p.rebase = p.rebase || q.dropped;
            for (const TouchSample& s : q.samples) {
                // 前の走行の物と、古い物（一時停止していた間の動き）は使わない。
                if (s.generation != generation || now - s.time > kHandStaleSeconds) p.rebase = true;
                else p.pending.push_back(s);
            }
            q = TouchQueue{};
        }
    }
    for (std::size_t i = 0; i < graphRt_.touchPointers.size(); ++i) {
        GraphRuntime::TouchPointer& p = graphRt_.touchPointers[i];
        while (p.pending.size() > kMaxTouchSamples) {
            p.pending.pop_front();
            p.rebase = true;
        }
        // 触れた・離れたは 1 ステップに 1 回まで（残りは次のステップ）。同じステップに両方が
        // あると、アクションの順が起きた順ではなくノードの並びで決まってしまう。
        bool changed = false;
        while (!p.pending.empty() && !changed) {
            const TouchSample s = p.pending.front();
            p.pending.pop_front();
            changed = advanceTouch(i, s);
        }
        if (changed || !p.pending.empty()) continue;

        // 標本が来なくても変わるもの: 手の追跡が途絶えた（HMD を外した）・カーソルの下の物が
        // 動いた・ほかの部品が押下を引き取った。
        TouchSample s;
        s.time = now;
        if (i >= cameras_.size()) {
            if (p.touching.empty() || now - p.lastTime <= kHandStaleSeconds) continue;
            s.camera = p.camera;
        } else {
            const BoxController& ctl = *controllers_[i];
            s.object = ctl.selected();
            s.down = ctl.pointer(s.x, s.y) && s.object != BoxController::kNone;
            s.touch = ctl.pointerIsTouch();
            if (!s.down && p.touching.empty()) continue;
        }
        advanceTouch(i, s);
    }
}
