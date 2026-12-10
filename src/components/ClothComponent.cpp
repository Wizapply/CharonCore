#include "components/ClothComponent.h"

#include <algorithm>
#include <chrono>
#include <cmath>

#include "core/Log.h"
#include "physics/ClothSim.h"
#include "physics/PhysicsWorld.h"
#include "scene/GameObject.h"
#include "scene/RenderBridge.h"
#include "scene/Scene.h"
#include "scene/SceneMath.h"

namespace ed = wizengine::editor;
namespace ph = wizengine::physics;
using wizengine::Vec3d;
using Vec3 = Eigen::Vector3d;
using Quat = Eigen::Quaterniond;

namespace {

// 1 回の仕事で進める時間の上限（ワーカーが遅れたとき、溜まった時間を捨てる）。
constexpr double kMaxJobSeconds = 0.05;
// 実効重力に入れる付け先の加速度の上限（置き直しなどの跳びを拾わない）。
constexpr double kMaxFrameAccel = 60.0;
// ワーカーの数の上限。
constexpr std::size_t kMaxWorkers = 8;
// 描画の格子の分割の上限。
constexpr int kMaxDrawX = 128;
constexpr int kMaxDrawY = 64;

const double kTwoPi = 6.283185307179586;

// 布のローカル座標系（付け先の姿勢 × 布の置き場所）をワールドで。
struct Frame {
    Vec3 origin{0, 0, 0};
    Quat q{1, 0, 0, 0};
};

Frame clothFrame(const ed::ClothDesc& c, const BodyTransform* body) {
    Quat qb(1, 0, 0, 0);
    Vec3 pb(0, 0, 0);
    if (body) {
        qb = Quat(body->qw, body->qx, body->qy, body->qz);
        pb = Vec3(body->px, body->py, body->pz);
    }
    const Quat ql = scenemath::quatFromEulerDegrees(c.rotation.x, c.rotation.y, c.rotation.z);
    Frame f;
    f.origin = pb + qb * Vec3(c.position.x, c.position.y, c.position.z);
    f.q = qb * ql;
    return f;
}

ph::ClothSpec specOf(const ed::ClothDesc& c) {
    ph::ClothSpec s;
    s.width = c.width;
    s.height = c.height;
    s.nx = c.segmentsX;
    s.ny = c.segmentsY;
    s.pin = c.pin == ed::ClothPin::Top ? 0 : (c.pin == ed::ClothPin::Corners ? 1 : 2);
    s.density = c.density;
    s.stretch = c.stretch;
    s.bend = c.bend;
    s.damping = c.damping;
    s.drag = c.drag;
    s.margin = c.margin;
    // 面は付け先のローカルで書かれているので、布のローカルへ直す。
    const Quat ql = scenemath::quatFromEulerDegrees(c.rotation.x, c.rotation.y, c.rotation.z);
    const Quat inv = ql.conjugate();
    for (const auto& p : c.planes) {
        const Vec3 point = inv * (Vec3(p.position.x, p.position.y, p.position.z) -
                                  Vec3(c.position.x, c.position.y, c.position.z));
        Vec3 normal = inv * Vec3(p.normal.x, p.normal.y, p.normal.z);
        const double len = normal.norm();
        if (len < 1.0e-9) continue;
        normal /= len;
        s.planes.push_back({Vec3d{point.x(), point.y(), point.z()},
                            Vec3d{normal.x(), normal.y(), normal.z()}});
    }
    return s;
}

// 静止形状の節点（ClothSim と同じ並び: iy * (nx + 1) + ix、iy = 0 が上の辺）。
void restNodes(const ed::ClothDesc& c, std::vector<Vec3d>& out) {
    const int nx = c.segmentsX, ny = c.segmentsY;
    out.resize(std::size_t(nx + 1) * std::size_t(ny + 1));
    for (int iy = 0; iy <= ny; ++iy) {
        for (int ix = 0; ix <= nx; ++ix) {
            out[std::size_t(iy * (nx + 1) + ix)] =
                Vec3d{(double(ix) / nx - 0.5) * c.width, -double(iy) / ny * c.height, 0.0};
        }
    }
}

// 描画の格子の作りが同じか（同じならスロットを使い回す）。
bool sameDrawGrid(const ed::ClothDesc& a, const ed::ClothDesc& b) {
    return a.segmentsX == b.segmentsX && a.segmentsY == b.segmentsY && a.pleats == b.pleats;
}

// Catmull-Rom の重み（t = 0..1 で p1 → p2）。
inline void catmullRom(double t, double w[4]) {
    const double t2 = t * t, t3 = t2 * t;
    w[0] = 0.5 * (-t3 + 2.0 * t2 - t);
    w[1] = 0.5 * (3.0 * t3 - 5.0 * t2 + 2.0);
    w[2] = 0.5 * (-3.0 * t3 + 4.0 * t2 + t);
    w[3] = 0.5 * (t3 - t2);
}

}  // namespace

