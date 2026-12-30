// PhysicsWorld の窓口: 構築・1 ステップの順番・全体を起こす・機能の有無・小さな担当の中継。

#include "physics/PhysicsParts.h"
#include "physics/ChronoCompat.h"  // physicsFeatures の WIZ_HAVE_*
#include "physics/ContactReport.h"
#include "physics/ModalAnalysis.h"
#include "physics/PluginWorld.h"
#include "core/Log.h"

#include <functional>
#include <algorithm>
#include <set>

#include <chrono/collision/ChCollisionModel.h>
#include <chrono/collision/ChCollisionSystem.h>
#include <chrono/physics/ChBody.h>

PhysicsFeatures physicsFeatures() {
    PhysicsFeatures f;
#ifdef WIZ_HAVE_FEA
    f.fea = true;
#endif
#ifdef WIZ_HAVE_LOADS
    f.loads = true;
#endif
#ifdef WIZ_HAVE_DIRECT_SOLVERS
    f.directSolvers = true;
#else
    f.directSolvers = false;
#endif
#ifdef WIZ_HAVE_PARDISO
    f.pardiso = true;
#endif
#ifdef WIZ_HAVE_MUMPS
    f.mumps = true;
#endif
#ifdef WIZ_HAVE_MODAL
    f.modal = true;
#endif
#ifdef WIZ_USE_MULTICORE
    f.fluid = true;
#endif
    return f;
}

PhysicsWorld::PhysicsWorld(PhysicsBackend backend, ContactMethod contact) {
    p_ = std::make_unique<Parts>(attachPlugin(backend), contact);
    p_->createSystem();
}

// Parts が完全型のここで定義する。壊れる順は PhysicsParts.h（Parts の宣言の逆順）。
PhysicsWorld::~PhysicsWorld() = default;

PhysicsBackend PhysicsWorld::attachPlugin(PhysicsBackend backend) {
    plugin_.reset();
    if (backend != PhysicsBackend::Plugin) return backend;
    std::string why;
    plugin_ = wizengine::physics::PluginWorld::create(why);
    if (!plugin_) LOGW("physics", "physics plugin unavailable: %s - using core", why.c_str());
    return PhysicsBackend::Core;
}

void PhysicsWorld::wakeAll() {
    p_->sleeping.wakeAll();
    p_->bodies.events().wakeAll();
    // 起こしたボディをソルバに入れる（理由は PhysicsSystem::setup）。
    p_->system.setup();
}

void PhysicsWorld::step(double dt) {
    if (plugin_) return plugin_->step(dt);
    // ソフトボディのばね: 積分の前に粒子の速度へ織り込む（接触ソルバは
    // この速度を見て解く）。
    p_->soft.solveSprings(dt);
    // Multicore 用の手計算のモータ・ばね（Core では空）。
    p_->joints.applyManual(dt);
    p_->gravity.cancel(dt);
    p_->advanceKinematic(dt);
    p_->staticPairs.syncIfPending();
    armContactReleases();
    p_->system.doStep(dt);
    p_->staticPairs.syncIfPending();
    if (p_->system.backend() == PhysicsBackend::Multicore) releaseAfterStep();
    if (p_->diag.afterStep(dt, p_->joints.count())) p_->joints.logReactions();
    // 破断: 反力が閾値を超えたジョイントを外す（このステップの反力を見る）。
    p_->joints.checkBreaks();
    p_->damping.apply(dt);
}

// ---- ジョイント（本体は Joints）---------------------------------------------

std::size_t PhysicsWorld::addJoint(JointType type, std::size_t bodyA,
                                   std::size_t bodyB, const chrono::ChVector3d& anchor,
                                   const chrono::ChVector3d& axis, double distance) {
    JointSpec spec;
    spec.type = type;
    spec.bodyA = bodyA;
    spec.bodyB = bodyB;
    spec.anchor = anchor;
    spec.axis = axis;
    spec.distance = distance;
    return addJoint(spec);
}

std::size_t PhysicsWorld::addJoint(const JointSpec& spec) {
    if (plugin_) return plugin_->addJoint(spec);
    return p_->joints.add(spec);
}

