// 1 次元のシャフト網（物理プラグインの約束 v35。PHYSICS スレッド）: 文書の <shafts> を名前から番号へ
// 引き直して物理へ張り（buildShafts。ジョイントを張るたびに buildJoints の最後から呼ぶ）、物理の
// パスの後に軸の角速度・角度とモータの電流・トルクを読み戻す（pullShafts）。/scene の shafts に出す。
// 持たない物理（Core）では 1 度警告して何もしない。
#include <algorithm>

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
        shaftNodeNames_.clear();
        shaftPipeNames_.clear();
        shaftPumpNames_.clear();
        shaftCylinderNames_.clear();
        shaftReliefNames_.clear();
        for (auto& v : shaftPartNames_) v.clear();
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
    std::vector<std::string> partNames[3];  // v52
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
        partNames[0].push_back(g.name);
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
        partNames[1].push_back(k.name);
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
    // 油圧の網（v48）: 節点の名前を番号へ（"tank" = -1）。
    std::vector<std::string> nodeNames, pipeNames, pumpNames;
    for (const auto& n : d.hydraulicNodes) {
        if (std::find(nodeNames.begin(), nodeNames.end(), n.name) != nodeNames.end()) {
            LOGW("scene", "shafts: hydraulicnode '%s' is defined twice - the second is ignored", n.name.c_str());
            continue;
        }
        nodeNames.push_back(n.name);
        spec.hydraulicNodes.push_back(wp::ShaftNetworkSpec::HydraulicNode{n.compliance, n.pressure});
    }
    // 戻り: -1 = タンク、-2 = 見つからない。
    auto nodeIndex = [&](const std::string& name) -> int {
        if (name == "tank") return -1;
        for (std::size_t i = 0; i < nodeNames.size(); ++i) {
            if (nodeNames[i] == name) return int(i);
        }
        return -2;
    };
    for (const auto& p : d.pipes) {
        const int a = nodeIndex(p.from), b = nodeIndex(p.to);
        if (a == -2 || b == -2 || a == b) {
            LOGW("scene", "shafts: pipe '%s' (%s - %s) refers to a missing node or connects a node to itself - skipped",
                 p.name.c_str(), p.from.c_str(), p.to.c_str());
            continue;
        }
        wp::ShaftNetworkSpec::Pipe pp;
        pp.maxFlow = p.maxFlow;  // v49
        pp.pumping = p.pumping;
        pp.from = a;
        pp.to = b;
        pp.length = p.length;
        pp.diameter = p.diameter;
        pp.density = p.density;
        pp.viscosity = p.viscosity;
        pp.flow = p.flow;
        spec.pipes.push_back(pp);
        pipeNames.push_back(p.name);
    }
    for (const auto& p : d.pumps) {
        const int s = shaftIndex(p.shaft), a = nodeIndex(p.from), b = nodeIndex(p.to);
        if (s < 0 || a == -2 || b == -2 || a == b) {
            LOGW("scene", "shafts: pump on '%s' (%s - %s) refers to a missing shaft or node - skipped",
                 p.shaft.c_str(), p.from.c_str(), p.to.c_str());
            continue;
        }
        spec.pumps.push_back(wp::ShaftNetworkSpec::Pump{s, a, b, p.displacement});
        pumpNames.push_back(p.name.empty() ? p.shaft : p.name);
    }
    spec.tankPressure = d.tankPressure;
    const auto joints = editor_.joints();
    // シリンダ（v49）: 直動ジョイントの名前を物理の番号へ。
    std::vector<std::string> cylNames, reliefNames;
    for (const auto& y : d.cylinders) {
        const int a = nodeIndex(y.in), b = nodeIndex(y.out);
        std::size_t joint = PhysicsWorld::kInvalidJoint;
        for (std::size_t i = 0; i < joints.size() && i < jointPhysIds_.size(); ++i) {
            if (joints[i].name == y.joint) {
                if (joints[i].kind == ed::JointKind::Prismatic) joint = jointPhysIds_[i];
                break;
            }
        }
        if (a == -2 || b == -2 || a == b || joint == PhysicsWorld::kInvalidJoint) {
            LOGW("scene", "shafts: cylinder on '%s' (%s - %s) needs a created prismatic joint and existing nodes - "
                          "skipped",
                 y.joint.c_str(), y.in.c_str(), y.out.c_str());
            continue;
        }
        spec.cylinders.push_back(wp::ShaftNetworkSpec::Cylinder{joint, a, b, y.areaIn, y.areaOut});
        cylNames.push_back(y.name.empty() ? y.joint : y.name);
    }
    for (const auto& v : d.reliefValves) {
        const int a = nodeIndex(v.node), b = nodeIndex(v.to);
        if (a == -2 || b == -2 || a == b) {
            LOGW("scene", "shafts: reliefvalve on '%s' (to %s) refers to a missing node - skipped", v.node.c_str(),
                 v.to.c_str());
            continue;
        }
        wp::ShaftNetworkSpec::ReliefValve r;
        r.node = a;
        r.to = b;
        r.cracking = v.cracking;
        r.fullOpen = v.fullOpen;
        r.area = v.area;
        r.drains = v.drains;
        r.length = v.length;
        r.density = v.density;
        r.viscosity = v.viscosity;
        spec.reliefValves.push_back(r);
        reliefNames.push_back(v.name.empty() ? v.node : v.name);
    }
    for (const auto& v : d.spoolValves) {  // v50: 口の名前を番号へ、段ごとの組を口ごとの組の番号へ
        wp::ShaftNetworkSpec::SpoolValve sv;
        bool bad = false;
        for (const auto& p : v.ports) {
            const int i = nodeIndex(p);
            if (i < 0) bad = true;
            sv.ports.push_back(i);
        }
        for (const auto& st : v.stages) {
            sv.times.push_back(st.time);
            std::vector<int> g(v.ports.size(), -1);
            for (std::size_t k = 0; k < st.links.size(); ++k) {
                for (const auto& name : st.links[k]) {
                    const auto it = std::find(v.ports.begin(), v.ports.end(), name);
                    if (it != v.ports.end()) g[std::size_t(it - v.ports.begin())] = int(k);
                }
            }
            sv.groups.insert(sv.groups.end(), g.begin(), g.end());
        }
        if (bad) {
            LOGW("scene", "shafts: spoolvalve '%s' has a port that is not a hydraulic node - skipped", v.name.c_str());
            continue;
        }
        spec.spoolValves.push_back(sv);
    }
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
    for (const auto& g : d.combustionEngines) {  // v51
        const int s = shaftIndex(g.shaft);
        if (s < 0) {
            LOGW("scene", "shafts: combustionengine on '%s' refers to a missing shaft - skipped",
                 g.shaft.c_str());
            continue;
        }
        wp::ShaftNetworkSpec::CombustionEngine en;
        en.shaft = s;
        en.displacement = g.displacement;
        en.maxTorque = g.maxTorque;
        en.maxTorqueRpm = g.maxTorqueRpm;
        en.idleRpm = g.idleRpm;
        en.maxRpm = g.maxRpm;
        en.cfr0 = g.cfr0;
        en.cfr1 = g.cfr1;
        en.cfr2 = g.cfr2;
        en.airFuel = g.airFuel;
        en.heatValue = g.heatValue;
        en.volumetric = g.volumetric;
        en.volumetricCurve = g.volumetricCurve;
        en.idleAngle = g.idleAngle;
        en.maxAngle = g.maxAngle;
        en.revolutions = g.revolutions;
        en.throttleTime = g.throttleTime;
        en.throttle = g.throttle;
        spec.combustionEngines.push_back(en);
        partNames[2].push_back(g.name);
    }
    // 空の網でも呼ぶ = 前の網を外す。
    const bool ok = physics_.setPluginShaftNetwork(spec);
    if (spec.shafts.empty() && spec.hydraulicNodes.empty() && spec.pipes.empty()) return;
    if (!ok) {
        LOGW("scene", "shafts: the physics plugin did not set the shaft network");
        return;
    }
    LOGI("scene",
         "shafts: %zu shafts, %zu gears, %zu planetaries, %zu clutches, %zu joint links, "
         "%zu electric motors, %zu engines (+%zu combustion), %zu hydraulic nodes, %zu pipes, %zu pumps",
         spec.shafts.size(), spec.gears.size(), spec.planetaries.size(), spec.clutches.size(),
         spec.jointLinks.size(),
         spec.electricMotors.size(), spec.engines.size(), spec.combustionEngines.size(), spec.hydraulicNodes.size(), spec.pipes.size(),
         spec.pumps.size());
    std::lock_guard<std::mutex> lk(shaftMutex_);
    shaftLive_ = true;
    shaftNames_ = std::move(names);
    shaftMotorShafts_ = std::move(motorShafts);
    shaftNodeNames_ = std::move(nodeNames);
    shaftPipeNames_ = std::move(pipeNames);
    shaftPumpNames_ = std::move(pumpNames);
    shaftCylinderNames_ = std::move(cylNames);
    shaftReliefNames_ = std::move(reliefNames);
    for (int i = 0; i < 3; ++i) shaftPartNames_[i] = std::move(partNames[i]);
}

