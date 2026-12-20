#include "nodebeam/NodeBeamTypes.h"

#include <algorithm>
#include <cmath>

namespace wizengine {
namespace nodebeam {

namespace {
double cl(double v, double lo, double hi, double fb) {
    if (!std::isfinite(v)) return fb;
    return v < lo ? lo : (v > hi ? hi : v);
}
bool finiteVec(const Vec3& v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}
}  // namespace

void clampNodeBeam(NodeBeamDesc& d, std::vector<std::string>* warnings) {
    auto warn = [&](const std::string& s) {
        if (warnings && warnings->size() < 40) warnings->push_back(s);
    };
    if (d.nodes.size() > kMaxNodes) {
        warn("more than " + std::to_string(kMaxNodes) + " nodes - the rest are dropped");
        d.nodes.resize(kMaxNodes);
    }
    const int N = int(d.nodes.size());
    for (Node& n : d.nodes) {
        if (!finiteVec(n.pos)) n.pos = Vec3{};
        n.pos = Vec3{cl(n.pos.x, -1e4, 1e4, 0.0), cl(n.pos.y, -1e4, 1e4, 0.0),
                     cl(n.pos.z, -1e4, 1e4, 0.0)};
        n.mass = cl(n.mass, 1e-3, 1e6, 1.0);
        n.friction = cl(n.friction, 0.0, 5.0, 0.5);
        n.radius = cl(n.radius, 0.0, 5.0, 0.0);
        n.group = sanitizeGroup(n.group);
        n.wheel = -1;  // 車輪の部品かは下で車輪から付け直す（文書の値は使わない）
    }
    // 車輪: ハブとトレッドの番号が範囲内で、トレッドが行の数で割り切れること。
    if (d.wheels.size() > kMaxWheels) {
        warn("more than " + std::to_string(kMaxWheels) + " wheels - the rest are dropped");
        d.wheels.resize(kMaxWheels);
    }
    std::vector<Wheel> wheels;
    for (Wheel w : d.wheels) {
        bool ok = w.hubIn >= 0 && w.hubIn < N && w.hubOut >= 0 && w.hubOut < N &&
                  w.hubIn != w.hubOut;
        for (int t : w.tread) ok = ok && t >= 0 && t < N;
        if (w.rows < 1) w.rows = 1;
        if (w.rows > 8) w.rows = 8;
        if (ok && (w.tread.size() < std::size_t(3 * w.rows) || w.tread.size() % std::size_t(w.rows) != 0)) {
            ok = false;
        }
        if (!ok) {
            warn("a <wheel> refers to missing nodes, or its tread is not rows x (3 or more) "
                 "nodes - dropped");
            continue;
        }
        w.axle = std::max(0, std::min(7, w.axle));
        w.brake = cl(w.brake, 0.0, 1e6, 1800.0);
        w.handbrake = cl(w.handbrake, 0.0, 1e6, 0.0);
        wheels.push_back(std::move(w));
    }
    d.wheels.swap(wheels);
    // 車輪の部品の印: ハブとトレッド。ナックルのような「車輪と一緒に動く部品」は、
    // 車輪のノードと axle のビームでつながったノードまで広げる（arm の判定と、姿勢の
    // 当てはめから外すため）。
    for (std::size_t w = 0; w < d.wheels.size(); ++w) {
        const Wheel& wh = d.wheels[w];
        d.nodes[std::size_t(wh.hubIn)].wheel = int(w);
        d.nodes[std::size_t(wh.hubOut)].wheel = int(w);
        for (int t : wh.tread) d.nodes[std::size_t(t)].wheel = int(w);
    }
    // ビーム。
    if (d.beams.size() > kMaxBeams) {
        warn("more than " + std::to_string(kMaxBeams) + " beams - the rest are dropped");
        d.beams.resize(kMaxBeams);
    }
    std::vector<Beam> beams;
    beams.reserve(d.beams.size());
    std::size_t dropped = 0;
    for (Beam b : d.beams) {
        if (b.a < 0 || b.a >= N || b.b < 0 || b.b >= N || b.a == b.b) {
            ++dropped;
            continue;
        }
        b.k = cl(b.k, 0.0, 1e10, 1e5);
        b.c = cl(b.c, 0.0, 1e8, 0.0);
        b.rest = cl(b.rest, 0.0, 1e4, 0.0);
        b.deform = cl(b.deform, 0.0, 1.0, 0.0);
        b.strength = cl(b.strength, 0.0, 10.0, 0.0);
        if (b.strength > 0.0 && b.deform > 0.0 && b.strength < b.deform) b.strength = b.deform;
        b.lo = cl(b.lo, 0.0, 1e4, 0.0);
        b.hi = cl(b.hi, b.lo, 1e4, b.lo);
        for (double& l : b.steerLen) l = cl(l, 0.0, 1e4, 0.0);
        beams.push_back(b);
    }
    if (dropped > 0) {
        warn(std::to_string(dropped) + " beam(s) refer to missing nodes (or the same node twice) "
                                       "- dropped");
    }
    d.beams.swap(beams);
    // ナックル: 車輪のノードと axle のビームで（何段でも）つながったノードも車輪の部品。
    for (bool changed = true; changed;) {
        changed = false;
        for (const Beam& b : d.beams) {
            if (b.role != BeamRole::Axle) continue;
            Node& na = d.nodes[std::size_t(b.a)];
            Node& nb = d.nodes[std::size_t(b.b)];
            if (na.wheel >= 0 && nb.wheel < 0) {
                nb.wheel = na.wheel;
                changed = true;
            } else if (nb.wheel >= 0 && na.wheel < 0) {
                na.wheel = nb.wheel;
                changed = true;
            }
        }
    }
    if (d.flexbodies.size() > kMaxFlexbodies) d.flexbodies.resize(kMaxFlexbodies);
    for (Flexbody& f : d.flexbodies) {
        f.groups = sanitizeGroupList(f.groups);
        f.tint = sanitizeGroupList(f.tint);
    }
    Powertrain& p = d.powertrain;
    p.torque = cl(p.torque, 0.0, 20000.0, 280.0);
    p.maxRpm = cl(p.maxRpm, 2000.0, 20000.0, 6800.0);
    p.finalDrive = cl(p.finalDrive, 0.5, 20.0, 3.9);
    p.centerBias = cl(p.centerBias, 0.0, 1.0, 0.4);
    if (p.diffs.size() > 8) p.diffs.resize(8);
    for (std::string& s : p.diffs) {
        if (s != "open" && s != "lsd" && s != "locked") s = "open";
    }
    d.steering.speed = cl(d.steering.speed, 0.0, 1000.0, 18.0);
    d.steering.rate = cl(d.steering.rate, 0.1, 100.0, 3.5);
    d.rate = std::max(200, std::min(6000, d.rate));
    d.dragArea = cl(d.dragArea, 0.0, 100.0, 0.0);
    d.frameGroups = sanitizeGroupList(d.frameGroups);
}

namespace {
bool sameVec(const Vec3& a, const Vec3& b) { return a.x == b.x && a.y == b.y && a.z == b.z; }
}  // namespace

bool samePhysics(const NodeBeamDesc& a, const NodeBeamDesc& b) {
    if (a.nodes.size() != b.nodes.size() || a.beams.size() != b.beams.size() ||
        a.wheels.size() != b.wheels.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.nodes.size(); ++i) {
        const Node& x = a.nodes[i];
        const Node& y = b.nodes[i];
        if (!sameVec(x.pos, y.pos) || x.mass != y.mass || x.friction != y.friction ||
            x.radius != y.radius || x.collides != y.collides || x.group != y.group) {
            return false;
        }
    }
    for (std::size_t i = 0; i < a.beams.size(); ++i) {
        const Beam& x = a.beams[i];
        const Beam& y = b.beams[i];
        if (x.a != y.a || x.b != y.b || x.k != y.k || x.c != y.c || x.rest != y.rest ||
            x.deform != y.deform || x.strength != y.strength || x.kind != y.kind ||
            x.role != y.role || x.lo != y.lo || x.hi != y.hi || x.steer != y.steer ||
            x.steerLen[0] != y.steerLen[0] || x.steerLen[1] != y.steerLen[1]) {
            return false;
        }
    }
    for (std::size_t i = 0; i < a.wheels.size(); ++i) {
        const Wheel& x = a.wheels[i];
        const Wheel& y = b.wheels[i];
        if (x.hubIn != y.hubIn || x.hubOut != y.hubOut || x.tread != y.tread ||
            x.rows != y.rows || x.axle != y.axle || x.driven != y.driven ||
            x.brake != y.brake || x.handbrake != y.handbrake) {
            return false;
        }
    }
    const Powertrain& p = a.powertrain;
    const Powertrain& q = b.powertrain;
    return p.enabled == q.enabled && p.torque == q.torque && p.maxRpm == q.maxRpm &&
           p.finalDrive == q.finalDrive && p.centerBias == q.centerBias && p.diffs == q.diffs &&
           a.steering.speed == b.steering.speed && a.steering.rate == b.steering.rate &&
           a.rate == b.rate && a.dragArea == b.dragArea && a.frameGroups == b.frameGroups;
}

}  // namespace nodebeam
}  // namespace wizengine