void PhysicsWorld::removeAllJoints() {
    p_->diag.restart();  // 次のシミュレート開始で診断行を出し直す
    jointOff_.clear();
    if (plugin_) { plugin_->removeAllJoints(); return; }
    p_->joints.removeAll();
}

std::size_t PhysicsWorld::jointCount() const {
    return plugin_ ? plugin_->jointCount() : p_->joints.count();
}

bool PhysicsWorld::setJointMotorTarget(std::size_t joint, double target) {
    if (plugin_) return plugin_->setJointMotorTarget(joint, target);
    return p_->joints.setMotorTarget(joint, target);
}

bool PhysicsWorld::jointReaction(std::size_t joint, double& force, double& torque) const {
    if (plugin_) return plugin_->jointReaction(joint, force, torque);
    return p_->joints.reaction(joint, force, torque);
}

bool PhysicsWorld::jointWrench(std::size_t joint, bool first, JointWrench& out) const {
    return !plugin_ && p_->joints.wrench(joint, first, out);
}

bool PhysicsWorld::jointBroken(std::size_t joint) const {
    return plugin_ ? plugin_->jointBroken(joint) : p_->joints.broken(joint);
}

std::vector<std::size_t> PhysicsWorld::takeBrokenJoints() {
    if (plugin_) return plugin_->takeBrokenJoints();
    return p_->joints.takeBroken();
}

bool PhysicsWorld::jointEnabled(std::size_t joint) const {
    return !(joint < jointOff_.size() && jointOff_[joint]);
}

void PhysicsWorld::setJointEnabled(std::size_t joint, bool enabled) {
    if (joint < (std::size_t(1) << 24)) {  // 番号がおかしいときに大きく取らない
        if (joint >= jointOff_.size()) jointOff_.resize(joint + 1, 0);
        jointOff_[joint] = enabled ? 0 : 1;
    }
    if (plugin_) return plugin_->setJointEnabled(joint, enabled);
    p_->joints.setEnabled(joint, enabled);
}

// ---- ケーブル（本体は Cables）-----------------------------------------------

std::size_t PhysicsWorld::addCable(const CableSpec& spec) {
    if (plugin_) return kInvalidId;
    return p_->cables.add(spec);
}

void PhysicsWorld::removeAllCables() { p_->cables.removeAll(); }

std::size_t PhysicsWorld::cableCount() const { return p_->cables.count(); }

void PhysicsWorld::cableNodePositions(std::size_t cable, std::vector<float>& out) const {
    p_->cables.nodePositions(cable, out);
}

double PhysicsWorld::cableTension(std::size_t cable) const { return p_->cables.tension(cable); }

// ---- 流体粒子（本体は FluidParticles）--------------------------------------------

bool PhysicsWorld::addFluid(const FluidSpec& spec, std::string& why) {
    if (plugin_) { why = "fluid particles are not supported on the physics plugin"; return false; }
    return p_->fluid.add(spec, why);
}

bool PhysicsWorld::hasFluid() const { return p_->fluid.active(); }

std::size_t PhysicsWorld::fluidParticleCount() const { return p_->fluid.count(); }

void PhysicsWorld::fluidParticlePositions(std::vector<float>& out) const {
    p_->fluid.positions(out);
}

double PhysicsWorld::fluidMaxSpeed() const { return p_->fluid.maxSpeed(); }

bool PhysicsWorld::resetFluid() { return p_->fluid.resetToInitial(); }

// ---- 1D のシャフト網（本体は ShaftNetworks）-------------------------------------

std::size_t PhysicsWorld::addShaftNetwork(const wizengine::physics::ShaftNetworkSpec& spec) {
    if (plugin_) return kInvalidId;
    return p_->shafts.add(spec);
}

void PhysicsWorld::removeAllShaftNetworks() { p_->shafts.removeAll(); }

bool PhysicsWorld::supportsPluginShaftNetwork() const {
    return plugin_ && plugin_->supportsShaftNetwork();
}
bool PhysicsWorld::setPluginShaftNetwork(const wizengine::physics::ShaftNetworkSpec& spec) {
    return plugin_ && plugin_->setShaftNetwork(spec);
}
bool PhysicsWorld::readPluginShaftNetwork(wizengine::physics::ShaftNetworkState& out) const {
    return plugin_ && plugin_->readShaftNetwork(out);
}
void PhysicsWorld::setPluginShaftInput(int input, std::size_t index, double value) {
    if (plugin_) plugin_->setShaftInput(input, index, value);
}

