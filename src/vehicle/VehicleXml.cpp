#include "vehicle/VehicleXml.h"

#include <cstddef>
#include <string>

namespace wizengine {
namespace vehicle {

namespace {

// 車両の警告の文の先頭（どの文書の警告かを示す）。
constexpr const char* kVehicleWarnPrefix = "<vehicle>: ";

// ---- タイヤ / サス（書き出しと読み込みは隣り合わせ）-------------------------
// 既定値（TireDesc{}）と同じ属性は書かない。
xml::Element tireElement(const TireDesc& t) {
    const TireDesc z;
    xml::Element e("tire");
    auto num = [&](const char* key, double v, double def) {
        if (v != def) e.setNumber(key, v);
    };
    num("radius", t.radius, z.radius);
    num("width", t.width, z.width);
    num("inertia", t.inertia, z.inertia);
    num("mu", t.mu, z.mu);
    num("bx", t.bx, z.bx);
    num("cx", t.cx, z.cx);
    num("ex", t.ex, z.ex);
    num("by", t.by, z.by);
    num("cy", t.cy, z.cy);
    num("ey", t.ey, z.ey);
    num("relax", t.relaxation, z.relaxation);
    num("rolling", t.rollingResistance, z.rollingResistance);
    if (t.rays != z.rays) e.setInt("rays", t.rays);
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

// 既定値（SuspensionDesc{}）と同じ属性は書かない。
xml::Element suspensionElement(const SuspensionDesc& s) {
    const SuspensionDesc z;
    xml::Element e("suspension");
    if (s.restLength != z.restLength) e.setNumber("rest", s.restLength);
    if (s.travel != z.travel) e.setNumber("travel", s.travel);
    if (s.stiffness != z.stiffness) e.setNumber("stiffness", s.stiffness);
    if (s.bump != z.bump) e.setNumber("bump", s.bump);
    if (s.rebound != z.rebound) e.setNumber("rebound", s.rebound);
    return e;
}
SuspensionDesc suspensionFromXml(const xml::Element& e, const SuspensionDesc& base) {
    SuspensionDesc s = base;
    s.restLength = e.number("rest", s.restLength);
    s.travel = e.number("travel", s.travel);
    s.stiffness = e.number("stiffness", s.stiffness);
    s.bump = e.number("bump", s.bump);
    s.rebound = e.number("rebound", s.rebound);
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


void readEngine(const xml::Element& eng, EngineDesc& d, xml::Warn& warn) {
    d.maxTorque = eng.number("torque", d.maxTorque);
    d.idleRpm = eng.number("idle", d.idleRpm);
    d.maxRpm = eng.number("max", d.maxRpm);
    d.inertia = eng.number("inertia", d.inertia);
    d.friction = eng.number("friction", d.friction);
    d.frictionConst = eng.number("frictionConst", d.frictionConst);
    if (eng.has("curve")) {
        double flat[64];
        const std::size_t n = eng.numbers("curve", flat, 64);
        std::vector<CurvePoint> curve;
        for (std::size_t i = 0; i + 1 < n; i += 2) curve.push_back({flat[i], flat[i + 1]});
        bool sorted = true;
        for (std::size_t i = 1; i < curve.size(); ++i) {
            if (curve[i].x < curve[i - 1].x) sorted = false;
        }
        if (curve.size() < 2 || !sorted) {
            warn("<engine curve>: needs \"rpm value\" pairs with rpm ascending - using the "
                 "default curve");
        } else {
            d.torqueCurve = std::move(curve);
        }
    }
}
void readClutch(const xml::Element& cl, ClutchDesc& d) {
    d.maxTorque = cl.number("torque", d.maxTorque);
    d.engageRpm = cl.number("engage", d.engageRpm);
    d.fullRpm = cl.number("full", d.fullRpm);
}
void readGearbox(const xml::Element& gb, GearboxDesc& d, xml::Warn& warn) {
    if (gb.has("ratios")) {
        double r[12];
        const std::size_t n = gb.numbers("ratios", r, 12);
        if (n == 0) {
            warn("<gearbox ratios>: no ratios - keeping the default");
        } else {
            d.gears.assign(r, r + n);
        }
    }
    d.reverse = gb.number("reverse", d.reverse);
    d.finalDrive = gb.number("final", d.finalDrive);
    d.efficiency = gb.number("efficiency", d.efficiency);
    d.shiftUpRpm = gb.number("up", d.shiftUpRpm);
    d.shiftDownRpm = gb.number("down", d.shiftDownRpm);
    d.shiftTime = gb.number("time", d.shiftTime);
    d.automatic = gb.boolean("automatic", d.automatic);
}

xml::Element wheelElement(const WheelDesc& w) {
    const WheelDesc z;
    xml::Element e("wheel");
    e.set("name", w.name);
    const double pos[3] = {w.x, w.y, w.z};
    e.setNumbers("pos", pos, 3);
    if (w.steerDeg != 0.0) e.setNumber("steer", w.steerDeg);
    if (w.steerDeg != 0.0 && w.ackermann != z.ackermann) e.setNumber("ackermann", w.ackermann);
    if (w.driven) e.setBool("driven", true);
    if (!w.group.empty()) e.set("group", w.group);
    if (w.brakeTorque != 0.0) e.setNumber("brake", w.brakeTorque);
    if (w.handbrakeTorque != 0.0) e.setNumber("handbrake", w.handbrakeTorque);
    xml::Element tire = tireElement(w.tire);
    if (!tire.attributes().empty()) e.append(std::move(tire));
    xml::Element sus = suspensionElement(w.suspension);
    if (!sus.attributes().empty()) e.append(std::move(sus));
    return e;
}

}  // namespace

xml::Element powertrainElement(const PowertrainDesc& d) {
    const PowertrainDesc z;
    xml::Element v("powertrain");
    if (d.tractionControl != z.tractionControl) v.setNumber("tcs", d.tractionControl);
    if (d.pedalRate != z.pedalRate) v.setNumber("pedalrate", d.pedalRate);
    if (d.ticks != z.ticks) v.setInt("ticks", d.ticks);
    if (d.dragArea != z.dragArea) v.setNumber("drag", d.dragArea);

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

    for (const GroupDiffDesc& g : d.diffs) {
        xml::Element de("diff");
        de.set("group", g.group);
        setDiff(de, "type", g.diff, /*withBias*/ false);
        v.append(std::move(de));
    }
    xml::Element center("center");
    setDiff(center, "type", d.center, /*withBias*/ true);
    v.append(std::move(center));
    return v;
}

PowertrainDesc powertrainFromXml(const xml::Element& e, const PowertrainDesc& base,
                                 xml::Warn& warn) {
    PowertrainDesc d = base;
    xml::warnUnknownChildren(e, {"engine", "clutch", "gearbox", "diff", "center"},
                             "<powertrain>", warn);
    d.tractionControl = e.number("tcs", d.tractionControl);
    d.pedalRate = e.number("pedalrate", d.pedalRate);
    d.ticks = e.integer("ticks", d.ticks);
    d.dragArea = e.number("drag", d.dragArea);
    if (const xml::Element* eng = e.first("engine")) readEngine(*eng, d.engine, warn);
    if (const xml::Element* cl = e.first("clutch")) readClutch(*cl, d.clutch);
    if (const xml::Element* gb = e.first("gearbox")) readGearbox(*gb, d.gearbox, warn);
    const auto diffs = e.all("diff");
    if (!diffs.empty()) d.diffs.clear();
    for (const xml::Element* de : diffs) {
        GroupDiffDesc g;
        g.group = de->attr("group");
        if (g.group.empty()) {
            warn("<powertrain><diff> needs group=\"<wheel group>\" - ignored");
            continue;
        }
        g.diff = diffFromXml(*de, "type", g.diff, /*withBias*/ false, warn);
        d.diffs.push_back(g);
    }
    if (const xml::Element* c = e.first("center")) {
        d.center = diffFromXml(*c, "type", d.center, /*withBias*/ true, warn);
    }
    clampPowertrain(d);
    return d;
}

void appendVehicleElements(xml::Element& body, const VehicleDesc& d) {
    for (const WheelDesc& w : d.wheels) body.append(wheelElement(w));
    for (const AntiRollDesc& b : d.antiRolls) {
        xml::Element e("antiroll");
        e.set("wheels", b.a + " " + b.b);
        e.setNumber("stiffness", b.stiffness);
        body.append(std::move(e));
    }
    const SteeringDesc zs;
    if (d.steerable() || d.steering.rate != zs.rate || d.steering.speedRef != zs.speedRef) {
        xml::Element e("steering");
        e.setNumber("rate", d.steering.rate);
        e.setNumber("speed", d.steering.speedRef);
        body.append(std::move(e));
    }
    if (d.hasPowertrain) body.append(powertrainElement(d.powertrain));
}

bool vehicleFromBody(const xml::Element& body, VehicleDesc& out, xml::Warn& warn) {
    const auto wheels = body.all("wheel");
    const auto bars = body.all("antiroll");
    const xml::Element* steering = body.first("steering");
    const xml::Element* powertrain = body.first("powertrain");
    if (wheels.empty() && bars.empty() && !steering && !powertrain) return false;
    VehicleDesc d;
    for (const xml::Element* we : wheels) {
        xml::warnUnknownChildren(*we, {"tire", "suspension"}, "<wheel>", warn);
        WheelDesc w;
        w.name = we->attr("name");
        double pos[3] = {w.x, w.y, w.z};
        we->numbers("pos", pos, 3);
        w.x = pos[0];
        w.y = pos[1];
        w.z = pos[2];
        w.steerDeg = we->number("steer", w.steerDeg);
        w.ackermann = we->number("ackermann", w.ackermann);
        w.driven = we->boolean("driven", w.driven);
        w.group = we->attr("group");
        w.brakeTorque = we->number("brake", w.brakeTorque);
        w.handbrakeTorque = we->number("handbrake", w.handbrakeTorque);
        if (const xml::Element* t = we->first("tire")) w.tire = tireFromXml(*t, w.tire);
        if (const xml::Element* s = we->first("suspension")) {
            if (s->has("antiroll")) {
                warn("<wheel name=\"" + w.name + "\"><suspension antiroll>: anti-roll bars are "
                     "<antiroll wheels=\"a b\"> now - ignored");
            }
            w.suspension = suspensionFromXml(*s, w.suspension);
        }
        d.wheels.push_back(w);
    }
    for (const xml::Element* be : bars) {
        AntiRollDesc b;
        const std::string names = be->attr("wheels");
        const std::size_t sp = names.find(' ');
        if (sp != std::string::npos) {
            b.a = names.substr(0, sp);
            std::size_t st = names.find_first_not_of(' ', sp);
            b.b = st == std::string::npos ? std::string() : names.substr(st);
        }
        b.stiffness = be->number("stiffness", b.stiffness);
        d.antiRolls.push_back(b);
    }
    if (steering) {
        d.steering.rate = steering->number("rate", d.steering.rate);
        d.steering.speedRef = steering->number("speed", d.steering.speedRef);
    }
    if (powertrain) {
        d.hasPowertrain = true;
        d.powertrain = powertrainFromXml(*powertrain, d.powertrain, warn);
    }
    std::vector<std::string> notes;
    d = clampVehicle(d, &notes);
    for (const std::string& n : notes) warn(n);
    if (d.wheels.empty()) {
        warn("<antiroll> / <steering> / <powertrain> without any <wheel> do nothing");
    }
    if (d.hasPowertrain) {
        bool anyDriven = false;
        for (const WheelDesc& w : d.wheels) anyDriven = anyDriven || w.driven;
        if (!anyDriven && !d.wheels.empty()) {
            warn("<powertrain>: no <wheel> has driven=\"true\" - it cannot move under power");
        }
        for (const GroupDiffDesc& g : d.powertrain.diffs) {
            bool used = false;
            for (const WheelDesc& w : d.wheels) used = used || w.group == g.group;
            if (!used) {
                warn("<powertrain><diff group=\"" + g.group + "\">: no <wheel> has this group");
            }
        }
    }
    out = d;
    return true;
}

VehicleDesc vehicleFromLegacyXml(const xml::Element& e, xml::Warn& warn) {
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
                     "\">: tire formulas were removed - the built-in model is used");
            }
        }
    };
    if (const xml::Element* t = e.first("tire")) warnRemovedTireAttrs(*t);
    for (const xml::Element* ax : e.all("axle")) {
        if (const xml::Element* t = ax->first("tire")) warnRemovedTireAttrs(*t);
    }

