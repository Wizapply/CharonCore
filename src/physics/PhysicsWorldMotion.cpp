// ボディの運動の窓口: 中継と、ソフトボディの静止形状の分岐・固定の順番。

#include "physics/PhysicsParts.h"
#include "physics/PluginWorld.h"
#include "physics/ChronoCompat.h"
#include "core/Log.h"

#include <chrono/physics/ChBody.h>

#include <cmath>

using namespace chrono;
using namespace wizengine::physics::compat;

void PhysicsWorld::setBodyVelocity(std::size_t id, const ChVector3d& linear,
                                   const ChVector3d& angular) {
    if (plugin_) return plugin_->setBodyVelocity(id, linear, angular);
    // キネマティック（固定で近似）は速度を覚えて step の前に置き直す。固定の物の速度は
    // Multicore で「動く床」になるので、実際の速度も書く（その速度で動いているのは本当）。
    const auto k = p_->kinematic.find(id);
    if (k != p_->kinematic.end()) {
        k->second.linear = linear;
        k->second.angular = angular;
        if (id < p_->bodies.count()) {
            auto& b = p_->bodies.body(id);
            setLinVel(b.get(), linear, 0);
            setAngVel(b.get(), angular, 0);
        }
        return;
    }
    p_->motion.setVelocity(id, linear, angular);
}

void PhysicsWorld::setBodyKinematic(std::size_t id, bool kinematic) {
    if (plugin_) {
        if (kinematic) p_->kinematic[id] = Parts::KinematicMotion{};
        else p_->kinematic.erase(id);
        return plugin_->setBodyKinematic(id, kinematic);
    }
    if (id >= p_->bodies.count() || p_->bodies.isGroupRoot(id)) return;
    if (kinematic) {
        // 固定にする前の速度を引き継ぐ（文書の初速 = 動きの速度）。
        auto& b = p_->bodies.body(id);
        Parts::KinematicMotion m;
        m.linear = getLinVel(b.get(), 0);
        m.angular = getAngVel(b.get(), 0);
        setBodyFixed(id, true);
        setLinVel(b.get(), m.linear, 0);
        setAngVel(b.get(), m.angular, 0);
        p_->kinematic[id] = m;
    } else if (p_->kinematic.erase(id) > 0) {
        setBodyFixed(id, false);
    }
}

bool PhysicsWorld::bodyKinematic(std::size_t id) const {
    return p_->kinematic.count(id) > 0;
}

bool PhysicsWorld::scaleTriangleMesh(std::size_t id, double scale, bool scaleMass) {
    if (plugin_) return plugin_->scaleTriangleMesh(id, scale, scaleMass);
    // 組み込みの物理は当たりの形を作り直せない（1 度だけ知らせる）。
    static bool warned = false;
    if (!warned) {
        warned = true;
        LOGW("physics", "meshscale is not supported by the built-in physics (body %zu keeps its shape)", id);
    }
    return false;
}

void PhysicsWorld::setBodyEnabled(std::size_t id, bool enabled) {
    if (plugin_) {
        // 状態が同じなら呼ばない（開始・Reset で全ボディに文書の値を渡すので）。
        if (enabled == (p_->suspended.count(id) == 0)) return;
        if (!enabled) p_->suspended[id] = false;
        else p_->suspended.erase(id);
        return plugin_->setBodyEnabled(id, enabled);
    }
    if (id >= p_->bodies.count() || !p_->bodies.active(id) || p_->bodies.isGroupRoot(id)) return;
    auto& b = p_->bodies.body(id);
    const bool multicore = p_->system.backend() == PhysicsBackend::Multicore;
    if (!enabled) {
        if (p_->suspended.count(id) > 0) return;
        p_->suspended[id] = b->IsFixed();
        b->SetFixed(true);
        b->ForceToRest();
        if (!multicore) {
            // 固定物の集合から先に外す（Bullet 側の実体が解放され、アドレスが
            // 別のボディに使い回されうる。退場と同じ）。
            p_->staticPairs.onBodyCollisionRemoving(id);
            b->EnableCollision(false);
        } else {
            LOGW("physics", "setBodyEnabled(false) on Multicore keeps collision (body %zu is only fixed)", id);
        }
    } else {
        const auto s = p_->suspended.find(id);
        if (s == p_->suspended.end()) return;
        const bool wasFixed = s->second;
        p_->suspended.erase(s);
        if (!multicore) b->EnableCollision(true);
        b->SetFixed(wasFixed);
        b->ForceToRest();
        if (!wasFixed) wakeUp(b.get(), 0);
        // 固定に戻った物は固定物の集合へ入れ直していない（固定どうしの狭域判定が
        // 走り続けるだけで、接触は Chrono が捨てる）。入れ直すとペアの並びが変わり、
        // 反復ソルバの結果がビット単位で動きうるので、従来のままにしてある。
    }
}

bool PhysicsWorld::bodyEnabled(std::size_t id) const {
    return p_->suspended.count(id) == 0;
}