void PhysicsWorld::setShaftLoads(std::size_t net, const std::vector<double>& torque) {
    p_->shafts.setLoads(net, torque);
}

void PhysicsWorld::setShaftClutchLimits(std::size_t net, const std::vector<double>& limit) {
    p_->shafts.setClutchLimits(net, limit);
}

void PhysicsWorld::setShaftMotorSpeeds(std::size_t net, const std::vector<double>& w) {
    p_->shafts.setMotorSpeeds(net, w);
}

void PhysicsWorld::readShaftNetwork(std::size_t net,
                                    wizengine::physics::ShaftNetworkState& out) const {
    p_->shafts.read(net, out);
}

// ---- モーダル解析（本体は ModalAnalysis）------------------------------------

bool PhysicsWorld::modalFrequencies(int count, std::vector<double>& hz, std::string& why) {
    if (plugin_) { why = "modal analysis is not supported on the physics plugin"; return false; }
    return wizengine::physics::modalFrequencies(p_->system, count, hz, why);
}

// ---- 眠り --------------------------------------------------------------------

void PhysicsWorld::setSleepingEnabled(bool enabled, float seconds,
                                      float minLinVel, float minAngVel) {
    p_->sleeping.setEnabled(enabled, seconds, minLinVel, minAngVel);
}

std::size_t PhysicsWorld::sleepingCount() const { return p_->sleeping.count(); }

// ---- ソフトボディ（本体は SoftBodies）-----------------------------------------

bool PhysicsWorld::isSoftBody(std::size_t id) const {
    if (plugin_) return plugin_->isSoftBody(id);  // 四面体のソフトボディ（v46）
    return p_->soft.isRoot(id);
}

std::size_t PhysicsWorld::softParticleCount(std::size_t id) const {
    if (plugin_) return plugin_->softNodeCount(id);
    return p_->soft.particleCount(id);
}

void PhysicsWorld::softParticlePositions(std::size_t id, std::vector<float>& out) const {
    if (plugin_) {
        plugin_->softNodePositions(id, out);
        return;
    }
    p_->soft.particlePositions(id, out);
}

// ---- 接触の材質 --------------------------------------------------------------

void PhysicsWorld::setSmcDefaults(double young, double poisson) {
    p_->materials.setSmcDefaults(young, poisson);
}

bool PhysicsWorld::setBodySurface(std::size_t id, const BodyOptions& options) {
    if (plugin_) { plugin_->setBodySurface(id, options); return true; }
    return p_->materials.setBodySurface(id, options);
}

void PhysicsWorld::setSurfaceMaterial(float friction, float restitution) {
    if (plugin_) plugin_->setSurfaceMaterial(friction, restitution);
    p_->materials.setSurfaceMaterial(friction, restitution);
}

void PhysicsWorld::setRollingFriction(float rolling, float spinning) {
    if (plugin_) plugin_->setRollingFriction(rolling, spinning);
    p_->materials.setRollingFriction(rolling, spinning);
}

// ---- テレイン（起こすのは窓口。TerrainContact は起こす必要だけを返す）--------

std::size_t PhysicsWorld::setTerrain(std::shared_ptr<const wizengine::terrain::HeightField> field,
                                     const BodyOptions& terrainOptions) {
    if (plugin_) return kInvalidId;  // プラグインはテレインを持たない（約束 v1）
    if (!field) {
        clearTerrain();
        return kInvalidId;
    }
    const std::size_t id = p_->terrain.set(std::move(field), terrainOptions);
    if (id != kInvalidId) wakeAll();
    return id;
}

void PhysicsWorld::setTerrainFrame(const chrono::ChVector3d& origin,
                                   const chrono::ChQuaternion<>& rot) {
    if (p_->terrain.setFrame(origin, rot)) wakeAll();
}

void PhysicsWorld::clearTerrain() {
    if (p_->terrain.clearField()) wakeAll();
}

bool PhysicsWorld::hasTerrain() const { return p_->terrain.hasTerrain(); }

std::size_t PhysicsWorld::terrainBodyId() const { return p_->terrain.bodyId(); }

