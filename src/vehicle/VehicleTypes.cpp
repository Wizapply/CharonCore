#include "vehicle/VehicleTypes.h"

#include <algorithm>
#include <cmath>

#include "vehicle/VehicleMath.h"

namespace wizengine {
namespace vehicle {

double sampleCurve(const std::vector<CurvePoint>& curve, double x,
                   double fallback) {
    if (curve.empty()) return fallback;
    if (x <= curve.front().x) return curve.front().y;
    if (x >= curve.back().x) return curve.back().y;
    for (std::size_t i = 1; i < curve.size(); ++i) {
        const CurvePoint& a = curve[i - 1];
        const CurvePoint& b = curve[i];
        if (x <= b.x) {
            const double span = b.x - a.x;
            const double t = span > 1e-12 ? (x - a.x) / span : 0.0;
            return a.y + (b.y - a.y) * t;
        }
    }
    return curve.back().y;
}

std::vector<CurvePoint> defaultTorqueCurve() {
    // 自然吸気の乗用車らしい形: 低回転で細く、中回転でピーク、高回転で落ちる。
    return {{0.0, 0.35},    {1000.0, 0.55}, {2000.0, 0.75}, {3000.0, 0.90},
            {4000.0, 1.00}, {5000.0, 0.97}, {6000.0, 0.85}, {7000.0, 0.60}};
}

const char* diffKindName(DiffKind k) {
    switch (k) {
        case DiffKind::Locked: return "locked";
        case DiffKind::Lsd: return "lsd";
        case DiffKind::Open: break;
    }
    return "open";
}

DiffKind diffKindFromName(const std::string& s, DiffKind fallback) {
    if (s == "open") return DiffKind::Open;
    if (s == "locked" || s == "lock") return DiffKind::Locked;
    if (s == "lsd" || s == "limited") return DiffKind::Lsd;
    return fallback;
}

VehicleDesc defaultVehicleDesc() {
    // 前輪操舵・後輪駆動の 4 輪（ホイールベース 2.6 m・トレッド 1.6 m）。ブレーキは
    // 前 2500・後 1625 N·m（前寄り）、ハンドブレーキは後ろだけ。
    VehicleDesc d;
    auto wheel = [](const char* name, double x, double z, bool front) {
        WheelDesc w;
        w.name = name;
        w.x = x;
        w.z = z;
        w.steerDeg = front ? 32.0 : 0.0;
        w.driven = !front;
        w.group = front ? "front" : "rear";
        w.brakeTorque = front ? 2500.0 : 1625.0;
        w.handbrakeTorque = front ? 0.0 : 2500.0;
        return w;
    };
    d.wheels = {wheel("fl", -0.8, -1.3, true), wheel("fr", 0.8, -1.3, true),
                wheel("rl", -0.8, 1.3, false), wheel("rr", 0.8, 1.3, false)};
    d.antiRolls = {AntiRollDesc{"fl", "fr", 6000.0}, AntiRollDesc{"rl", "rr", 6000.0}};
    d.hasPowertrain = true;
    return d;
}

void clampSoftTire(TireDesc& t) {
    auto cl = [](double& v, double lo, double hi) {
        if (!std::isfinite(v)) v = lo;
        if (v < lo) v = lo;
        if (v > hi) v = hi;
    };
    // 分割は見た目と描画コストの範囲で（タイヤらしい形は細かく割れる）。
    const bool profile = std::isfinite(t.rimRadius) && t.rimRadius > 0.0;
    cl(t.stiffness, 1000.0, 1.0e8);
    cl(t.damping, 0.0, 5.0);
    t.segments = std::max(8, std::min(t.segments, profile ? 128 : 64));
    t.rows = std::max(profile ? 2 : 1, std::min(t.rows, profile ? 16 : 8));
    t.iterations = std::max(1, std::min(t.iterations, 10));
    cl(t.pressure, 0.0, 1.0e6);
    if (!profile) {
        t.rimRadius = 0.0;
    } else {
        cl(t.rimRadius, 0.05 * t.radius, 0.9 * t.radius);
    }
    if (!std::isfinite(t.rimWidth) || t.rimWidth < 0.0) t.rimWidth = 0.0;
    if (t.rimWidth > t.width) t.rimWidth = t.width;
    t.sidewallRows = std::max(1, std::min(t.sidewallRows, 8));
    cl(t.grip, 0.0, 3.0);
}

namespace {
void clampDiff(DifferentialDesc& x) {
    x.stiffness = clampd(x.stiffness, 0.0, 1e6);
    x.lockTorque = clampd(x.lockTorque, 0.0, 1e6);
    x.bias = clampd(x.bias, 0.0, 1.0);
}
std::string cleanName(const std::string& s) {
    std::string out;
    for (const char c : s) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '_' || c == '-';
        if (ok) out.push_back(c);
        if (out.size() >= 32) break;
    }
    return out;
}
}  // namespace

void clampPowertrain(PowertrainDesc& d) {
    auto cl = [](double& v, double lo, double hi) { v = clampd(v, lo, hi); };
    cl(d.engine.maxTorque, 1.0, 100000.0);
    cl(d.engine.idleRpm, 100.0, 5000.0);
    cl(d.engine.maxRpm, d.engine.idleRpm + 100.0, 30000.0);
    cl(d.engine.inertia, 0.01, 100.0);
    cl(d.engine.friction, 0.0, 10.0);
    cl(d.engine.frictionConst, 0.0, 1000.0);
    cl(d.clutch.maxTorque, 1.0, 100000.0);
    cl(d.clutch.engageRpm, 0.0, 20000.0);
    cl(d.clutch.fullRpm, d.clutch.engageRpm + 1.0, 30000.0);
    if (d.gearbox.gears.empty()) d.gearbox.gears = {1.0};
    if (d.gearbox.gears.size() > 12) d.gearbox.gears.resize(12);
    for (double& g : d.gearbox.gears) g = clampd(g, 0.05, 50.0);
    cl(d.gearbox.reverse, 0.05, 50.0);
    cl(d.gearbox.finalDrive, 0.05, 50.0);
    cl(d.gearbox.efficiency, 0.1, 1.0);
    cl(d.gearbox.shiftUpRpm, 100.0, 30000.0);
    cl(d.gearbox.shiftDownRpm, 0.0, d.gearbox.shiftUpRpm);
    cl(d.gearbox.shiftTime, 0.0, 5.0);
    clampDiff(d.center);
    if (d.diffs.size() > 32) d.diffs.resize(32);
    for (GroupDiffDesc& g : d.diffs) {
        g.group = cleanName(g.group);
        clampDiff(g.diff);
    }
    cl(d.tractionControl, 0.0, 10.0);
    cl(d.pedalRate, 0.1, 100.0);
    cl(d.dragArea, 0.0, 100.0);
    d.ticks = d.ticks < 1 ? 1 : (d.ticks > 64 ? 64 : d.ticks);
}

bool samePowertrain(const PowertrainDesc& a, const PowertrainDesc& b) {
    auto sameDiff = [](const DifferentialDesc& x, const DifferentialDesc& y) {
        return x.kind == y.kind && x.stiffness == y.stiffness && x.lockTorque == y.lockTorque &&
               x.bias == y.bias;
    };
    const EngineDesc& ea = a.engine;
    const EngineDesc& eb = b.engine;
    if (ea.maxTorque != eb.maxTorque || ea.idleRpm != eb.idleRpm || ea.maxRpm != eb.maxRpm ||
        ea.inertia != eb.inertia || ea.friction != eb.friction ||
        ea.frictionConst != eb.frictionConst || ea.torqueCurve.size() != eb.torqueCurve.size()) {
        return false;
    }
    for (std::size_t i = 0; i < ea.torqueCurve.size(); ++i) {
        if (ea.torqueCurve[i].x != eb.torqueCurve[i].x ||
            ea.torqueCurve[i].y != eb.torqueCurve[i].y) {
            return false;
        }
    }
    const GearboxDesc& ga = a.gearbox;
    const GearboxDesc& gb = b.gearbox;
    if (a.clutch.maxTorque != b.clutch.maxTorque || a.clutch.engageRpm != b.clutch.engageRpm ||
        a.clutch.fullRpm != b.clutch.fullRpm || ga.gears != gb.gears ||
        ga.reverse != gb.reverse || ga.finalDrive != gb.finalDrive ||
        ga.efficiency != gb.efficiency || ga.shiftUpRpm != gb.shiftUpRpm ||
        ga.shiftDownRpm != gb.shiftDownRpm || ga.shiftTime != gb.shiftTime ||
        ga.automatic != gb.automatic || !sameDiff(a.center, b.center) ||
        a.diffs.size() != b.diffs.size() || a.tractionControl != b.tractionControl ||
        a.pedalRate != b.pedalRate || a.ticks != b.ticks || a.dragArea != b.dragArea) {
        return false;
    }
    for (std::size_t i = 0; i < a.diffs.size(); ++i) {
        if (a.diffs[i].group != b.diffs[i].group || !sameDiff(a.diffs[i].diff, b.diffs[i].diff)) {
            return false;
        }
    }
    return true;
}

VehicleDesc clampVehicle(VehicleDesc d, std::vector<std::string>* notes) {
    auto cl = [](double& v, double lo, double hi) { v = clampd(v, lo, hi); };
    auto note = [&](const std::string& s) {
        if (notes) notes->push_back(s);
    };
    auto clampTire = [&](TireDesc& t) {
        cl(t.radius, 0.05, 5.0);
        cl(t.width, 0.01, 5.0);
        cl(t.inertia, 0.001, 1000.0);
        cl(t.mu, 0.0, 5.0);
        cl(t.bx, 0.1, 100.0);
        cl(t.cx, 0.5, 3.0);
        cl(t.ex, -10.0, 1.0);
        cl(t.by, 0.1, 100.0);
        cl(t.cy, 0.5, 3.0);
        cl(t.ey, -10.0, 1.0);
        cl(t.relaxation, 0.0, 5.0);
        cl(t.rollingResistance, 0.0, 1.0);
        if (t.rays < 1) t.rays = 1;
        if (t.rays > 15) t.rays = 15;
        clampSoftTire(t);
    };
    auto clampSus = [&](SuspensionDesc& s) {
        cl(s.restLength, 0.01, 5.0);
        cl(s.travel, 0.0, s.restLength);
        cl(s.stiffness, 1.0, 1e7);
        cl(s.bump, 0.0, 1e6);
        cl(s.rebound, 0.0, 1e6);
    };
    if (d.wheels.size() > 32) {
        note("more than 32 wheels - the rest are dropped");
        d.wheels.resize(32);
    }
    for (std::size_t i = 0; i < d.wheels.size(); ++i) {
        WheelDesc& w = d.wheels[i];
        const std::string given = w.name;
        w.name = cleanName(w.name);
        bool taken = w.name.empty();
        for (std::size_t j = 0; j < i && !taken; ++j) taken = d.wheels[j].name == w.name;
        if (taken) {
            std::string base = w.name.empty() ? std::string("w") : w.name + "_";
            for (int n = int(i) + 1; n < 1000; ++n) {
                const std::string cand = base + std::to_string(n);
                bool used = false;
                for (std::size_t j = 0; j < d.wheels.size() && !used; ++j) {
                    used = j != i && d.wheels[j].name == cand;
                }
                if (!used) {
                    w.name = cand;
                    break;
                }
            }
            note("wheel " + std::to_string(i) + " has " +
                 (given.empty() ? std::string("no name") : "the name \"" + given + "\" twice") +
                 " - named \"" + w.name + "\"");
        }
        w.group = cleanName(w.group);
        cl(w.x, -50.0, 50.0);
        cl(w.y, -10.0, 10.0);
        cl(w.z, -50.0, 50.0);
        cl(w.steerDeg, -80.0, 80.0);
        cl(w.ackermann, 0.0, 1.0);
        cl(w.brakeTorque, 0.0, 1e6);
        cl(w.handbrakeTorque, 0.0, 1e6);
        clampTire(w.tire);
        clampSus(w.suspension);
    }
    std::vector<AntiRollDesc> bars;
    for (AntiRollDesc& b : d.antiRolls) {
        b.a = cleanName(b.a);
        b.b = cleanName(b.b);
        cl(b.stiffness, 0.0, 1e7);
        if (d.wheelIndex(b.a) < 0 || d.wheelIndex(b.b) < 0 || b.a == b.b) {
            note("<antiroll wheels=\"" + b.a + " " + b.b +
                 "\"> needs two different wheels of this body - ignored");
            continue;
        }
        bars.push_back(b);
    }
    d.antiRolls = std::move(bars);
    cl(d.steering.rate, 0.1, 100.0);
    cl(d.steering.speedRef, 0.0, 1000.0);
    clampPowertrain(d.powertrain);
    return d;
}

}  // namespace vehicle
}  // namespace wizengine
