#include "nodebeam/NodeBeamXml.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

#include "vehicle/VehicleXml.h"

namespace wizengine {
namespace nodebeam {

namespace {

// 番号の並び（"1 2 3"）を読む。
std::vector<int> readIndexList(const xml::Element& e, const char* key) {
    std::vector<int> out;
    const std::string s = e.attr(key);
    std::size_t i = 0;
    while (i < s.size() && out.size() < 4096) {
        while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == ',')) ++i;
        if (i >= s.size()) break;
        std::size_t j = i;
        bool neg = false;
        if (s[j] == '-') {
            neg = true;
            ++j;
        }
        long long v = 0;
        bool any = false;
        while (j < s.size() && s[j] >= '0' && s[j] <= '9') {
            v = v * 10 + (s[j] - '0');
            if (v > 10000000) v = 10000000;
            any = true;
            ++j;
        }
        if (!any) {
            // 数でない字は飛ばす
            ++i;
            continue;
        }
        out.push_back(int(neg ? -v : v));
        i = j;
    }
    return out;
}

std::string formatIndexList(const std::vector<int>& v) {
    std::string out;
    for (std::size_t i = 0; i < v.size(); ++i) {
        if (i) out += ' ';
        out += std::to_string(v[i]);
    }
    return out;
}

void warnUnknownAttrs(const xml::Element& e, std::initializer_list<const char*> known,
                      xml::Warn& warn, std::size_t& count) {
    for (const auto& kv : e.attributes()) {
        bool ok = false;
        for (const char* k : known) ok = ok || kv.first == k;
        if (!ok && count < 8) {
            warn("<" + e.name() + " " + kv.first + "> is not a " + e.name() +
                 " attribute - ignored");
            ++count;
        }
    }
}

constexpr int kPrec = 7;  // 位置・長さ（mm より十分細かい）

}  // namespace

xml::Element nodeBeamElement(const NodeBeamDesc& d, bool withContents) {
    xml::Element e("nodebeam");
    e.set("name", d.name);
    if (!d.file.empty()) e.set("file", d.file);
    if (!withContents) return e;
    const NodeBeamDesc def;
    if (d.rate != def.rate) e.setInt("rate", d.rate);
    if (d.dragArea != def.dragArea) e.setNumber("drag", d.dragArea);
    if (!d.frameGroups.empty()) e.set("frame", d.frameGroups);

    // 駆動系は車輪付きの <body> と同じ書式（vehicle::powertrainElement）。
    if (d.powertrain.enabled) e.append(vehicle::powertrainElement(d.powertrain.desc));
    if (d.steering.speed != def.steering.speed || d.steering.rate != def.steering.rate) {
        xml::Element se("steering");
        se.setNumber("speed", d.steering.speed);
        se.setNumber("rate", d.steering.rate);
        e.append(std::move(se));
    }
    const Node dn;
    for (const Node& n : d.nodes) {
        xml::Element ne("node");
        const double p[3] = {n.pos.x, n.pos.y, n.pos.z};
        ne.setNumbers("pos", p, 3, kPrec);
        if (n.mass != dn.mass) ne.setNumber("mass", n.mass, kPrec);
        if (n.friction != dn.friction) ne.setNumber("friction", n.friction, kPrec);
        if (n.radius != dn.radius) ne.setNumber("radius", n.radius, kPrec);
        if (!n.collides) ne.setBool("collide", false);
        if (!n.group.empty()) ne.set("group", n.group);
        e.append(std::move(ne));
    }
    const Beam db;
    for (const Beam& b : d.beams) {
        xml::Element be("beam");
        be.setInt("a", b.a);
        be.setInt("b", b.b);
        be.setNumber("k", b.k, kPrec);
        if (b.c != db.c) be.setNumber("c", b.c, kPrec);
        if (b.rest > 0.0) be.setNumber("rest", b.rest, kPrec);
        if (b.deform != db.deform) be.setNumber("deform", b.deform, kPrec);
        if (b.strength != db.strength) be.setNumber("strength", b.strength, kPrec);
        if (b.role != BeamRole::Body) be.set("role", beamRoleName(b.role));
        if (b.kind == BeamKind::Bounded) {
            be.set("kind", "bounded");
            be.setNumber("lo", b.lo, kPrec);
            be.setNumber("hi", b.hi, kPrec);
        }
        if (b.steer) be.setNumbers("steer", b.steerLen, 2, kPrec);
        e.append(std::move(be));
    }
    const Wheel dw;
    for (const Wheel& w : d.wheels) {
        xml::Element we("wheel");
        we.setInt("hubin", w.hubIn);
        we.setInt("hubout", w.hubOut);
        we.set("tread", formatIndexList(w.tread));
        if (w.rows != dw.rows) we.setInt("rows", w.rows);
        if (w.axle != dw.axle) we.setInt("axle", w.axle);
        if (w.driven) we.setBool("driven", true);
        if (w.brake != dw.brake) we.setNumber("brake", w.brake);
        if (w.handbrake != dw.handbrake) we.setNumber("handbrake", w.handbrake);
        e.append(std::move(we));
    }
    for (const Flexbody& f : d.flexbodies) {
        xml::Element fe("flexbody");
        fe.set("mesh", f.mesh);
        if (!f.groups.empty()) fe.set("groups", f.groups);
        if (f.wheels) fe.setBool("wheels", true);
        if (!f.tint.empty()) fe.set("tint", f.tint);
        e.append(std::move(fe));
    }
    return e;
}