bool PhysicsWorld::hasTerrainProxy(std::size_t id) const {
    if (plugin_) return false;
    return p_->terrain.hasProxy(id);
}

PhysicsWorld::TerrainContactShape PhysicsWorld::terrainContactShape(std::size_t id) const {
    return p_->terrain.contactShape(id);
}

// ---- 重力オフ・減衰・接触の報告 ----------------------------------------------

void PhysicsWorld::setGravityField(int kind, const chrono::ChVector3d& center,
                                   double strength) {
    if (plugin_) { plugin_->setGravityField(kind, center.x(), center.y(), center.z(), strength); return; }
    p_->gravity.setField(kind, center, strength);
}

void PhysicsWorld::setBodyGravity(std::size_t id, bool enabled) {
    if (plugin_) { plugin_->setBodyGravity(id, enabled); return; }
    p_->gravity.setEnabled(id, enabled);
}

void PhysicsWorld::setDamping(double linearPerSecond, double angularPerSecond) {
    if (plugin_) plugin_->setDamping(linearPerSecond, angularPerSecond);
    p_->damping.set(linearPerSecond, angularPerSecond);
}

void PhysicsWorld::colliderBodies(std::vector<ColliderBody>& out) {
    if (plugin_) { out.clear(); return; }
    p_->colliderLines.collect(out);
}

std::vector<ContactInfo> PhysicsWorld::activeContacts() const {
    if (plugin_) return plugin_->activeContacts();
    return wizengine::physics::activeContacts(p_->system, p_->bodies);
}

bool PhysicsWorld::rayCast(const chrono::ChVector3d& origin, const chrono::ChVector3d& dir,
                           double maxDist, RayResult& out) {
    const double len = dir.Length();
    if (!(len > 1e-12) || !(maxDist > 0.0)) return false;
    const chrono::ChVector3d d = dir / len;
    if (plugin_) return plugin_->rayCast(origin, d, maxDist, out);
    const auto& sys = p_->system.sys();
    if (!sys) return false;
    auto coll = sys->GetCollisionSystem();
    if (!coll) return false;
    chrono::ChCollisionSystem::ChRayhitResult r;
    r.hit = false;
    const chrono::ChVector3d to = origin + d * maxDist;
    if (!coll->RayHit(origin, to, r) || !r.hit) return false;
    out.distance = r.dist_factor * maxDist;
    out.px = r.abs_hitPoint.x(); out.py = r.abs_hitPoint.y(); out.pz = r.abs_hitPoint.z();
    chrono::ChVector3d n = r.abs_hitNormal;
    if (n.Dot(d) > 0.0) n = -n;  // 始点の側へ向ける
    const double nl = n.Length();
    if (nl > 1e-12) n /= nl;
    out.nx = n.x(); out.ny = n.y(); out.nz = n.z();
    out.body = kInvalidId;
    if (r.hitModel) {
        if (const auto* b = dynamic_cast<const chrono::ChBody*>(r.hitModel->GetContactable())) {
            const std::size_t id = p_->bodies.indexOf(b);
            if (id != kInvalidId) out.body = p_->bodies.owner(id);
        }
    }
    return true;
}

namespace {
// 切った組の接触点を捨てる narrowphase のコールバック（約束 v30 の組み込み版）。組の番号は
// 接触の報告と同じ持ち主の番号（グループの代表・別名を寄せたもの）で比べる。
class PairFilter : public chrono::ChCollisionSystem::NarrowphaseCallback {
public:
    PairFilter(const wizengine::physics::BodyRegistry& bodies,
               std::shared_ptr<std::set<std::pair<std::size_t, std::size_t>>> pairs)
        : bodies_(bodies), pairs_(std::move(pairs)) {}
    bool OnNarrowphase(chrono::ChCollisionInfo& info) override {
        if (pairs_->empty() || !info.modelA || !info.modelB) return true;
        const std::size_t a = ownerOf(info.modelA), b = ownerOf(info.modelB);
        if (a == PhysicsWorld::kInvalidId || b == PhysicsWorld::kInvalidId) return true;
        return pairs_->count({std::min(a, b), std::max(a, b)}) == 0;
    }

private:
    std::size_t ownerOf(chrono::ChCollisionModel* m) const {
        const auto* body = dynamic_cast<const chrono::ChBody*>(m->GetContactable());
        if (!body) return PhysicsWorld::kInvalidId;
        const std::size_t id = bodies_.indexOf(body);
        return id == PhysicsWorld::kInvalidId ? id : bodies_.owner(id);
    }
    const wizengine::physics::BodyRegistry& bodies_;
    std::shared_ptr<std::set<std::pair<std::size_t, std::size_t>>> pairs_;
};
}  // namespace