void PhysicsWorld::Parts::advanceKinematic(double dt) {
    for (const auto& [id, m] : kinematic) {
        if (id >= bodies.count() || !bodies.active(id) || suspended.count(id) > 0) continue;
        auto& b = bodies.body(id);
        b->SetPos(b->GetPos() + m.linear * dt);
        const double w = m.angular.Length();
        if (w > 0.0) {
            const double half = 0.5 * w * dt;
            const ChVector3d a = m.angular * (std::sin(half) / w);
            ChQuaternion<> q = ChQuaternion<>(std::cos(half), a.x(), a.y(), a.z()) * b->GetRot();
            q.Normalize();
            b->SetRot(q);
        }
        // Multicore の接触は固定の物の速度も見る（動く床）。Core は見ない。
        setLinVel(b.get(), m.linear, 0);
        setAngVel(b.get(), m.angular, 0);
    }
}

void PhysicsWorld::applyForce(std::size_t id, const ChVector3d& force, double dt) {
    if (plugin_) return plugin_->applyForce(id, force, dt);
    p_->motion.applyForce(id, force, dt);
}

chrono::ChVector3d PhysicsWorld::bodyVelocity(std::size_t id) const {
    if (plugin_) return plugin_->bodyVelocity(id);
    return p_->motion.velocity(id);
}

void PhysicsWorld::applyForceAtPoint(std::size_t id, const ChVector3d& force,
                                     const ChVector3d& point, double dt) {
    if (plugin_) return plugin_->applyForceAtPoint(id, force, point, dt);
    p_->motion.applyForceAtPoint(id, force, point, dt);
}

chrono::ChVector3d PhysicsWorld::bodyAngularVelocity(std::size_t id) const {
    if (plugin_) return plugin_->bodyAngularVelocity(id);
    return p_->motion.angularVelocity(id);
}

chrono::ChVector3d PhysicsWorld::bodyPointVelocity(
    std::size_t id, const chrono::ChVector3d& point) const {
    if (plugin_) return plugin_->bodyPointVelocity(id, point);
    return p_->motion.pointVelocity(id, point);
}

double PhysicsWorld::bodyMass(std::size_t id) const {
    // 外部の物理プラグインでは組み込みの物理の体が無い（0 を返していた = 空気・水の抗力の
    // 安全弁 m v / dt が 0 になり、抗力が掛からなかった）。
    if (plugin_) return plugin_->bodyMass(id);
    return p_->motion.mass(id);
}

BodyTransform PhysicsWorld::bodyTransform(std::size_t id) const {
    if (plugin_) return plugin_->bodyTransform(id);
    // 番号は系の作り直し（recreate）で全部無効になる。古い番号で呼ばれても
    // 落ちないよう、範囲外は単位姿勢を返す（他の bodyXxx と同じ守り）。
    if (id >= p_->bodies.count()) return BodyTransform{0, 0, 0, 1, 0, 0, 0};
    BodyTransform soft;
    if (p_->soft.transform(id, soft)) return soft;
    return p_->motion.rigidTransform(id);
}

void PhysicsWorld::placeBody(std::size_t id, const ChVector3d& pos,
                             const ChQuaternion<>& rot) {
    if (plugin_) return plugin_->placeBody(id, pos, rot);
    if (id >= p_->bodies.count()) return;
    if (p_->soft.place(id, pos, rot)) return;
    p_->motion.place(id, pos, rot);
    p_->bodies.events().bodyPlaced(id);
}

void PhysicsWorld::setBodyFixed(std::size_t id, bool fixed) {
    if (plugin_) return plugin_->setBodyFixed(id, fixed);
    if (id >= p_->bodies.count()) return;
    // 固定するときは速度も捨てる（ForceToRest）。走行中に固定された物が
    // 速度を持ったままだと、Multicore の接触拘束がそれを「動く床」として
    // 上の物へ伝え続ける（applyForce の注記と同じ理屈）。
    // ソフトボディは全粒子を固定 = 形を保ったまま動かない土台になる。
    for (const std::size_t p : p_->bodies.members(id)) {
        p_->bodies.body(p)->SetFixed(fixed);
        if (fixed) {
            p_->bodies.body(p)->ForceToRest();
        } else {
            wakeUp(p_->bodies.body(p).get(), 0);
            p_->sleeping.resetTimer(p);  // 固定を外した直後に眠らせない（粒子は眠らないので何もしない）
        }
        p_->bodies.events().bodyFixedChanged(p);
    }
}

bool PhysicsWorld::bodyFixed(std::size_t id) const {
    if (plugin_) return plugin_->bodyFixed(id);
    if (id >= p_->bodies.count()) return false;
    // ソフトボディは代表粒子で代表させる（setBodyFixed は全粒子を揃えて
    // 固定するので、代表を見れば足りる）。
    return p_->bodies.body(id)->IsFixed();
}