    VehicleDesc d;
    d.hasPowertrain = true;
    PowertrainDesc& pt = d.powertrain;
    pt.ticks = e.integer("ticks", pt.ticks);
    const double brake = e.number("brake", 2500.0);
    pt.dragArea = e.number("drag", pt.dragArea);
    d.steering.rate = e.number("steerRate", d.steering.rate);
    d.steering.speedRef = e.number("steerSpeed", d.steering.speedRef);
    pt.tractionControl = e.number("tcs", pt.tractionControl);
    pt.pedalRate = e.number("pedalRate", pt.pedalRate);
    if (const xml::Element* eng = e.first("engine")) readEngine(*eng, pt.engine, warn);
    if (const xml::Element* cl = e.first("clutch")) readClutch(*cl, pt.clutch);
    if (const xml::Element* gb = e.first("gearbox")) readGearbox(*gb, pt.gearbox, warn);
    if (const xml::Element* c = e.first("center")) {
        pt.center = diffFromXml(*c, "type", pt.center, /*withBias*/ true, warn);
    }
    TireDesc tireDefaults;
    SuspensionDesc susDefaults;
    double antiRollDefault = 6000.0;
    if (const xml::Element* t = e.first("tire")) tireDefaults = tireFromXml(*t, tireDefaults);
    if (const xml::Element* s = e.first("suspension")) {
        susDefaults = suspensionFromXml(*s, susDefaults);
        antiRollDefault = s->number("antiroll", antiRollDefault);
    }

