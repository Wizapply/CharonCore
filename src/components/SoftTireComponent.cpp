#include "components/SoftTireComponent.h"

#include <algorithm>
#include <cmath>
#include <string>

#include "components/ControlComponent.h"
#include "core/Log.h"
#include "physics/PhysicsWorld.h"
#include "render/Renderer.h"
#include "scene/GameObject.h"
#include "scene/RenderBridge.h"
#include "scene/Scene.h"
#include "scene/SceneMath.h"
#include "scene/SoftLattice.h"

namespace ed = wizengine::editor;
namespace veh = wizengine::vehicle;
using Vec3 = veh::Vec3;
using Quat = veh::Quat;

namespace {

// 1 回の仕事で進める時間の上限（ワーカーが遅れたとき、溜まった時間を捨てる）。
constexpr double kMaxJobSeconds = 0.05;
// 刻みの細かさ: 最低の周波数、路面が 1 刻みに進む距離、車輪が 1 刻みに回る角度。
constexpr double kMinRate = 1000.0;   // 剛性の較正（単体の試験）と同じ刻み。陰解法のばねは刻みが粗いと実効的に柔らかくなる
constexpr double kMaxTravel = 0.03;
constexpr double kMaxTurn = 0.17;   // rad（約 10°）
constexpr int kMaxSubsteps = 96;
constexpr std::size_t kMaxWorkers = 4;

// X 軸を a（単位ベクトル）へ回す最短の回転。
Quat quatFromX(const Vec3& a) {
    const Vec3 x{1.0, 0.0, 0.0};
    const double d = x.dot(a);
    if (d > 1.0 - 1e-12) return Quat{};
    if (d < -1.0 + 1e-12) return Quat::fromAxisAngle(Vec3{0.0, 1.0, 0.0}, wizengine::kPi);
    const Vec3 c = x.cross(a);
    return Quat{1.0 + d, c.x, c.y, c.z}.normalized();
}

// 最短経路の正規化した線形補間（区間の回転は 1 パスぶん = 小さい）。
Quat nlerp(const Quat& a, Quat b, double u) {
    if (a.w * b.w + a.x * b.x + a.y * b.y + a.z * b.z < 0.0) b = Quat{-b.w, -b.x, -b.y, -b.z};
    return Quat{a.w + (b.w - a.w) * u, a.x + (b.x - a.x) * u, a.y + (b.y - a.y) * u,
                a.z + (b.z - a.z) * u}
        .normalized();
}

double angleBetween(const Quat& a, const Quat& b) {
    const double d = std::fabs(a.w * b.w + a.x * b.x + a.y * b.y + a.z * b.z);
    return 2.0 * std::acos(std::min(1.0, d));
}

// 車軸の枠（車軸 e1・路面の法線寄りの e2・前後の e3）。車輪の回転を含まないので、接地面は
// この枠でいつも下にある。車軸が法線と平行に近いとき（車輪が倒れている）はタイヤの Z を使う。
void axleFrame(const Quat& rot, const Vec3& up, Vec3& e1, Vec3& e2, Vec3& e3) {
    e1 = rot.rotate(Vec3{1.0, 0.0, 0.0});
    Vec3 c = e1.cross(up);
    if (c.length() < 1e-6) c = rot.rotate(Vec3{0.0, 0.0, 1.0});
    e3 = c.normalized();
    e2 = e3.cross(e1);
}

// タイヤの姿勢（中心と、X = 車軸の向き）。
void tirePose(const ed::SoftTireDesc& d, const BodyTransform& t, Vec3& center, Quat& rot) {
    const Quat q = Quat{t.qw, t.qx, t.qy, t.qz}.normalized();
    center = Vec3{t.px, t.py, t.pz} +
             q.rotate(Vec3{d.position.x, d.position.y, d.position.z});
    rot = (q * quatFromX(Vec3{d.axis.x, d.axis.y, d.axis.z})).normalized();
}

// 地面の面（点と法線）。tirePos がその広さの外なら false。
bool groundPlane(Scene& scene, const Vec3& tirePos, double radius, Vec3& point, Vec3& normal) {
    if (!scene.groundEnabled()) return false;
    const ed::Vec3d& p = scene.groundPosition();
    const ed::Vec3d& r = scene.groundRotation();
    const auto q = scenemath::quatFromEulerDegrees(r.x, r.y, r.z);
    const Quat g{q.w(), q.x(), q.y(), q.z()};
    point = Vec3{p.x, p.y, p.z};
    normal = g.rotate(Vec3{0.0, 1.0, 0.0}).normalized();
    const Vec3 local = g.rotateBack(tirePos - point);
    const double half = scene.groundHalf() + radius;
    return std::fabs(local.x) <= half && std::fabs(local.z) <= half;
}

// 形（頂点の並び）を決める値。
std::string shapeKey(const veh::TireDesc& t) {
    return std::to_string(t.radius) + "/" + std::to_string(t.width) + "/" +
           std::to_string(t.rimRadius) + "/" + std::to_string(t.rimWidth) + "/" +
           std::to_string(t.segments) + "x" + std::to_string(t.rows) + "+" +
           std::to_string(t.sidewallRows);
}

}  // namespace