void nodeBeamFromXml(const xml::Element& e, NodeBeamDesc& d, xml::Warn& warn) {
    d.rate = e.integer("rate", d.rate);
    d.dragArea = e.number("drag", d.dragArea);
    d.frameGroups = e.attr("frame", d.frameGroups.c_str());
    {
        std::size_t count = 0;
        warnUnknownAttrs(e, {"name", "file", "rate", "drag", "frame"}, warn, count);
    }
    xml::warnUnknownChildren(e, {"powertrain", "steering", "node", "beam", "wheel", "flexbody"},
                             "<nodebeam>", warn);
    std::size_t badAttrs = 0;
    if (const xml::Element* pe = e.first("powertrain")) {
        Powertrain& p = d.powertrain;
        p.enabled = true;
        // 車輪付きの <body> と同じ書式。以前の短い書き方（torque maxrpm final center diffs の
        // 属性）も読む（デフは車輪の axle の番号を group にする）。
        p.desc = vehicle::powertrainFromXml(*pe, defaultNodeBeamPowertrain(), warn);
        p.desc.engine.maxTorque = pe->number("torque", p.desc.engine.maxTorque);
        if (pe->has("maxrpm")) {
            p.desc.engine.maxRpm = pe->number("maxrpm", p.desc.engine.maxRpm);
            p.desc.gearbox.shiftUpRpm =
                std::min(p.desc.gearbox.shiftUpRpm, p.desc.engine.maxRpm - 400.0);
        }
        p.desc.gearbox.finalDrive = pe->number("final", p.desc.gearbox.finalDrive);
        p.desc.center.bias = pe->number("center", p.desc.center.bias);
        if (pe->has("diffs")) {
            p.desc.diffs.clear();
            std::string cur;
            const std::string s = pe->attr("diffs") + " ";
            int axle = 0;
            for (char c : s) {
                if (c == ' ' || c == ',') {
                    if (!cur.empty()) {
                        vehicle::GroupDiffDesc g;
                        g.group = std::to_string(axle++);
                        g.diff.kind = vehicle::diffKindFromName(cur, vehicle::DiffKind::Open);
                        if (vehicle::diffKindFromName(cur, vehicle::DiffKind::Open) !=
                            vehicle::diffKindFromName(cur, vehicle::DiffKind::Lsd)) {
                            warn("<powertrain diffs> \"" + cur +
                                 "\" is not open / lsd / locked - open is used");
                        }
                        if (g.diff.kind != vehicle::DiffKind::Open) p.desc.diffs.push_back(g);
                    }
                    cur.clear();
                } else {
                    cur.push_back(c);
                }
            }
        }
        vehicle::clampPowertrain(p.desc);
        warnUnknownAttrs(*pe, {"tcs", "pedalrate", "ticks", "drag", "torque", "maxrpm", "final",
                               "center", "diffs"},
                         warn, badAttrs);
    }
    if (const xml::Element* se = e.first("steering")) {
        d.steering.speed = se->number("speed", d.steering.speed);
        d.steering.rate = se->number("rate", d.steering.rate);
        warnUnknownAttrs(*se, {"speed", "rate"}, warn, badAttrs);
    }
    d.nodes.clear();
    d.beams.clear();
    d.wheels.clear();
    d.flexbodies.clear();
    for (const xml::Element& c : e.children()) {
        if (c.name() == "node") {
            Node n;
            double p[3] = {0.0, 0.0, 0.0};
            if (c.numbers("pos", p, 3) < 3 && c.has("pos")) {
                warn("<node pos> needs three numbers - the missing ones are 0");
            }
            n.pos = Vec3{p[0], p[1], p[2]};
            n.mass = c.number("mass", n.mass);
            n.friction = c.number("friction", n.friction);
            n.radius = c.number("radius", n.radius);
            n.collides = c.boolean("collide", n.collides);
            n.group = c.attr("group");
            warnUnknownAttrs(c, {"pos", "mass", "friction", "radius", "collide", "group"}, warn,
                             badAttrs);
            d.nodes.push_back(std::move(n));
        } else if (c.name() == "beam") {
            Beam b;
            b.a = c.integer("a", -1);
            b.b = c.integer("b", -1);
            b.k = c.number("k", b.k);
            b.c = c.number("c", b.c);
            b.rest = c.number("rest", b.rest);
            b.deform = c.number("deform", b.deform);
            b.strength = c.number("strength", b.strength);
            if (c.has("role")) {
                const std::string r = c.attr("role");
                if (!beamRoleFromName(r, b.role)) {
                    warn("<beam role=\"" + r + "\"> is not body / tire / arm / spring / bump / "
                                               "axle - body is used");
                }
            }
            if (c.has("kind")) {
                const std::string k = c.attr("kind");
                if (k == "bounded") {
                    b.kind = BeamKind::Bounded;
                } else if (k != "normal") {
                    warn("<beam kind=\"" + k + "\"> is not normal / bounded - normal is used");
                }
            }
            b.lo = c.number("lo", b.lo);
            b.hi = c.number("hi", b.hi);
            if (c.has("steer")) {
                double s[2] = {0.0, 0.0};
                if (c.numbers("steer", s, 2) == 2) {
                    b.steer = true;
                    b.steerLen[0] = s[0];
                    b.steerLen[1] = s[1];
                } else {
                    warn("<beam steer> needs two lengths (steer -1 and +1) - ignored");
                }
            }
            warnUnknownAttrs(c, {"a", "b", "k", "c", "rest", "deform", "strength", "role", "kind",
                                 "lo", "hi", "steer"},
                             warn, badAttrs);
            d.beams.push_back(b);
        } else if (c.name() == "wheel") {
            Wheel w;
            w.hubIn = c.integer("hubin", -1);
            w.hubOut = c.integer("hubout", -1);
            w.tread = readIndexList(c, "tread");
            w.rows = c.integer("rows", w.rows);
            w.axle = c.integer("axle", w.axle);
            w.driven = c.boolean("driven", w.driven);
            w.brake = c.number("brake", w.brake);
            w.handbrake = c.number("handbrake", w.handbrake);
            warnUnknownAttrs(c, {"hubin", "hubout", "tread", "rows", "axle", "driven", "brake",
                                 "handbrake"},
                             warn, badAttrs);
            d.wheels.push_back(std::move(w));
        } else if (c.name() == "flexbody") {
            Flexbody f;
            f.mesh = c.attr("mesh");
            f.groups = c.attr("groups");
            f.wheels = c.boolean("wheels", false);
            f.tint = c.attr("tint");
            warnUnknownAttrs(c, {"mesh", "groups", "wheels", "tint"}, warn, badAttrs);
            if (f.mesh.empty()) {
                warn("<flexbody> needs mesh=\"...\" (a .glb under assets/) - ignored");
                continue;
            }
            d.flexbodies.push_back(std::move(f));
        }
    }
    std::vector<std::string> clampWarnings;
    clampNodeBeam(d, &clampWarnings);
    for (auto& w : clampWarnings) warn("<nodebeam name=\"" + d.name + "\">: " + w);
}

std::string nodeBeamToLibraryXmlText(const NodeBeamDesc& d) {
    NodeBeamDesc copy = d;
    copy.file.clear();  // ファイルの中に自分の置き場は書かない
    return xml::write(nodeBeamElement(copy, true));
}

bool parseNodeBeamLibraryXml(const std::string& text, NodeBeamDesc& out, std::string& error,
                             std::vector<std::string>* warnings) {
    xml::Element root;
    if (!xml::parse(text, root, error)) return false;
    xml::Warn warn(warnings);
    if (root.name() != "nodebeam") {
        warn("nodebeam file: the root element is <" + root.name() +
             ">, expected <nodebeam> - reading it anyway");
    }
    out = NodeBeamDesc{};
    out.name = root.attr("name");
    nodeBeamFromXml(root, out, warn);
    return true;
}

}  // namespace nodebeam
}  // namespace wizengine
