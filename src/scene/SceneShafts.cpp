// 1 次元のシャフト網（物理プラグインの約束 v35。PHYSICS スレッド）: 文書の <shafts> を名前から番号へ
// 引き直して物理へ張り（buildShafts。ジョイントを張るたびに buildJoints の最後から呼ぶ）、物理の
// パスの後に軸の角速度・角度とモータの電流・トルクを読み戻す（pullShafts）。/scene の shafts に出す。
// 持たない物理（Core）では 1 度警告して何もしない。
#include "scene/SceneInternal.h"

using namespace scene_detail;

void Scene::buildShafts() {
    namespace wp = wizengine::physics;
    const ed::ShaftsDesc d = editor_.shafts();
    {
        std::lock_guard<std::mutex> lk(shaftMutex_);
        shaftLive_ = false;
        shaftNames_.clear();
        shaftMotorShafts_.clear();
        shaftState_ = wp::ShaftNetworkState{};
    }
    if (!physics_.supportsPluginShaftNetwork()) {
        if (!d.empty() && !shaftWarned_) {
            shaftWarned_ = true;
            LOGW("scene", "shafts: <shafts> is not supported on the %s backend - ignored",
                 physics_.backendName());
        }
        return;
    }
    wp::ShaftNetworkSpec spec;
    std::vector<std::string> names;
    auto shaftIndex = [&](const std::string& name) -> int {
        for (std::size_t i = 0; i < names.size(); ++i) {
            if (names[i] == name) return int(i);
        }
        return -1;
    };
    for (const auto& s : d.shafts) {
        if (shaftIndex(s.name) >= 0) {
            LOGW("scene", "shafts: shaft '%s' is defined twice - the second is ignored",
                 s.name.c_str());
            continue;
        }
        names.push_back(s.name);
        wp::ShaftNetworkSpec::Shaft sh;
        sh.inertia = s.inertia;
        sh.w0 = s.w0;
        sh.damping = s.damping;
        spec.shafts.push_back(sh);
    }
    for (const auto& g : d.gears) {
        const int a = shaftIndex(g.a), b = shaftIndex(g.b);
        if (a < 0 || b < 0 || a == b) {
            LOGW("scene", "shafts: gear '%s' - '%s' refers to a missing shaft - skipped",
                 g.a.c_str(), g.b.c_str());
            continue;
        }
        wp::ShaftNetworkSpec::Gear ge;
        ge.a = a;
        ge.b = b;
        ge.ratio = g.ratio;
        ge.ratioTime = g.ratioTime;    // v40
        ge.ratioValue = g.ratioValue;
        spec.gears.push_back(ge);
    }
    for (const auto& p : d.planetaries) {
        const int c = shaftIndex(p.carrier), s = shaftIndex(p.sun), r = shaftIndex(p.ring);
        if (c < 0 || s < 0 || r < 0 || c == s || c == r || s == r) {
            LOGW("scene", "shafts: planetary '%s' / '%s' / '%s' needs three different shafts - skipped",
                 p.carrier.c_str(), p.sun.c_str(), p.ring.c_str());
            continue;
        }
        spec.planetaries.push_back(wp::ShaftNetworkSpec::Planetary{c, s, r, p.k});
    }
    for (const auto& k : d.clutches) {
        const int a = shaftIndex(k.a), b = k.b.empty() ? -1 : shaftIndex(k.b);
        if (a < 0 || (!k.b.empty() && b < 0) || a == b) {
            LOGW("scene", "shafts: clutch '%s' - '%s' refers to a missing shaft - skipped",
                 k.a.c_str(), k.b.c_str());
            continue;
        }
        wp::ShaftNetworkSpec::Clutch cl;
        cl.a = a;
        cl.b = b;
        cl.torqueTime = k.torqueTime;
        cl.torque = k.torque;
        cl.viscosityTime = k.viscosityTime;
        cl.viscosity = k.viscosity;
        spec.clutches.push_back(cl);
    }
    for (const auto& k : d.torqueConverters) {
        const int p = shaftIndex(k.pump), t = shaftIndex(k.turbine);
        if (p < 0 || t < 0 || p == t) {
            LOGW("scene", "shafts: torqueconverter '%s' - '%s' needs two different shafts - skipped",
                 k.pump.c_str(), k.turbine.c_str());
            continue;
        }
        wp::ShaftNetworkSpec::TorqueConverter tc;
        tc.pump = p;
        tc.turbine = t;
        tc.geometryRatio = k.geometryRatio;
        tc.geometry = k.geometry;
        tc.efficiencyRatio = k.efficiencyRatio;
        tc.efficiency = k.efficiency;
        tc.density = k.density;
        tc.diameter = k.diameter;
        spec.torqueConverters.push_back(tc);
    }
    const auto joints = editor_.joints();
    for (const auto& l : d.jointLinks) {
        const int s = shaftIndex(l.shaft);
        std::size_t joint = PhysicsWorld::kInvalidJoint;
        for (std::size_t i = 0; i < joints.size() && i < jointPhysIds_.size(); ++i) {
            if (joints[i].name == l.joint) {
                if (joints[i].kind == ed::JointKind::Revolute) joint = jointPhysIds_[i];
                break;
            }
        }
        if (s < 0 || joint == PhysicsWorld::kInvalidJoint) {
            LOGW("scene", "shafts: jointlink '%s' - '%s' needs a shaft and a created hinge joint - "
                          "skipped",
                 l.shaft.c_str(), l.joint.c_str());
            continue;
        }
        spec.jointLinks.push_back(wp::ShaftNetworkSpec::JointLink{s, joint});
    }
    std::vector<std::string> motorShafts;
    for (const auto& m : d.motors) {
        const int s = shaftIndex(m.shaft);
        if (s < 0) {
            LOGW("scene", "shafts: electricmotor on '%s' refers to a missing shaft - skipped",
                 m.shaft.c_str());
            continue;
        }
        wp::ShaftNetworkSpec::ElectricMotor em;
        em.shaft = s;
        em.voltage = m.voltage;
        em.resistance = m.resistance;
        em.inductance = m.inductance;
        em.torqueConstant = m.torqueConstant;
        em.emfConstant = m.emfConstant;
        spec.electricMotors.push_back(em);
        motorShafts.push_back(m.shaft);
    }
    for (const auto& g : d.engines) {
        const int s = shaftIndex(g.shaft);
        if (s < 0) {
            LOGW("scene", "shafts: engine on '%s' refers to a missing shaft - skipped",
                 g.shaft.c_str());
            continue;
        }
        wp::ShaftNetworkSpec::Engine en;
        en.shaft = s;
        en.rpm = g.rpm;
        en.torque = g.torque;
        en.defaultTorque = g.defaultTorque;
        en.throttle = g.throttle;
        en.targetRpm = g.targetRpm;
        en.pGain = g.pGain;
        en.dGain = g.dGain;
        en.iGain = g.iGain;
        en.iRange = g.iRange;
        spec.engines.push_back(en);
    }
    // 空の網でも呼ぶ = 前の網を外す。
    const bool ok = physics_.setPluginShaftNetwork(spec);
    if (spec.shafts.empty()) return;
    if (!ok) {
        LOGW("scene", "shafts: the physics plugin did not set the shaft network");
        return;
    }
    LOGI("scene",
         "shafts: %zu shafts, %zu gears, %zu planetaries, %zu clutches, %zu joint links, "
         "%zu electric motors, %zu engines",
         spec.shafts.size(), spec.gears.size(), spec.planetaries.size(), spec.clutches.size(),
         spec.jointLinks.size(),
         spec.electricMotors.size(), spec.engines.size());
    std::lock_guard<std::mutex> lk(shaftMutex_);
    shaftLive_ = true;
    shaftNames_ = std::move(names);
    shaftMotorShafts_ = std::move(motorShafts);
}