SoftTireComponent::~SoftTireComponent() { stopWorkers(); }

// ---- ワーカー ---------------------------------------------------------------------

void SoftTireComponent::startWorkers(std::size_t count) {
    const std::size_t hw = std::max<std::size_t>(1, std::thread::hardware_concurrency() / 2);
    const std::size_t want = std::min({count, hw, kMaxWorkers});
    while (workers_.size() < want) workers_.emplace_back([this] { workerLoop(); });
}

void SoftTireComponent::stopWorkers() {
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

void SoftTireComponent::waitIdle() {
    std::unique_lock<std::mutex> lk(mutex_);
    idle_.wait(lk, [this] {
        if (!queue_.empty()) return false;
        for (char b : busy_) {
            if (b) return false;
        }
        return true;
    });
}

void SoftTireComponent::workerLoop() {
    for (;;) {
        std::size_t index = 0;
        Item* it = nullptr;
        {
            std::unique_lock<std::mutex> lk(mutex_);
            wake_.wait(lk, [this] { return stop_ || !queue_.empty(); });
            if (stop_) return;
            index = queue_.front();
            queue_.pop_front();
            // items_ を作り直すのは waitIdle の後だけなので、busy の間この番地は動かない。
            it = &items_[index];
        }
        bool ok = true;
        std::vector<float> offsets;
        try {
            veh::SoftTire& sim = *it->sim;
            if (it->haveShift) sim.setPatchShift(it->shift);
            else sim.clearPatchShift();
            const double dt = it->to.time - it->from.time;
            if (dt <= 1e-9) {
                sim.step(it->to.center, it->to.rot, it->grounded, it->groundPoint,
                         it->groundNormal, 0.0);
            } else {
                const double travel = (it->to.center - it->from.center).length();
                const double turn = angleBetween(it->from.rot, it->to.rot);
                const int n = std::clamp(
                    int(std::ceil(std::max({dt * kMinRate, travel / kMaxTravel, turn / kMaxTurn}))),
                    1, kMaxSubsteps);
                for (int s = 1; s <= n; ++s) {
                    const double u = double(s) / double(n);
                    const Vec3 c = it->from.center + (it->to.center - it->from.center) * u;
                    sim.step(c, nlerp(it->from.rot, it->to.rot, u), it->grounded, it->groundPoint,
                             it->groundNormal, dt / double(n));
                }
            }
            // 車軸の枠へ。
            Vec3 e1, e2, e3;
            axleFrame(it->to.rot, it->groundNormal, e1, e2, e3);
            const auto& world = sim.particles();
            offsets.resize(world.size() * 3);
            for (std::size_t k = 0; k < world.size(); ++k) {
                const Vec3 d = world[k] - it->to.center;
                const float a = float(d.dot(e1)), b = float(d.dot(e2)), c = float(d.dot(e3));
                if (!std::isfinite(a) || !std::isfinite(b) || !std::isfinite(c)) {
                    ok = false;
                    break;
                }
                offsets[k * 3 + 0] = a;
                offsets[k * 3 + 1] = b;
                offsets[k * 3 + 2] = c;
            }
            if (!ok) sim.reset();  // 壊れた: 静止形状からやり直す
        } catch (...) {
            ok = false;
        }
        // 接地面のずれ: 路面から 3 mm 以内の粒子の、リムに付いた静止位置からの変位の平均を
        // 車軸の向き（横）と前後で（キャンバーが付いていても 0 から測れる）。
        int contacts = 0;
        double latSum = 0.0, longSum = 0.0;
        if (ok) {
            Vec3 e1, e2, e3;
            axleFrame(it->to.rot, it->groundNormal, e1, e2, e3);
            const auto& world = it->sim->particles();
            const auto& rest = it->sim->restPositions();
            for (std::size_t k = 0; k < world.size() && k < rest.size(); ++k) {
                if (!it->grounded || (world[k] - it->groundPoint).dot(it->groundNormal) > 0.003) continue;
                const Vec3 d = world[k] - (it->to.center + it->to.rot.rotate(rest[k]));
                latSum += d.dot(e1);
                longSum += d.dot(e3);
                ++contacts;
            }
        }
        {
            std::lock_guard<std::mutex> lk(mutex_);
            if (ok && it->epoch == epoch_) {
                Result& r = results_[it->object];
                r.offsets.swap(offsets);
                r.epoch = epoch_;
                r.name = it->name;
                r.contacts = it->sim->contactCount();
                r.normal = it->sim->contactForce().length();
                r.tangential = it->sim->contactFriction().length();
                r.shiftLat = contacts > 0 ? latSum / contacts : 0.0;
                r.shiftLong = contacts > 0 ? longSum / contacts : 0.0;
            }
            busy_[index] = 0;
        }
        idle_.notify_all();
    }
}

// ---- PHYSICS ----------------------------------------------------------------------

// 車輪のソフトタイヤを持つ生きている物の一覧と、解く側の作り直し。
void SoftTireComponent::sync(Scene& scene) {
    std::vector<std::pair<std::size_t, const ed::SoftTireDesc*>> want;
    for (std::size_t i = 0; i < scene.objectCount(); ++i) {
        if (!scene.objectAlive(i)) continue;
        const ed::BodyDesc& d = scene.object(i).desc;
        if (d.hasSoftTire) want.emplace_back(i, &d.softTire);
    }
    bool same = want.size() == items_.size();
    for (std::size_t k = 0; same && k < want.size(); ++k) {
        same = items_[k].object == want[k].first &&
               ed::sameSoftTirePhysics(items_[k].desc, *want[k].second);
    }
    if (same) {
        for (std::size_t k = 0; k < want.size(); ++k) items_[k].desc = *want[k].second;
        return;
    }
    waitIdle();
    std::vector<Item> next(want.size());
    for (std::size_t k = 0; k < want.size(); ++k) {
        Item& it = next[k];
        it.object = want[k].first;
        it.name = scene.object(it.object).desc.name;
        it.desc = *want[k].second;
        for (Item& old : items_) {
            if (old.object == it.object && old.sim && ed::sameSoftTirePhysics(old.desc, it.desc)) {
                it.sim = std::move(old.sim);
                it.haveLast = old.haveLast;
                it.last = old.last;
                it.atRest = old.atRest;
                break;
            }
        }
        if (!it.sim) it.sim = std::make_unique<veh::SoftTire>(it.desc.tire);
    }
    items_ = std::move(next);
    {
        std::lock_guard<std::mutex> lk(mutex_);
        busy_.assign(items_.size(), 0);
        // 無くなった物の結果を捨てる。
        for (auto r = results_.begin(); r != results_.end();) {
            bool keep = false;
            for (const Item& it : items_) keep = keep || it.object == r->first;
            r = keep ? std::next(r) : results_.erase(r);
        }
    }
    if (!items_.empty()) startWorkers(items_.size());
}

void SoftTireComponent::resetAll() {
    waitIdle();
    for (Item& it : items_) {
        if (it.sim) it.sim->reset();
        it.haveLast = false;
        it.atRest = true;
        it.stillTime = 0.0;
    }
    std::lock_guard<std::mutex> lk(mutex_);
    ++epoch_;
    results_.clear();
}

void SoftTireComponent::onEditorStep(Scene& scene, double dt) {
    sync(scene);
    if (items_.empty()) return;
    if (!lastEditor_) {
        // シミュレートから戻った: 置いた姿勢の静止形状からやり直す。
        lastEditor_ = true;
        resetAll();
    }
    // エディタでも解く（置いた姿勢 = 静止荷重で潰れた形を見せる）。路面の力は無い。止まって
    // 0.5 s 解いたタイヤはもう渡さない（動かすとまた解く）。
    editorClock_ += std::max(dt, 0.0);
    schedule(scene, editorClock_, false);
}

void SoftTireComponent::onObjectsCleared(Scene& scene) {
    (void)scene;
    waitIdle();
    items_.clear();
    std::lock_guard<std::mutex> lk(mutex_);
    busy_.clear();
    results_.clear();
    ++epoch_;
}

void SoftTireComponent::onPhysicsPassEnd(Scene& scene) {
    if (scene.editor().isEditor()) return;
    sync(scene);
    if (items_.empty()) return;
    const std::uint64_t gen = scene.runGeneration();
    if (gen != physGen_ || lastEditor_) {
        // シミュレートの開始・Reset: 静止形状からやり直す。
        physGen_ = gen;
        lastEditor_ = false;
        resetAll();
    }
    schedule(scene, scene.physicsSimTime(), true);
}

void SoftTireComponent::schedule(Scene& scene, double now, bool simulating) {
    PhysicsWorld& physics = scene.physics();
    for (std::size_t i = 0; i < items_.size(); ++i) {
        Item& it = items_[i];
        const GameObject& o = scene.object(it.object);
        if (o.physId == GameObject::kInvalidId) continue;
        {
            std::lock_guard<std::mutex> lk(mutex_);
            if (busy_[i]) continue;  // 前の仕事がまだ: 飛ばす（経過は次がまとめて進める）
        }
        Sample s;
        tirePose(it.desc, physics.bodyTransform(o.physId), s.center, s.rot);
        s.time = now;
        if (!simulating && it.haveLast) {
            const bool still = (s.center - it.last.center).length() < 1e-6 &&
                               angleBetween(s.rot, it.last.rot) < 1e-6;
            it.stillTime = still ? it.stillTime + (s.time - it.last.time) : 0.0;
            if (still && it.stillTime > 0.5) {
                it.last.time = s.time;
                continue;
            }
        }
        it.from = it.haveLast ? it.last : s;
        if (s.time - it.from.time > kMaxJobSeconds) it.from.time = s.time - kMaxJobSeconds;
        if (it.from.time > s.time) it.from.time = s.time;
        it.to = s;
        it.last = s;
        it.haveLast = true;
        it.atRest = false;
        it.grounded = groundPlane(scene, s.center, it.desc.tire.radius, it.groundPoint,
                                  it.groundNormal);
        if (!it.grounded) it.groundNormal = Vec3{0.0, 1.0, 0.0};
        // 路面の力（制御器の変数）→ 接地面のずれ。3 つのどれかが書かれていれば使う。
        it.haveShift = false;
        if (simulating && !it.desc.force.empty() && control_) {
            double f[3] = {0.0, 0.0, 0.0};
            bool any = false;
            const char* axes[3] = {".x", ".y", ".z"};
            for (int a = 0; a < 3; ++a) {
                any = control_->varValue(it.desc.force + axes[a], f[a]) || any;
            }
            if (any && std::isfinite(f[0]) && std::isfinite(f[1]) && std::isfinite(f[2])) {
                const Vec3 n = it.groundNormal;
                Vec3 ft = Vec3{f[0], f[1], f[2]};
                ft -= n * ft.dot(n);
                const Vec3 e1 = s.rot.rotate(Vec3{1.0, 0.0, 0.0});
                Vec3 e3 = e1.cross(n);
                if (e3.length() > 1e-6) {
                    e3 = e3.normalized();
                    const double latMax = 0.25 * it.desc.tire.width;
                    const double longMax = 0.15 * it.desc.tire.radius;
                    const double lat = std::clamp(ft.dot(e1) / it.desc.lateral, -latMax, latMax);
                    const double lon = std::clamp(ft.dot(e3) / it.desc.longitudinal, -longMax, longMax);
                    it.haveShift = true;
                    it.shift = e1 * lat + e3 * lon;
                }
            }
        }
        {
            std::lock_guard<std::mutex> lk(mutex_);
            it.epoch = epoch_;
            busy_[i] = 1;
            queue_.push_back(i);
        }
        wake_.notify_one();
    }
}

nlohmann::json SoftTireComponent::statsJson() {
    nlohmann::json arr = nlohmann::json::array();
    std::lock_guard<std::mutex> lk(mutex_);
    for (const auto& kv : results_) {
        const Result& r = kv.second;
        if (r.epoch != epoch_) continue;
        arr.push_back({{"name", r.name},
                       {"contacts", r.contacts},
                       {"normal", std::round(r.normal)},
                       {"tangential", std::round(r.tangential)},
                       {"shiftLat", std::round(r.shiftLat * 1e4) / 1e4},
                       {"shiftLong", std::round(r.shiftLong * 1e4) / 1e4}});
    }
    return arr;
}

// ---- RENDER -----------------------------------------------------------------------

void SoftTireComponent::release(Scene& scene, Draw& d) {
    if (d.slot != std::size_t(-1)) scene.renderer().removeShape(d.slot);
    d.slot = std::size_t(-1);
}

void SoftTireComponent::onRender(Scene& scene) {
    wizengine::Renderer& r = scene.renderer();
    if (scene.objectsEpoch() != objectsEpoch_) {
        objectsEpoch_ = scene.objectsEpoch();
        for (auto& kv : draws_) release(scene, kv.second);
        draws_.clear();
    }
    std::uint64_t epoch = 0;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        epoch = epoch_;
    }
    // 消えた物・ソフトタイヤを外した物の実体を片付ける。
    for (auto d = draws_.begin(); d != draws_.end();) {
        if (!scene.objectAlive(d->first) || !scene.object(d->first).desc.hasSoftTire) {
            release(scene, d->second);
            d = draws_.erase(d);
        } else {
            ++d;
        }
    }
    for (std::size_t i = 0; i < scene.objectCount(); ++i) {
        if (!scene.objectAlive(i)) continue;
        const ed::BodyDesc& desc = scene.object(i).desc;
        if (!desc.hasSoftTire) continue;
        const ed::SoftTireDesc& st = desc.softTire;
        BodyTransform pose;
        if (!scene.latestPose(i, pose)) continue;  // 置いた直後のフレーム
        Draw& d = draws_[i];
        const std::string key = shapeKey(st.tire);
        if (d.key != key || d.slot == std::size_t(-1)) {
            release(scene, d);
            d.topology = std::make_shared<const veh::SoftTireTopology>(veh::SoftTire::topology(st.tire));
            d.slot = r.addSoftShape(d.topology->vertexCount, d.topology->indices);
            d.key = key;
            d.color = ed::Color3{-1.0f, -1.0f, -1.0f};   // 下で必ず入れる
        }
        if (d.color.r != st.color.r || d.color.g != st.color.g || d.color.b != st.color.b ||
            d.material.roughness != st.material.roughness ||
            d.material.metallic != st.material.metallic ||
            d.material.reflectance != st.material.reflectance ||
            d.material.clearCoat != st.material.clearCoat ||
            d.material.clearCoatRoughness != st.material.clearCoatRoughness ||
            d.material.emissive != st.material.emissive) {
            r.setShapeColor(d.slot, {st.color.r, st.color.g, st.color.b});
            r.setShapeMaterial(d.slot, wizengine::toRendererMaterial(st.material));
            d.color = st.color;
            d.material = st.material;
        }
        Vec3 center;
        Quat rot;
        tirePose(st, pose, center, rot);
        const std::size_t count = d.topology->vertexCount;
        const float* pts = nullptr;
        {
            std::lock_guard<std::mutex> lk(mutex_);
            const auto res = results_.find(i);
            if (res != results_.end() && res->second.epoch == epoch &&
                res->second.offsets.size() == count * 3) {
                Vec3 gp, up{0.0, 1.0, 0.0};
                if (!groundPlane(scene, center, st.tire.radius, gp, up)) up = Vec3{0.0, 1.0, 0.0};
                Vec3 e1, e2, e3;
                axleFrame(rot, up, e1, e2, e3);
                world_.resize(count * 3);
                const std::vector<float>& o = res->second.offsets;
                for (std::size_t k = 0; k < count; ++k) {
                    const Vec3 p = center + e1 * o[k * 3 + 0] + e2 * o[k * 3 + 1] + e3 * o[k * 3 + 2];
                    world_[k * 3 + 0] = float(p.x);
                    world_[k * 3 + 1] = float(p.y);
                    world_[k * 3 + 2] = float(p.z);
                }
                pts = world_.data();
            }
        }
        if (!pts) {
            veh::SoftTire::restParticles(st.tire, center, rot, rest_);
            if (rest_.size() != count * 3) continue;
            pts = rest_.data();
        }
        if (scene.renderHidden(i)) {
            // 休ませた物（約束 v22）は見えないほど小さく。
            const std::vector<float> src(pts, pts + count * 3);
            world_ = src;
            for (std::size_t k = 0; k < count; ++k) {
                world_[k * 3 + 0] = float(center.x) + (world_[k * 3 + 0] - float(center.x)) * 1e-6f;
                world_[k * 3 + 1] = float(center.y) + (world_[k * 3 + 1] - float(center.y)) * 1e-6f;
                world_[k * 3 + 2] = float(center.z) + (world_[k * 3 + 2] - float(center.z)) * 1e-6f;
            }
            pts = world_.data();
        }
        wizengine::softlattice::buildSurfaceMesh(
            nullptr, count, d.topology->indices.data(), d.topology->indices.size(),
            veh::SoftTire::particleRadius(st.tire), pts, verts_, normals_);
        r.setSoftShapeVertices(d.slot, verts_.data(), normals_.data(), count);
    }
}