ClothComponent::ClothComponent() = default;

ClothComponent::~ClothComponent() { stopWorkers(); }

// ---- ワーカー ---------------------------------------------------------------------

void ClothComponent::startWorkers(std::size_t count) {
    const std::size_t hw = std::max<std::size_t>(1, std::thread::hardware_concurrency() / 2);
    const std::size_t want = std::min({count, hw, kMaxWorkers});
    while (workers_.size() < want) {
        workers_.emplace_back([this] { workerLoop(); });
    }
}

void ClothComponent::stopWorkers() {
    {
        std::lock_guard<std::mutex> lk(mutex_);
        stop_ = true;
    }
    wake_.notify_all();
    for (auto& t : workers_) {
        if (t.joinable()) t.join();
    }
    workers_.clear();
}

void ClothComponent::waitIdle() {
    std::unique_lock<std::mutex> lk(mutex_);
    idle_.wait(lk, [this] {
        if (!queue_.empty()) return false;
        for (char b : busy_) {
            if (b) return false;
        }
        return true;
    });
}

void ClothComponent::workerLoop() {
    for (;;) {
        std::size_t index = 0;
        Item* item = nullptr;
        {
            std::unique_lock<std::mutex> lk(mutex_);
            wake_.wait(lk, [this] { return stop_ || !queue_.empty(); });
            if (stop_) return;
            index = queue_.front();
            queue_.pop_front();
            // items_ を作り直すのは waitIdle の後だけなので、busy の間この番地は動かない。
            item = &items_[index];
        }
        const auto t0 = std::chrono::steady_clock::now();
        bool ok = false;
        try {
            ok = item->sim->step(item->jobDt, item->jobGravity, item->jobDisturbance);
        } catch (...) {
            ok = false;
        }
        const double ms =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        statSteps_.fetch_add(1);
        if (!ok) statFailed_.fetch_add(1);
        statStepMs_.store(statStepMs_.load() * 0.9 + ms * 0.1);
        if (ok) {
            // 静止形状からのずれの最大（揺れの大きさの目安。ゆっくり忘れる）。
            const auto& pos = item->sim->positions();
            const int nx = item->desc.segmentsX, ny = item->desc.segmentsY;
            double sway = 0.0;
            for (int iy = 0; iy <= ny; ++iy) {
                for (int ix = 0; ix <= nx; ++ix) {
                    const Vec3d& p = pos[std::size_t(iy * (nx + 1) + ix)];
                    const double dx = p.x - (double(ix) / nx - 0.5) * item->desc.width;
                    const double dy = p.y + double(iy) / ny * item->desc.height;
                    sway = std::max(sway, std::sqrt(dx * dx + dy * dy + p.z * p.z));
                }
            }
            statSway_.store(std::max(statSway_.load() * 0.995, sway));
        }
        {
            std::lock_guard<std::mutex> lk(mutex_);
            if (item->jobEpoch == epoch_ && index < results_.size()) {
                Result& r = results_[index];
                if (ok && r.hasCur) {
                    r.prev.swap(r.cur);
                    r.tPrev = r.tCur;
                    r.hasPrev = true;
                } else {
                    r.hasPrev = false;  // 壊れて静止形状へ戻った: 補間しない
                }
                r.cur = item->sim->positions();
                r.tCur = item->jobTime;
                r.hasCur = true;
            }
            busy_[index] = 0;
        }
        idle_.notify_all();
    }
}

// ---- PHYSICS ----------------------------------------------------------------------