bool PhysicsWorld::supportsDeformableTerrain() const {
    return plugin_ && plugin_->supportsDeformableTerrain();
}
bool PhysicsWorld::setDeformableTerrain(const DeformableTerrainSpec& spec) {
    return plugin_ && plugin_->setDeformableTerrain(spec);
}
std::size_t PhysicsWorld::terrainHeights(std::vector<double>& out, bool includeLoose) {
    return plugin_ ? plugin_->terrainHeights(out, includeLoose) : 0;
}

std::size_t PhysicsWorld::looseParticles(std::vector<double>& out, std::size_t max) {
    if (!plugin_) {
        out.clear();
        return 0;
    }
    return plugin_->looseParticles(out, max);
}
bool PhysicsWorld::setDiggingTool(std::size_t body, const DiggingToolSpec& tool) {
    return plugin_ && plugin_->setDiggingTool(body, tool);
}
bool PhysicsWorld::diggingToolState(std::size_t body, DiggingToolStats& out) {
    return plugin_ && plugin_->diggingToolState(body, out);
}

void PhysicsWorld::setPairContactEnabled(std::size_t a, std::size_t b, bool enabled) {
    if (a == kInvalidId || b == kInvalidId || a == b) return;
    const std::pair<std::size_t, std::size_t> key{std::min(a, b), std::max(a, b)};
    auto& pairs = *p_->noContact;
    if (enabled ? pairs.erase(key) == 0 : !pairs.insert(key).second) return;  // 同じ状態
    if (plugin_) return plugin_->setPairContactEnabled(a, b, enabled);
    if (enabled) return;  // 組を消せば次の衝突判定から当たる
    if (p_->system.backend() == PhysicsBackend::Multicore) {
        static bool warned = false;
        if (!warned) LOGW("physics", "setPairContactEnabled is not supported on Multicore (ignored)");
        warned = true;
        return;
    }
    const auto& sys = p_->system.sys();
    auto coll = sys ? sys->GetCollisionSystem() : nullptr;
    if (!coll) return;
    // 系は作り直されることがあるので、切るたびに付け直す（同じものを渡すだけ）。
    if (!p_->noContactCallback)
        p_->noContactCallback = std::make_shared<PairFilter>(p_->bodies, p_->noContact);
    coll->RegisterNarrowphaseCallback(p_->noContactCallback);
}

void PhysicsWorld::enableAllPairContacts() {
    const auto pairs = *p_->noContact;  // 写し（setPairContactEnabled が消すので）
    for (const auto& k : pairs) setPairContactEnabled(k.first, k.second, true);
}

namespace {
// 触れたら外す（約束 v42 の組み込み版）: 接触点が足されるたびに呼ばれる（衝突判定の後・解く前）。
// 外すのは Chrono のリンクの無効化なので、同じ刻みのソルバにはもう入らない。
class ReleaseOnContact : public chrono::ChContactContainer::AddContactCallback {
public:
    ReleaseOnContact(std::shared_ptr<std::vector<ContactReleaseRule>> rules,
                     wizengine::physics::Joints& joints, const wizengine::physics::BodyRegistry& bodies,
                     wizengine::physics::PhysicsSystem& system, std::function<void(std::size_t)> wake)
        : rules_(std::move(rules)), joints_(joints), bodies_(bodies), system_(system), wake_(std::move(wake)) {}
    void OnAddContact(const chrono::ChCollisionInfo& info,
                      chrono::ChContactMaterialComposite* const) override {
        if (!info.modelA || !info.modelB) return;
        const std::size_t a = ownerOf(info.modelA), b = ownerOf(info.modelB);
        if (a == PhysicsWorld::kInvalidId || b == PhysicsWorld::kInvalidId) return;
        for (auto& r : *rules_) {
            if (r.fired) continue;
            if (!((r.a.count(a) && r.b.count(b)) || (r.a.count(b) && r.b.count(a)))) continue;
            r.fired = true;
            for (std::size_t j : r.joints) joints_.setEnabled(j, false);
            // v43: キネマティックを動く物へ戻す（固定を外すだけ。Setup の前なので同じ刻みに解かれる）
            for (std::size_t id : r.wake) wake_(id);
            const auto& sys = system_.sys();
            LOGI("physics", "contact release: %zu joints released, %zu bodies woken at t %.4f (bodies %zu-%zu, before solve)",
                 r.joints.size(), r.wake.size(), sys ? sys->GetChTime() : 0.0, a, b);
        }
    }

private:
    std::size_t ownerOf(chrono::ChCollisionModel* m) const {
        const auto* body = dynamic_cast<const chrono::ChBody*>(m->GetContactable());
        if (!body) return PhysicsWorld::kInvalidId;
        const std::size_t id = bodies_.indexOf(body);
        return id == PhysicsWorld::kInvalidId ? id : bodies_.owner(id);
    }
    std::shared_ptr<std::vector<ContactReleaseRule>> rules_;
    wizengine::physics::Joints& joints_;
    const wizengine::physics::BodyRegistry& bodies_;
    wizengine::physics::PhysicsSystem& system_;
    std::function<void(std::size_t)> wake_;
};
}  // namespace

