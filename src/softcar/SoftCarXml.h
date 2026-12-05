#pragma once

#include <cmath>
#include <string>

#include "core/Xml.h"
#include "core/XmlWarnings.h"
#include "softcar/SoftCarTypes.h"

// <body> の中の <softcar> 節（ソフトボディ車）の XML の読み書き。書式:
//
//   <softcar length="4.3" width="1.75" height="1.4" floor="0.32" beltline="0.9"
//            cabin="0.42 0.82" sections="9" mass="1150"
//            stiffness="1200000" damping="120" deform="0.015" strength="0.12" friction="0.5"
//            wheelbase="2.6" track="1.52" wheelradius="0.31" wheelwidth="0.21"
//            treadnodes="16" wheelmass="22" tirestiffness="220000" tiredamping="600"
//            tirefriction="1.1" suspstiffness="38000" suspdamping="3200" travel="0.12"
//            steer="34" drive="rwd" torque="280" maxrpm="6800" final="3.9" brake="1800"
//            drag="0.7" rate="2000" tirergba="0.035 0.035 0.04" glassrgba="0.02 0.03 0.04"
//            beams="false"/>
//
//   どれも既定値付き（<softcar/> だけで 1 台の乗用車になる）。書き出しは既定値と
//   同じ属性を省く。車体の色は <body> の <geom rgba> ではなく softcar を付けた
//   ボディの色（BodyDesc::color、文書では <softcar rgba>）。
//   ヘッダだけで完結させてある（文書層のテストのビルドに .cpp を足さなくて済むように）。
namespace wizengine {
namespace softcar {

namespace softcarxml_detail {
inline void setRgb(xml::Element& e, const char* key, const double* c) {
    e.setNumbers(key, c, 3);
}
inline void getRgb(const xml::Element& e, const char* key, double* c) {
    double v[4] = {c[0], c[1], c[2], 1.0};
    if (e.numbers(key, v, 4) >= 3) {
        c[0] = v[0];
        c[1] = v[1];
        c[2] = v[2];
    }
}
}  // namespace softcarxml_detail

inline xml::Element softCarElement(const SoftCarDesc& s) {
    xml::Element e("softcar");
    const SoftCarDesc d;
    auto num = [&](const char* key, double v, double dv) {
        if (v != dv) e.setNumber(key, v);
    };
    num("length", s.length, d.length);
    num("width", s.width, d.width);
    num("height", s.height, d.height);
    num("floor", s.floor, d.floor);
    num("beltline", s.beltline, d.beltline);
    if (s.cabinFront != d.cabinFront || s.cabinRear != d.cabinRear) {
        const double cab[2] = {s.cabinFront, s.cabinRear};
        e.setNumbers("cabin", cab, 2);
    }
    if (s.sections != d.sections) e.setInt("sections", s.sections);
    num("mass", s.bodyMass, d.bodyMass);
    num("stiffness", s.stiffness, d.stiffness);
    num("damping", s.damping, d.damping);
    num("deform", s.deform, d.deform);
    num("strength", s.strength, d.strength);
    num("friction", s.bodyFriction, d.bodyFriction);
    num("wheelbase", s.wheelbase, d.wheelbase);
    num("track", s.track, d.track);
    num("wheelradius", s.wheelRadius, d.wheelRadius);
    num("wheelwidth", s.wheelWidth, d.wheelWidth);
    if (s.treadNodes != d.treadNodes) e.setInt("treadnodes", s.treadNodes);
    num("wheelmass", s.wheelMass, d.wheelMass);
    num("tirestiffness", s.tireStiffness, d.tireStiffness);
    num("tiredamping", s.tireDamping, d.tireDamping);
    num("tirefriction", s.tireFriction, d.tireFriction);
    num("suspstiffness", s.suspStiffness, d.suspStiffness);
    num("suspdamping", s.suspDamping, d.suspDamping);
    num("travel", s.suspTravel, d.suspTravel);
    num("steer", s.steerDeg, d.steerDeg);
    if (s.drive != d.drive) e.set("drive", driveName(s.drive));
    num("torque", s.maxTorque, d.maxTorque);
    num("maxrpm", s.maxRpm, d.maxRpm);
    num("final", s.finalDrive, d.finalDrive);
    num("brake", s.brakeTorque, d.brakeTorque);
    num("drag", s.dragArea, d.dragArea);
    if (s.rate != d.rate) e.setInt("rate", s.rate);
    auto rgbDiffers = [](const double* a, const double* b) {
        return a[0] != b[0] || a[1] != b[1] || a[2] != b[2];
    };
    if (rgbDiffers(s.tireColor, d.tireColor)) softcarxml_detail::setRgb(e, "tirergba", s.tireColor);
    if (rgbDiffers(s.glassColor, d.glassColor)) {
        softcarxml_detail::setRgb(e, "glassrgba", s.glassColor);
    }
    if (s.showBeams) e.setBool("beams", true);
    return e;
}

// 知っている属性（打ち間違いを警告するため）。rgba は BodyDesc の色で、呼び出し側が読む。
inline bool softCarKnownAttribute(const std::string& k) {
    static const char* const kKeys[] = {
        "length", "width", "height", "floor", "beltline", "cabin", "sections", "mass",
        "stiffness", "damping", "deform", "strength", "friction", "wheelbase", "track",
        "wheelradius", "wheelwidth", "treadnodes", "wheelmass", "tirestiffness",
        "tiredamping", "tirefriction", "suspstiffness", "suspdamping", "travel", "steer",
        "drive", "torque", "maxrpm", "final", "brake", "drag", "rate", "tirergba",
        "glassrgba", "beams", "rgba"};
    for (const char* key : kKeys) {
        if (k == key) return true;
    }
    return false;
}

inline SoftCarDesc softCarFromXml(const xml::Element& e, xml::Warn& warn) {
    SoftCarDesc s;
    s.length = e.number("length", s.length);
    s.width = e.number("width", s.width);
    s.height = e.number("height", s.height);
    s.floor = e.number("floor", s.floor);
    s.beltline = e.number("beltline", s.beltline);
    {
        double cab[2] = {s.cabinFront, s.cabinRear};
        if (e.numbers("cabin", cab, 2) == 2) {
            s.cabinFront = cab[0];
            s.cabinRear = cab[1];
        } else if (e.has("cabin")) {
            warn("<softcar cabin> needs two numbers (front and rear, 0..1) - ignored");
        }
    }
    s.sections = e.integer("sections", s.sections);
    s.bodyMass = e.number("mass", s.bodyMass);
    s.stiffness = e.number("stiffness", s.stiffness);
    s.damping = e.number("damping", s.damping);
    s.deform = e.number("deform", s.deform);
    s.strength = e.number("strength", s.strength);
    s.bodyFriction = e.number("friction", s.bodyFriction);
    s.wheelbase = e.number("wheelbase", s.wheelbase);
    s.track = e.number("track", s.track);
    s.wheelRadius = e.number("wheelradius", s.wheelRadius);
    s.wheelWidth = e.number("wheelwidth", s.wheelWidth);
    s.treadNodes = e.integer("treadnodes", s.treadNodes);
    s.wheelMass = e.number("wheelmass", s.wheelMass);
    s.tireStiffness = e.number("tirestiffness", s.tireStiffness);
    s.tireDamping = e.number("tiredamping", s.tireDamping);
    s.tireFriction = e.number("tirefriction", s.tireFriction);
    s.suspStiffness = e.number("suspstiffness", s.suspStiffness);
    s.suspDamping = e.number("suspdamping", s.suspDamping);
    s.suspTravel = e.number("travel", s.suspTravel);
    s.steerDeg = e.number("steer", s.steerDeg);
    if (e.has("drive")) {
        const std::string name = e.attr("drive");
        if (!driveFromName(name.c_str(), s.drive)) {
            warn("<softcar drive=\"" + name + "\"> is not rwd / fwd / awd - rwd is used");
        }
    }
    s.maxTorque = e.number("torque", s.maxTorque);
    s.maxRpm = e.number("maxrpm", s.maxRpm);
    s.finalDrive = e.number("final", s.finalDrive);
    s.brakeTorque = e.number("brake", s.brakeTorque);
    s.dragArea = e.number("drag", s.dragArea);
    s.rate = e.integer("rate", s.rate);
    softcarxml_detail::getRgb(e, "tirergba", s.tireColor);
    softcarxml_detail::getRgb(e, "glassrgba", s.glassColor);
    s.showBeams = e.boolean("beams", s.showBeams);
    for (const auto& kv : e.attributes()) {
        if (!softCarKnownAttribute(kv.first)) {
            warn("<softcar " + kv.first + "> is not a soft-car attribute - ignored");
        }
    }
    if (!e.children().empty()) warn("<softcar> has no child elements - they are ignored");
    const SoftCarDesc clamped = clampSoftCar(s);
    if (clamped.sections != s.sections || clamped.treadNodes != s.treadNodes ||
        clamped.rate != s.rate) {
        warn("<softcar> sections (4-16), treadnodes (8-32) or rate (500-6000) is out of "
             "range - clamped");
    }
    return clamped;
}

}  // namespace softcar
}  // namespace wizengine