void ClothComponent::syncPhysics(Scene& scene) {
    const std::uint64_t ver = scene.editor().clothVersion();
    if (ver == physVersion_) return;
    waitIdle();
    const auto descs = scene.editor().cloths();
    std::vector<Item> next(descs.size());
    const bool available = ph::ClothSim::available();
    if (!available && !descs.empty() && !warnedUnavailable_) {
        warnedUnavailable_ = true;
        LOGW("cloth", "this Chrono build has no FEA shell elements - <cloth> is drawn at rest");
    }
    for (std::size_t i = 0; i < descs.size(); ++i) {
        Item& it = next[i];
        it.desc = descs[i];
        if (i < items_.size() && items_[i].sim && ed::sameClothPhysics(items_[i].desc, descs[i])) {
            // 解く側は同じ（色・ひだだけの変更）: 揺れている途中の状態を引き継ぐ。
            it.sim = std::move(items_[i].sim);
            it.simTime = items_[i].simTime;
            it.haveVelocity = items_[i].haveVelocity;
            it.lastVelocity = items_[i].lastVelocity;
            it.atRest = items_[i].atRest;
            continue;
        }
        if (!available) continue;
        it.sim = std::make_unique<ph::ClothSim>(specOf(it.desc));
        if (!it.sim->valid()) {
            LOGW("cloth", "cloth #%zu (%s): could not build the Chrono shell mesh: %s", i,
                 it.desc.name.c_str(), it.sim->error().c_str());
            it.sim.reset();
            continue;
        }
        it.simTime = scene.physicsSimTime();
        LOGI("cloth", "cloth #%zu (%s): %dx%d shell elements, %zu nodes, %d substep(s) at %.0f Hz",
             i, it.desc.name.c_str(), it.desc.segmentsX, it.desc.segmentsY * 2,
             it.sim->nodeCount(), it.sim->substepsFor(1.0 / it.desc.rate), it.desc.rate);
    }
    items_ = std::move(next);
    int maxSub = 1;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        ++epoch_;
        queue_.clear();
        busy_.assign(items_.size(), 0);
        results_.assign(items_.size(), Result{});
        for (std::size_t i = 0; i < items_.size(); ++i) {
            if (!items_[i].sim) continue;
            results_[i].cur = items_[i].sim->positions();
            results_[i].tCur = items_[i].simTime;
            results_[i].hasCur = true;
            maxSub = std::max(maxSub, items_[i].sim->substepsFor(1.0 / items_[i].desc.rate));
        }
        resultVersion_ = ver;
    }
    physVersion_ = ver;
    statCount_.store(int(items_.size()));
    statSubsteps_.store(maxSub);
    startWorkers(items_.size());
}

void ClothComponent::resetAll(double simTime) {
    waitIdle();
    for (auto& it : items_) {
        if (it.sim) it.sim->reset();
        it.simTime = simTime;
        it.haveVelocity = false;
        it.atRest = true;
    }
    std::lock_guard<std::mutex> lk(mutex_);
    ++epoch_;
    for (std::size_t i = 0; i < items_.size() && i < results_.size(); ++i) {
        Result& r = results_[i];
        r.hasPrev = false;
        r.hasCur = false;
        if (!items_[i].sim) continue;
        r.cur = items_[i].sim->positions();
        r.tCur = simTime;
        r.hasCur = true;
    }
}

void ClothComponent::onEditorStep(Scene& scene, double dt) {
    (void)dt;
    syncPhysics(scene);
    bool moved = false;
    for (const auto& it : items_) {
        if (!it.atRest) moved = true;
    }
    if (moved) resetAll(scene.physicsSimTime());
}