void PhysicsWorld::addContactRelease(const std::vector<std::size_t>& a,
                                     const std::vector<std::size_t>& b,
                                     const std::vector<std::size_t>& joints,
                                     const std::vector<std::size_t>& wake) {
    if (a.empty() || b.empty() || (joints.empty() && wake.empty())) return;
    if (plugin_) {
        // 中継だけ。プラグインが戻した物の Charon 側の印（bodyKinematic）は残るが、Reset で
        // setBodyKinematic(true) を付け直すので開始の状態はそろう。
        return plugin_->addContactRelease(a, b, joints, wake);
    }
    ContactReleaseRule r;
    for (std::size_t id : a)
        if (id != kInvalidId) r.a.insert(p_->bodies.owner(id));
    for (std::size_t id : b)
        if (id != kInvalidId) r.b.insert(p_->bodies.owner(id));
    r.joints = joints;
    r.wake = wake;
    p_->releases->push_back(std::move(r));
}

void PhysicsWorld::clearContactReleases() {
    if (plugin_) return plugin_->clearContactReleases();
    p_->releases->clear();
}

void PhysicsWorld::armContactReleases() {
    if (p_->releases->empty() || p_->system.backend() == PhysicsBackend::Multicore) return;
    const auto& sys = p_->system.sys();
    if (!sys || !sys->GetContactContainer()) return;
    // 系は作り直されることがあるので、step ごとに付け直す（同じものを渡すだけ）。
    if (!p_->releaseCallback) p_->releaseCallback = std::make_shared<ReleaseOnContact>(
        p_->releases, p_->joints, p_->bodies, p_->system,
        [this](std::size_t id) { setBodyKinematic(id, false); });
    sys->GetContactContainer()->RegisterAddContactCallback(p_->releaseCallback);
}

void PhysicsWorld::releaseAfterStep() {
    bool pending = false;
    for (const auto& r : *p_->releases) pending = pending || !r.fired;
    if (!pending) return;
    static bool warned = false;
    if (!warned) LOGW("physics", "contact release on Multicore is applied after the step (one step late)");
    warned = true;
    for (const auto& pr : activeContactPairs()) {
        for (auto& r : *p_->releases) {
            if (r.fired) continue;
            if (!((r.a.count(pr.first) && r.b.count(pr.second)) ||
                  (r.a.count(pr.second) && r.b.count(pr.first))))
                continue;
            r.fired = true;
            for (std::size_t j : r.joints) p_->joints.setEnabled(j, false);
            for (std::size_t id : r.wake) setBodyKinematic(id, false);
            LOGI("physics", "contact release: %zu joints released, %zu bodies woken after step (Multicore)",
                 r.joints.size(), r.wake.size());
        }
    }
}

std::vector<std::pair<std::size_t, std::size_t>> PhysicsWorld::activeContactPairs() const {
    if (plugin_) return plugin_->activeContactPairs();
    return wizengine::physics::activeContactPairs(p_->system, p_->bodies);
}
