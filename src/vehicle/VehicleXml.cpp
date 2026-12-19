#include "vehicle/VehicleXml.h"

#include <cstddef>

namespace wizengine {
namespace vehicle {

namespace {

// 車両の警告の文の先頭（どの文書の警告かを示す）。
constexpr const char* kVehicleWarnPrefix = "<vehicle>: ";

// ---- タイヤ / サス（書き出しと読み込みは隣り合わせ）-------------------------
xml::Element tireElement(const TireDesc& t) {
    xml::Element e("tire");
    e.setNumber("radius", t.radius);
    e.setNumber("width", t.width);
    e.setNumber("inertia", t.inertia);
    e.setNumber("mu", t.mu);
    e.setNumber("bx", t.bx);
    e.setNumber("cx", t.cx);
    e.setNumber("ex", t.ex);
    e.setNumber("by", t.by);
    e.setNumber("cy", t.cy);
    e.setNumber("ey", t.ey);
    e.setNumber("relax", t.relaxation);
    e.setNumber("rolling", t.rollingResistance);
    e.setInt("rays", t.rays);
    // ソフトタイヤの一群は有効なときだけ書く（無効な軸に毎回並べない）。
    if (t.soft) {
        e.setBool("soft", true);
        e.setNumber("stiffness", t.stiffness);
        e.setNumber("damping", t.damping);
        e.setInt("segments", t.segments);
        e.setInt("rows", t.rows);
        e.setInt("iterations", t.iterations);
        e.setNumber("pressure", t.pressure);
        // タイヤらしい形と路面への食いつき（既定 = 旧来の形・滑る なら書かない）。
        if (t.rimRadius > 0.0) {
            e.setNumber("rimradius", t.rimRadius);
            if (t.rimWidth > 0.0) e.setNumber("rimwidth", t.rimWidth);
            e.setInt("sidewall", t.sidewallRows);
        }
        if (t.grip > 0.0) e.setNumber("grip", t.grip);
    }
    return e;
}
TireDesc tireFromXml(const xml::Element& e, const TireDesc& base) {
    TireDesc t = base;
    t.radius = e.number("radius", t.radius);
    t.width = e.number("width", t.width);
    t.inertia = e.number("inertia", t.inertia);
    t.mu = e.number("mu", t.mu);
    t.bx = e.number("bx", t.bx);
    t.cx = e.number("cx", t.cx);
    t.ex = e.number("ex", t.ex);
    t.by = e.number("by", t.by);
    t.cy = e.number("cy", t.cy);
    t.ey = e.number("ey", t.ey);
    t.relaxation = e.number("relax", t.relaxation);
    t.rollingResistance = e.number("rolling", t.rollingResistance);
    t.rays = e.integer("rays", t.rays);
    t.soft = e.boolean("soft", t.soft);
    t.stiffness = e.number("stiffness", t.stiffness);
    t.damping = e.number("damping", t.damping);
    t.segments = e.integer("segments", t.segments);
    t.rows = e.integer("rows", t.rows);
    t.iterations = e.integer("iterations", t.iterations);
    t.pressure = e.number("pressure", t.pressure);
    t.rimRadius = e.number("rimradius", t.rimRadius);
    t.rimWidth = e.number("rimwidth", t.rimWidth);
    t.sidewallRows = e.integer("sidewall", t.sidewallRows);
    t.grip = e.number("grip", t.grip);
    return t;
}

xml::Element suspensionElement(const SuspensionDesc& s) {
    xml::Element e("suspension");
    e.setNumber("rest", s.restLength);
    e.setNumber("travel", s.travel);
    e.setNumber("stiffness", s.stiffness);
    e.setNumber("bump", s.bump);
    e.setNumber("rebound", s.rebound);
    e.setNumber("antiroll", s.antiRoll);
    return e;
}
SuspensionDesc suspensionFromXml(const xml::Element& e, const SuspensionDesc& base) {
    SuspensionDesc s = base;
    s.restLength = e.number("rest", s.restLength);
    s.travel = e.number("travel", s.travel);
    s.stiffness = e.number("stiffness", s.stiffness);
    s.bump = e.number("bump", s.bump);
    s.rebound = e.number("rebound", s.rebound);
    s.antiRoll = e.number("antiroll", s.antiRoll);
    return s;
}

// ---- デフ ------------------------------------------------------------------
void setDiff(xml::Element& e, const char* kindKey, const DifferentialDesc& d,
             bool withBias) {
    e.set(kindKey, diffKindName(d.kind));
    if (withBias) e.setNumber("bias", d.bias);
    e.setNumber("stiffness", d.stiffness);
    e.setNumber("lock", d.lockTorque);
}
DifferentialDesc diffFromXml(const xml::Element& e, const char* kindKey,
                             const DifferentialDesc& base, bool withBias,
                             xml::Warn& warn) {
    DifferentialDesc d = base;
    if (e.has(kindKey)) {
        const std::string s = e.attr(kindKey);
        if (diffKindFromName(s, DiffKind::Open) != diffKindFromName(s, DiffKind::Locked)) {
            warn(std::string(kVehicleWarnPrefix) + "differential type \"" + s +
                 "\" is unknown - reading as open");
        }
        d.kind = diffKindFromName(s, d.kind);
    }
    if (withBias) d.bias = e.number("bias", d.bias);
    d.stiffness = e.number("stiffness", d.stiffness);
    d.lockTorque = e.number("lock", d.lockTorque);
    return d;
}

}  // namespace

xml::Element vehicleElement(const VehicleDesc& d) {
    xml::Element v("vehicle");
    v.setInt("ticks", d.ticks);
    v.setNumber("brake", d.brakeTorque);
    v.setNumber("drag", d.dragArea);
    v.setNumber("steerRate", d.steerRate);
    v.setNumber("steerSpeed", d.steerSpeedRef);
    v.setNumber("tcs", d.tractionControl);
    v.setNumber("pedalRate", d.pedalRate);

    xml::Element eng("engine");
    eng.setNumber("torque", d.engine.maxTorque);
    eng.setNumber("idle", d.engine.idleRpm);
    eng.setNumber("max", d.engine.maxRpm);
    eng.setNumber("inertia", d.engine.inertia);
    eng.setNumber("friction", d.engine.friction);
    eng.setNumber("frictionConst", d.engine.frictionConst);
    if (!d.engine.torqueCurve.empty()) {
        std::vector<double> flat;
        for (const CurvePoint& p : d.engine.torqueCurve) {
            flat.push_back(p.x);
            flat.push_back(p.y);
        }
        eng.setNumbers("curve", flat.data(), flat.size());
    }
    v.append(std::move(eng));

    xml::Element cl("clutch");
    cl.setNumber("torque", d.clutch.maxTorque);
    cl.setNumber("engage", d.clutch.engageRpm);
    cl.setNumber("full", d.clutch.fullRpm);
    v.append(std::move(cl));

    xml::Element gb("gearbox");
    gb.setNumbers("ratios", d.gearbox.gears.data(), d.gearbox.gears.size());
    gb.setNumber("reverse", d.gearbox.reverse);
    gb.setNumber("final", d.gearbox.finalDrive);
    gb.setNumber("efficiency", d.gearbox.efficiency);
    gb.setNumber("up", d.gearbox.shiftUpRpm);
    gb.setNumber("down", d.gearbox.shiftDownRpm);
    gb.setNumber("time", d.gearbox.shiftTime);
    gb.setBool("automatic", d.gearbox.automatic);
    v.append(std::move(gb));

    xml::Element center("center");
    setDiff(center, "type", d.center, /*withBias*/ true);
    v.append(std::move(center));

    for (const AxleDesc& a : d.axles) {
        xml::Element ax("axle");
        ax.setNumber("z", a.z);
        ax.setNumber("y", a.y);
        ax.setNumber("track", a.halfTrack * 2.0);
        ax.setNumber("steer", a.steerDeg);
        ax.setNumber("ackermann", a.ackermann);
        ax.setBool("driven", a.driven);
        ax.setNumber("brake", a.brakeBias);
        ax.setNumber("handbrake", a.handbrake);
        setDiff(ax, "diff", a.diff, /*withBias*/ false);
        ax.append(tireElement(a.tire));
        ax.append(suspensionElement(a.suspension));
        v.append(std::move(ax));
    }
    return v;
}

VehicleDesc vehicleFromXml(const xml::Element& e,
                           std::vector<std::string>* warnings) {
    xml::Warn warn(warnings);
    return vehicleFromXml(e, warn);
}

VehicleDesc vehicleFromXml(const xml::Element& e, xml::Warn& warn) {
    VehicleDesc d = defaultVehicleDesc();
    xml::warnUnknownChildren(e, {"engine", "clutch", "gearbox", "center", "tire",
                                 "suspension", "axle", "formula"},
                             "<vehicle>", warn, kVehicleWarnPrefix);

    // タイヤ / 空気圧をノード式で差し替える仕組みは廃止した（タイヤは組み込みの
    // Magic Formula、空気圧は等温変化）。古い文書の参照は警告して読み飛ばす。
    if (e.first("formula") != nullptr) {
        warn(std::string(kVehicleWarnPrefix) +
             "<formula> (node formulas for tires) is no longer "
             "supported - ignored (move it to <asset> to keep it as a formula)");
    }
    auto warnRemovedTireAttrs = [&](const xml::Element& t) {
        for (const char* key : {"formula", "pressureFormula"}) {
            if (t.has(key)) {
                warn(std::string("<tire ") + key + "=\"" + t.attr(key) +
                     "\">: tire formulas were removed - the built-in "
                     "model is used");
            }
        }
    };
    if (const xml::Element* t = e.first("tire")) warnRemovedTireAttrs(*t);
    for (const xml::Element* ax : e.all("axle")) {
        if (const xml::Element* t = ax->first("tire")) warnRemovedTireAttrs(*t);
    }

    d.ticks = e.integer("ticks", d.ticks);
    d.brakeTorque = e.number("brake", d.brakeTorque);
    d.dragArea = e.number("drag", d.dragArea);
    d.steerRate = e.number("steerRate", d.steerRate);
    d.steerSpeedRef = e.number("steerSpeed", d.steerSpeedRef);
    d.tractionControl = e.number("tcs", d.tractionControl);
    d.pedalRate = e.number("pedalRate", d.pedalRate);

    if (const xml::Element* eng = e.first("engine")) {
        d.engine.maxTorque = eng->number("torque", d.engine.maxTorque);
        d.engine.idleRpm = eng->number("idle", d.engine.idleRpm);
        d.engine.maxRpm = eng->number("max", d.engine.maxRpm);
        d.engine.inertia = eng->number("inertia", d.engine.inertia);
        d.engine.friction = eng->number("friction", d.engine.friction);
        d.engine.frictionConst = eng->number("frictionConst", d.engine.frictionConst);
        if (eng->has("curve")) {
            double flat[64];
            const std::size_t n = eng->numbers("curve", flat, 64);
            std::vector<CurvePoint> curve;
            for (std::size_t i = 0; i + 1 < n; i += 2) {
                curve.push_back({flat[i], flat[i + 1]});
            }
            bool sorted = true;
            for (std::size_t i = 1; i < curve.size(); ++i) {
                if (curve[i].x < curve[i - 1].x) sorted = false;
            }
            if (curve.size() < 2 || !sorted) {
                warn("<vehicle><engine curve>: needs \"rpm value\" pairs "
                     "with rpm ascending - using the default curve");
            } else {
                d.engine.torqueCurve = std::move(curve);
            }
        }
    }
    if (const xml::Element* cl = e.first("clutch")) {
        d.clutch.maxTorque = cl->number("torque", d.clutch.maxTorque);
        d.clutch.engageRpm = cl->number("engage", d.clutch.engageRpm);
        d.clutch.fullRpm = cl->number("full", d.clutch.fullRpm);
    }
    if (const xml::Element* gb = e.first("gearbox")) {
        if (gb->has("ratios")) {
            double r[12];
            const std::size_t n = gb->numbers("ratios", r, 12);
            if (n == 0) {
                warn("<vehicle><gearbox ratios>: no ratios - keeping the default");
            } else {
                d.gearbox.gears.assign(r, r + n);
            }
        }
        d.gearbox.reverse = gb->number("reverse", d.gearbox.reverse);
        d.gearbox.finalDrive = gb->number("final", d.gearbox.finalDrive);
        d.gearbox.efficiency = gb->number("efficiency", d.gearbox.efficiency);
        d.gearbox.shiftUpRpm = gb->number("up", d.gearbox.shiftUpRpm);
        d.gearbox.shiftDownRpm = gb->number("down", d.gearbox.shiftDownRpm);
        d.gearbox.shiftTime = gb->number("time", d.gearbox.shiftTime);
        d.gearbox.automatic = gb->boolean("automatic", d.gearbox.automatic);
    }
    if (const xml::Element* c = e.first("center")) {
        d.center = diffFromXml(*c, "type", d.center, /*withBias*/ true, warn);
    }
    if (const xml::Element* t = e.first("tire")) {
        d.tireDefaults = tireFromXml(*t, d.tireDefaults);
    }
    if (const xml::Element* s = e.first("suspension")) {
        d.suspensionDefaults = suspensionFromXml(*s, d.suspensionDefaults);
    }

    const auto axles = e.all("axle");
    if (!axles.empty()) {
        d.axles.clear();
        for (const xml::Element* ax : axles) {
            xml::warnUnknownChildren(*ax, {"tire", "suspension"}, "<axle>", warn,
                                     kVehicleWarnPrefix);
            AxleDesc a;
            a.tire = d.tireDefaults;
            a.suspension = d.suspensionDefaults;
            a.z = ax->number("z", a.z);
            a.y = ax->number("y", a.y);
            a.halfTrack = ax->number("track", a.halfTrack * 2.0) * 0.5;
            a.steerDeg = ax->number("steer", 0.0);
            a.ackermann = ax->number("ackermann", a.ackermann);
            a.driven = ax->boolean("driven", false);
            a.brakeBias = ax->number("brake", a.brakeBias);
            a.handbrake = ax->number("handbrake", a.handbrake);
            a.diff = diffFromXml(*ax, "diff", a.diff, /*withBias*/ false, warn);
            if (const xml::Element* t = ax->first("tire")) a.tire = tireFromXml(*t, a.tire);
            if (const xml::Element* s = ax->first("suspension")) {
                a.suspension = suspensionFromXml(*s, a.suspension);
            }
            d.axles.push_back(a);
        }
        bool anyDriven = false;
        for (const AxleDesc& a : d.axles) anyDriven = anyDriven || a.driven;
        if (!anyDriven) {
            warn(std::string(kVehicleWarnPrefix) +
                 "no axle has driven=\"true\" - the vehicle cannot move under power");
        }
    }
    return clampVehicle(d);
}

}  // namespace vehicle
}  // namespace wizengine