void ClothComponent::onPhysicsStep(Scene& scene, double dt) {
    (void)dt;
    syncPhysics(scene);
    if (items_.empty()) return;
    const double now = scene.physicsSimTime();
    const std::uint64_t gen = scene.runGeneration();
    if (gen != physGen_) {
        // シミュレートの開始・Reset: 静止形状からやり直す。
        physGen_ = gen;
        resetAll(now);
    }
    const ed::SimSettings sim = scene.editor().sim();
    const Vec3 gravity(sim.gravityX, sim.gravity, sim.gravityZ);
    PhysicsWorld& physics = scene.physics();

    for (std::size_t i = 0; i < items_.size(); ++i) {
        Item& it = items_[i];
        if (!it.sim) continue;
        const double elapsed = now - it.simTime;
        if (elapsed < 1.0 / it.desc.rate - 1.0e-9) continue;
        {
            // 前の仕事がまだ終わっていない: 待たずに飛ばす（経過は次の仕事がまとめて進める）。
            std::lock_guard<std::mutex> lk(mutex_);
            if (busy_[i]) {
                statSkipped_.fetch_add(1);
                continue;
            }
        }
        // 付け先のこのステップの姿勢と、留めた点（布の原点）の速度。
        BodyTransform bt{0, 0, 0, 1, 0, 0, 0};
        const BodyTransform* body = nullptr;
        Vec3 v(0, 0, 0), w(0, 0, 0);
        if (it.desc.body >= 0 && std::size_t(it.desc.body) < scene.objectCount()) {
            const GameObject& o = scene.object(std::size_t(it.desc.body));
            if (o.alive && o.physId != GameObject::kInvalidId) {
                bt = physics.bodyTransform(o.physId);
                body = &bt;
                const auto bv = physics.bodyVelocity(o.physId);
                const auto bw = physics.bodyAngularVelocity(o.physId);
                v = Vec3(bv.x(), bv.y(), bv.z());
                w = Vec3(bw.x(), bw.y(), bw.z());
            }
        }
        const Frame f = clothFrame(it.desc, body);
        const Vec3 arm = body ? Vec3(f.origin - Vec3(bt.px, bt.py, bt.pz)) : Vec3(0, 0, 0);
        const Vec3 pointVelocity = v + w.cross(arm);
        // 付け先の加速度 = 前に渡したときからの速度の変化 ÷ 経過。布のローカルで見ると
        // 逆向きの慣性力になるので、重力から引いて「実効重力」にする。
        Vec3 accel(0, 0, 0);
        if (it.haveVelocity && elapsed > 1.0e-6) {
            accel = (pointVelocity - it.lastVelocity) / elapsed;
            const double mag = accel.norm();
            if (!(mag < kMaxFrameAccel)) accel = mag > 0.0 ? Vec3(accel * (kMaxFrameAccel / mag)) : Vec3(0, 0, 0);
            if (!std::isfinite(accel.x()) || !std::isfinite(accel.y()) || !std::isfinite(accel.z())) {
                accel = Vec3(0, 0, 0);
            }
        }
        it.lastVelocity = pointVelocity;
        it.haveVelocity = true;
        const Vec3 local = f.q.conjugate() * (gravity - accel);

        it.jobDt = std::min(elapsed, kMaxJobSeconds);
        it.jobGravity = Vec3d{local.x(), local.y(), local.z()};
        it.jobDisturbance = accel.norm();
        it.jobTime = now;
        it.simTime = now;
        it.atRest = false;
        {
            std::lock_guard<std::mutex> lk(mutex_);
            it.jobEpoch = epoch_;
            busy_[i] = 1;
            queue_.push_back(i);
        }
        wake_.notify_one();
    }
}

nlohmann::json ClothComponent::statsJson() const {
    nlohmann::json j;
    j["count"] = statCount_.load();
    j["steps"] = statSteps_.load();
    j["stepMs"] = statStepMs_.load();
    j["skipped"] = statSkipped_.load();
    j["failed"] = statFailed_.load();
    j["substeps"] = statSubsteps_.load();
    j["sway"] = statSway_.load();
    j["available"] = ph::ClothSim::available();
    return j;
}

// ---- RENDER -----------------------------------------------------------------------

void ClothComponent::buildDraw(Scene& scene, Draw& d) {
    const ed::ClothDesc& c = d.desc;
    d.rx = std::clamp(std::max(c.segmentsX * 3, c.pleats * 8), 2, kMaxDrawX);
    d.ry = std::clamp(c.segmentsY * 2, 2, kMaxDrawY);
    const std::size_t count = std::size_t(d.rx + 1) * std::size_t(d.ry + 1);
    std::vector<uint32_t> indices;
    indices.reserve(std::size_t(d.rx) * std::size_t(d.ry) * 6);
    for (int j = 0; j < d.ry; ++j) {
        for (int i = 0; i < d.rx; ++i) {
            const uint32_t v00 = uint32_t(j * (d.rx + 1) + i);
            const uint32_t v10 = v00 + 1;
            const uint32_t v01 = uint32_t((j + 1) * (d.rx + 1) + i);
            const uint32_t v11 = v01 + 1;
            // 表（+Z）から見て反時計回り（行は下へ進む）。
            indices.insert(indices.end(), {v00, v01, v10, v10, v01, v11});
        }
    }
    d.pos.assign(count * 3, 0.0f);
    d.nrm.assign(count * 3, 0.0f);
    d.base.assign(count * 3, 0.0);
    d.slot = scene.renderer().addSoftShape(count, indices);
}