void Scene::pullShafts() {
    bool live;
    {
        std::lock_guard<std::mutex> lk(shaftMutex_);
        live = shaftLive_;
    }
    if (!live) return;
    wizengine::physics::ShaftNetworkState st;
    if (!physics_.readPluginShaftNetwork(st)) return;
    std::lock_guard<std::mutex> lk(shaftMutex_);
    shaftState_ = std::move(st);
}

nlohmann::json Scene::shaftsJson() const {
    std::lock_guard<std::mutex> lk(shaftMutex_);
    if (!shaftLive_) return nlohmann::json();
    nlohmann::json j;
    j["shafts"] = nlohmann::json::array();
    for (std::size_t i = 0; i < shaftNames_.size(); ++i) {
        nlohmann::json s;
        s["name"] = shaftNames_[i];
        s["w"] = i < shaftState_.w.size() ? shaftState_.w[i] : 0.0;
        s["angle"] = i < shaftState_.angle.size() ? shaftState_.angle[i] : 0.0;
        j["shafts"].push_back(s);
    }
    j["motors"] = nlohmann::json::array();
    for (std::size_t i = 0; i < shaftMotorShafts_.size(); ++i) {
        nlohmann::json m;
        m["shaft"] = shaftMotorShafts_[i];
        m["current"] = i < shaftState_.motorCurrent.size() ? shaftState_.motorCurrent[i] : 0.0;
        m["torque"] = i < shaftState_.electricTorque.size() ? shaftState_.electricTorque[i] : 0.0;
        j["motors"].push_back(m);
    }
    return j;
}