    // <axle> を 1 本も書かない古い文書の軸（以前の書式の既定 = 前 z 1.3 操舵 32°・後 z -1.3
    // 駆動）。古い文書をそのまま読むためだけの値。
    struct Axle {
        double z = 1.3, y = -0.15, halfTrack = 0.8, steer = 0.0, ackermann = 1.0;
        bool driven = false;
        double brakeBias = 1.0, handbrake = 0.0, antiRoll = 6000.0;
        DifferentialDesc diff;
        TireDesc tire;
        SuspensionDesc sus;
    };
    std::vector<Axle> axles;
    const auto axleEls = e.all("axle");
    if (axleEls.empty()) {
        Axle front, rear;
        front.steer = 32.0;
        rear.z = -1.3;
        rear.driven = true;
        rear.brakeBias = 0.65;
        rear.handbrake = 1.0;
        for (Axle* a : {&front, &rear}) {
            a->tire = tireDefaults;
            a->sus = susDefaults;
            a->antiRoll = antiRollDefault;
        }
        axles = {front, rear};
    }
    for (const xml::Element* ax : axleEls) {
        xml::warnUnknownChildren(*ax, {"tire", "suspension"}, "<axle>", warn, kVehicleWarnPrefix);
        Axle a;
        a.tire = tireDefaults;
        a.sus = susDefaults;
        a.antiRoll = antiRollDefault;
        a.z = ax->number("z", a.z);
        a.y = ax->number("y", a.y);
        a.halfTrack = ax->number("track", a.halfTrack * 2.0) * 0.5;
        a.steer = ax->number("steer", 0.0);
        a.ackermann = ax->number("ackermann", a.ackermann);
        a.driven = ax->boolean("driven", false);
        a.brakeBias = ax->number("brake", a.brakeBias);
        a.handbrake = ax->number("handbrake", a.handbrake);
        a.diff = diffFromXml(*ax, "diff", a.diff, /*withBias*/ false, warn);
        if (const xml::Element* t = ax->first("tire")) a.tire = tireFromXml(*t, a.tire);
        if (const xml::Element* s = ax->first("suspension")) {
            a.sus = suspensionFromXml(*s, a.sus);
            a.antiRoll = s->number("antiroll", a.antiRoll);
        }
        axles.push_back(a);
    }
    if (axles.size() > 8) axles.resize(8);
    bool anyDriven = false;
    for (std::size_t i = 0; i < axles.size(); ++i) {
        const Axle& a = axles[i];
        anyDriven = anyDriven || a.driven;
        const std::string group = std::to_string(i);
        for (int side = -1; side <= 1; side += 2) {
            WheelDesc w;
            w.name = group + (side < 0 ? "L" : "R");
            w.x = a.halfTrack * side;
            w.y = a.y;
            w.z = -a.z;
            w.steerDeg = a.steer < 0.0 ? 0.0 : a.steer;
            w.ackermann = a.ackermann;
            w.driven = a.driven;
            w.group = group;
            w.brakeTorque = brake * a.brakeBias;
            w.handbrakeTorque = brake * a.handbrake;
            w.tire = a.tire;
            w.suspension = a.sus;
            d.wheels.push_back(w);
        }
        d.antiRolls.push_back(AntiRollDesc{group + "L", group + "R", a.antiRoll});
        if (a.driven && a.diff.kind != DiffKind::Open) {
            pt.diffs.push_back(GroupDiffDesc{group, a.diff});
        }
    }
    if (!anyDriven) {
        warn(std::string(kVehicleWarnPrefix) +
             "no axle has driven=\"true\" - the vehicle cannot move under power");
    }
    std::vector<std::string> notes;
    d = clampVehicle(d, &notes);
    for (const std::string& n : notes) warn(std::string(kVehicleWarnPrefix) + n);
    return d;
}

}  // namespace vehicle
}  // namespace wizengine