int Scene::shaftIndexOf(const std::string& name) const {
    std::lock_guard<std::mutex> lk(shaftMutex_);
    for (std::size_t i = 0; i < shaftNames_.size(); ++i) {
        if (shaftNames_[i] == name) return int(i);
    }
    return -1;
}

int Scene::shaftPartOf(int part, const std::string& name) const {
    if (part < 0 || part > 2 || name.empty()) return -1;
    std::lock_guard<std::mutex> lk(shaftMutex_);
    const auto& v = shaftPartNames_[part];
    for (std::size_t i = 0; i < v.size(); ++i) {
        if (v[i] == name) return int(i);
    }
    return -1;
}

double Scene::shaftReading(int shaft, bool angle) const {
    std::lock_guard<std::mutex> lk(shaftMutex_);
    const auto& v = angle ? shaftState_.angle : shaftState_.w;
    return shaft >= 0 && std::size_t(shaft) < v.size() ? v[std::size_t(shaft)] : 0.0;
}

void Scene::setShaftPart(int part, int index, double value) {
    if (index < 0) return;
    {
        std::lock_guard<std::mutex> lk(shaftMutex_);
        if (!shaftLive_) return;
    }
    physics_.setPluginShaftInput(part, std::size_t(index), value);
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
    if (!shaftNodeNames_.empty() || !shaftPipeNames_.empty()) {  // 油圧（v48）
        nlohmann::json h;
        h["nodes"] = nlohmann::json::array();
        for (std::size_t i = 0; i < shaftNodeNames_.size(); ++i) {
            h["nodes"].push_back({{"name", shaftNodeNames_[i]},
                                  {"pressure", i < shaftState_.nodePressure.size() ? shaftState_.nodePressure[i] : 0.0}});
        }
        h["pipes"] = nlohmann::json::array();
        for (std::size_t i = 0; i < shaftPipeNames_.size(); ++i) {
            h["pipes"].push_back({{"name", shaftPipeNames_[i]},
                                  {"flow", i < shaftState_.pipeFlow.size() ? shaftState_.pipeFlow[i] : 0.0}});
        }
        h["pumps"] = nlohmann::json::array();
        for (std::size_t i = 0; i < shaftPumpNames_.size(); ++i) {
            h["pumps"].push_back({{"name", shaftPumpNames_[i]},
                                  {"flow", i < shaftState_.pumpFlow.size() ? shaftState_.pumpFlow[i] : 0.0},
                                  {"torque", i < shaftState_.pumpTorque.size() ? shaftState_.pumpTorque[i] : 0.0}});
        }
        h["cylinders"] = nlohmann::json::array();  // v49
        for (std::size_t i = 0; i < shaftCylinderNames_.size(); ++i) {
            const auto& st = shaftState_;
            h["cylinders"].push_back(
                {{"name", shaftCylinderNames_[i]},
                 {"force", i < st.cylinderForce.size() ? st.cylinderForce[i] : 0.0},
                 {"velocity", i < st.cylinderVelocity.size() ? st.cylinderVelocity[i] : 0.0}});
        }
        h["reliefvalves"] = nlohmann::json::array();
        for (std::size_t i = 0; i < shaftReliefNames_.size(); ++i) {
            const auto& st = shaftState_;
            h["reliefvalves"].push_back({{"name", shaftReliefNames_[i]},
                                         {"flow", i < st.reliefFlow.size() ? st.reliefFlow[i] : 0.0},
                                         {"open", i < st.reliefOpen.size() ? st.reliefOpen[i] : 0}});
        }
        j["hydraulics"] = h;
    }
    return j;
}