void ClothComponent::updateDraw(Scene& scene, std::size_t index, Draw& d) {
    if (d.slot == std::size_t(-1)) return;
    const ed::ClothDesc& c = d.desc;
    const int nx = c.segmentsX, ny = c.segmentsY;
    const std::size_t nodeCount = std::size_t(nx + 1) * std::size_t(ny + 1);

    // 1) 節点（布のローカル）: 結果の前回 / 今回を、描くフレームの時刻で補間する。
    bool have = false;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        if (resultVersion_ == renderVersion_ && index < results_.size()) {
            const Result& r = results_[index];
            if (r.hasCur && r.cur.size() == nodeCount) {
                d.nodes = r.cur;
                have = true;
                if (r.hasPrev && r.prev.size() == nodeCount && r.tCur > r.tPrev) {
                    const double a =
                        std::clamp((scene.renderSimTime() - r.tPrev) / (r.tCur - r.tPrev), 0.0, 1.0);
                    if (a < 1.0) {
                        for (std::size_t k = 0; k < nodeCount; ++k) {
                            d.nodes[k].x = r.prev[k].x + (r.cur[k].x - r.prev[k].x) * a;
                            d.nodes[k].y = r.prev[k].y + (r.cur[k].y - r.prev[k].y) * a;
                            d.nodes[k].z = r.prev[k].z + (r.cur[k].z - r.prev[k].z) * a;
                        }
                    }
                }
            }
        }
    }
    if (!have) restNodes(c, d.nodes);

    // 2) 描画の格子へ Catmull-Rom で写す（横 → 縦の順に 1 次元ずつ）。縁の外は直線で延ばす。
    const int rx = d.rx, ry = d.ry;
    const auto node = [&](int ix, int iy) -> Vec3 {
        const auto raw = [&](int x, int y) {
            const Vec3d& p = d.nodes[std::size_t(y * (nx + 1) + x)];
            return Vec3(p.x, p.y, p.z);
        };
        if (ix < 0) return Vec3(2.0 * raw(0, iy) - raw(1, iy));
        if (ix > nx) return Vec3(2.0 * raw(nx, iy) - raw(nx - 1, iy));
        return raw(ix, iy);
    };
    // 横: 節点の行ごとに (rx + 1) 点
    std::vector<Vec3> rows(std::size_t(ny + 1) * std::size_t(rx + 1));
    for (int iy = 0; iy <= ny; ++iy) {
        for (int i = 0; i <= rx; ++i) {
            const double u = double(i) / rx * nx;
            const int x0 = std::min(int(u), nx - 1);
            double w[4];
            catmullRom(u - x0, w);
            rows[std::size_t(iy * (rx + 1) + i)] = w[0] * node(x0 - 1, iy) + w[1] * node(x0, iy) +
                                                   w[2] * node(x0 + 1, iy) + w[3] * node(x0 + 2, iy);
        }
    }
    const auto row = [&](int i, int iy) -> Vec3 {
        if (iy < 0) return Vec3(2.0 * rows[std::size_t(i)] - rows[std::size_t((rx + 1) + i)]);
        if (iy > ny) {
            return Vec3(2.0 * rows[std::size_t(ny * (rx + 1) + i)] -
                        rows[std::size_t((ny - 1) * (rx + 1) + i)]);
        }
        return rows[std::size_t(iy * (rx + 1) + i)];
    };
    const auto at = [&](std::vector<double>& buf, int i, int j) -> double* {
        return &buf[(std::size_t(j) * std::size_t(rx + 1) + std::size_t(i)) * 3];
    };
    for (int j = 0; j <= ry; ++j) {
        const double v = double(j) / ry * ny;
        const int y0 = std::min(int(v), ny - 1);
        double w[4];
        catmullRom(v - y0, w);
        for (int i = 0; i <= rx; ++i) {
            const Vec3 p = w[0] * row(i, y0 - 1) + w[1] * row(i, y0) + w[2] * row(i, y0 + 1) +
                           w[3] * row(i, y0 + 2);
            double* o = at(d.base, i, j);
            o[0] = p.x();
            o[1] = p.y();
            o[2] = p.z();
        }
    }

    // 格子の法線（隣の点への差の外積。行は下へ進むので 縦 × 横 が表 = +Z）。
    const auto gridNormal = [&](std::vector<double>& buf, int i, int j) -> Vec3 {
        const double* l = at(buf, std::max(i - 1, 0), j);
        const double* r = at(buf, std::min(i + 1, rx), j);
        const double* u = at(buf, i, std::max(j - 1, 0));
        const double* dn = at(buf, i, std::min(j + 1, ry));
        const Vec3 du(r[0] - l[0], r[1] - l[1], r[2] - l[2]);
        const Vec3 dv(dn[0] - u[0], dn[1] - u[1], dn[2] - u[2]);
        Vec3 n = dv.cross(du);
        const double len = n.norm();
        return len > 1.0e-12 ? Vec3(n / len) : Vec3(0, 0, 1);
    };

    // 3) ひだ（見た目だけ）: 面の法線の向きへ波を足す。
    if (c.pleats > 0 && c.pleatDepth > 0.0) {
        std::vector<double> shifted(d.base.size());
        for (int j = 0; j <= ry; ++j) {
            for (int i = 0; i <= rx; ++i) {
                const Vec3 n = gridNormal(d.base, i, j);
                const double wave =
                    0.5 * c.pleatDepth * std::sin(kTwoPi * c.pleats * double(i) / rx);
                const double* b = at(d.base, i, j);
                double* o = at(shifted, i, j);
                o[0] = b[0] + n.x() * wave;
                o[1] = b[1] + n.y() * wave;
                o[2] = b[2] + n.z() * wave;
            }
        }
        d.base.swap(shifted);
    }

    // 4) 付け先の描くフレームの姿勢でワールドへ（留めた辺は付け先から遅れない）。
    BodyTransform bt{0, 0, 0, 1, 0, 0, 0};
    const BodyTransform* body = nullptr;
    if (c.body >= 0 && scene.latestPose(std::size_t(c.body), bt)) body = &bt;
    const Frame f = clothFrame(c, body);
    for (int j = 0; j <= ry; ++j) {
        for (int i = 0; i <= rx; ++i) {
            const double* b = at(d.base, i, j);
            const Vec3 p = f.origin + f.q * Vec3(b[0], b[1], b[2]);
            const Vec3 n = f.q * gridNormal(d.base, i, j);
            const std::size_t k = (std::size_t(j) * std::size_t(rx + 1) + std::size_t(i)) * 3;
            d.pos[k] = float(p.x());
            d.pos[k + 1] = float(p.y());
            d.pos[k + 2] = float(p.z());
            d.nrm[k] = float(n.x());
            d.nrm[k + 1] = float(n.y());
            d.nrm[k + 2] = float(n.z());
        }
    }
    scene.renderer().setSoftShapeVertices(d.slot, d.pos.data(), d.nrm.data(), d.pos.size() / 3);
}

void ClothComponent::onRender(Scene& scene) {
    wizengine::Renderer& r = scene.renderer();
    const std::uint64_t ver = scene.editor().clothVersion();
    if (ver != renderVersion_) {
        renderVersion_ = ver;
        const auto descs = scene.editor().cloths();
        std::vector<Draw> next(descs.size());
        for (std::size_t i = 0; i < descs.size(); ++i) {
            if (i < draws_.size() && draws_[i].slot != std::size_t(-1) &&
                sameDrawGrid(draws_[i].desc, descs[i])) {
                next[i] = std::move(draws_[i]);
                draws_[i].slot = std::size_t(-1);
                next[i].desc = descs[i];
            } else {
                next[i].desc = descs[i];
                buildDraw(scene, next[i]);
            }
            const ed::ClothDesc& c = next[i].desc;
            if (next[i].slot != std::size_t(-1)) {
                r.setShapeColor(next[i].slot,
                                filament::math::float3(c.color.r, c.color.g, c.color.b));
                r.setShapeMaterial(next[i].slot, wizengine::toRendererMaterial(c.material));
            }
        }
        for (auto& old : draws_) {
            if (old.slot != std::size_t(-1)) r.removeShape(old.slot);
        }
        draws_ = std::move(next);
    }
    for (std::size_t i = 0; i < draws_.size(); ++i) updateDraw(scene, i, draws_[i]);
}
