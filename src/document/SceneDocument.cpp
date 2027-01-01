#include "document/SceneDocument.h"

#include "core/Clamp.h"
#include "core/MathConstants.h"
#include "document/FluidXml.h"
#include "document/XmlValues.h"
#include "formula/FormulaXml.h"
#include "ui/UiProps.h"  // UI のノード（SetUiProp）の性質の名前と型
#include "ui/UiValue.h"
#include "ui/UiXml.h"
#include "transmission/AtXml.h"
#include "nodebeam/NodeBeamXml.h"
#include "vehicle/VehicleXml.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <utility>

namespace wizengine {
namespace editor {
namespace {

double toDegrees(double radians) { return radians * 180.0 / kPi; }
double toRadians(double degrees) { return degrees * kPi / 180.0; }

// 警告の集積（Warn）・語彙の照合（unknownName / warnUnknownChildren）・
// Vec3 の読み書きは document/XmlValues.h（UI の文書と共用）。

// 零ベクトルか（既定値と同じ置き場所・回転を書かないため）。
bool isZero(const Vec3d& v) { return v.x == 0.0 && v.y == 0.0 && v.z == 0.0; }
// 色の読み書き（setColor / getColor）は document/XmlValues.h。
// 材質（PBR）。**既定値と同じ値は書かない** - 全部書くと、材質を触って
// いないシーンの保存ファイルまで 6 属性ぶん太って差分が読めなくなる。
// 読む側は既定値付きなので、書いていない属性は従来の見た目になる。
void setMaterial(xml::Element& e, const MaterialDesc& m) {
    const MaterialDesc d;
    if (m.roughness != d.roughness) e.setNumber("roughness", m.roughness, 4);
    if (m.metallic != d.metallic) e.setNumber("metallic", m.metallic, 4);
    if (m.reflectance != d.reflectance) {
        e.setNumber("reflectance", m.reflectance, 4);
    }
    if (m.clearCoat != d.clearCoat) e.setNumber("clearcoat", m.clearCoat, 4);
    if (m.clearCoatRoughness != d.clearCoatRoughness) {
        e.setNumber("clearcoatRoughness", m.clearCoatRoughness, 4);
    }
    if (m.emissive != d.emissive) e.setNumber("emissive", m.emissive, 4);
}
MaterialDesc getMaterial(const xml::Element& e, const MaterialDesc& base) {
    MaterialDesc m = base;
    m.roughness = e.number("roughness", m.roughness);
    m.metallic = e.number("metallic", m.metallic);
    m.reflectance = e.number("reflectance", m.reflectance);
    m.clearCoat = e.number("clearcoat", m.clearCoat);
    m.clearCoatRoughness = e.number("clearcoatRoughness", m.clearCoatRoughness);
    m.emissive = e.number("emissive", m.emissive);
    return clampMaterial(m);
}

// ---- 種類の名前（MJCF の語彙に寄せる）--------------------------------------
const char* geomTypeName(ShapeKind s) {
    switch (s) {
        case ShapeKind::Sphere: return "sphere";
        case ShapeKind::Model: return "mesh";
        case ShapeKind::None: return "none";   // 書き出しでは <geom> ごと省く
        case ShapeKind::Trimesh: return "trimesh";  // collision= にだけ出る
        case ShapeKind::Box: break;
    }
    return "box";
}
ShapeKind geomTypeFromName(const std::string& s, ShapeKind fallback) {
    if (s == "box") return ShapeKind::Box;
    if (s == "sphere") return ShapeKind::Sphere;
    if (s == "mesh" || s == "model") return ShapeKind::Model;
    if (s == "none") return ShapeKind::None;
    if (s == "trimesh") return ShapeKind::Trimesh;
    return fallback;
}

// 拘束の種類。MuJoCo の joint / equality の名前を採る（weld, hinge, ball,
// slide, distance）。旧 JSON の名前（fixed, revolute, ...）でも読める。
const char* jointTypeName(JointKind k) {
    switch (k) {
        case JointKind::Fixed: return "weld";
        case JointKind::Spherical: return "ball";
        case JointKind::Prismatic: return "slide";
        case JointKind::Distance: return "distance";
        // 以下は MJCF に無い WizEngine の拡張（Chrono の ChLink* に対応）。
        case JointKind::Universal: return "universal";
        case JointKind::Cylindrical: return "cylindrical";
        case JointKind::Planar: return "planar";
        case JointKind::PointLine: return "pointline";
        case JointKind::PointPlane: return "pointplane";
        case JointKind::Gear: return "gear";
        case JointKind::Screw: return "screw";
        case JointKind::Spring: return "spring";
        case JointKind::Bushing: return "bushing";
        case JointKind::SlideUniversal: return "slideuniversal";
        case JointKind::Spline: return "spline";
        case JointKind::Rope: return "rope";
        case JointKind::Revolute: break;
    }
    return "hinge";
}
JointKind jointTypeFromName(const std::string& s, JointKind fallback) {
    if (s == "weld") return JointKind::Fixed;
    if (s == "slide") return JointKind::Prismatic;
    return jointFromName(s, fallback);  // fixed / hinge / ball / rod / gear ...
}
// モータの種類名（<joint motor="speed|position|force">）。
const char* motorTypeName(MotorMode m) { return motorModeName(m); }

const char* lightTypeName(LightKind k) {
    switch (k) {
        case LightKind::Sun: return "directional";
        case LightKind::Spot: return "spot";
        case LightKind::Point: break;
    }
    return "point";
}

// ---- body の参照（名前 or 番号、-1 = 地面）---------------------------------
bool looksNumeric(const std::string& s) {
    if (s.empty()) return false;
    for (const char c : s) {
        if (!std::isdigit(static_cast<unsigned char>(c)) && c != '-' &&
            c != '+') {
            return false;
        }
    }
    return true;
}

// 保存側: 名前が一意で、数字と紛れないときだけ名前で書く。
std::string bodyRefText(const std::vector<BodyDesc>& bodies, int index) {
    if (index < 0 || std::size_t(index) >= bodies.size()) return "world";
    const std::string& name = bodies[std::size_t(index)].name;
    if (!name.empty() && !looksNumeric(name)) {
        int count = 0;
        for (const auto& b : bodies) {
            if (b.name == name) ++count;
        }
        if (count == 1) return name;
    }
    return std::to_string(index);
}

// 読み込み側: 数字ならその番号、"world"（と空・負数）は地面、それ以外は
// 名前引き。見つからない参照は黙って地面にしない - 打ち間違えたジョイントが
// 「なぜか固定される」のは追いにくいので、警告を残す。
int bodyRefIndex(const std::vector<BodyDesc>& bodies, const std::string& text,
                 const char* attr, Warn& warn) {
    if (text.empty() || text == "world" || text == "ground") return -1;
    if (looksNumeric(text)) {
        const int index = std::atoi(text.c_str());
        if (index < 0) return -1;  // -1 は明示的な地面
        if (std::size_t(index) >= bodies.size()) {
            warn(std::string(attr) + "=\"" + text + "\" is out of range (" +
                 std::to_string(bodies.size()) +
                 " objects) - reading as world");
            return -1;
        }
        return index;
    }
    for (std::size_t i = 0; i < bodies.size(); ++i) {
        if (bodies[i].name == text) return int(i);
    }
    warn(std::string(attr) + "=\"" + text +
         "\" does not name an object - reading as world (ground)");
    return -1;
}

// ---- 各節の書き出し ---------------------------------------------------------
xml::Element optionElement(const SimSettings& s) {
    xml::Element o("option");
    const double gravity[3] = {s.gravityX, s.gravity, s.gravityZ};
    o.setNumbers("gravity", gravity, 3);
    if (s.gravityField != "uniform") {
        // 重力場（一様のときは書かない = 前の文書と同じ）。
        o.set("gravityfield", s.gravityField);
        const double center[3] = {s.gravityCenterX, s.gravityCenterY, s.gravityCenterZ};
        o.setNumbers("gravitycenter", center, 3);
        o.setNumber("gravitystrength", s.gravityStrength);
    }
    o.setInt("rate", s.hz);  // MuJoCo の timestep に相当（こちらは Hz）
    o.setInt("substeps", s.substeps);
    o.setInt("iterations", s.iterations);
    o.setNumber("envelope", s.envelope);
    o.setNumber("recovery", s.recovery);
    o.setNumber("friction", s.friction, 6);
    o.setNumber("restitution", s.restitution, 6);
    o.setNumber("lineardamping", s.linearDamping);
    o.setNumber("angulardamping", s.angularDamping);
    // 空気抵抗（MuJoCo と同じ density / wind）。既定（無し）なら書かない =
    // 空気を使わないシーンのファイルは変わらない。
    if (s.airDensity > 0.0) o.setNumber("density", s.airDensity, 6);
    if (s.windX != 0.0 || s.windY != 0.0 || s.windZ != 0.0) {
        const double wind[3] = {s.windX, s.windY, s.windZ};
        o.setNumbers("wind", wind, 3);
    }
    if (s.airDrag != 1.0) o.setNumber("airdrag", s.airDrag, 6);
    if (s.airLift != 1.0) o.setNumber("airlift", s.airLift, 6);
    if (s.airMagnus != 1.0) o.setNumber("magnus", s.airMagnus, 6);
    // 気象条件（atmosphere="true" で密度をここから出す）。既定値は書かない。
    if (s.airAtmosphere) o.setBool("atmosphere", true);
    if (s.airTemperature != 15.0) o.setNumber("temperature", s.airTemperature, 6);
    if (s.airHumidity != 0.0) o.setNumber("humidity", s.airHumidity, 6);
    if (s.airPressure != 101325.0) o.setNumber("pressure", s.airPressure, 8);
    if (s.airAltitude != 0.0) o.setNumber("altitude", s.airAltitude, 6);
    o.setBool("sleeping", s.sleeping);
    // 積分器・ソルバ・材質の合成（EditorTypes.h の *NameValid が語彙）。
    o.set("integrator", s.integrator);
    o.set("solver", s.solver);
    o.set("combine", s.combine);
    // 接触の解き方（nsc / smc）と SMC の材質の既定。既定（nsc）でも書く -
    // 積分器・ソルバと同じく「どう解くか」は文書を見れば分かるようにする。
    o.set("contact", s.contact);
    if (s.contact == "smc" || s.young != 2.0e7) o.setNumber("young", s.young);
    if (s.contact == "smc" || s.poisson != 0.3) o.setNumber("poisson", s.poisson, 4);
    if (s.modal > 0) o.setInt("modal", s.modal);
    return o;
}

// ---- <visual>（描画品質）----------------------------------------------------
// MuJoCo の <visual> と同じ「見え方の設定」の置き場。中身は Filament の
// 語彙（後処理・露出・トーンマップ）で、4 つの小節に分けてある - 1 要素に
// 20 属性を並べるより、どこを触っているかが分かる。
xml::Element visualElement(const RenderDesc& r) {
    xml::Element v("visual");

    xml::Element q("quality");
    q.setInt("shadowMap", r.shadowMap);
    q.setInt("cascades", r.cascades);
    q.set("shadow", r.shadow);
    q.setBool("contactShadows", r.contactShadows);
    q.setInt("msaa", r.msaa);
    q.setBool("taa", r.taa);
    q.setBool("fxaa", r.fxaa);
    v.append(std::move(q));

    xml::Element pp("postprocess");
    pp.setBool("enabled", r.postProcess);
    pp.setBool("ssao", r.ssao);
    pp.setNumber("ssaoIntensity", r.ssaoIntensity, 4);
    pp.setNumber("bloom", r.bloom, 4);
    pp.setBool("ssr", r.ssr);
    pp.setNumber("dof", r.dof, 4);
    pp.setNumber("dofBlur", r.dofBlur, 4);
    pp.setNumber("vignette", r.vignette, 4);
    v.append(std::move(pp));

    xml::Element ex("exposure");
    ex.setNumber("aperture", r.aperture, 4);
    ex.setNumber("shutter", r.shutter, 4);
    ex.setNumber("sensitivity", r.sensitivity, 4);
    v.append(std::move(ex));

    xml::Element gr("grading");
    gr.set("tonemap", r.tonemap);
    gr.setNumber("contrast", r.contrast, 4);
    gr.setNumber("saturation", r.saturation, 4);
    gr.setNumber("temperature", r.temperature, 4);
    gr.setNumber("tint", r.tint, 4);
    v.append(std::move(gr));
    return v;
}

// 画面に重ねる目印（<marks>）。既定値と違う項目だけを書く。
xml::Element marksElement(const ViewMarks& m) {
    const ViewMarks d;
    xml::Element e("marks");
    if (m.grid != d.grid) e.setBool("grid", m.grid);
    if (m.gridStep != d.gridStep) e.setNumber("gridStep", m.gridStep, 4);
    if (m.icons != d.icons) e.setBool("icons", m.icons);
    if (m.jointLines != d.jointLines) e.setBool("jointLines", m.jointLines);
    if (m.centers != d.centers) e.setBool("centers", m.centers);
    if (m.contacts != d.contacts) e.setBool("contacts", m.contacts);
    if (m.colliders != d.colliders) e.setBool("colliders", m.colliders);
    return e;
}

ViewMarks marksFromXml(const xml::Element& e, ViewMarks m) {
    m.grid = e.boolean("grid", m.grid);
    m.gridStep = e.number("gridStep", m.gridStep);
    m.icons = e.boolean("icons", m.icons);
    m.jointLines = e.boolean("jointLines", m.jointLines);
    m.centers = e.boolean("centers", m.centers);
    m.contacts = e.boolean("contacts", m.contacts);
    m.colliders = e.boolean("colliders", m.colliders);
    return clampMarks(m);
}

RenderDesc visualFromXml(const xml::Element& e, const RenderDesc& base,
                         Warn& warn) {
    RenderDesc r = base;
    warnUnknownChildren(e, {"quality", "postprocess", "exposure", "grading", "marks"},
                        "<visual>", warn);
    if (const xml::Element* q = e.first("quality")) {
        r.shadowMap = q->integer("shadowMap", r.shadowMap);
        r.cascades = q->integer("cascades", r.cascades);
        const std::string sh = q->attr("shadow", r.shadow.c_str());
        if (sh != "pcf" && sh != "dpcf" && sh != "pcss" && sh != "vsm") {
            warn("<visual>: <quality shadow=\"" + sh +
                 "\"> is unknown (pcf / dpcf / pcss / vsm) - reading as pcf");
        }
        r.shadow = sh;
        r.contactShadows = q->boolean("contactShadows", r.contactShadows);
        r.msaa = q->integer("msaa", r.msaa);
        r.taa = q->boolean("taa", r.taa);
        r.fxaa = q->boolean("fxaa", r.fxaa);
    }
    if (const xml::Element* pp = e.first("postprocess")) {
        r.postProcess = pp->boolean("enabled", r.postProcess);
        r.ssao = pp->boolean("ssao", r.ssao);
        r.ssaoIntensity = pp->number("ssaoIntensity", r.ssaoIntensity);
        r.bloom = pp->number("bloom", r.bloom);
        r.ssr = pp->boolean("ssr", r.ssr);
        r.dof = pp->number("dof", r.dof);
        r.dofBlur = pp->number("dofBlur", r.dofBlur);
        r.vignette = pp->number("vignette", r.vignette);
    }
    if (const xml::Element* ex = e.first("exposure")) {
        r.aperture = ex->number("aperture", r.aperture);
        r.shutter = ex->number("shutter", r.shutter);
        r.sensitivity = ex->number("sensitivity", r.sensitivity);
    }
    if (const xml::Element* gr = e.first("grading")) {
        const std::string tm = gr->attr("tonemap", r.tonemap.c_str());
        if (tm != "aceslegacy" && tm != "aces" && tm != "filmic" &&
            tm != "agx" && tm != "pbrneutral" && tm != "linear") {
            warn("<visual>: <grading tonemap=\"" + tm +
                 "\"> is unknown (aceslegacy / aces / filmic / agx / "
                 "pbrneutral / linear) - reading as aceslegacy");
        }
        r.tonemap = tm;
        r.contrast = gr->number("contrast", r.contrast);
        r.saturation = gr->number("saturation", r.saturation);
        r.temperature = gr->number("temperature", r.temperature);
        r.tint = gr->number("tint", r.tint);
    }
    return clampRender(r);
}

SimSettings optionFromXml(const xml::Element& o, SimSettings base, Warn& warn) {
    double gravity[3] = {base.gravityX, base.gravity, base.gravityZ};
    const std::size_t got = o.numbers("gravity", gravity, 3);
    if (got >= 3) {
        base.gravityX = gravity[0];
        base.gravity = gravity[1];
        base.gravityZ = gravity[2];
    } else if (got == 1) {
        base.gravity = gravity[0];  // スカラー表記（Y だけ）も受ける
    }
    if (o.has("gravityfield")) {
        const std::string f = o.attr("gravityfield", "uniform");
        if (f == "uniform" || f == "point" || f == "linear") {
            base.gravityField = f;
        } else {
            warn("<option gravityfield=\"" + f +
                 "\"> is not uniform / point / linear - reading as uniform");
            base.gravityField = "uniform";
        }
    }
    if (o.has("gravitycenter")) {
        double c[3] = {base.gravityCenterX, base.gravityCenterY, base.gravityCenterZ};
        if (o.numbers("gravitycenter", c, 3) >= 3) {
            base.gravityCenterX = c[0];
            base.gravityCenterY = c[1];
            base.gravityCenterZ = c[2];
        } else {
            warn("<option gravitycenter=\"" + std::string(o.attr("gravitycenter", "")) +
                 "\"> needs 3 numbers (x y z, m) - reading as the origin");
        }
    }
    base.gravityStrength = o.number("gravitystrength", base.gravityStrength);
    if (o.has("rate")) {
        base.hz = o.integer("rate", base.hz);
    } else if (o.has("timestep")) {
        // MuJoCo 流の timestep（秒）で書かれていたら Hz に直す。
        const double dt = o.number("timestep", 1.0 / double(base.hz));
        if (std::isfinite(dt) && dt > 1e-6) base.hz = roundToInt(1.0 / dt, base.hz);
    }
    base.substeps = o.integer("substeps", base.substeps);
    base.iterations = o.integer("iterations", base.iterations);
    base.envelope = o.number("envelope", base.envelope);
    base.recovery = o.number("recovery", base.recovery);
    base.friction = float(o.number("friction", base.friction));
    base.restitution = float(o.number("restitution", base.restitution));
    base.linearDamping = o.number("lineardamping", base.linearDamping);
    base.angularDamping = o.number("angulardamping", base.angularDamping);
    base.airDensity = o.number("density", base.airDensity);
    double wind[3] = {base.windX, base.windY, base.windZ};
    if (o.has("wind")) {
        if (o.numbers("wind", wind, 3) >= 3) {
            base.windX = wind[0];
            base.windY = wind[1];
            base.windZ = wind[2];
        } else {
            warn("<option wind=\"" + std::string(o.attr("wind", "")) +
                 "\"> needs 3 numbers (x y z, m/s) - reading as no wind");
        }
    }
    base.airDrag = o.number("airdrag", base.airDrag);
    base.airLift = o.number("airlift", base.airLift);
    base.airMagnus = o.number("magnus", base.airMagnus);
    base.airAtmosphere = o.boolean("atmosphere", base.airAtmosphere);
    base.airTemperature = o.number("temperature", base.airTemperature);
    base.airHumidity = o.number("humidity", base.airHumidity);
    base.airPressure = o.number("pressure", base.airPressure);
    base.airAltitude = o.number("altitude", base.airAltitude);
    // 気象条件は atmosphere="false" でも読む（制御器が気温などを書いたときの土台になる）。
    if (base.airDensity <= 0.0 && !base.airAtmosphere &&
        (base.windX != 0.0 || base.windY != 0.0 || base.windZ != 0.0 ||
         base.airDrag != 1.0 || base.airLift != 1.0 || base.airMagnus != 1.0)) {
        warn("<option wind / airdrag / airlift / magnus> has no effect without density "
             "(air density in kg/m^3, e.g. density=\"1.225\", or atmosphere=\"true\")");
    }
    base.sleeping = o.boolean("sleeping", base.sleeping);
    // 名前の打ち間違いは黙って既定にせず伝える（clampSim が既定へ戻す）。
    const std::string integ = o.attr("integrator", base.integrator.c_str());
    if (!integratorNameValid(integ)) {
        warn("<option integrator=\"" + integ +
             "\"> is unknown (euler / projected / implicit / trapezoidal / hht / "
             "newmark) - reading as euler");
    }
    base.integrator = integ;
    const std::string solverAttr = o.attr("solver", base.solver.c_str());
    const std::string solver = currentSolverName(solverAttr);
    if (solver != solverAttr) {
        warn("<option solver=\"" + solverAttr + "\"> was removed in Chrono 10 - reading as " +
             solver);
    }
    if (!solverNameValid(solver)) {
        warn("<option solver=\"" + solver +
             "\"> is unknown (bb / apgd / psor / jacobi / admm / minres / "
             "sparselu / sparseqr / pardiso / mumps) - reading as bb");
    }
    base.solver = solver;
    const std::string contact = o.attr("contact", base.contact.c_str());
    if (!contactNameValid(contact)) {
        warn("<option contact=\"" + contact + "\"> is unknown (nsc / smc) - reading as nsc");
    }
    base.contact = contact;
    base.young = o.number("young", base.young);
    base.poisson = o.number("poisson", base.poisson);
    base.modal = o.integer("modal", base.modal);
    // 直接法は片側拘束（NSC の接触）を解けない。読み込みで伝えて、実行側は
    // bb に戻す（PhysicsWorld::setSolver）。
    if (solverIsLinear(solver) && contact != "smc") {
        warn("<option solver=\"" + solver + "\"> is a linear solver and needs "
             "contact=\"smc\" (NSC contacts are one-sided constraints) - the "
             "engine falls back to bb until the contact model is changed");
    }
    const std::string combine = o.attr("combine", base.combine.c_str());
    if (!combineNameValid(combine)) {
        warn("<option combine=\"" + combine +
             "\"> is unknown (min / average / max) - reading as min");
    }
    base.combine = combine;
    return base;
}

// ---- 接触の物性・レイヤ・重力・初速（<geom> または geom の無い <body>）------
// **既定と同じ値は書かない**（材質と同じ流儀）。負 = シーン設定に従う、は
// 書かないことで表す。
void setSurfaceAttrs(xml::Element& e, const BodyDesc& b) {
    if (b.surface.friction >= 0.0f) e.setNumber("friction", b.surface.friction, 4);
    if (b.surface.restitution >= 0.0f) {
        e.setNumber("restitution", b.surface.restitution, 4);
    }
    if (b.surface.rolling >= 0.0f) e.setNumber("rolling", b.surface.rolling, 4);
    if (b.surface.cohesion != 0.0f) e.setNumber("cohesion", b.surface.cohesion, 4);
    if (b.surface.cohesionDist > 0.0f) e.setNumber("cohesiondist", b.surface.cohesionDist, 8);
    if (b.surface.young >= 0.0f) e.setNumber("young", b.surface.young);
    if (b.surface.poisson >= 0.0f) e.setNumber("poisson", b.surface.poisson, 4);
    if (surfaceHasVelocity(b.surface)) setVec3(e, "surfvel", b.surface.velocity);
    if (!b.surface.path.empty()) {
        std::vector<double> v;
        for (const auto& p : b.surface.path) {
            v.push_back(p.x);
            v.push_back(p.y);
            v.push_back(p.z);
        }
        e.setNumbers("surfpath", v.data(), v.size());
        e.setNumber("surfspeed", b.surface.pathSpeed);
    }
    if (surfaceHasSpin(b.surface)) {
        setVec3(e, "surfspin", b.surface.spin);
        const Vec3d& c = b.surface.spinCenter;
        if (c.x != 0.0 || c.y != 0.0 || c.z != 0.0) setVec3(e, "surfcenter", c);
        if (b.surface.spinRadius > 0.0) e.setNumber("surfradius", b.surface.spinRadius);
    }
    // 摩擦モデル（物理プラグインだけが効かせる）。既定は書かない。
    static const char* const kFrictionModels[] = {"", "cone", "box", "scaledbox"};
    static const char* const kFrictionSolves[] = {"", "direct", "iterative", "split"};
    if (b.surface.frictionModel > 0) e.set("frictionmodel", kFrictionModels[b.surface.frictionModel]);
    if (b.surface.frictionSolve > 0) e.set("frictionsolve", kFrictionSolves[b.surface.frictionSolve]);
    if (b.surface.frictionNormal > 0.0f) e.setNumber("frictionnormal", b.surface.frictionNormal);
    const auto& fd = b.surface.frictionDir;
    if (fd.x != 0.0 || fd.y != 0.0 || fd.z != 0.0) setVec3(e, "frictiondir", fd);
    if (b.surface.friction2 >= 0.0f) e.setNumber("friction2", b.surface.friction2, 4);
    if (b.surface.slipVisc >= 0.0f) e.setNumber("slipvisc", b.surface.slipVisc);
    if (b.surface.slipVisc2 >= 0.0f) e.setNumber("slipvisc2", b.surface.slipVisc2);
    // 接触点の間引き（物理プラグインだけが効かせる）。0 = 既定は書かない。
    if (b.surface.contactReduce > 0) e.setInt("contactreduce", b.surface.contactReduce);
    if (b.layer != 0) e.setInt("layer", b.layer);
    if (!b.nocollide.empty()) {
        std::vector<double> v(b.nocollide.begin(), b.nocollide.end());
        e.setNumbers("nocollide", v.data(), v.size(), 0);
    }
    if (!b.gravity) e.setBool("gravity", false);
    const bool hasVel = b.velocity.x != 0.0 || b.velocity.y != 0.0 || b.velocity.z != 0.0;
    const bool hasAng = b.angularVelocity.x != 0.0 || b.angularVelocity.y != 0.0 ||
                        b.angularVelocity.z != 0.0;
    if (hasVel) setVec3(e, "velocity", b.velocity);
    if (hasAng) setVec3(e, "angvel", b.angularVelocity);
    // 定常荷重（ChLoad。Core バックエンド専用 - 使えば Core へ切り替わる）。
    if (b.force.x != 0.0 || b.force.y != 0.0 || b.force.z != 0.0) setVec3(e, "force", b.force);
    if (b.torque.x != 0.0 || b.torque.y != 0.0 || b.torque.z != 0.0) {
        setVec3(e, "torque", b.torque);
    }
    // 質量の分布（慣性・重心のずらし）。0 = 自動なので書かない。
    if (b.inertia.x > 0.0 || b.inertia.y > 0.0 || b.inertia.z > 0.0) {
        setVec3(e, "inertia", b.inertia);
    }
    if (b.com.x != 0.0 || b.com.y != 0.0 || b.com.z != 0.0) setVec3(e, "com", b.com);
}
void getSurfaceAttrs(const xml::Element& e, BodyDesc& b, const std::string& label,
                     Warn& warn) {
    b.surface.friction = float(e.number("friction", b.surface.friction));
    b.surface.restitution = float(e.number("restitution", b.surface.restitution));
    b.surface.rolling = float(e.number("rolling", b.surface.rolling));
    b.surface.cohesion = float(e.number("cohesion", b.surface.cohesion));
    b.surface.cohesionDist = float(e.number("cohesiondist", b.surface.cohesionDist));
    b.surface.young = float(e.number("young", b.surface.young));
    b.surface.poisson = float(e.number("poisson", b.surface.poisson));
    b.surface.velocity = getVec3(e, "surfvel", b.surface.velocity);
    // 折れ線に沿う面の速度: surfpath="x y z x y z ..."（ボディの座標、2 点以上）・surfspeed（m/s）。
    if (e.has("surfpath")) {
        std::vector<double> v(3 * 20000, 0.0);  // 2 万点まで
        const std::size_t got = e.numbers("surfpath", v.data(), v.size());
        if (got % 3 != 0) {
            warn("<body name=\"" + label + "\">: surfpath= has " + std::to_string(got) +
                 " numbers (not a multiple of 3) - the rest is dropped");
        }
        b.surface.path.clear();
        for (std::size_t i = 0; i + 2 < got; i += 3) {
            b.surface.path.push_back(Vec3d{v[i], v[i + 1], v[i + 2]});
        }
        if (b.surface.path.size() < 2) {
            warn("<body name=\"" + label + "\">: surfpath= needs two or more points (x y z x y z ...) - ignored");
            b.surface.path.clear();
        }
    }
    b.surface.pathSpeed = e.number("surfspeed", b.surface.pathSpeed);
    if (e.has("surfspeed") && b.surface.path.empty()) {
        warn("<body name=\"" + label + "\">: surfspeed= has no effect without surfpath=");
    }
    // 回転の面の速度: surfspin="wx wy wz"（度毎秒、ボディの座標）・surfcenter（ボディの座標 m）・surfradius（m、0 = 限りなし）。
    b.surface.spin = getVec3(e, "surfspin", b.surface.spin);
    b.surface.spinCenter = getVec3(e, "surfcenter", b.surface.spinCenter);
    b.surface.spinRadius = e.number("surfradius", b.surface.spinRadius);
    if ((e.has("surfcenter") || e.has("surfradius")) && !surfaceHasSpin(b.surface)) {
        warn("<body name=\"" + label + "\">: surfcenter= / surfradius= have no effect without surfspin=");
    }
    if (surfaceHasSpin(b.surface) && !b.surface.path.empty()) {
        warn("<body name=\"" + label + "\">: surfspin= is ignored while surfpath= is set");
    }
    // 摩擦モデル: frictionmodel="cone|box|scaledbox"、frictionsolve="direct|iterative|split"、
    // frictionnormal（N）、frictiondir（ボディの座標）。物理プラグインだけが効かせる。
    if (e.has("frictionmodel")) {
        const std::string m = e.attr("frictionmodel");
        if (m == "cone") b.surface.frictionModel = 1;
        else if (m == "box") b.surface.frictionModel = 2;
        else if (m == "scaledbox") b.surface.frictionModel = 3;
        else warn("<body name=\"" + label + "\">: frictionmodel=\"" + m +
                  "\" is unknown (cone / box / scaledbox) - ignored");
    }
    if (e.has("frictionsolve")) {
        const std::string m = e.attr("frictionsolve");
        if (m == "direct") b.surface.frictionSolve = 1;
        else if (m == "iterative") b.surface.frictionSolve = 2;
        else if (m == "split") b.surface.frictionSolve = 3;
        else warn("<body name=\"" + label + "\">: frictionsolve=\"" + m +
                  "\" is unknown (direct / iterative / split) - ignored");
    }
    b.surface.frictionNormal = float(e.number("frictionnormal", b.surface.frictionNormal));
    b.surface.frictionDir = getVec3(e, "frictiondir", b.surface.frictionDir);
    // 向きで違う摩擦: friction2（2 本目の軸の摩擦係数）、slipvisc / slipvisc2（1 本目 / 2 本目の軸の
    // 滑りの柔らかさ m/(N s)、接触点 1 つあたり）。物理プラグインの任意の機能。
    b.surface.friction2 = float(e.number("friction2", b.surface.friction2));
    b.surface.slipVisc = float(e.number("slipvisc", b.surface.slipVisc));
    b.surface.slipVisc2 = float(e.number("slipvisc2", b.surface.slipVisc2));
    // 接触点の間引きの細かさ（1 軸あたりの区切りの数、0 = 間引かない）。物理プラグインだけが効かせる。
    b.surface.contactReduce = e.integer("contactreduce", b.surface.contactReduce);
    if (b.surface.contactReduce < 0 || b.surface.contactReduce > 64) {
        warn("<body name=\"" + label + "\">: contactreduce=\"" + std::to_string(b.surface.contactReduce) +
             "\" is out of range (0..64) - clamped");
    }
    b.layer = e.integer("layer", b.layer);
    if (b.layer < 0 || b.layer >= kCollisionLayers) {
        warn("<body name=\"" + label + "\">: layer=\"" + std::to_string(b.layer) +
             "\" is out of range (0-" + std::to_string(kCollisionLayers - 1) +
             ") - reading as 0");
        b.layer = 0;
    }
    if (e.has("nocollide")) {
        double v[kCollisionLayers] = {0};
        const std::size_t got = e.numbers("nocollide", v, kCollisionLayers);
        b.nocollide.clear();
        for (std::size_t i = 0; i < got; ++i) {
            const int L = int(v[i]);
            if (L < 0 || L >= kCollisionLayers) {
                warn("<body name=\"" + label + "\">: nocollide layer " +
                     std::to_string(L) + " is out of range - skipped");
                continue;
            }
            b.nocollide.push_back(L);
        }
    }
    b.gravity = e.boolean("gravity", b.gravity);
    b.velocity = getVec3(e, "velocity", b.velocity);
    b.angularVelocity = getVec3(e, "angvel", b.angularVelocity);
    b.force = getVec3(e, "force", b.force);
    b.torque = getVec3(e, "torque", b.torque);
    b.inertia = getVec3(e, "inertia", b.inertia);
    b.com = getVec3(e, "com", b.com);
}

// <body> の geom 以外の子（イベント・プレハブ・車両・ソフト）。geom の
// 有無で共通。
void appendBodyChildren(xml::Element& body, const BodyDesc& b) {
    // 付いているイベントアセット（<asset> の <event> を名前で参照）。
    // Unity のコンポーネント欄と同じで、順番はインスペクタの並び順。
    for (const auto& name : b.events) {
        xml::Element ev("event");
        ev.set("name", name);
        body.append(std::move(ev));
    }
    // 車輪の部品（<wheel> <antiroll> <steering> <powertrain>。WizEngine の拡張。書式は
    // vehicle/VehicleXml.h）。
    if (b.hasVehicle || b.vehicle.hasPowertrain) vehicle::appendVehicleElements(body, b.vehicle);
    // 付いているプレハブ（<asset> の <prefab> を名前で参照）。
    if (!b.prefab.empty()) {
        xml::Element pf("prefab");
        pf.set("name", b.prefab);
        body.append(std::move(pf));
    }
    // 付いているノード＆ビーム構造（<asset> の <nodebeam> を名前で参照。WizEngine の拡張）。
    // geom が無いので、flexbody の tint の材質を塗る色はここ（rgba）に持つ。
    if (!b.nodebeam.empty()) {
        xml::Element nb("nodebeam");
        nb.set("name", b.nodebeam);
        setColor(nb, "rgba", b.color);
        body.append(std::move(nb));
    }
    // 車輪の剛体のソフトタイヤ（WizEngine の拡張。EditorTypes.h の SoftTireDesc）。形の 3 つ
    // （radius width rimradius）はいつも、他は既定値と違うときだけ書く。
    if (b.hasSoftTire) {
        const SoftTireDesc d;
        const auto& t = b.softTire.tire;
        const auto& dt = d.tire;
        xml::Element st("softtire");
        st.setNumber("radius", t.radius);
        st.setNumber("width", t.width);
        st.setNumber("rimradius", t.rimRadius);
        if (t.rimWidth != dt.rimWidth) st.setNumber("rimwidth", t.rimWidth);
        if (!isZero(b.softTire.position)) setVec3(st, "pos", b.softTire.position);
        const Vec3d& ax = b.softTire.axis;
        if (ax.x != 1.0 || ax.y != 0.0 || ax.z != 0.0) setVec3(st, "axis", ax);
        if (!b.softTire.force.empty()) st.set("force", b.softTire.force);
        if (b.softTire.lateral != d.lateral) st.setNumber("lateral", b.softTire.lateral);
        if (b.softTire.longitudinal != d.longitudinal) {
            st.setNumber("longitudinal", b.softTire.longitudinal);
        }
        if (t.segments != dt.segments) st.setInt("segments", t.segments);
        if (t.rows != dt.rows) st.setInt("rows", t.rows);
        if (t.sidewallRows != dt.sidewallRows) st.setInt("sidewall", t.sidewallRows);
        if (t.stiffness != dt.stiffness) st.setNumber("stiffness", t.stiffness);
        if (t.damping != dt.damping) st.setNumber("damping", t.damping);
        if (t.pressure != dt.pressure) st.setNumber("pressure", t.pressure);
        if (t.grip != dt.grip) st.setNumber("grip", t.grip);
        if (t.iterations != dt.iterations) st.setInt("iterations", t.iterations);
        const Color3& c = b.softTire.color;
        if (c.r != d.color.r || c.g != d.color.g || c.b != d.color.b) setColor(st, "rgba", c);
        const MaterialDesc& m = b.softTire.material;
        const MaterialDesc& dm = d.material;
        if (m.roughness != dm.roughness) st.setNumber("roughness", m.roughness, 4);
        if (m.metallic != dm.metallic) st.setNumber("metallic", m.metallic, 4);
        if (m.reflectance != dm.reflectance) st.setNumber("reflectance", m.reflectance, 4);
        if (m.clearCoat != dm.clearCoat) st.setNumber("clearcoat", m.clearCoat, 4);
        if (m.clearCoatRoughness != dm.clearCoatRoughness) {
            st.setNumber("clearcoatRoughness", m.clearCoatRoughness, 4);
        }
        if (m.emissive != dm.emissive) st.setNumber("emissive", m.emissive, 4);
        body.append(std::move(st));
    }
    // ソフトボディ（WizEngine の拡張。書式は EditorTypes.h の SoftDesc）。
    if (b.hasSoft) {
        xml::Element soft("soft");
        soft.setInt("res", b.soft.resolution);
        soft.setNumber("stiffness", b.soft.stiffness);
        soft.setNumber("damping", b.soft.damping);
        soft.setNumber("shear", b.soft.shear);
        soft.setNumber("bend", b.soft.bend);
        soft.setInt("iterations", b.soft.iterations);
        if (b.soft.isTetra()) {
            soft.set("type", "tetra");
            soft.setNumbers("vertices", b.soft.tetVertices.data(), b.soft.tetVertices.size());
            std::string ts;
            for (std::size_t i = 0; i < b.soft.tets.size(); ++i) {
                if (i) ts += ' ';
                ts += std::to_string(b.soft.tets[i]);
            }
            soft.set("tets", std::move(ts));
            soft.setNumber("young", b.soft.young);
            soft.setNumber("poisson", b.soft.poisson);
            soft.setNumber("density", b.soft.density);
            if (b.soft.dampingTime >= 0.0) soft.setNumber("dampingtime", b.soft.dampingTime);
        }
        body.append(std::move(soft));
    }
}

xml::Element bodyElement(const BodyDesc& b) {
    xml::Element body("body");
    if (!b.name.empty()) body.set("name", b.name);
    setVec3(body, "pos", b.position);
    setVec3(body, "euler", b.rotation);
    body.setBool("fixed", b.fixed);
    if (b.kinematic) body.setBool("kinematic", true);
    if (!b.release.empty()) body.set("release", b.release);
    if (!b.enabled) body.setBool("enabled", false);
    if (!b.grabbable) body.setBool("grabbable", false);
    const auto& st = b.strength;
    if (st.valid()) {
        body.set("grade", st.grade);
        body.set("stressLoad", st.load);
        body.setNumber("yieldMPa", st.yieldMPa, 15);
        body.setNumber("areaMM2", st.areaMM2, 15);
        body.setNumber("modulusMM3", st.modulusMM3, 15);
    }

    // geom の無いボディ（プレハブの部品だけ）: MJCF と同じく <geom> を書かず、
    // 質量だけ body に付ける。
    if (b.shape == ShapeKind::None) {
        body.setNumber("mass", b.mass);
        setSurfaceAttrs(body, b);  // geom が無いので body に付ける
        appendBodyChildren(body, b);
        return body;
    }

    xml::Element geom("geom");
    geom.set("type", geomTypeName(b.shape));
    if (b.shape == ShapeKind::Model && !b.mesh.empty()) {
        geom.set("mesh", b.mesh);
    }
    // MuJoCo と同じ「半分の寸法」。box は 3 つ、sphere / mesh は半径 1 つ。
    if (b.shape == ShapeKind::Box) {
        const double half[3] = {b.size.x * 0.5, b.size.y * 0.5, b.size.z * 0.5};
        geom.setNumbers("size", half, 3);
    } else {
        geom.setNumber("size", b.size.x * 0.5);
    }
    geom.setNumber("mass", b.mass);
    setColor(geom, "rgba", b.color);
    setMaterial(geom, b.material);  // 既定と違う値だけが属性になる
    // 当たり判定が見た目と違うときだけ書く（既存シーンの「見た目は glTF・
    // 当たりは球」のような組み合わせ）。
    if (b.collision != b.shape) {
        geom.set("collision", geomTypeName(b.collision));
    }
    if (b.hullParts) geom.setBool("parts", true);
    setSurfaceAttrs(geom, b);  // 物性・レイヤ・重力・初速（既定は書かない）
    body.append(std::move(geom));
    appendBodyChildren(body, b);
    return body;
}

BodyDesc bodyFromXml(const xml::Element& e,
                     const std::vector<MeshAssetDesc>& meshes, Warn& warn) {
    BodyDesc b;
    b.name = e.attr("name");
    b.position = getVec3(e, "pos", b.position);
    b.rotation = getVec3(e, "euler", b.rotation);
    b.fixed = e.boolean("fixed", b.fixed);
    b.kinematic = e.boolean("kinematic", b.kinematic);
    // 触れたら動かす（約束 v43）: release="<名前>:<名前>"（ジョイントの release と同じ書式）
    if (e.has("release")) {
        const std::string r = e.attr("release");
        const auto c = r.find(':');
        if (c == std::string::npos || c == 0 || c + 1 >= r.size() || r.find(':', c + 1) != std::string::npos)
            warn("body " + b.name + " release=\"" + r + "\" needs <name>:<name> - ignored");
        else
            b.release = r;
    }
    b.enabled = e.boolean("enabled", b.enabled);
    b.grabbable = e.boolean("grabbable", b.grabbable);
    if (e.has("grade") || e.has("stressLoad") || e.has("yieldMPa") ||
        e.has("areaMM2") || e.has("modulusMM3")) {
        StrengthDesc st{e.attr("grade"), e.attr("stressLoad"), e.number("yieldMPa", 0),
                        e.number("areaMM2", 0), e.number("modulusMM3", 0)};
        if (st.valid()) b.strength = st;
        else warn("Invalid strength settings on body " + b.name + "; evaluation disabled");
    }

    // 構造の検査。MJCF の入れ子 <body> は親からの相対姿勢なので、姿勢を
    // 合成せずに取り込むと物が別の場所に出る - 黙って捨てず、必ず伝える。
    const std::string label =
        b.name.empty() ? std::string("(unnamed)") : b.name;
    if (b.kinematic && b.fixed) {
        warn("<body name=\"" + label + "\">: kinematic and fixed - kinematic wins");
        b.fixed = false;
    }
    std::size_t geoms = 0;
    bool legacyVehicle = false;
    for (const auto& c : e.children()) {
        if (c.name() == "geom") {
            ++geoms;
        } else if (c.name() == "event") {
            // 付けるイベントアセットの名前。実在するかは呼び出し側
            // （fromXml）がアセット一覧と突き合わせて確かめる。
            const std::string name = sanitizeEventName(c.attr("name"));
            if (name.empty()) {
                warn("<body name=\"" + label +
                     "\">: <event> needs name=\"<asset name>\" - ignored");
            } else if (std::find(b.events.begin(), b.events.end(), name) !=
                       b.events.end()) {
                warn("<body name=\"" + label + "\">: <event name=\"" + name +
                     "\"> is attached twice - ignored");
            } else {
                b.events.push_back(name);
            }
        } else if (c.name() == "prefab") {
            // 付けるプレハブの名前。実在するかは fromXml が一覧と突き合わせる。
            const std::string name = sanitizeEventName(c.attr("name"));
            if (name.empty()) {
                warn("<body name=\"" + label + "\">: <prefab> needs name=\"...\" - ignored");
            } else if (!b.prefab.empty()) {
                warn("<body name=\"" + label + "\">: extra <prefab> elements are ignored");
            } else {
                b.prefab = name;
            }
        } else if (c.name() == "wheel" || c.name() == "antiroll" || c.name() == "steering" ||
                   c.name() == "powertrain") {
            // 車輪の部品はループの後でまとめて読む（vehicleFromBody）。
        } else if (c.name() == "vehicle") {
            // 以前の書式（<axle> = 左右 2 輪の並び）。部品へ直して読む。2 個目以降は警告して
            // 無視（1 体に 1 台）。
            if (legacyVehicle) {
                warn("<body name=\"" + label + "\">: extra <vehicle> elements are ignored");
            } else {
                // 警告の上限は文書全体で 1 つ（子の Warn は親の一覧へ流す）。
                Warn vw(warn, "<body name=\"" + label + "\"> ");
                vw("<vehicle> is the old format - read as <wheel> / <antiroll> / <steering> / "
                   "<powertrain> parts (saving writes them; old prefab sockets "
                   "\"wheel:<axle>:<L|R>\" still work)");
                b.vehicle = vehicle::vehicleFromLegacyXml(c, vw);
                legacyVehicle = true;
            }
        } else if (c.name() == "nodebeam") {
            // ノード＆ビーム構造の参照。2 個目以降は警告して無視（1 体に 1 つ）。
            const std::string name = sanitizeEventName(c.attr("name"));
            if (name.empty()) {
                warn("<body name=\"" + label + "\">: <nodebeam> needs name=\"...\" - ignored");
            } else if (!b.nodebeam.empty()) {
                warn("<body name=\"" + label + "\">: extra <nodebeam> elements are ignored");
            } else {
                b.nodebeam = name;
                b.color = getColor(c, "rgba", b.color);
            }
        } else if (c.name() == "softcar") {
            // 旧書式のソフトボディ車（以前はエンジンに組み込みの機能だった）。同梱の雛形
            // 資産 nodebeams/softcar.xml を参照する形に読み替える（寸法などの属性は使わない。
            // 雛形の中身はエディタの「🕸 構造を編集」か 📄 XML で直す）。参照の宣言は文書の
            // 終わりで足す（「ノード＆ビーム構造の参照」の項）。
            if (b.nodebeam.empty()) {
                b.nodebeam = "softcar";
                b.color = getColor(c, "rgba", b.color);
                bool custom = false;
                for (const auto& kv : c.attributes()) custom = custom || kv.first != "rgba";
                warn("<body name=\"" + label +
                     "\">: <softcar> is replaced by the template node-and-beam asset "
                     "nodebeams/softcar.xml (<nodebeam name=\"softcar\"/>)" +
                     std::string(custom ? " - its other attributes are ignored" : ""));
            }
        } else if (c.name() == "softtire") {
            // 車輪の剛体のソフトタイヤ。属性は全部既定値付き。
            if (b.hasSoftTire) {
                warn("<body name=\"" + label + "\">: extra <softtire> elements are ignored");
            } else {
                b.hasSoftTire = true;
                SoftTireDesc& st = b.softTire;
                auto& t = st.tire;
                t.radius = c.number("radius", t.radius);
                t.width = c.number("width", t.width);
                t.rimRadius = c.number("rimradius", t.rimRadius);
                t.rimWidth = c.number("rimwidth", t.rimWidth);
                t.segments = c.integer("segments", t.segments);
                t.rows = c.integer("rows", t.rows);
                t.sidewallRows = c.integer("sidewall", t.sidewallRows);
                t.stiffness = c.number("stiffness", t.stiffness);
                t.damping = c.number("damping", t.damping);
                t.pressure = c.number("pressure", t.pressure);
                t.grip = c.number("grip", t.grip);
                t.iterations = c.integer("iterations", t.iterations);
                st.position = getVec3(c, "pos", st.position);
                st.axis = getVec3(c, "axis", st.axis);
                st.force = c.attr("force");
                st.lateral = c.number("lateral", st.lateral);
                st.longitudinal = c.number("longitudinal", st.longitudinal);
                if (sanitizePortName(st.force) != st.force) {
                    warn("<body name=\"" + label + "\">: <softtire force=\"" + st.force +
                         "\"> has characters other than letters, digits and _ : . - - removed");
                }
                st.color = getColor(c, "rgba", st.color);
                st.material = getMaterial(c, st.material);
                if (!(t.rimRadius > 0.0 && t.rimRadius < t.radius)) {
                    warn("<body name=\"" + label + "\">: <softtire rimradius> must be between 0 "
                         "and radius - 65 % of radius is used");
                    t.rimRadius = 0.0;
                }
            }
        } else if (c.name() == "soft") {
            // ソフトボディ。属性は全部既定値付き（<soft/> だけでも有効になる）。
            if (b.hasSoft) {
                warn("<body name=\"" + label +
                     "\">: extra <soft> elements are ignored");
            } else {
                b.hasSoft = true;
                b.soft.resolution = c.integer("res", b.soft.resolution);
                b.soft.stiffness = c.number("stiffness", b.soft.stiffness);
                b.soft.damping = c.number("damping", b.soft.damping);
                b.soft.shear = c.number("shear", b.soft.shear);
                b.soft.bend = c.number("bend", b.soft.bend);
                b.soft.iterations = c.integer("iterations", b.soft.iterations);
                // 四面体（v46）: vertices = 3 個で 1 点（ボディのローカル）、tets = 4 個で 1 つの頂点番号。
                if (c.attr("type") == "tetra") {
                    std::istringstream vs(c.attr("vertices"));
                    for (double x; vs >> x;) b.soft.tetVertices.push_back(x);
                    std::istringstream ts(c.attr("tets"));
                    for (int k; ts >> k;) b.soft.tets.push_back(k);
                    b.soft.young = c.number("young", b.soft.young);
                    b.soft.poisson = c.number("poisson", b.soft.poisson);
                    b.soft.density = c.number("density", b.soft.density);
                    b.soft.dampingTime = c.number("dampingtime", b.soft.dampingTime);
                    const std::size_t want = b.soft.tets.size() / 4;
                    if (b.soft.tets.empty() || b.soft.tetVertices.size() < 12) {
                        warn("<body name=\"" + label +
                             "\">: <soft type=\"tetra\"> needs vertices and tets - lattice is used");
                        b.soft.tets.clear();
                        b.soft.tetVertices.clear();
                    } else if (clampSoft(b.soft).tets.size() / 4 != want) {
                        warn("<body name=\"" + label +
                             "\">: <soft type=\"tetra\"> has tets with bad vertex numbers - dropped");
                    }
                }
                const SoftDesc clamped = clampSoft(b.soft);
                if (clamped.resolution != b.soft.resolution) {
                    warn("<body name=\"" + label + "\">: <soft res=\"" +
                         std::to_string(b.soft.resolution) +
                         "\"> is out of range (2-8) - clamped");
                }
                b.soft = clamped;
            }
        } else if (c.name() == "body") {
            warn("<body name=\"" + label + "\">: nested <body> is not "
                 "supported - ignored (place bodies directly under "
                 "worldbody)");
        } else {
            warn("<body name=\"" + label + "\">: unsupported <" + c.name() +
                 "> - ignored");
        }
    }
    {
        Warn vw(warn, "<body name=\"" + label + "\"> ");
        vehicle::VehicleDesc parts;
        if (vehicle::vehicleFromBody(e, parts, vw)) {
            if (legacyVehicle) {
                vw("has both <vehicle> and <wheel> / <powertrain> parts - the parts are used");
            }
            b.vehicle = parts;
        }
        b.hasVehicle = !b.vehicle.wheels.empty();
    }
    if (geoms > 1) {
        warn("<body name=\"" + label +
             "\">: extra <geom> elements are ignored (one shape per body)");
    }

    // ソフトボディは箱か球の格子（メッシュ形状は箱として扱う）。
    // ここで警告し、下の geom 読み込みが済んでから倒す（mesh の警告と
    // 二重に出さないため、形の判定は最後に行う）。
    const bool softBody = b.hasSoft;

    // MJCF は 1 つの body に複数 geom を書けるが、こちらの剛体は 1 形状。
    // 先頭の geom だけを見る。
    if (const xml::Element* g = e.first("geom")) {
        if (g->has("type") &&
            unknownName(geomTypeFromName, g->attr("type"), ShapeKind::Box,
                        ShapeKind::Sphere)) {
            warn("<body name=\"" + label + "\">: geom type=\"" +
                 g->attr("type") + "\" is unknown - reading as box");
        }
        b.shape = geomTypeFromName(g->attr("type", "box"), b.shape);
        if (g->has("collision") &&
            unknownName(geomTypeFromName, g->attr("collision"), ShapeKind::Box,
                        ShapeKind::Sphere)) {
            warn("<body name=\"" + label + "\">: collision=\"" +
                 g->attr("collision") +
                 "\" is unknown - using the visual shape");
        }
        b.collision = geomTypeFromName(g->attr("collision"), b.shape);
        b.material = getMaterial(*g, b.material);
        // mesh geom はアセット参照が要る。無い・見つからないは球へ倒す
        // （読める文書は必ず描ける、を保つ。旧 JSON 由来の「名無しの model」
        // も createObject 側で同じ倒し方をする）。
        b.mesh = g->attr("mesh");
        if (b.shape == ShapeKind::Model) {
            bool found = false;
            for (const auto& m : meshes) {
                if (m.name == b.mesh) { found = true; break; }
            }
            if (b.mesh.empty()) {
                warn("<body name=\"" + label + "\">: geom type=\"mesh\" "
                     "needs mesh=\"<asset name>\" - reading as a sphere");
            } else if (!found) {
                warn("<body name=\"" + label + "\">: mesh=\"" + b.mesh +
                     "\" is not declared in <asset> - reading as a sphere");
            }
            if (b.mesh.empty() || !found) {
                b.shape = ShapeKind::Sphere;
                b.mesh.clear();
                if (b.collision == ShapeKind::Model) {
                    b.collision = ShapeKind::Sphere;
                }
            }
        }
        if (b.shape == ShapeKind::Box) {
            double half[3] = {b.size.x * 0.5, b.size.y * 0.5, b.size.z * 0.5};
            const std::size_t got = g->numbers("size", half, 3);
            if (got == 1) half[1] = half[2] = half[0];  // 立方体の省略記法
            b.size = Vec3d{half[0] * 2.0, half[1] * 2.0, half[2] * 2.0};
        } else {
            const double d = g->number("size", b.size.x * 0.5) * 2.0;
            b.size = Vec3d{d, d, d};
        }
        b.mass = g->number("mass", b.mass);
        b.color = getColor(*g, "rgba", b.color);
        getSurfaceAttrs(*g, b, label, warn);
        // 当たり判定なしはメッシュ形状にだけ書ける（箱 / 球は形そのものが当たり）。
        if (b.collision == ShapeKind::None && b.shape != ShapeKind::Model) {
            warn("<body name=\"" + label +
                 "\">: collision=\"none\" needs geom type=\"mesh\" - using "
                 "the visual shape");
            b.collision = b.shape;
        }
        // 三角メッシュの当たり判定はメッシュ形状にだけ付く。
        if (b.collision == ShapeKind::Trimesh && b.shape != ShapeKind::Model) {
            warn("<body name=\"" + label +
                 "\">: collision=\"trimesh\" needs geom type=\"mesh\" - using "
                 "the visual shape");
            b.collision = b.shape;
        }
        // 凸包の部品（凸分解した形、約束 v21）はモデルの凸包の当たり判定にだけ付く。
        b.hullParts = g->boolean("parts", false);
        if (b.hullParts && (b.shape != ShapeKind::Model || b.collision != ShapeKind::Model)) {
            warn("<body name=\"" + label +
                 "\">: parts=\"true\" needs geom type=\"mesh\" with the convex-hull "
                 "collision - ignored");
            b.hullParts = false;
        }
    } else {
        // geom の無い body = 部品（プレハブ）だけのフレーム。見た目も当たり
        // 判定も部品が持つので、プレハブが無ければ何も見えない - 伝える。
        b.shape = ShapeKind::None;
        b.collision = ShapeKind::None;
        b.mass = e.number("mass", b.mass);
        getSurfaceAttrs(e, b, label, warn);
        if (b.prefab.empty() && b.nodebeam.empty()) {
            warn("<body name=\"" + label +
                 "\"> has no <geom> and no <prefab> - an invisible frame");
        }
    }
    if (!b.nodebeam.empty() && geoms > 0) {
        warn("<body name=\"" + label +
             "\">: a <nodebeam> body has no <geom> (the object is its nodes and beams) - "
             "the geom is ignored");
    }
    if (!b.nodebeam.empty() && (b.hasVehicle || b.hasSoft)) {
        warn("<body name=\"" + label +
             "\">: <nodebeam> cannot be combined with <wheel> or <soft> - they are ignored");
    }
    if (softBody && b.nodebeam.empty() &&
        (b.shape == ShapeKind::Model || b.shape == ShapeKind::None)) {
        warn("<body name=\"" + label +
             "\">: <soft> needs a box or sphere geom - drawn as a soft box of "
             "its size");
        b.shape = ShapeKind::Box;
        b.collision = ShapeKind::Box;
        b.mesh.clear();
    }
    return clampBody(b);
}

xml::Element lightElement(const LightDesc& l) {
    xml::Element e("light");
    if (!l.name.empty()) e.set("name", l.name);
    e.set("type", lightTypeName(l.kind));
    setVec3(e, "pos", l.position);
    // 向きはオイラー角（度）。ゼロ = 真下 (0,-1,0) を向く、が全体の約束。
    setVec3(e, "euler", l.rotation);
    setColor(e, "diffuse", l.color);
    e.setNumber("intensity", l.intensity);
    e.setNumber("falloff", l.falloff);
    e.setNumber("inner", l.spotInnerDeg);
    e.setNumber("cutoff", l.spotOuterDeg);  // MuJoCo の cutoff = 円錐の外側
    e.setBool("castshadow", l.shadows);
    return e;
}

LightDesc lightFromXml(const xml::Element& e, Warn& warn) {
    LightDesc l;
    l.name = e.attr("name");
    if (e.has("type") &&
        unknownName(lightKindFromName, e.attr("type"), LightKind::Sun,
                    LightKind::Point)) {
        warn("<light> type=\"" + e.attr("type") +
             "\" is unknown - reading as point");
    }
    // directional="true" 表記（MJCF）も受ける。
    l.kind = lightKindFromName(e.attr("type", "point"), l.kind);
    if (e.boolean("directional", false)) l.kind = LightKind::Sun;
    l.position = getVec3(e, "pos", l.position);
    l.rotation = getVec3(e, "euler", l.rotation);
    l.color = getColor(e, "diffuse", l.color);
    l.intensity = e.number("intensity", l.intensity);
    l.falloff = e.number("falloff", l.falloff);
    l.spotInnerDeg = e.number("inner", l.spotInnerDeg);
    l.spotOuterDeg = e.number("cutoff", l.spotOuterDeg);
    l.shadows = e.boolean("castshadow", l.shadows);
    return clampLight(l);
}

xml::Element cameraElement(const CameraPose& c, std::size_t slot,
                           const std::vector<BodyDesc>& bodies) {
    xml::Element e("camera");
    e.set("name", "cam" + std::to_string(slot));
    if (c.xr) {
        // XR カメラ（一人称のリグ。xr/XrTypes.h の冒頭が属性の一覧）。オービットの値は
        // 使わないので書かない。既定値と同じ属性は書かない。
        e.set("type", "xr");
        if (c.xrBody >= 0) e.set("body", bodyRefText(bodies, c.xrBody));
        setVec3(e, "pos", c.xrPos);
        e.setNumber("yaw", c.xrYaw, 6);
        const xr::RigDesc d;
        const xr::RigDesc& r = c.rig;
        if (r.eyeHeight != d.eyeHeight) e.setNumber("height", r.eyeHeight);
        if (r.locomotion != d.locomotion) e.set("locomotion", xr::locomotionName(r.locomotion));
        if (r.moveFrame != d.moveFrame) e.set("move", xr::moveFrameName(r.moveFrame));
        if (r.speed != d.speed) e.setNumber("speed", r.speed);
        if (r.runFactor != d.runFactor) e.setNumber("run", r.runFactor);
        if (r.turn != d.turn) e.set("turn", xr::turnModeName(r.turn));
        if (r.snapDeg != d.snapDeg) e.setNumber("snap", r.snapDeg);
        if (r.turnSpeedDeg != d.turnSpeedDeg) e.setNumber("turnspeed", r.turnSpeedDeg);
        if (r.stepHeight != d.stepHeight) e.setNumber("step", r.stepHeight);
        if (r.radius != d.radius) e.setNumber("radius", r.radius);
        e.setBool("active", c.active);
        return e;
    }
    setVec3(e, "target", c.target);
    // オービット表現のまま持つ（実体の CameraObject と同じ）。角度は度。
    // 角度は 6 桁で十分（0.000001 度 = 2e-8 ラジアン）。既定の 10 桁だと
    // ラジアンからの変換で出た端数がそのまま並んで読みにくい。
    e.setNumber("azimuth", toDegrees(c.azimuth), 6);
    e.setNumber("elevation", toDegrees(c.elevation), 6);
    e.setNumber("radius", c.radius);
    e.setBool("active", c.active);
    return e;
}

CameraPose cameraFromXml(const xml::Element& e, const std::vector<BodyDesc>& bodies,
                         Warn& warn) {
    CameraPose c;
    const std::string type = e.attr("type", "orbit");
    if (type == "xr") {
        c.xr = true;
        const std::string label = "<camera name=\"" + e.attr("name") + "\" type=\"xr\">";
        c.xrBody = bodyRefIndex(bodies, e.attr("body", "world"), (label + " body").c_str(), warn);
        c.xrPos = getVec3(e, "pos", c.xrPos);
        c.xrYaw = e.number("yaw", c.xrYaw);
        if (!std::isfinite(c.xrYaw)) c.xrYaw = 180.0;
        xr::RigDesc& r = c.rig;
        r.eyeHeight = e.number("height", r.eyeHeight);
        r.speed = e.number("speed", r.speed);
        r.runFactor = e.number("run", r.runFactor);
        r.snapDeg = e.number("snap", r.snapDeg);
        r.turnSpeedDeg = e.number("turnspeed", r.turnSpeedDeg);
        r.stepHeight = e.number("step", r.stepHeight);
        r.radius = e.number("radius", r.radius);
        if (e.has("locomotion") && !xr::parseLocomotion(e.attr("locomotion"), r.locomotion)) {
            warn(label + ": unknown locomotion=\"" + e.attr("locomotion") +
                 "\" (walk | fly) - using walk");
        }
        if (e.has("move") && !xr::parseMoveFrame(e.attr("move"), r.moveFrame)) {
            warn(label + ": unknown move=\"" + e.attr("move") + "\" (head | body) - using head");
        }
        if (e.has("turn") && !xr::parseTurnMode(e.attr("turn"), r.turn)) {
            warn(label + ": unknown turn=\"" + e.attr("turn") + "\" (snap | smooth) - using snap");
        }
        // オービットの属性を書いても使わない（打ち間違いで type を付けた、を知らせる。
        // radius は XR では体の半径なので数えない）。
        for (const char* k : {"target", "azimuth", "elevation"}) {
            if (e.has(k)) {
                warn(label + ": " + k + " is ignored for an XR camera (use pos / yaw)");
            }
        }
        c.rig = xr::clampRig(r);
        c.active = e.boolean("active", c.active);
        return c;
    }
    if (type != "orbit") {
        warn("<camera name=\"" + e.attr("name") + "\">: unknown type=\"" + type +
             "\" (orbit | xr) - reading as orbit");
    }
    c.target = getVec3(e, "target", c.target);
    c.azimuth = toRadians(e.number("azimuth", toDegrees(c.azimuth)));
    c.elevation = toRadians(e.number("elevation", toDegrees(c.elevation)));
    c.radius = e.number("radius", c.radius);
    c.active = e.boolean("active", c.active);
    return c;
}

xml::Element jointElement(const JointDesc& j,
                          const std::vector<BodyDesc>& bodies) {
    xml::Element e("joint");
    if (!j.name.empty()) e.set("name", j.name);
    e.set("type", jointTypeName(j.kind));
    e.set("body1", bodyRefText(bodies, j.bodyA));
    e.set("body2", bodyRefText(bodies, j.bodyB));
    setVec3(e, "anchor", j.anchor);
    setVec3(e, "axis", j.axis);
    if (j.kind == JointKind::Distance || j.kind == JointKind::Spring ||
        j.kind == JointKind::Rope) {
        e.setNumber("distance", j.distance);
    }
    // 以下は使うときだけ書く（既定と同じ値は書かない）。
    if (j.limited) {
        const double range[2] = {j.limitLo, j.limitHi};
        e.setNumbers("range", range, 2);  // MJCF の joint range
    }
    if (j.motor != MotorMode::None) {
        e.set("motor", motorTypeName(j.motor));
        if (j.kind == JointKind::Universal) {
            const double t[2] = {j.motorTarget, j.motorTarget2};
            e.setNumbers("target", t, 2);  // 十字軸の 1 本目・2 本目
        } else {
            e.setNumber("target", j.motorTarget);
        }
        if (j.motorMaxForce >= 0.0) e.setNumber("maxforce", j.motorMaxForce);
        if (j.motorCompliance >= 0.0) e.setNumber("motorcompliance", j.motorCompliance);
    }
    if (j.solve >= 1 && j.solve <= 3) {
        static const char* const kSolveNames[] = {"", "direct", "iterative", "both"};
        e.set("solve", kSolveNames[j.solve]);
    }
    if (j.stiffness != 0.0) e.setNumber("stiffness", j.stiffness);
    if (j.damping != 0.0) e.setNumber("damping", j.damping);
    if (j.kind == JointKind::Bushing) {
        if (j.rotStiffness != 0.0) e.setNumber("rotstiffness", j.rotStiffness);
        if (j.rotDamping != 0.0) e.setNumber("rotdamping", j.rotDamping);
    }
    if (j.breakForce != 0.0) e.setNumber("breakforce", j.breakForce);
    if (j.breakLateral) e.set("breakmode", "lateral");
    if (!j.enabled) e.setBool("enabled", false);
    if (j.capture) e.setBool("capture", true);
    if (!j.release.empty()) e.set("release", j.release);
    if (j.linCompliance >= 0.0 || j.rotCompliance >= 0.0) {
        const double c[2] = {j.linCompliance, j.rotCompliance};
        e.setNumbers("compliance", c, 2);  // 片方だけ負（= 既定）もそのまま書く
    }
    if (j.linComplianceAxial >= 0.0 || j.rotComplianceAxial >= 0.0) {
        const double c[2] = {j.linComplianceAxial, j.rotComplianceAxial};
        e.setNumbers("axiscompliance", c, 2);  // 片方だけ負（= compliance と同じ）もそのまま書く
    }
    if (j.complianceDamping >= 0.0) e.setNumber("compliancedamping", j.complianceDamping);
    if (j.linSlack >= 0.0 || j.rotSlack >= 0.0) {
        const double sl[2] = {j.linSlack, j.rotSlack};
        e.setNumbers("slack", sl, 2);  // 片方だけ負（= 遊びなし）もそのまま書く
    }
    if (j.kind == JointKind::Spherical && (j.coneAngle1 > 0.0 || j.coneAngle2 > 0.0)) {
        const double cn[2] = {j.coneAngle1, j.coneAngle2};
        e.setNumbers("cone", cn, 2);  // フレームの X へ・Y へ倒れる向きの半角（度）
    }
    if (j.friction > 0.0) e.setNumber("friction", j.friction);
    if (j.coneFriction > 0.0) e.setNumber("conefriction", j.coneFriction);
    if (j.kind == JointKind::Gear) {
        e.setNumber("ratio", j.ratio);
        if (j.epicyclic) e.setBool("epicyclic", true);
        const bool hasA2 = j.anchor2.x != 0.0 || j.anchor2.y != 0.0 || j.anchor2.z != 0.0;
        const bool hasX2 = j.axis2.x != 0.0 || j.axis2.y != 0.0 || j.axis2.z != 0.0;
        if (hasA2) setVec3(e, "anchor2", j.anchor2);
        if (hasX2) setVec3(e, "axis2", j.axis2);
    }
    if (j.kind == JointKind::Distance &&
        (j.anchor2.x != 0.0 || j.anchor2.y != 0.0 || j.anchor2.z != 0.0)) {
        setVec3(e, "anchor2", j.anchor2);  // 距離の 2 つ目の端点（b の上の点）
    }
    if (j.kind == JointKind::Screw) e.setNumber("pitch", j.pitch);
    if (j.kind == JointKind::Spline || j.kind == JointKind::Rope) {
        std::vector<double> v;
        v.reserve(j.points.size() * 3);
        for (const auto& p : j.points) {
            v.push_back(p.x);
            v.push_back(p.y);
            v.push_back(p.z);
        }
        if (!v.empty()) e.setNumbers("points", v.data(), v.size());
        if (j.tension != 0.0) e.setNumber("tension", j.tension);
        if (j.twistLocked) e.set("twist", "lock");
        if (j.kind == JointKind::Rope && !j.via.empty()) {
            std::string t;
            for (std::size_t i = 0; i < j.via.size(); ++i) {
                if (i) t += ' ';
                t += j.via[i] == 1 ? "body1" : j.via[i] == 2 ? "body2" : "world";
            }
            e.set("via", t);
        }
    }
    return e;
}

JointDesc jointFromXml(const xml::Element& e,
                       const std::vector<BodyDesc>& bodies, Warn& warn) {
    JointDesc j;
    j.name = e.attr("name");
    const std::string label =
        j.name.empty() ? std::string("<joint>")
                       : "<joint name=\"" + j.name + "\">";
    if (e.has("type") &&
        unknownName(jointTypeFromName, e.attr("type"), JointKind::Fixed,
                    JointKind::Revolute)) {
        warn(label + " type=\"" + e.attr("type") +
             "\" is unknown - reading as hinge");
    }
    j.kind = jointTypeFromName(e.attr("type", "hinge"), j.kind);
    j.bodyA = bodyRefIndex(bodies, e.attr("body1", "world"), "body1", warn);
    j.bodyB = bodyRefIndex(bodies, e.attr("body2", "world"), "body2", warn);
    j.anchor = getVec3(e, "anchor", j.anchor);
    j.axis = getVec3(e, "axis", j.axis);
    // 零ベクトルの軸は正規化できず、Chrono に渡る前にここで止める
    // （hinge / slide は軸が意味を持つ。他の種類でも害は無い）。
    const double len2 =
        j.axis.x * j.axis.x + j.axis.y * j.axis.y + j.axis.z * j.axis.z;
    if (len2 < 1e-12) {
        warn(label + " has a zero-length axis - using 0 1 0");
        j.axis = Vec3d{0.0, 1.0, 0.0};
    }
    j.distance = e.number("distance", j.distance);
    // 可動範囲（書いてあれば有効）。
    if (e.has("range")) {
        double range[2] = {j.limitLo, j.limitHi};
        const std::size_t got = e.numbers("range", range, 2);
        if (got == 2) {
            j.limited = true;
            j.limitLo = range[0];
            j.limitHi = range[1];
        } else {
            warn(label + " range=\"" + e.attr("range") +
                 "\" needs two numbers (lo hi) - ignored");
        }
        const bool limitable = j.kind == JointKind::Revolute ||
                               j.kind == JointKind::Prismatic ||
                               j.kind == JointKind::Cylindrical ||
                               j.kind == JointKind::Universal ||
                               j.kind == JointKind::SlideUniversal ||
                               j.kind == JointKind::Spherical ||  // ねじれの範囲
                               j.kind == JointKind::Distance ||
                               j.kind == JointKind::Spline ||  // 曲線の端から外へ出られる長さ
                               j.kind == JointKind::Screw;     // 軸方向の位置 m（約束 v54）
        if (j.limited && !limitable) {
            warn(label + " range= only applies to hinge / slide / cylindrical / "
                 "universal / slideuniversal / ball / distance / spline / screw - ignored");
            j.limited = false;
        }
    }
    // モータ（hinge / slide、universal は speed / position だけ）。
    if (e.has("motor")) {
        const std::string m = e.attr("motor");
        if (unknownName(motorModeFromName, m, MotorMode::None, MotorMode::Speed)) {
            warn(label + " motor=\"" + m +
                 "\" is unknown (speed / position / force) - ignored");
        }
        j.motor = motorModeFromName(m, MotorMode::None);
        if (j.motor != MotorMode::None && j.kind != JointKind::Revolute &&
            j.kind != JointKind::Prismatic && j.kind != JointKind::Universal &&
            j.kind != JointKind::Spline && j.kind != JointKind::Screw) {
            warn(label + " motor= only applies to hinge / slide / universal / spline / screw - "
                 "ignored");
            j.motor = MotorMode::None;
        }
        if (j.motor != MotorMode::None && j.motor != MotorMode::Speed &&
            (j.kind == JointKind::Spline || j.kind == JointKind::Screw)) {
            // ねじ（約束 v54）は回転の速さ deg/s とトルクの上限だけ。
            warn(label + (j.kind == JointKind::Spline ? " spline" : " screw") +
                 " takes only motor=\"speed\" - ignored");
            j.motor = MotorMode::None;
        }
        if (j.motor == MotorMode::Force && j.kind == JointKind::Universal) {
            warn(label + " motor=\"force\" does not apply to universal (speed / position) - "
                 "ignored");
            j.motor = MotorMode::None;
        }
        // モータと range の併用は文書に残してバックエンドへ渡す。併用できるかは
        // バックエンドしだい（Chrono のモータは拘束ごと置き換わるので範囲を持てず、
        // 物理の側で警告して範囲を捨てる。外部の物理プラグインは両方を掛けられる）。
    }
    if (j.kind == JointKind::Universal && e.has("target")) {
        // 自在継手: target="1 本目 2 本目"（十字軸 = フレームの X・Y、deg/s または deg）。
        // 1 つだけなら 2 本とも同じ値。
        double t[2] = {j.motorTarget, j.motorTarget2};
        const std::size_t got = e.numbers("target", t, 2);
        if (got == 0) {
            warn(label + " target=\"" + e.attr("target") + "\" needs one or two numbers - ignored");
        } else {
            j.motorTarget = t[0];
            j.motorTarget2 = got >= 2 ? t[1] : t[0];
        }
    } else {
        j.motorTarget = e.number("target", j.motorTarget);
    }
    // モータの力の上限（回転は N·m、直動は N）。負 = 上限なし。
    j.motorMaxForce = e.number("maxforce", j.motorMaxForce);
    if (e.has("maxforce") && j.motor != MotorMode::Speed && j.motor != MotorMode::Position) {
        warn(label + " maxforce= only applies to motor=\"speed\" / \"position\" - ignored");
        j.motorMaxForce = -1.0;
    }
    // モータの柔らかさ（目標からのずれ / 力）。負 = エンジンの既定。
    j.motorCompliance = e.number("motorcompliance", j.motorCompliance);
    if (e.has("motorcompliance") && j.motor != MotorMode::Speed &&
        j.motor != MotorMode::Position) {
        warn(label + " motorcompliance= only applies to motor=\"speed\" / \"position\" - ignored");
        j.motorCompliance = -1.0;
    }
    // ジョイントの解き方の希望（外部の物理プラグインへ渡す。組み込みの物理は使わない）
    if (e.has("solve")) {
        const std::string s = e.attr("solve");
        if (s == "direct") j.solve = 1;
        else if (s == "iterative") j.solve = 2;
        else if (s == "both") j.solve = 3;
        else if (s == "default" || s.empty()) j.solve = 0;
        else warn(label + " solve=\"" + s + "\" is not direct / iterative / both - ignored");
    }
    j.stiffness = e.number("stiffness", j.stiffness);
    j.damping = e.number("damping", j.damping);
    j.rotStiffness = e.number("rotstiffness", j.rotStiffness);
    j.rotDamping = e.number("rotdamping", j.rotDamping);
    if (j.kind == JointKind::Bushing && j.stiffness <= 0.0 && j.rotStiffness <= 0.0) {
        warn(label + " is a bushing with no stiffness= / rotstiffness= - it will "
             "not hold anything");
    }
    j.breakForce = e.number("breakforce", j.breakForce);
    j.enabled = e.boolean("enabled", j.enabled);
    // 戻したときに今の姿勢でつなぎ直す（約束 v44）: capture="true"
    j.capture = e.boolean("capture", j.capture);
    // 触れたら外す（約束 v42）: release="<名前>:<名前>"
    if (e.has("release")) {
        const std::string r = e.attr("release");
        const auto c = r.find(':');
        if (c == std::string::npos || c == 0 || c + 1 >= r.size() || r.find(':', c + 1) != std::string::npos)
            warn(label + " release=\"" + r + "\" needs <name>:<name> - ignored");
        else
            j.release = r;
    }
    // 曲線に沿うジョイント: points="x y z x y z ..."（ワールド座標、2 点以上）・tension・twist。
    // 縄（rope）も points を使い、via="world body1 body2 .." で点ごとの持ち主を書く。
    if (j.kind == JointKind::Rope) {
        std::vector<double> v(3 * 20000, 0.0);
        const std::size_t got = e.numbers("points", v.data(), v.size());
        if (got % 3 != 0) {
            warn(label + " points= has " + std::to_string(got) +
                 " numbers (not a multiple of 3) - the rest is dropped");
        }
        for (std::size_t i = 0; i + 2 < got; i += 3) {
            j.points.push_back(Vec3d{v[i], v[i + 1], v[i + 2]});
        }
        if (j.points.size() < 2) {
            warn(label + " rope needs points= with two or more points (x y z x y z ...)");
        }
        // via: 空白で区切った world / body1 / body2（点と同じ数。足りない点は world）。
        const std::string via = e.attr("via", "");
        std::size_t pos = 0;
        while (pos < via.size()) {
            const std::size_t s = via.find_first_not_of(" \t\r\n,", pos);
            if (s == std::string::npos) break;
            std::size_t t = via.find_first_of(" \t\r\n,", s);
            if (t == std::string::npos) t = via.size();
            const std::string w = via.substr(s, t - s);
            if (w == "body1") j.via.push_back(1);
            else if (w == "body2") j.via.push_back(2);
            else {
                if (w != "world") warn(label + " via=\"" + w + "\" is unknown (world / body1 / body2) - using world");
                j.via.push_back(0);
            }
            pos = t;
        }
        if (j.via.size() != j.points.size()) {
            warn(label + " via= has " + std::to_string(j.via.size()) + " entries for " +
                 std::to_string(j.points.size()) + " points - missing ones are world");
        }
        j.via.resize(j.points.size(), 0);
        if (e.has("twist") || e.has("tension")) warn(label + " twist= / tension= only apply to spline - ignored");
    } else if (e.has("via")) {
        warn(label + " via= only applies to rope - ignored");
    }
    if (j.kind == JointKind::Spline) {
        std::vector<double> v(3 * 20000, 0.0);  // 2 万点まで
        const std::size_t got = e.numbers("points", v.data(), v.size());
        if (got % 3 != 0) {
            warn(label + " points= has " + std::to_string(got) +
                 " numbers (not a multiple of 3) - the rest is dropped");
        }
        for (std::size_t i = 0; i + 2 < got; i += 3) {
            j.points.push_back(Vec3d{v[i], v[i + 1], v[i + 2]});
        }
        if (j.points.size() < 2) {
            warn(label + " spline needs points= with two or more points (x y z x y z ...)");
        }
        j.tension = e.number("tension", j.tension);
        const std::string tw = e.attr("twist", "free");
        if (tw != "free" && tw != "lock") {
            warn(label + " twist=\"" + tw + "\" is unknown (free / lock) - using free");
        }
        j.twistLocked = tw == "lock";
    } else if (j.kind != JointKind::Rope && (e.has("points") || e.has("twist"))) {
        warn(label + " points= / twist= only apply to spline / rope - ignored");
    }
    // 破断の判定の仕方: breakmode="total"（反力の大きさ全体、既定）/ "lateral"
    // （軸方向の成分を除いた大きさ）。
    if (e.has("breakmode")) {
        const std::string m = e.attr("breakmode");
        if (m == "lateral") {
            j.breakLateral = true;
        } else if (m == "total") {
            j.breakLateral = false;
        } else {
            warn(label + " breakmode=\"" + m + "\" is unknown (total / lateral) - ignored");
        }
        if (j.breakForce <= 0.0) warn(label + " breakmode= has no effect without breakforce=");
    }
    // 拘束の柔らかさ: compliance="並進 回転"（m/N と rad/(N·m)）。1 つだけなら両方に同じ値。
    if (e.has("compliance")) {
        double c[2] = {-1.0, -1.0};
        const std::size_t got = e.numbers("compliance", c, 2);
        if (got == 1) c[1] = c[0];
        if (got == 0) {
            warn(label + " compliance=\"" + e.attr("compliance") +
                 "\" needs one or two numbers (linear angular) - ignored");
        } else {
            j.linCompliance = c[0];
            j.rotCompliance = c[1];
        }
    }
    // 軸の向きだけの柔らかさ: axiscompliance="並進 回転"。軸に沿った並進・軸まわりの回転に
    // compliance= の代わりに掛ける（ヒンジの軸方向だけ固い・ロックの 1 自由度だけ柔らかい）。
    // 負 = compliance= と同じ。1 つだけなら並進だけ。
    if (e.has("axiscompliance")) {
        double c[2] = {-1.0, -1.0};
        const std::size_t got = e.numbers("axiscompliance", c, 2);
        if (got == 0) {
            warn(label + " axiscompliance=\"" + e.attr("axiscompliance") +
                 "\" needs one or two numbers (linear angular) - ignored");
        } else {
            j.linComplianceAxial = c[0];
            j.rotComplianceAxial = c[1];
        }
    }
    j.complianceDamping = e.number("compliancedamping", j.complianceDamping);
    // 拘束の遊び: slack="並進 回転"（m と度）。1 つだけなら並進だけ（回転は遊びなし）。
    if (e.has("cone")) {
        // 球ジョイントのコーン制限: cone="半角 1 半角 2"（度、1 つなら円のコーン）。
        double cn[2] = {-1.0, -1.0};
        const std::size_t got = e.numbers("cone", cn, 2);
        if (got == 0) {
            warn(label + " cone=\"" + e.attr("cone") +
                 "\" needs one or two numbers (half angles, deg) - ignored");
        } else if (j.kind != JointKind::Spherical) {
            warn(label + " cone= only applies to ball - ignored");
        } else {
            j.coneAngle1 = cn[0];
            j.coneAngle2 = got >= 2 ? cn[1] : cn[0];
            if (j.coneAngle1 <= 0.0 || j.coneAngle1 >= 90.0 || j.coneAngle2 <= 0.0 ||
                j.coneAngle2 >= 90.0) {
                warn(label + " cone= half angles must be between 0 and 90 deg (0 or less = no cone, "
                     "90 or more = 89.9)");
            }
        }
    }
    // ジョイントの摩擦: friction="係数"（自由な向き。回転は m を含む）、conefriction="係数"（コーンの縁）。
    if (e.has("friction")) {
        const bool frictionable = j.kind == JointKind::Revolute || j.kind == JointKind::Prismatic ||
                                  j.kind == JointKind::Cylindrical || j.kind == JointKind::Spherical;
        if (!frictionable) {
            warn(label + " friction= only applies to hinge / slide / cylindrical / ball - ignored");
        } else {
            j.friction = e.number("friction", j.friction);
        }
    }
    if (e.has("conefriction")) {
        if (j.kind != JointKind::Spherical) {
            warn(label + " conefriction= only applies to ball - ignored");
        } else {
            j.coneFriction = e.number("conefriction", j.coneFriction);
            if (j.coneAngle1 <= 0.0 && j.coneAngle2 <= 0.0) {
                warn(label + " conefriction= has no effect without cone=");
            }
        }
    }
    if (e.has("slack")) {
        double sl[2] = {-1.0, -1.0};
        const std::size_t got = e.numbers("slack", sl, 2);
        if (got == 0) {
            warn(label + " slack=\"" + e.attr("slack") +
                 "\" needs one or two numbers (linear m, angular deg) - ignored");
        } else if (j.kind != JointKind::Fixed && j.kind != JointKind::Revolute &&
                   j.kind != JointKind::Prismatic && j.kind != JointKind::Cylindrical) {
            warn(label + " slack= only applies to weld / hinge / slide / cylindrical - ignored");
        } else {
            j.linSlack = sl[0];
            j.rotSlack = sl[1];
        }
    }
    j.ratio = e.number("ratio", j.ratio);
    j.epicyclic = e.boolean("epicyclic", j.epicyclic);
    if (j.epicyclic && j.kind != JointKind::Gear) {
        warn(label + " epicyclic= only applies to type=\"gear\" - ignored");
    }
    j.pitch = e.number("pitch", j.pitch);
    j.anchor2 = getVec3(e, "anchor2", j.anchor2);
    j.axis2 = getVec3(e, "axis2", j.axis2);
    if (j.kind == JointKind::Gear && j.ratio == 0.0) {
        warn(label + " ratio=\"0\" is not a gear ratio - using 1");
        j.ratio = 1.0;
    }
    return clampJoint(j);
}

// ---- ケーブル（FEA。MuJoCo の tendon に近いが、こちらは梁要素の実体）------
// 端の相手は body1 / body2（名前・番号・world。"none" は自由端）、端の位置は
// anchor1 / anchor2。既定と同じ値は書かない（材質と同じ流儀）。
std::string cableEndText(const std::vector<BodyDesc>& bodies, int index) {
    if (index == kCableFreeEnd) return "none";
    return bodyRefText(bodies, index);
}
int cableEndIndex(const std::vector<BodyDesc>& bodies, const std::string& text,
                  const char* attr, Warn& warn) {
    if (text == "none" || text == "free") return kCableFreeEnd;
    return bodyRefIndex(bodies, text, attr, warn);
}
xml::Element cableElement(const CableDesc& c, const std::vector<BodyDesc>& bodies) {
    xml::Element e("cable");
    if (!c.name.empty()) e.set("name", c.name);
    e.set("body1", cableEndText(bodies, c.bodyA));
    e.set("body2", cableEndText(bodies, c.bodyB));
    setVec3(e, "anchor1", c.anchorA);
    setVec3(e, "anchor2", c.anchorB);
    e.setInt("segments", c.segments);
    e.setNumber("diameter", c.diameter);
    const CableDesc def;
    if (c.density != def.density) e.setNumber("density", c.density);
    e.setNumber("young", c.young);
    if (c.damping != def.damping) e.setNumber("damping", c.damping);
    if (!c.collide) e.setBool("collide", false);
    setColor(e, "rgba", c.color);
    return e;
}
CableDesc cableFromXml(const xml::Element& e, const std::vector<BodyDesc>& bodies, Warn& warn) {
    CableDesc c;
    c.name = e.attr("name");
    const std::string label =
        c.name.empty() ? std::string("<cable>") : "<cable name=\"" + c.name + "\">";
    c.bodyA = cableEndIndex(bodies, e.attr("body1", "world"), "body1", warn);
    c.bodyB = cableEndIndex(bodies, e.attr("body2", "world"), "body2", warn);
    c.anchorA = getVec3(e, "anchor1", c.anchorA);
    c.anchorB = getVec3(e, "anchor2", c.anchorB);
    const double dx = c.anchorB.x - c.anchorA.x, dy = c.anchorB.y - c.anchorA.y,
                 dz = c.anchorB.z - c.anchorA.z;
    if (dx * dx + dy * dy + dz * dz < 1e-8) {
        warn(label + ": anchor1 and anchor2 coincide - a cable needs a length; "
             "moving anchor2 up by 1 m");
        c.anchorB.y = c.anchorA.y + 1.0;
    }
    c.segments = e.integer("segments", c.segments);
    if (c.segments < 2 || c.segments > 64) {
        warn(label + ": segments=\"" + std::to_string(c.segments) +
             "\" is outside 2-64 - clamped");
    }
    c.diameter = e.number("diameter", c.diameter);
    c.density = e.number("density", c.density);
    c.young = e.number("young", c.young);
    c.damping = e.number("damping", c.damping);
    c.collide = e.boolean("collide", c.collide);
    c.color = getColor(e, "rgba", c.color);
    return clampCable(c);
}

// ---- パーティクルのエミッタ（WizEngine の拡張。見た目だけ）------------------
// 付け先は body（名前・番号・world）。既定と同じ値は書かない。
xml::Element emitterElement(const EmitterDesc& m, const std::vector<BodyDesc>& bodies) {
    xml::Element e("emitter");
    const EmitterDesc d;
    if (!m.name.empty()) e.set("name", m.name);
    e.set("body", bodyRefText(bodies, m.body));
    if (!isZero(m.position)) setVec3(e, "pos", m.position);
    if (!isZero(m.rotation)) setVec3(e, "euler", m.rotation);
    e.setNumber("radius", m.radius);
    if (m.height != d.height) e.setNumber("height", m.height);
    if (m.rate != d.rate) e.setNumber("rate", m.rate);
    if (m.life != d.life) e.setNumber("life", m.life);
    if (m.size != d.size) e.setNumber("size", m.size);
    if (m.grow != d.grow) e.setNumber("grow", m.grow);
    if (m.speed != d.speed) e.setNumber("speed", m.speed);
    if (m.inherit != d.inherit) e.setNumber("inherit", m.inherit);
    setColor(e, "rgba", m.color);
    setColor(e, "rgba2", m.color2);
    if (m.intensity != d.intensity) e.setNumber("intensity", m.intensity);
    if (m.light != d.light) e.setNumber("light", m.light);
    if (m.lightRange != d.lightRange) e.setNumber("lightrange", m.lightRange);
    if (m.max != d.max) e.setInt("max", m.max);
    return e;
}
EmitterDesc emitterFromXml(const xml::Element& e, const std::vector<BodyDesc>& bodies,
                           Warn& warn) {
    EmitterDesc m;
    m.name = e.attr("name");
    m.body = bodyRefIndex(bodies, e.attr("body", "world"), "body", warn);
    m.position = getVec3(e, "pos", m.position);
    m.rotation = getVec3(e, "euler", m.rotation);
    m.radius = e.number("radius", m.radius);
    m.height = e.number("height", m.height);
    m.rate = e.number("rate", m.rate);
    m.life = e.number("life", m.life);
    m.size = e.number("size", m.size);
    m.grow = e.number("grow", m.grow);
    m.speed = e.number("speed", m.speed);
    m.inherit = e.number("inherit", m.inherit);
    m.color = getColor(e, "rgba", m.color);
    m.color2 = getColor(e, "rgba2", m.color2);
    m.intensity = e.number("intensity", m.intensity);
    m.light = e.number("light", m.light);
    m.lightRange = e.number("lightrange", m.lightRange);
    m.max = e.integer("max", m.max);
    if (m.name.empty()) {
        warn("<emitter>: no name - controllers can only drive it by name "
             "(emitter:<name>.rate), so it only uses its own rate");
    }
    return clampEmitter(m);
}

// ---- 布（WizEngine の拡張。見た目だけ。document/ClothTypes.h）--------------------
// 付け先は body（名前・番号・world）。既定と同じ値は書かない。
xml::Element clothElement(const ClothDesc& c, const std::vector<BodyDesc>& bodies) {
    xml::Element e("cloth");
    const ClothDesc d;
    if (!c.name.empty()) e.set("name", c.name);
    e.set("body", bodyRefText(bodies, c.body));
    setVec3(e, "pos", c.position);
    if (!isZero(c.rotation)) setVec3(e, "euler", c.rotation);
    e.set("size", xml::formatNumber(c.width) + " " + xml::formatNumber(c.height));
    e.set("segments", std::to_string(c.segmentsX) + " " + std::to_string(c.segmentsY));
    if (c.pin != d.pin) e.set("pin", clothPinName(c.pin));
    if (c.density != d.density) e.setNumber("density", c.density);
    if (c.stretch != d.stretch) e.setNumber("stretch", c.stretch);
    if (c.bend != d.bend) e.setNumber("bend", c.bend);
    if (c.damping != d.damping) e.setNumber("damping", c.damping);
    if (c.drag != d.drag) e.setNumber("drag", c.drag);
    if (c.pleats != d.pleats) e.setInt("pleats", c.pleats);
    if (c.pleatDepth != d.pleatDepth) e.setNumber("pleatdepth", c.pleatDepth);
    if (c.rate != d.rate) e.setNumber("rate", c.rate);
    if (c.margin != d.margin) e.setNumber("margin", c.margin);
    setColor(e, "rgba", c.color);
    setMaterial(e, c.material);
    for (const auto& p : c.planes) {
        xml::Element pe("plane");
        setVec3(pe, "pos", p.position);
        setVec3(pe, "normal", p.normal);
        e.append(pe);
    }
    return e;
}
// "a b" の 2 つの数。読めなければ false（out は触らない）。
bool twoNumbers(const std::string& text, double& a, double& b) {
    std::istringstream in(text);
    double x = 0.0, y = 0.0;
    if (!(in >> x >> y)) return false;
    a = x;
    b = y;
    return true;
}
ClothDesc clothFromXml(const xml::Element& e, const std::vector<BodyDesc>& bodies,
                       Warn& warn) {
    ClothDesc c;
    c.name = e.attr("name");
    const std::string label = "<cloth" + (c.name.empty() ? std::string() : " name=\"" + c.name + "\"") + ">";
    warnUnknownChildren(e, {"plane"}, label.c_str(), warn);
    c.body = bodyRefIndex(bodies, e.attr("body", "world"), "body", warn);
    c.position = getVec3(e, "pos", c.position);
    c.rotation = getVec3(e, "euler", c.rotation);
    if (e.has("size") && !twoNumbers(e.attr("size"), c.width, c.height)) {
        warn(label + ": size needs two numbers (\"width height\" in metres) - using the default");
    }
    if (e.has("segments")) {
        double sx = c.segmentsX, sy = c.segmentsY;
        if (twoNumbers(e.attr("segments"), sx, sy)) {
            c.segmentsX = int(sx);
            c.segmentsY = int(sy);
        } else {
            warn(label + ": segments needs two numbers (\"across down\") - using the default");
        }
    }
    if (e.has("pin") && !clothPinFromName(e.attr("pin"), c.pin)) {
        warn(label + ": unknown pin \"" + e.attr("pin") + "\" (top, corners or none) - using top");
    }
    c.density = e.number("density", c.density);
    c.stretch = e.number("stretch", c.stretch);
    c.bend = e.number("bend", c.bend);
    c.damping = e.number("damping", c.damping);
    c.drag = e.number("drag", c.drag);
    c.pleats = e.integer("pleats", c.pleats);
    c.pleatDepth = e.number("pleatdepth", c.pleatDepth);
    c.rate = e.number("rate", c.rate);
    c.margin = e.number("margin", c.margin);
    c.color = getColor(e, "rgba", c.color);
    c.material = getMaterial(e, c.material);
    for (const xml::Element* p : e.all("plane")) {
        if (c.planes.size() >= kMaxClothPlanes) {
            warn(label + ": more than " + std::to_string(kMaxClothPlanes) +
                 " <plane> - the rest are ignored");
            break;
        }
        ClothPlaneDesc pd;
        pd.position = getVec3(*p, "pos", pd.position);
        pd.normal = getVec3(*p, "normal", pd.normal);
        if (pd.normal.x == 0.0 && pd.normal.y == 0.0 && pd.normal.z == 0.0) {
            warn(label + ": <plane> with a zero normal - using 0 0 1");
        }
        c.planes.push_back(pd);
    }
    return clampCloth(c);
}

// ---- オーディオ（WizEngine の拡張。Unity の AudioSource / AudioListener）-----------
// 付け先は body（名前・番号・world）。既定と同じ値は書かない（clip は常に書く）。
xml::Element audioSourceElement(const AudioSourceDesc& a, const std::vector<BodyDesc>& bodies) {
    xml::Element e("audiosource");
    const AudioSourceDesc d;
    if (!a.name.empty()) e.set("name", a.name);
    if (!a.group.empty()) e.set("group", a.group);
    e.set("body", bodyRefText(bodies, a.body));
    if (!isZero(a.position)) setVec3(e, "pos", a.position);
    e.set("clip", a.clip);
    if (a.volume != d.volume) e.setNumber("volume", a.volume);
    if (a.pitch != d.pitch) e.setNumber("pitch", a.pitch);
    if (a.loop != d.loop) e.setBool("loop", a.loop);
    if (a.playOnAwake != d.playOnAwake) e.setBool("playonawake", a.playOnAwake);
    if (a.mute != d.mute) e.setBool("mute", a.mute);
    if (a.spatialBlend != d.spatialBlend) e.setNumber("spatialblend", a.spatialBlend);
    if (a.panStereo != d.panStereo) e.setNumber("pan", a.panStereo);
    if (a.minDistance != d.minDistance) e.setNumber("mindistance", a.minDistance);
    if (a.maxDistance != d.maxDistance) e.setNumber("maxdistance", a.maxDistance);
    if (a.rolloff != d.rolloff) e.set("rolloff", audioRolloffName(a.rolloff));
    if (a.dopplerLevel != d.dopplerLevel) e.setNumber("doppler", a.dopplerLevel);
    return e;
}
AudioSourceDesc audioSourceFromXml(const xml::Element& e, const std::vector<BodyDesc>& bodies,
                                   Warn& warn) {
    AudioSourceDesc a;
    a.name = e.attr("name");
    const std::string label =
        "<audiosource" + (a.name.empty() ? std::string() : " name=\"" + a.name + "\"") + ">";
    if (!a.name.empty() && sanitizeAudioName(a.name) != a.name) {
        warn(label + ": the name may only use letters, digits, _ and - (read as \"" +
             sanitizeAudioName(a.name) + "\")");
    }
    a.group = e.attr("group");
    if (!a.group.empty() && sanitizeAudioName(a.group) != a.group) {
        warn(label + ": the group may only use letters, digits, _ and - (read as \"" +
             sanitizeAudioName(a.group) + "\")");
    }
    a.body = bodyRefIndex(bodies, e.attr("body", "world"), "body", warn);
    a.position = getVec3(e, "pos", a.position);
    a.clip = e.attr("clip");
    if (a.clip.empty()) {
        warn(label + ": no clip - it stays silent (clip=\"audio/<file>.wav\", relative to assets/)");
    } else if (!assetFileAllowed(a.clip)) {
        warn(label + ": clip=\"" + a.clip +
             "\" must be a path relative to assets/ (no .. or absolute path) - ignored");
    } else if (!audioClipExtension(a.clip)) {
        warn(label + ": clip=\"" + a.clip +
             "\" is not an audio file (.wav .ogg .mp3 .flac .m4a .aac .opus .webm) - ignored");
    }
    a.volume = e.number("volume", a.volume);
    a.pitch = e.number("pitch", a.pitch);
    a.loop = e.boolean("loop", a.loop);
    a.playOnAwake = e.boolean("playonawake", a.playOnAwake);
    a.mute = e.boolean("mute", a.mute);
    a.spatialBlend = e.number("spatialblend", a.spatialBlend);
    a.panStereo = e.number("pan", a.panStereo);
    a.minDistance = e.number("mindistance", a.minDistance);
    a.maxDistance = e.number("maxdistance", a.maxDistance);
    if (e.has("rolloff") &&
        unknownName(audioRolloffFromName, e.attr("rolloff"), AudioRolloff::Logarithmic,
                    AudioRolloff::Linear)) {
        warn(label + ": rolloff=\"" + e.attr("rolloff") +
             "\" is unknown (logarithmic / linear) - reading as logarithmic");
    }
    a.rolloff = audioRolloffFromName(e.attr("rolloff"), a.rolloff);
    a.dopplerLevel = e.number("doppler", a.dopplerLevel);
    if (a.maxDistance <= a.minDistance) {
        warn(label + ": maxdistance must be larger than mindistance - set to twice mindistance");
    }
    return clampAudioSource(a);
}
xml::Element audioListenerElement(const AudioListenerDesc& l, const std::vector<BodyDesc>& bodies) {
    xml::Element e("audiolistener");
    const AudioListenerDesc d;
    if (l.body >= 0) e.set("body", bodyRefText(bodies, l.body));
    // カメラに固定した耳（<camera> の name は保存で "cam<スロット>" になる）。
    else if (l.camera >= 0) e.set("camera", "cam" + std::to_string(l.camera));
    if (!isZero(l.position)) setVec3(e, "pos", l.position);
    if (!isZero(l.rotation)) setVec3(e, "euler", l.rotation);
    if (l.volume != d.volume) e.setNumber("volume", l.volume);
    if (l.doppler != d.doppler) e.setNumber("doppler", l.doppler);
    if (l.soundSpeed != d.soundSpeed) e.setNumber("soundspeed", l.soundSpeed);
    return e;
}
// cameraNames = 文書の <camera> の name（並び順 = スロット番号）。
AudioListenerDesc audioListenerFromXml(const xml::Element& e, const std::vector<BodyDesc>& bodies,
                                       const std::vector<std::string>& cameraNames, Warn& warn) {
    AudioListenerDesc l;
    // body を書かない・"camera" = 各ページのカメラ（Unity のカメラに付いた AudioListener）。
    const std::string body = e.attr("body", "camera");
    if (body != "camera") l.body = bodyRefIndex(bodies, body, "<audiolistener> body", warn);
    // camera = 耳にするカメラを 1 台に決める（<camera> の name・"cam<スロット>"・番号）。
    // 書かない = そのページ / 操作している窓のカメラ。
    if (e.has("camera")) {
        const std::string cam = e.attr("camera");
        int slot = -1;
        for (std::size_t i = 0; i < cameraNames.size() && slot < 0; ++i) {
            if (!cam.empty() && cameraNames[i] == cam) slot = int(i);
        }
        if (slot < 0) {
            const std::string digits = cam.rfind("cam", 0) == 0 ? cam.substr(3) : cam;
            const bool number = !digits.empty() && digits.size() <= 2 &&
                                digits.find_first_not_of("0123456789") == std::string::npos;
            if (number) slot = std::stoi(digits);
        }
        if (slot < 0 || slot >= kMaxListenerCamera) {
            warn("<audiolistener> camera \"" + cam + "\" is not a <camera> name, \"cam<N>\" or a "
                 "slot number - listening from each page's camera");
        } else if (l.body >= 0) {
            warn("<audiolistener> has both body and camera - using body");
        } else {
            if (!cameraNames.empty() && std::size_t(slot) >= cameraNames.size()) {
                warn("<audiolistener> camera \"" + cam + "\": the scene has only " +
                     std::to_string(cameraNames.size()) + " <camera> elements - each page's "
                     "camera is used while that slot has no camera");
            }
            l.camera = slot;
        }
    }
    l.position = getVec3(e, "pos", l.position);
    l.rotation = getVec3(e, "euler", l.rotation);
    l.volume = e.number("volume", l.volume);
    l.doppler = e.number("doppler", l.doppler);
    l.soundSpeed = e.number("soundspeed", l.soundSpeed);
    return clampAudioListener(l);
}

// SetUiProp の値の欄（性質の型で決まる 1 つ = ui::nodeField）の属性名。
const char* uiNodeValueAttr(ui::NodeField field) {
    switch (field) {
        case ui::NodeField::Value: return "value";
        case ui::NodeField::Vec: return "vec";
        case ui::NodeField::Color: return "rgba";
        case ui::NodeField::Text: break;
    }
    return "text";
}

// SetUiProp の値の欄を 1 つ書く（ui::nodeField の欄 → 属性。Vec は型の成分の数だけ）。
void setUiNodeField(xml::Element& e, const NodeDesc& n, ui::NodeField field,
                    std::size_t vecCount) {
    const char* attr = uiNodeValueAttr(field);
    switch (field) {
        case ui::NodeField::Value: e.setNumber(attr, n.value); break;
        case ui::NodeField::Vec: {
            const double v[3] = {n.vec.x, n.vec.y, n.vec.z};
            e.setNumbers(attr, v, vecCount);
            break;
        }
        case ui::NodeField::Color: setColor(e, attr, n.color); break;
        case ui::NodeField::Text: e.set(attr, n.text); break;
    }
}

// SetUiProp の値を書く: 性質の型で決まる欄だけ。性質を選んでいない・知らない性質は、書いて
// ある欄（既定値でない欄）を全部残す（直したときに値が消えていない）。
void setUiPropValue(xml::Element& e, const NodeDesc& n) {
    if (const ui::PropInfo* p = ui::propFromName(n.prop)) {
        setUiNodeField(e, n, ui::nodeField(p->spec.type), ui::componentCount(p->spec.type));
        return;
    }
    const NodeDesc d;
    const bool hasVec = n.vec.x != d.vec.x || n.vec.y != d.vec.y || n.vec.z != d.vec.z;
    const bool hasColor = n.color.r != d.color.r || n.color.g != d.color.g ||
                          n.color.b != d.color.b;
    if (n.value != 0.0) setUiNodeField(e, n, ui::NodeField::Value, 3);
    if (hasVec) setUiNodeField(e, n, ui::NodeField::Vec, 3);
    if (hasColor) setUiNodeField(e, n, ui::NodeField::Color, 3);
    if (!n.text.empty()) setUiNodeField(e, n, ui::NodeField::Text, 3);
}

// SetUiProp の性質の名前と値を確かめる（打ち間違い・型に合わない文字は警告。実行時は
// そのノードを動かさない）。規則は ui::nodePropValue（実行と同じ）。性質を選んでいない
// ノード（置いたばかり）は未設定で、警告しない（ノードエディタが印を出す）。その種類の
// 要素が持つかは Canvas の中身を見る実行時に確かめる。
void checkUiPropNode(const NodeDesc& n, Warn& warn) {
    const ui::NodePropValue got = ui::nodePropValue(n.prop, uiNodeFields(n));
    if (got.message.empty()) return;
    warn("<node type=\"setUiProp\">: " + got.message + " - it does nothing");
}

// イベントグラフ（MuJoCo には無い WizEngine の拡張）。種類ごとに意味のある
// 属性だけを書く - 使わない欄まで並べると、手で読むときに嘘の情報になる。
xml::Element nodeElement(const NodeDesc& n) {
    xml::Element e("node");
    e.setInt("id", n.id);
    e.set("type", nodeKindName(n.kind));
    const double pos[2] = {n.x, n.y};
    e.setNumbers("pos", pos, 2);  // ノードエディタのキャンバス座標 (px)

    const NodeTargetKind tk = nodeTargetKind(n.kind);
    if (tk != NodeTargetKind::None) e.setInt("target", n.target);
    if (nodeOtherIsObject(n.kind)) e.setInt("other", n.other);
    if (n.kind == NodeKind::OnTimer) e.setNumber("seconds", n.seconds);
    if (n.kind == NodeKind::SetColor || n.kind == NodeKind::SetLightColor) {
        setColor(e, "rgba", n.color);
    }
    if (n.kind == NodeKind::ApplyImpulse || n.kind == NodeKind::SetVelocity) {
        setVec3(e, "velocity", n.vec);
    }
    // OnCollision の絞り込み: 最小接触力 (N) と求める接触の向き（零 = 問わない）。
    if (n.kind == NodeKind::OnCollision) {
        if (n.value != 0.0) e.setNumber("minforce", n.value);
        if (n.vec.x != 0.0 || n.vec.y != 0.0 || n.vec.z != 0.0) {
            setVec3(e, "normal", n.vec);
        }
    }
    // カメラのアクション: 数字の欄を流用せず、名前の付いた属性で書く（手で
    // 読むため）。注視の高さは 0（物の中心）なら書かない = 従来の文書のまま。
    if (n.kind == NodeKind::CameraLookAt && n.value != 0.0) {
        e.setNumber("height", n.value);
    }
    if (n.kind == NodeKind::CameraBehind) {
        e.setNumber("smooth", n.seconds);
        if (n.value != 0.0) e.setNumber("angle", n.value);
    }
    if (n.kind == NodeKind::CameraOrbit) {
        e.setNumber("distance", n.vec.x);
        e.setNumber("elevation", n.vec.y);
    }
    // value の意味は種類ごと（EditorTypes.h の clampNode）。GrabPull では
    // 引き寄せる強さの倍率、SetVelocity では 1 = 加算、SetMotor では目標値。
    if (n.kind == NodeKind::SetFixed || n.kind == NodeKind::SetLightIntensity ||
        n.kind == NodeKind::GrabPull || n.kind == NodeKind::SetVelocity ||
        n.kind == NodeKind::SetMotor) {
        e.setNumber("value", n.value);
    }
    // UI のノード: 要素の名前（空 = トリガーが渡した要素 / 何でも）と、SetUiProp の性質と値
    // （性質を選んでいなければ prop は書かない）。
    if (nodeIsUi(n.kind) && !n.element.empty()) e.set("element", n.element);
    // オーディオのノード: 鳴らす / 止める音源の名前（空 = 対象に付いている音源の全部）。
    if (nodeIsAudio(n.kind) && !n.element.empty()) e.set("source", n.element);
    // メッセージのトリガー: 受ける名前（空 = どの名前でも）。
    if (nodeIsMessage(n.kind) && !n.element.empty()) e.set("message", n.element);
    if (n.kind == NodeKind::RunCommand && !n.element.empty()) e.set("command", n.element);
    // シーンの切り替え: 切り替え先の名前（空 = 今のシーンを読み直す）とフェード。フェードの
    // 欄は既定値（使わない・kSceneFadeSeconds・黒）なら書かない = フェードの無い切り替えは
    // 従来の文書のまま。秒数と色は使わないときも既定値でなければ書く（チェックを外して
    // 保存しても、付け直したときに前の秒数と色が戻る）。
    if (nodeIsScene(n.kind)) {
        if (!n.element.empty()) e.set("scene", n.element);
        if (n.value != 0.0) e.setBool("fade", true);
        if (n.seconds != kSceneFadeSeconds) e.setNumber("fadetime", n.seconds);
        if (n.color.r != 0.0f || n.color.g != 0.0f || n.color.b != 0.0f) {
            setColor(e, "fadergba", n.color);
        }
    }
    // 掴み・触れたトリガー: 受ける入力の種類（空 = どれでも = 書かない）。
    if (nodeHasGrabSource(n.kind) && !n.text.empty()) e.set("source", n.text);
    // 触れたトリガー: 動きと、なでる長さ（使わない動きでも既定値でなければ残す）。
    if (n.kind == NodeKind::OnTouch) {
        e.set("gesture", n.prop);
        if (n.prop == touchGestureName(TouchGesture::Stroke) || n.value != kTouchStrokeMeters) {
            e.setNumber("distance", n.value);
        }
    }
    // 見ている人との距離のトリガー。
    if (n.kind == NodeKind::OnNear) {
        e.set("when", n.prop);
        e.setNumber("distance", n.value);
    }
    // 制御器の変数へ書くアクション: 変数の名前（var: は付けない）と値、足すか。
    if (n.kind == NodeKind::SetVar) {
        if (!n.element.empty()) e.set("var", n.element);
        e.setNumber("value", n.value);
        if (!n.prop.empty()) e.set("mode", n.prop);
    }
    // キーとパッドのボタン（空 = どれでも = 書かない）。
    if (nodeIsButton(n.kind)) {
        if (n.kind == NodeKind::OnHand && !n.text.empty()) e.set("hand", n.text);
        const bool axis = nodeAxis(n) >= 0;
        if (!n.element.empty()) e.set(n.kind == NodeKind::OnKey ? "key" : axis ? "axis" : "button", n.element);
        if (n.kind == NodeKind::OnPad && n.value != 0.0) e.setNumber("pad", n.value);
        if (!axis) e.set("when", n.prop);
    }
    if (n.kind == NodeKind::AppControl) {
        if (!n.prop.empty()) e.set("do", n.prop);
        if (!n.element.empty()) e.set("table", n.element);
    }
    // glTF のアニメーション: クリップの名前（空 = 設計のモーションへ戻す / どれでも）と流し方。
    if (nodeIsAnim(n.kind) && !n.text.empty()) e.set("clip", n.text);
    if (n.kind == NodeKind::PlayAnim) {
        e.set("mode", n.prop);
        e.setNumber("fade", n.seconds);
        if (n.value != 0.0) e.setBool("restart", true);
    }
    // マウスの入力のトリガー: ボタンと修飾キー（空 = 問わない = 書かない）。
    if (nodeIsInput(n.kind)) {
        if (!n.element.empty()) e.set("button", n.element);
        if (!n.text.empty()) e.set("keys", n.text);
    }
    // 入力の量でカメラを動かすアクション: 感度の倍率（0 = 1 倍なら書かない）。
    // キーやボタンから動かす量（0 = 動かさないなら書かない）。
    if (nodeIsCameraInput(n.kind)) {
        if (n.value != 0.0) e.setNumber("scale", n.value);
        const double step[2] = {n.vec.x, n.vec.y};
        if (step[0] != 0.0 || step[1] != 0.0) e.setNumbers("step", step, 2);
    }
    if (n.kind == NodeKind::SetUiProp) {
        if (!n.prop.empty()) e.set("prop", n.prop);
        setUiPropValue(e, n);
    }
    return e;
}

NodeDesc nodeFromXml(const xml::Element& e, Warn& warn) {
    NodeDesc n;
    n.id = e.integer("id", 0);  // 0 = 未指定（呼び出し側が採番する）
    if (e.has("type") &&
        unknownName(nodeKindFromName, e.attr("type"), NodeKind::OnCollision,
                    NodeKind::OnSimStart)) {
        warn("<node> type=\"" + e.attr("type") +
             "\" is unknown - reading as onCollision");
    }
    n.kind = nodeKindFromName(e.attr("type", "onCollision"), n.kind);
    double pos[2] = {n.x, n.y};
    e.numbers("pos", pos, 2);
    n.x = pos[0];
    n.y = pos[1];
    n.target = e.integer("target", n.target);
    n.other = e.integer("other", n.other);
    n.seconds = e.number("seconds", n.seconds);
    n.color = getColor(e, "rgba", n.color);
    if (n.kind == NodeKind::OnCollision) {
        // 既定の vec は impulse 用の (0,5,0) なので、ここでは零から読む。
        n.vec = getVec3(e, "normal", Vec3d{0.0, 0.0, 0.0});
        n.value = e.number("minforce", 0.0);
    } else if (n.kind == NodeKind::CameraLookAt) {
        n.value = e.number("height", 0.0);
    } else if (n.kind == NodeKind::CameraBehind) {
        n.seconds = e.number("smooth", kBehindSmooth);
        n.value = e.number("angle", 0.0);
    } else if (n.kind == NodeKind::CameraOrbit) {
        n.vec = Vec3d{e.number("distance", kOrbitDistance),
                      e.number("elevation", kOrbitElevation), 0.0};
    } else if (nodeIsAudio(n.kind)) {
        n.element = e.attr("source");
    } else if (nodeIsMessage(n.kind)) {
        n.element = e.attr("message");
    } else if (n.kind == NodeKind::RunCommand) {
        n.element = e.attr("command");
        if (!n.element.empty() && !wizengine::isSafeName(n.element)) {
            warn("<node type=\"runCommand\"> invalid command name - ignored");
            n.element.clear();
        }
    } else if (nodeIsScene(n.kind)) {
        n.element = e.attr("scene");
        // 名前はファイル名の決まり（英数字と _ -）。拡張子やフォルダを書いたら黙って別の
        // 名前になるので知らせる（.xml だけは落として読む）。
        std::string name = n.element;
        if (name.size() > 4 && name.compare(name.size() - 4, 4, ".xml") == 0) {
            name.resize(name.size() - 4);
        }
        if (sanitizeSafeName(name) != name) {
            warn("<node type=\"loadScene\"> scene=\"" + n.element +
                 "\" is not a scene name (letters, digits, _ and - only) - reading as \"" +
                 sanitizeSafeName(name) + "\"");
        }
        n.element = name;
        // フェード（書いていない = 使わない・既定の秒数・黒）。seconds と rgba は他の種類の
        // 欄なので、この種類の名前（fadetime / fadergba）だけを見る。
        bool fadeOn = false;
        if (e.has("fade") && !xml::parseBool(e.attr("fade"), fadeOn)) {
            // fade="0.5" のように秒数を書いた打ち間違いを黙って「使わない」にしない。
            warn("<node type=\"loadScene\"> fade=\"" + e.attr("fade") +
                 "\" is not true / false (the time is fadetime) - reading as no fade");
        }
        n.value = fadeOn ? 1.0 : 0.0;
        n.seconds = e.number("fadetime", kSceneFadeSeconds);
        n.color = getColor(e, "fadergba", Color3{0.0f, 0.0f, 0.0f});
        if (e.has("seconds") || e.has("rgba")) {
            warn("<node type=\"loadScene\"> uses fadetime / fadergba for the fade - ignoring "
                 "seconds / rgba");
        }
    } else if (nodeIsInput(n.kind)) {
        n.element = e.attr("button");
        n.text = e.attr("keys");
        if (n.kind == NodeKind::OnMouseDrag && !n.element.empty() &&
            inputButtonFromName(n.element) < 0) {
            warn("<node type=\"onMouseDrag\"> button=\"" + n.element +
                 "\" is unknown (left / middle / right) - reading as any button");
        }
        if (n.kind == NodeKind::OnWheel && e.has("button")) {
            warn("<node type=\"onWheel\"> has no button - ignoring button=\"" +
                 n.element + "\"");
        }
        if (normalizeInputKeys(n.text).empty() && !n.text.empty()) {
            warn("<node> keys=\"" + n.text +
                 "\" names no known key (ctrl / shift / alt) - reading as none");
        }
    } else if (nodeHasGrabSource(n.kind)) {
        n.text = e.attr("source");
        const std::string low = toLowerAscii(n.text);
        if (!n.text.empty() && low.find("mouse") == std::string::npos &&
            low.find("touch") == std::string::npos && low.find("hand") == std::string::npos) {
            // 知っている名前が 1 つも無い（3 つ全部書いたときの空 = どれでも、とは別）。
            warn("<node type=\"" + std::string(nodeKindName(n.kind)) + "\"> source=\"" + n.text +
                 "\" names no known input (mouse / touch / hand) - reading as any");
        }
        if (n.kind == NodeKind::OnTouch) {
            n.prop = e.attr("gesture", "enter");
            if (normalizeTouchGesture(n.prop) != toLowerAscii(n.prop)) {
                warn("<node type=\"onTouch\"> gesture=\"" + n.prop +
                     "\" is unknown (enter / leave / stroke) - reading as enter");
            }
            n.value = e.number("distance", kTouchStrokeMeters);
        }
    } else if (n.kind == NodeKind::OnNear) {
        n.prop = e.attr("when", "enter");
        if (normalizeNearWhen(n.prop) != toLowerAscii(n.prop)) {
            warn("<node type=\"onNear\"> when=\"" + n.prop +
                 "\" is unknown (enter / leave) - reading as enter");
        }
        n.value = e.number("distance", kNearMeters);
    } else if (n.kind == NodeKind::SetVar) {
        n.element = e.attr("var");
        if (!n.element.empty() && !wizengine::isSafeName(n.element)) {
            // "var:x" と書いた等。黙って別の変数に書かない。
            warn("<node type=\"setVar\"> var=\"" + n.element +
                 "\" is not a variable name (letters, digits, _ and -, without \"var:\") - ignored");
            n.element.clear();
        }
        n.value = e.number("value", 0.0);
        n.prop = e.attr("mode");
        if (!n.prop.empty() && toLowerAscii(n.prop) != "set" && normalizeVarMode(n.prop).empty()) {
            warn("<node type=\"setVar\"> mode=\"" + n.prop + "\" is unknown (set / add / while) - reading as set");
        }
        bool add = false;  // 以前の書き方（add="true"）
        if (e.has("add") && !xml::parseBool(e.attr("add"), add)) {
            warn("<node type=\"setVar\"> add=\"" + e.attr("add") +
                 "\" is not true / false - reading as false");
        }
        if (add) n.prop = "add";
    } else if (n.kind == NodeKind::AppControl) {
        n.prop = e.attr("do");
        if (normalizeAppControl(n.prop).empty()) {
            std::string all;
            for (const char* name : appControlNames()) all += std::string(all.empty() ? "" : " / ") + name;
            warn("<node type=\"appControl\"> do=\"" + n.prop + "\" is unknown (" + all +
                 ") - it does nothing");
        }
        n.element = e.attr("table");
    } else if (nodeIsButton(n.kind)) {
        const bool key = n.kind == NodeKind::OnKey;
        const bool hand = n.kind == NodeKind::OnHand;
        const std::string type = nodeKindName(n.kind);
        const bool axis = !key && e.has("axis");
        n.element = e.attr(key ? "key" : axis ? "axis" : "button");
        if (axis) {
            n.element = toLowerAscii(n.element);
            if (nodeAxis(n) < 0) {
                warn("<node type=\"" + type + "\"> axis=\"" + e.attr("axis") + "\" is unknown (" +
                     (hand ? "stickx sticky triggervalue" : "lx ly rx ry ltvalue rtvalue") + ") - reading as any button");
                n.element.clear();
            }
        } else if (!n.element.empty() &&
            (key ? wizengine::normalizeKeyName(n.element).empty()
             : hand ? wizengine::pad::indexOf(wizengine::pad::handButtons(), toLowerAscii(n.element)) < 0
                    : wizengine::pad::indexOf(wizengine::pad::buttonNames(), toLowerAscii(n.element)) < 0)) {
            warn("<node type=\"" + type + "\"> " + (key ? "key" : "button") + "=\"" + n.element +
                 "\" is unknown - reading as any");
        }
        n.prop = e.attr("when", "press");
        if (normalizePressWhen(n.prop) != toLowerAscii(n.prop)) {
            warn("<node type=\"" + type + "\"> when=\"" + n.prop +
                 "\" is unknown (press / release / hold) - reading as press");
        }
        if (hand) {
            n.text = e.attr("hand");
            if (!n.text.empty() && normalizeHandSide(n.text).empty()) {
                warn("<node type=\"onHand\"> hand=\"" + n.text +
                     "\" is unknown (left / right) - reading as either hand");
            }
        } else if (!key) {
            n.value = e.number("pad", 0.0);
            if (n.value != 0.0 && !(n.value >= 1.0 && n.value <= wizengine::pad::kPads)) {
                warn("<node type=\"onPad\"> pad=\"" + e.attr("pad") + "\" is out of range (1 to " +
                     std::to_string(wizengine::pad::kPads) + ", 0 = any)");
            }
        }
    } else if (nodeIsAnim(n.kind)) {
        n.text = e.attr("clip");
        if (n.text.size() > kMaxPartAnimBytes) {
            warn("<node type=\"" + std::string(nodeKindName(n.kind)) + "\"> clip is longer than " +
                 std::to_string(kMaxPartAnimBytes) + " bytes - truncated");
        }
        if (n.kind == NodeKind::PlayAnim) {
            n.prop = e.attr("mode", "once");
            if (normalizeAnimMode(n.prop) != toLowerAscii(n.prop)) {
                warn("<node type=\"playAnim\"> mode=\"" + n.prop +
                     "\" is unknown (once / loop / hold) - reading as once");
            }
            n.seconds = e.number("fade", kAnimFadeSeconds);
            bool restart = false;
            if (e.has("restart") && !xml::parseBool(e.attr("restart"), restart)) {
                warn("<node type=\"playAnim\"> restart=\"" + e.attr("restart") +
                     "\" is not true / false - reading as false");
            }
            n.value = restart ? 1.0 : 0.0;
        }
    } else if (nodeIsCameraInput(n.kind)) {
        n.value = e.number("scale", 0.0);
        double step[2] = {0.0, 0.0};
        e.numbers("step", step, 2);
        n.vec = Vec3d{step[0], step[1], 0.0};
    } else if (nodeIsUi(n.kind)) {
        // 値の欄は全部読む（書くのは性質の型で決まる 1 つ = setUiPropValue）。
        n.element = e.attr("element");
        n.prop = e.attr("prop");
        n.text = e.attr("text");
        n.value = e.number("value", 0.0);
        // 書いていない欄は NodeDesc の既定値（書き出しの「既定値でない欄」と同じ比べ方）。
        double v[3] = {n.vec.x, n.vec.y, n.vec.z};
        e.numbers("vec", v, 3);
        n.vec = Vec3d{v[0], v[1], v[2]};
    } else {
        n.vec = getVec3(e, "velocity", n.vec);
        n.value = e.number("value", n.value);
    }
    // 確かめは丸めた後（警告の名前を実行時と同じ正規化した名前にする）。
    const NodeDesc c = clampNode(n);
    if (c.kind == NodeKind::SetUiProp) checkUiPropNode(c, warn);
    return c;
}

// <event name="..."> 1 個ぶん（ノードとワイヤー）。ノード id はアセットの中
// だけで一意ならよく、省略もできる（空き番号を振る）。対象番号のうち文書の
// 中で完結して検証できるもの（範囲外の番号）はここで落とす - 読み込んだ後で
// ずらしてからでは、どれが元から壊れていたのか分からなくなるため。
// checkRanges = false はイベントライブラリのファイル（どのシーンで使うか
// 分からない = 番号の範囲は読むシーンが決める）。
EventAssetDesc eventAssetFromXml(const xml::Element& e,
                                 const std::vector<BodyDesc>& bodies,
                                 const std::vector<LightDesc>& lights,
                                 bool hasLights, std::size_t jointCount,
                                 std::size_t canvasCount, const std::string& label, Warn& warn,
                                 bool checkRanges = true) {
    EventAssetDesc asset;
    warnUnknownChildren(e, {"node", "wire"}, label.c_str(), warn);

    // ノード。重複した id は後の方を捨て、未指定（id 属性なし）は空き番号を
    // 振る - 手書きの XML で id を省けるように。
    std::set<int> usedIds;
    std::vector<NodeDesc> pending;
    for (const xml::Element* n : e.all("node")) {
        NodeDesc nd = nodeFromXml(*n, warn);
        const std::string nodeLabel =
            label + " " +
            (nd.id > 0 ? "<node id=\"" + std::to_string(nd.id) + "\">"
                       : std::string("<node>"));

        const NodeTargetKind tk = nodeTargetKind(nd.kind);
        // checkRanges = false（ライブラリのファイル）は範囲を見ない（下の id と
        // ワイヤーの検査だけ）。
        if (checkRanges && tk == NodeTargetKind::Object && nd.target >= 0 &&
            std::size_t(nd.target) >= bodies.size()) {
            warn(nodeLabel + " target=" + std::to_string(nd.target) +
                 " is out of range (objects) - cleared");
            nd.target = -1;
        }
        if (checkRanges && tk == NodeTargetKind::Light && hasLights && nd.target >= 0 &&
            std::size_t(nd.target) >= lights.size()) {
            warn(nodeLabel + " target=" + std::to_string(nd.target) +
                 " is out of range (lights) - cleared");
            nd.target = -1;
        }
        if (checkRanges && tk == NodeTargetKind::Joint && nd.target >= 0 &&
            std::size_t(nd.target) >= jointCount) {
            warn(nodeLabel + " target=" + std::to_string(nd.target) +
                 " is out of range (joints) - cleared");
            nd.target = -1;
        }
        if (checkRanges && tk == NodeTargetKind::Canvas && nd.target >= 0 &&
            std::size_t(nd.target) >= canvasCount) {
            warn(nodeLabel + " target=" + std::to_string(nd.target) +
                 " is out of range (canvases) - cleared");
            nd.target = -1;
        }
        if (checkRanges && nodeOtherIsObject(nd.kind) && nd.other >= 0 &&
            std::size_t(nd.other) >= bodies.size()) {
            warn(nodeLabel + " other=" + std::to_string(nd.other) +
                 " is out of range (objects)");
            nd.other = (nd.kind == NodeKind::OnCollision) ? -2 : -1;
        }

        if (nd.id > 0) {
            if (!usedIds.insert(nd.id).second) {
                warn(nodeLabel + " duplicates an earlier node id - ignored");
                continue;
            }
        }
        pending.push_back(nd);
    }
    int nextId = usedIds.empty() ? 1 : (*usedIds.rbegin() + 1);
    for (auto& nd : pending) {
        if (nd.id <= 0) nd.id = nextId++;
        asset.nodes.push_back(nd);
    }

    // ワイヤー。エディタ経由なら addGraphWire が検証するが、文書からの
    // 読み込みはここが唯一の関所: 存在する id か・向きは
    // トリガー → アクションか・重複していないか。
    std::map<int, NodeKind> kindById;
    for (const auto& nd : asset.nodes) kindById[nd.id] = nd.kind;
    std::set<std::pair<int, int>> seen;
    for (const xml::Element* w : e.all("wire")) {
        WireDesc wire;
        wire.from = w->integer("from", -1);
        wire.to = w->integer("to", -1);
        const std::string wireLabel = label + " <wire from=\"" +
                                      std::to_string(wire.from) + "\" to=\"" +
                                      std::to_string(wire.to) + "\">";
        const auto f = kindById.find(wire.from);
        const auto t = kindById.find(wire.to);
        if (f == kindById.end() || t == kindById.end()) {
            warn(wireLabel + " points at a missing node - ignored");
            continue;
        }
        if (!nodeIsTrigger(f->second) || nodeIsTrigger(t->second)) {
            warn(wireLabel + " has the wrong direction (from=trigger, "
                 "to=action) - ignored");
            continue;
        }
        if (!seen.insert({wire.from, wire.to}).second) {
            warn(wireLabel + " duplicates an earlier wire - ignored");
            continue;
        }
        asset.wires.push_back(wire);
    }
    return asset;
}

// ---- プレハブ（書き出しと読み込みは隣り合わせ）-----------------------------
xml::Element partElement(const PartDesc& p) {
    xml::Element e("part");
    if (!p.name.empty()) e.set("name", p.name);
    e.set("type", partKindName(p.kind));
    if (p.kind == PartKind::Mesh && !p.mesh.empty()) e.set("mesh", p.mesh);
    if (p.kind == PartKind::Mesh && !p.anim.empty()) e.set("anim", p.anim);
    setVec3(e, "pos", p.position);
    setVec3(e, "euler", p.rotation);
    setVec3(e, "size", p.size);
    setColor(e, "rgba", p.color);
    setMaterial(e, p.material);
    if (!p.socket.empty()) e.set("socket", p.socket);
    if (p.collide) e.setBool("collide", true);
    if (!p.visible) e.setBool("visible", false);
    return e;
}
PartDesc partFromXml(const xml::Element& e, const std::vector<MeshAssetDesc>& meshes,
                     const std::string& label, Warn& warn) {
    PartDesc p;
    p.name = e.attr("name");
    if (e.has("type") &&
        unknownName(partKindFromName, e.attr("type"), PartKind::Box, PartKind::Sphere)) {
        warn(label + ": <part type=\"" + e.attr("type") + "\"> is unknown - reading as box");
    }
    p.kind = partKindFromName(e.attr("type", "box"), p.kind);
    p.mesh = e.attr("mesh");
    if (p.kind == PartKind::Mesh) {
        bool found = false;
        for (const auto& m : meshes) found = found || m.name == p.mesh;
        if (!found) {
            warn(label + ": <part mesh=\"" + p.mesh +
                 "\"> is not declared in <asset> - drawing a sphere");
        }
    }
    p.anim = e.attr("anim");
    if (!p.anim.empty() && p.kind != PartKind::Mesh) {
        warn(label + ": <part anim=\"" + p.anim + "\"> only works for type=\"mesh\" - ignored");
        p.anim.clear();
    }
    if (p.anim.size() > kMaxPartAnimBytes) {
        warn(label + ": <part anim> is longer than " + std::to_string(kMaxPartAnimBytes) +
             " bytes - cut");
    }
    p.position = getVec3(e, "pos", p.position);
    p.rotation = getVec3(e, "euler", p.rotation);
    p.size = getVec3(e, "size", p.size);
    p.color = getColor(e, "rgba", p.color);
    p.material = getMaterial(e, p.material);
    p.socket = e.attr("socket");
    {
        std::string wheel;
        if (!p.socket.empty() && !parseWheelSocket(p.socket, wheel)) {
            warn(label + ": <part socket=\"" + p.socket +
                 "\"> is unknown (use \"wheel:<wheel name>\") - fixed to the body");
            p.socket.clear();
        }
    }
    p.collide = e.boolean("collide", p.collide);
    // 当たり判定は車体に固定の箱 / 球 / 円柱だけ（clampPart と同じ条件。
    // 円柱の当たり形状は Chrono・外部プラグインの両方にあるので、箱と球と
    // 同じく読み込みで通す。メッシュ部品とソケット付きの部品は未対応）。
    if (p.collide && (!p.socket.empty() ||
                      (p.kind != PartKind::Box && p.kind != PartKind::Sphere &&
                       p.kind != PartKind::Cylinder))) {
        warn(label + ": <part collide=\"true\"> only works for box / sphere / cylinder "
                     "parts fixed to the body - ignored");
        p.collide = false;
    }
    p.visible = e.boolean("visible", p.visible);
    return clampPart(p);
}
// プレハブを書き出す（<asset> の中）。グローバル（file あり）は参照だけ。
// withContents = true はライブラリのファイルそのもの（prefabToLibraryXmlText）。
xml::Element prefabElement(const PrefabDesc& d, bool withContents = false) {
    xml::Element e("prefab");
    e.set("name", d.name);
    if (!d.file.empty() && !withContents) {
        e.set("file", d.file);
        return e;
    }
    for (const auto& p : d.parts) e.append(partElement(p));
    return e;
}

// イベントアセットを書き出す（<asset> の中）。共通化したもの（file あり）は
// 参照だけ（中身はイベントライブラリのファイルが持つ）。withContents = true は
// ライブラリのファイルそのもの（eventAssetToXmlText）を書くとき。
xml::Element eventAssetElement(const EventAssetDesc& a, bool withContents = false) {
    xml::Element e("event");
    e.set("name", a.name);
    if (!a.file.empty() && !withContents) {
        e.set("file", a.file);
        return e;
    }
    for (const auto& n : a.nodes) e.append(nodeElement(n));
    for (const auto& w : a.wires) {
        xml::Element wire("wire");
        wire.setInt("from", w.from);
        wire.setInt("to", w.to);
        e.append(std::move(wire));
    }
    return e;
}

// ---- テレイン（<worldbody> の <terrain/>）-----------------------------------
// 書き出しと読み込みの対。書くのは新形式だけ: data（テレイン名）・guid・pos・
// 表面。size / resolution / height とノイズ、塗り分けの層（texture / tile）は
// .terrain ファイルが持つので書かない（2 か所に書くと食い違う）。表面は
// <ground> と同じく全属性を書く（手で値を変えるときに属性名を探さずに済む）。
// guid は空なら書かない。
// 1 次元のシャフト網（約束 v35）。<shafts> の子に <shaft name inertia w0>・<gear a b ratio>・
// <planetary carrier sun ring k>（v38）・<clutch a b torque viscosity>（v39）・<jointlink shaft joint>・<electricmotor shaft voltage resistance inductance torqueconstant
// emfconstant>・<engine shaft table torque throttle>（v36。<shaft> の damping も v36）。部品どうしは名前で引き、名前の確かめは開始時（Scene::buildShafts）にする。
xml::Element shaftsElement(const ShaftsDesc& s) {
    xml::Element e("shafts");
    for (const auto& sh : s.shafts) {
        xml::Element c("shaft");
        c.set("name", sh.name);
        if (sh.inertia > 0.0) c.setNumber("inertia", sh.inertia, 9);
        if (sh.w0 != 0.0) c.setNumber("w0", sh.w0, 9);
        if (sh.damping > 0.0) c.setNumber("damping", sh.damping, 9);
        e.append(c);
    }
    for (const auto& g : s.gears) {
        xml::Element c("gear");
        if (!g.name.empty()) c.set("name", g.name);
        c.set("a", g.a);
        c.set("b", g.b);
        c.setNumber("ratio", g.ratio, 9);
        std::vector<double> rs;  // v40: ratios="時刻 比 ..."
        for (std::size_t i = 0; i < g.ratioTime.size() && i < g.ratioValue.size(); ++i) {
            rs.push_back(g.ratioTime[i]);
            rs.push_back(g.ratioValue[i]);
        }
        if (!rs.empty()) c.setNumbers("ratios", rs.data(), rs.size());
        e.append(c);
    }
    for (const auto& p : s.planetaries) {
        xml::Element c("planetary");
        c.set("carrier", p.carrier);
        c.set("sun", p.sun);
        c.set("ring", p.ring);
        c.setNumber("k", p.k, 9);
        e.append(c);
    }
    // クラッチ（v39）: torque= / viscosity= は「時刻 値 ...」の組。空なら書かない。
    auto pairs = [](const std::vector<double>& t, const std::vector<double>& v) {
        std::vector<double> out;
        for (std::size_t i = 0; i < t.size() && i < v.size(); ++i) {
            out.push_back(t[i]);
            out.push_back(v[i]);
        }
        return out;
    };
    for (const auto& k : s.clutches) {
        xml::Element c("clutch");
        if (!k.name.empty()) c.set("name", k.name);
        c.set("a", k.a);
        if (!k.b.empty()) c.set("b", k.b);
        const auto tq = pairs(k.torqueTime, k.torque);
        if (!tq.empty()) c.setNumbers("torque", tq.data(), tq.size());
        const auto vs = pairs(k.viscosityTime, k.viscosity);
        if (!vs.empty()) c.setNumbers("viscosity", vs.data(), vs.size());
        e.append(c);
    }
    for (const auto& k : s.torqueConverters) {
        xml::Element c("torqueconverter");
        c.set("pump", k.pump);
        c.set("turbine", k.turbine);
        const auto gf = pairs(k.geometryRatio, k.geometry);
        if (!gf.empty()) c.setNumbers("geometry", gf.data(), gf.size());
        const auto ef = pairs(k.efficiencyRatio, k.efficiency);
        if (!ef.empty()) c.setNumbers("efficiency", ef.data(), ef.size());
        c.setNumber("density", k.density);
        c.setNumber("diameter", k.diameter);
        e.append(c);
    }
    // 油圧の網（v48）。
    if (s.tankPressure != 0.0) e.setNumber("tankpressure", s.tankPressure, 9);
    for (const auto& n : s.hydraulicNodes) {
        xml::Element c("hydraulicnode");
        c.set("name", n.name);
        c.setNumber("compliance", n.compliance, 9);
        if (n.pressure != 0.0) c.setNumber("pressure", n.pressure, 9);
        e.append(c);
    }
    for (const auto& p : s.pipes) {
        xml::Element c("pipe");
        c.set("name", p.name);
        c.set("from", p.from);
        c.set("to", p.to);
        c.setNumber("length", p.length, 9);
        c.setNumber("diameter", p.diameter, 9);
        c.setNumber("density", p.density, 9);
        c.setNumber("viscosity", p.viscosity, 9);
        if (p.flow != 0.0) c.setNumber("flow", p.flow, 9);
        if (p.maxFlow > 0.0) c.setNumber("maxflow", p.maxFlow, 9);  // v49
        if (p.pumping) c.setBool("pumping", true);
        e.append(c);
    }
    for (const auto& p : s.pumps) {
        xml::Element c("pump");
        if (!p.name.empty()) c.set("name", p.name);
        c.set("shaft", p.shaft);
        c.set("from", p.from);
        c.set("to", p.to);
        c.setNumber("displacement", p.displacement, 9);
        e.append(c);
    }
    for (const auto& y : s.cylinders) {  // v49
        xml::Element c("cylinder");
        if (!y.name.empty()) c.set("name", y.name);
        c.set("joint", y.joint);
        c.set("in", y.in);
        c.set("out", y.out);
        c.setNumber("areain", y.areaIn, 9);
        c.setNumber("areaout", y.areaOut, 9);
        e.append(c);
    }
    for (const auto& v : s.reliefValves) {  // v49
        xml::Element c("reliefvalve");
        if (!v.name.empty()) c.set("name", v.name);
        c.set("node", v.node);
        if (v.to != "tank") c.set("to", v.to);
        c.setNumber("cracking", v.cracking, 9);
        c.setNumber("fullopen", v.fullOpen, 9);
        c.setNumber("area", v.area, 9);
        c.setNumber("drains", v.drains, 9);
        c.setNumber("length", v.length, 9);
        c.setNumber("density", v.density, 9);
        c.setNumber("viscosity", v.viscosity, 9);
        e.append(c);
    }
    for (const auto& v : s.spoolValves) {  // v50
        xml::Element c("spoolvalve");
        if (!v.name.empty()) c.set("name", v.name);
        std::string ports;
        for (const auto& p : v.ports) ports += (ports.empty() ? "" : " ") + p;
        c.set("ports", ports);
        for (const auto& st : v.stages) {
            xml::Element g("stage");
            g.setNumber("time", st.time, 9);
            std::string links;
            for (const auto& grp : st.links) {
                if (!links.empty()) links += ", ";
                for (std::size_t k = 0; k < grp.size(); ++k) links += (k ? " " : "") + grp[k];
            }
            g.set("links", links);
            c.append(g);
        }
        e.append(c);
    }
    for (const auto& l : s.jointLinks) {
        xml::Element c("jointlink");
        c.set("shaft", l.shaft);
        c.set("joint", l.joint);
        e.append(c);
    }
    for (const auto& m : s.motors) {
        xml::Element c("electricmotor");
        c.set("shaft", m.shaft);
        c.setNumber("voltage", m.voltage, 9);
        c.setNumber("resistance", m.resistance, 9);
        c.setNumber("inductance", m.inductance, 9);
        c.setNumber("torqueconstant", m.torqueConstant, 9);
        c.setNumber("emfconstant", m.emfConstant, 9);
        e.append(c);
    }
    for (const auto& g : s.engines) {
        xml::Element c("engine");
        c.set("shaft", g.shaft);
        if (!g.rpm.empty()) {
            std::vector<double> v;
            for (std::size_t i = 0; i < g.rpm.size() && i < g.torque.size(); ++i) {
                v.push_back(g.rpm[i]);
                v.push_back(g.torque[i]);
            }
            c.setNumbers("table", v.data(), v.size());
        }
        c.setNumber("torque", g.defaultTorque, 9);
        c.setNumber("throttle", g.throttle, 9);
        if (g.targetRpm > 0.0) {
            c.setNumber("targetrpm", g.targetRpm, 9);
            c.setNumber("pgain", g.pGain, 9);
            c.setNumber("dgain", g.dGain, 9);
            c.setNumber("igain", g.iGain, 9);
            c.setNumber("irange", g.iRange, 9);
        }
        e.append(c);
    }
    for (const auto& g : s.combustionEngines) {  // v51
        xml::Element c("combustionengine");
        if (!g.name.empty()) c.set("name", g.name);
        c.set("shaft", g.shaft);
        c.setNumber("displacement", g.displacement, 9);
        c.setNumber("maxtorque", g.maxTorque, 9);
        c.setNumber("maxtorquerpm", g.maxTorqueRpm, 9);
        c.setNumber("idlerpm", g.idleRpm, 9);
        c.setNumber("maxrpm", g.maxRpm, 9);
        const double cfr[3] = {g.cfr0, g.cfr1, g.cfr2};
        c.setNumbers("friction", cfr, 3);
        c.setNumber("airfuel", g.airFuel, 9);
        c.setNumber("heatvalue", g.heatValue, 9);
        c.setNumber("volumetric", g.volumetric, 9);
        c.setNumber("volumetriccurve", g.volumetricCurve, 9);
        c.setNumber("idleangle", g.idleAngle, 9);
        c.setNumber("maxangle", g.maxAngle, 9);
        c.setNumber("revolutions", g.revolutions, 9);
        const auto th = pairs(g.throttleTime, g.throttle);
        if (!th.empty()) c.setNumbers("throttle", th.data(), th.size());
        e.append(c);
    }
    return e;
}

ShaftsDesc shaftsFromXml(const xml::Element& e, Warn& warn) {
    ShaftsDesc s;
    warnUnknownChildren(e, {"shaft", "gear", "planetary", "clutch", "torqueconverter", "jointlink", "electricmotor", "combustionengine",
                         "engine", "hydraulicnode", "pipe", "pump", "cylinder", "reliefvalve", "spoolvalve"},
                        "<shafts>",
                        warn);
    s.tankPressure = e.number("tankpressure", 0.0);  // v48
    for (const auto& c : e.children()) {
        if (c.name() == "hydraulicnode") {
            ShaftsDesc::HydraulicNode n;
            n.name = c.attr("name");
            n.compliance = c.number("compliance", 1.0e-10);
            n.pressure = c.number("pressure", 0.0);
            if (n.name.empty() || n.name == "tank" || !(n.compliance > 0.0)) {
                warn("<shafts><hydraulicnode> needs name= (not \"tank\") and compliance > 0 - ignored");
                continue;
            }
            s.hydraulicNodes.push_back(n);
            continue;
        }
        if (c.name() == "pipe") {
            ShaftsDesc::Pipe p;
            p.name = c.attr("name");
            p.from = c.attr("from");
            p.to = c.attr("to");
            p.length = c.number("length", 1.0);
            p.diameter = c.number("diameter", 0.01);
            p.density = c.number("density", 800.0);
            p.viscosity = c.number("viscosity", 1.0e-5);
            p.flow = c.number("flow", 0.0);
            p.maxFlow = c.number("maxflow", 0.0);  // v49
            p.pumping = c.boolean("pumping", false);
            if (p.pumping && !(p.maxFlow > 0.0)) {
                warn("<shafts><pipe pumping> needs maxflow > 0 - pumping ignored");
                p.pumping = false;
            }
            if (p.name.empty() || p.from.empty() || p.to.empty() || p.from == p.to || !(p.length > 0.0) ||
                !(p.diameter > 0.0) || !(p.density > 0.0) || p.viscosity < 0.0) {
                warn("<shafts><pipe> needs name=, from= / to= (different nodes or \"tank\"), length > 0, "
                     "diameter > 0, density > 0 and viscosity >= 0 - ignored");
                continue;
            }
            s.pipes.push_back(p);
            continue;
        }
        if (c.name() == "pump") {
            ShaftsDesc::Pump p;
            p.name = c.attr("name");
            p.shaft = c.attr("shaft");
            p.from = c.attr("from");
            p.to = c.attr("to");
            if (p.from.empty()) p.from = "tank";
            p.displacement = c.number("displacement", 0.0);
            if (p.shaft.empty() || p.to.empty() || p.from == p.to || !(p.displacement > 0.0)) {
                warn("<shafts><pump> needs shaft=, to= (from= defaults to \"tank\", different from to=) and "
                     "displacement > 0 - ignored");
                continue;
            }
            s.pumps.push_back(p);
            continue;
        }
        if (c.name() == "cylinder") {  // v49
            ShaftsDesc::Cylinder y;
            y.name = c.attr("name");
            y.joint = c.attr("joint");
            y.in = c.attr("in");
            y.out = c.attr("out");
            y.areaIn = c.number("areain", 0.0);
            y.areaOut = c.number("areaout", 0.0);
            if (y.joint.empty() || y.in.empty() || y.out.empty() || y.in == y.out || !(y.areaIn > 0.0) ||
                !(y.areaOut > 0.0)) {
                warn("<shafts><cylinder> needs joint=, in= / out= (different nodes or \"tank\"), areain > 0 and "
                     "areaout > 0 - ignored");
                continue;
            }
            s.cylinders.push_back(y);
            continue;
        }
        if (c.name() == "reliefvalve") {  // v49
            ShaftsDesc::ReliefValve v;
            v.name = c.attr("name");
            v.node = c.attr("node");
            v.to = c.attr("to");
            if (v.to.empty()) v.to = "tank";
            v.cracking = c.number("cracking", 0.0);
            v.fullOpen = c.number("fullopen", v.cracking);
            v.area = c.number("area", 0.0);
            v.drains = int(c.number("drains", 6.0));
            v.length = c.number("length", 0.1);
            v.density = c.number("density", 800.0);
            v.viscosity = c.number("viscosity", 1.0e-5);
            if (v.node.empty() || v.node == v.to || v.drains < 1 || !(v.area > 0.0) || !(v.length > 0.0) ||
                !(v.density > 0.0) || v.viscosity < 0.0 || (v.drains > 1 && !(v.fullOpen > v.cracking))) {
                warn("<shafts><reliefvalve> needs node= (different from to=), area > 0, drains >= 1, "
                     "fullopen > cracking (when drains > 1), length > 0, density > 0 and viscosity >= 0 - ignored");
                continue;
            }
            s.reliefValves.push_back(v);
            continue;
        }
        if (c.name() == "spoolvalve") {  // v50
            ShaftsDesc::SpoolValve v;
            v.name = c.attr("name");
            {
                std::istringstream in(c.attr("ports"));
                std::string w;
                while (in >> w) v.ports.push_back(w);
            }
            std::set<std::string> portSet(v.ports.begin(), v.ports.end());
            bool bad = v.ports.empty() || portSet.size() != v.ports.size() || portSet.count("tank") > 0;
            warnUnknownChildren(c, {"stage"}, "<spoolvalve>", warn);
            for (const auto& g : c.children()) {
                if (g.name() != "stage") continue;
                ShaftsDesc::SpoolValve::Stage st;
                st.time = g.number("time", 0.0);
                if (!v.stages.empty() && !(st.time > v.stages.back().time)) bad = true;
                std::set<std::string> used;
                std::stringstream all(g.attr("links"));
                std::string part;
                while (std::getline(all, part, ',')) {
                    std::istringstream in(part);
                    std::vector<std::string> grp;
                    std::string w;
                    while (in >> w) {
                        if (!portSet.count(w) || !used.insert(w).second) bad = true;
                        grp.push_back(w);
                    }
                    if (!grp.empty()) st.links.push_back(grp);
                }
                v.stages.push_back(st);
            }
            if (bad || v.stages.empty()) {
                warn("<shafts><spoolvalve> needs distinct ports= (nodes, not tank) and <stage time links> with "
                     "increasing time and links of listed ports, each port at most once per stage - ignored");
                continue;
            }
            s.spoolValves.push_back(v);
            continue;
        }
        if (c.name() == "shaft") {
            ShaftsDesc::Shaft sh;
            sh.name = c.attr("name");
            if (sh.name.empty()) {
                warn("<shafts><shaft> needs name= - ignored");
                continue;
            }
            sh.inertia = c.number("inertia", 0.0);
            if (!(sh.inertia > 0.0)) sh.inertia = 0.0;
            sh.w0 = c.number("w0", 0.0);
            sh.damping = c.number("damping", 0.0);
            if (!(sh.damping > 0.0)) sh.damping = 0.0;
            s.shafts.push_back(sh);
        } else if (c.name() == "gear") {
            ShaftsDesc::Gear g;
            g.name = c.attr("name");
            g.a = c.attr("a");
            g.b = c.attr("b");
            g.ratio = c.number("ratio", 1.0);
            // v40: ratios="時刻 比 時刻 比 ..."（時刻は増える順、比は 0 以外）。
            bool goodRatios = true;
            {
                std::vector<double> buf(2 * 1024, 0.0);
                const std::size_t got = c.numbers("ratios", buf.data(), buf.size());
                if (got % 2 != 0) goodRatios = false;
                for (std::size_t i = 0; i + 1 < got; i += 2) {
                    if ((!g.ratioTime.empty() && !(buf[i] > g.ratioTime.back())) || buf[i + 1] == 0.0)
                        goodRatios = false;
                    g.ratioTime.push_back(buf[i]);
                    g.ratioValue.push_back(buf[i + 1]);
                }
            }
            if (g.a.empty() || g.b.empty() || g.ratio == 0.0 || !goodRatios) {
                warn("<shafts><gear> needs a=, b=, a nonzero ratio= and ratios= as increasing time / "
                     "nonzero ratio pairs - ignored");
                continue;
            }
            s.gears.push_back(g);
        } else if (c.name() == "planetary") {
            ShaftsDesc::Planetary p;
            p.carrier = c.attr("carrier");
            p.sun = c.attr("sun");
            p.ring = c.attr("ring");
            p.k = c.number("k", 1.0);
            if (p.carrier.empty() || p.sun.empty() || p.ring.empty() || !(p.k > 0.0)) {
                warn("<shafts><planetary> needs carrier=, sun=, ring= and k > 0 - ignored");
                continue;
            }
            s.planetaries.push_back(p);
        } else if (c.name() == "clutch") {
            // v39: torque= / viscosity= は「時刻 値 時刻 値 ...」（時刻は増える順、値は 0 以上）。
            ShaftsDesc::Clutch k;
            k.name = c.attr("name");
            k.a = c.attr("a");
            k.b = c.attr("b");
            bool good = !k.a.empty() && k.a != k.b;
            auto readPairs = [&](const char* name, std::vector<double>& t, std::vector<double>& v) {
                std::vector<double> buf(2 * 1024, 0.0);
                const std::size_t got = c.numbers(name, buf.data(), buf.size());
                if (got % 2 != 0) good = false;
                for (std::size_t i = 0; i + 1 < got; i += 2) {
                    if ((!t.empty() && !(buf[i] > t.back())) || buf[i + 1] < 0.0) good = false;
                    t.push_back(buf[i]);
                    v.push_back(buf[i + 1]);
                }
            };
            readPairs("torque", k.torqueTime, k.torque);
            readPairs("viscosity", k.viscosityTime, k.viscosity);
            if (!good) {
                warn("<shafts><clutch> needs a= (and b= other than a, empty = brake) and torque= / "
                     "viscosity= as increasing time / non-negative value pairs - ignored");
                continue;
            }
            s.clutches.push_back(k);
        } else if (c.name() == "torqueconverter") {
            // v47: geometry= / efficiency= は「速度比 値 速度比 値 ...」（速度比は増える順、2 組以上）。
            ShaftsDesc::TorqueConverter k;
            k.pump = c.attr("pump");
            k.turbine = c.attr("turbine");
            k.density = c.number("density", 890.0);
            k.diameter = c.number("diameter", 0.0);
            bool good = !k.pump.empty() && !k.turbine.empty() && k.pump != k.turbine && k.density > 0.0 &&
                        k.diameter > 0.0;
            auto readTable = [&](const char* name, std::vector<double>& x, std::vector<double>& v) {
                std::vector<double> buf(2 * 1024, 0.0);
                const std::size_t got = c.numbers(name, buf.data(), buf.size());
                if (got % 2 != 0 || got < 4) good = false;
                for (std::size_t i = 0; i + 1 < got; i += 2) {
                    if (!x.empty() && !(buf[i] > x.back())) good = false;
                    x.push_back(buf[i]);
                    v.push_back(buf[i + 1]);
                }
            };
            readTable("geometry", k.geometryRatio, k.geometry);
            readTable("efficiency", k.efficiencyRatio, k.efficiency);
            if (!good) {
                warn("<shafts><torqueconverter> needs pump=, turbine= (different shafts), diameter > 0, density > 0 "
                     "and geometry= / efficiency= as 2 or more increasing speed ratio / value pairs - ignored");
                continue;
            }
            s.torqueConverters.push_back(k);
        } else if (c.name() == "jointlink") {
            ShaftsDesc::JointLink l;
            l.shaft = c.attr("shaft");
            l.joint = c.attr("joint");
            if (l.shaft.empty() || l.joint.empty()) {
                warn("<shafts><jointlink> needs shaft= and joint= - ignored");
                continue;
            }
            s.jointLinks.push_back(l);
        } else if (c.name() == "electricmotor") {
            ShaftsDesc::ElectricMotor m;
            m.shaft = c.attr("shaft");
            m.voltage = c.number("voltage", 0.0);
            m.resistance = c.number("resistance", 1.0);
            m.inductance = c.number("inductance", 0.0);
            m.torqueConstant = c.number("torqueconstant", 1.0);
            m.emfConstant = c.number("emfconstant", 1.0);
            if (m.shaft.empty() || !(m.resistance > 0.0) || m.inductance < 0.0) {
                warn("<shafts><electricmotor> needs shaft=, resistance > 0 and inductance >= 0 - "
                     "ignored");
                continue;
            }
            s.motors.push_back(m);
        } else if (c.name() == "engine") {
            // table="rpm トルク rpm トルク ..."（rpm は増える順）。表が無ければ torque= の一定。
            ShaftsDesc::Engine g;
            g.shaft = c.attr("shaft");
            std::vector<double> v(2 * 256, 0.0);
            const std::size_t got = c.numbers("table", v.data(), v.size());
            bool sorted = true;
            for (std::size_t i = 0; i + 1 < got; i += 2) {
                if (!g.rpm.empty() && !(v[i] > g.rpm.back())) sorted = false;
                g.rpm.push_back(v[i]);
                g.torque.push_back(v[i + 1]);
            }
            g.defaultTorque = c.number("torque", 0.0);
            g.throttle = c.number("throttle", 1.0);
            g.targetRpm = c.number("targetrpm", 0.0);  // v37: > 0 で回転数の制御器
            g.pGain = c.number("pgain", 0.0);
            g.dGain = c.number("dgain", 0.0);
            g.iGain = c.number("igain", 0.0);
            g.iRange = c.number("irange", 0.0);
            if (g.shaft.empty() || got % 2 != 0 || !sorted) {
                warn("<shafts><engine> needs shaft= and table= as increasing rpm / torque pairs - "
                     "ignored");
                continue;
            }
            s.engines.push_back(g);
        } else if (c.name() == "combustionengine") {
            // v51: friction="cfr0 cfr1 cfr2"（bar）、throttle="時刻 値 時刻 値 ..."（時刻は増える順、値は 0〜1）。
            ShaftsDesc::CombustionEngine g;
            g.name = c.attr("name");
            g.shaft = c.attr("shaft");
            g.displacement = c.number("displacement", 0.0);
            g.maxTorque = c.number("maxtorque", 0.0);
            g.maxTorqueRpm = c.number("maxtorquerpm", 0.0);
            g.idleRpm = c.number("idlerpm", 0.0);
            g.maxRpm = c.number("maxrpm", 0.0);
            double cfr[3] = {g.cfr0, g.cfr1, g.cfr2};
            const std::size_t nf = c.numbers("friction", cfr, 3);
            if (nf == 3) {
                g.cfr0 = cfr[0];
                g.cfr1 = cfr[1];
                g.cfr2 = cfr[2];
            }
            g.airFuel = c.number("airfuel", g.airFuel);
            g.heatValue = c.number("heatvalue", g.heatValue);
            g.volumetric = c.number("volumetric", g.volumetric);
            g.volumetricCurve = c.number("volumetriccurve", g.volumetricCurve);
            g.idleAngle = c.number("idleangle", g.idleAngle);
            g.maxAngle = c.number("maxangle", g.maxAngle);
            g.revolutions = c.number("revolutions", g.revolutions);
            bool good = !g.shaft.empty() && g.displacement > 0.0 && g.maxTorque > 0.0 && g.maxTorqueRpm > 0.0 &&
                        g.idleRpm > 0.0 && g.idleRpm < g.maxTorqueRpm && g.maxRpm >= 0.0 &&
                        (nf == 0 || nf == 3) && g.airFuel > 0.0 && g.heatValue > 0.0 && g.volumetric > 0.0 &&
                        g.volumetricCurve >= 0.0 && g.idleAngle >= 0.0 && g.maxAngle > g.idleAngle &&
                        g.maxAngle <= 90.0 && g.revolutions > 0.0;
            std::vector<double> buf(2 * 1024, 0.0);
            const std::size_t got = c.numbers("throttle", buf.data(), buf.size());
            if (got % 2 != 0) good = false;
            for (std::size_t i = 0; i + 1 < got; i += 2) {
                if ((!g.throttleTime.empty() && !(buf[i] > g.throttleTime.back())) || buf[i + 1] < 0.0 ||
                    buf[i + 1] > 1.0)
                    good = false;
                g.throttleTime.push_back(buf[i]);
                g.throttle.push_back(buf[i + 1]);
            }
            if (!good) {
                warn("<shafts><combustionengine> needs shaft=, displacement > 0, maxtorque > 0, "
                     "0 < idlerpm < maxtorquerpm, idleangle < maxangle <= 90, friction= as 3 numbers and "
                     "throttle= as increasing time / 0..1 pairs - ignored");
                continue;
            }
            s.combustionEngines.push_back(g);
        }
    }
    return s;
}

xml::Element terrainElement(const TerrainDesc& t) {
    xml::Element e("terrain");
    e.set("data", t.data);
    if (!t.guid.empty()) e.set("guid", t.guid);
    setVec3(e, "pos", t.position);
    if (!isZero(t.rotation)) setVec3(e, "euler", t.rotation);  // 回転なしは書かない
    setColor(e, "rgba", t.color);
    e.setNumber("roughness", t.roughness, 4);
    e.setNumber("metallic", t.metallic, 4);
    if (t.deform) {
        e.setBool("deform", true);
        if (t.depth > 0.0) e.setNumber("depth", t.depth, 6);
        if (!t.soil.empty()) e.set("soil", t.soil);
        for (const auto& d : t.diggers) {
            xml::Element c("digger");
            c.set("body", d.body);
            const double cut[6] = {d.cutA.x, d.cutA.y, d.cutA.z, d.cutB.x, d.cutB.y, d.cutB.z};
            const double top[6] = {d.topA.x, d.topA.y, d.topA.z, d.topB.x, d.topB.y, d.topB.z};
            c.setNumbers("cut", cut, 6);
            c.setNumbers("top", top, 6);
            if (!isZero(d.direction)) setVec3(c, "dir", d.direction);
            if (!d.options.empty()) c.set("options", d.options);
            e.append(c);
        }
    }
    return e;
}

// 旧形式（data の無い <terrain>）だけが持つ属性。
constexpr const char* kTerrainLegacyAttrs[] = {"size",    "resolution", "height",
                                               "seed",    "octaves",    "gain",
                                               "lacunarity", "scale"};

// 書いてある旧形式の属性（空白区切り、無ければ空）。旧形式の hasNoise と、
// 新形式に混ざったときの警告の文の両方がこれを使う。
std::string presentLegacyAttrs(const xml::Element& e) {
    std::string present;
    for (const char* k : kTerrainLegacyAttrs) {
        if (e.has(k)) present += std::string(present.empty() ? "" : " ") + k;
    }
    return present;
}

// 旧形式の大きさ（t の実行時の値へ）とノイズ（戻り値）。読み込みは全部既定値
// 付き。整数の属性は実数で読んでから範囲を決めて詰める（"5000" や "1e20" を
// int へそのまま変換しない）。大きさの範囲の丸めは呼び出し側の clampTerrain。
TerrainLegacyDesc terrainLegacyFromXml(const xml::Element& e, TerrainDesc& t) {
    TerrainLegacyDesc l;
    l.used = true;
    l.hasNoise = !presentLegacyAttrs(e).empty();
    t.size = e.number("size", t.size);
    t.resolution = int(roundedInteger(e.number("resolution", t.resolution), 1,
                                      kTerrainMaxResolution, t.resolution));
    t.height = e.number("height", t.height);
    l.noise = terrainNoiseFrom(
        [&e](const char* key, double fallback) { return e.number(key, fallback); }, l.noise);
    return l;
}

// 読み込みは全部既定値付き（無い属性・読めない値 = 既定値）。範囲外の値は
// clampTerrain が丸める。黙って意味が変わるもの（不正な data / guid /
// texture、新形式に混ざった旧属性）だけ警告。
// **新形式か旧形式かはここ 1 か所で決める**: 検査を通った data が空でなければ
// 新形式、それ以外（data が無い・空・不正）は旧形式として大きさを t の実行時の
// 値へ、ノイズを legacy へ読む（legacy.used = true。旧形式であること自体は警告しない =
// 古い文書は黙って開く）。
TerrainDesc terrainFromXml(const xml::Element& e, TerrainLegacyDesc& legacy,
                           Warn& warn) {
    TerrainDesc t;
    legacy = TerrainLegacyDesc{};
    t.data = e.attr("data");
    if (!t.data.empty() && !isSafeName(t.data)) {
        warn("<terrain> data=\"" + t.data +
             "\" is not a valid terrain name (letters, digits, _ and - only) - "
             "ignored");
        t.data.clear();
    }
    if (!t.data.empty()) {
        const std::string mixed = presentLegacyAttrs(e);
        if (!mixed.empty()) {
            warn("<terrain data=\"" + t.data + "\"> ignores " + mixed +
                 " (the .terrain file holds the shape)");
        }
    } else {
        legacy = terrainLegacyFromXml(e, t);
    }
    const std::string guid = e.attr("guid");
    t.guid = normalizedGuidHex(guid);
    if (!guid.empty() && t.guid.empty()) {
        warn("<terrain> guid=\"" + guid +
             "\" is not a valid guid (32 hex digits, not all zero) - ignored");
    }
    t.position = getVec3(e, "pos", t.position);
    t.rotation = getVec3(e, "euler", t.rotation);
    // 旧属性 texture / tile（層の定義は .terrain へ移った）。新旧どちらの形式でも
    // legacy に読み、読込側が層 0 へ取り込む（警告はしない = 古い文書は黙って開く）。
    if (e.has("texture")) {
        legacy.hasSurface = true;
        const std::string tex = e.attr("texture");
        if (tex.empty() || assetFileAllowed(tex)) {
            legacy.texture = tex;
        } else {
            warn("<terrain> texture=\"" + tex +
                 "\" is not allowed (assets-relative paths only) - "
                 "not moved to terrain layer 0");
        }
    }
    if (e.has("tile")) {
        legacy.hasSurface = true;
        // 読めない値は NaN（取り込む側の層の検査が既定へ倒す。範囲もそこ）。
        legacy.tile = e.number("tile", std::nan(""));
    }
    t.color = getColor(e, "rgba", t.color);
    t.roughness = e.number("roughness", t.roughness);
    t.metallic = e.number("metallic", t.metallic);
    // 掘れる地面（約束 v34）: deform="true" depth="m" soil="名前" と子の
    // <digger body="名前" cut="x y z x y z" top="x y z x y z" dir="x y z"/>（ボディの座標）。
    t.deform = e.boolean("deform", false);
    t.depth = e.number("depth", 0.0);
    if (!(t.depth > 0.0)) t.depth = 0.0;
    t.soil = e.attr("soil");
    for (const auto& c : e.children()) {
        if (c.name() != "digger") continue;
        TerrainDesc::Digger d;
        d.body = c.attr("body");
        double cut[6] = {0}, top[6] = {0};
        if (d.body.empty() || c.numbers("cut", cut, 6) != 6 || c.numbers("top", top, 6) != 6) {
            warn("<terrain><digger> needs body=, cut=\"6 numbers\" and top=\"6 numbers\" - ignored");
            continue;
        }
        d.cutA = Vec3d{cut[0], cut[1], cut[2]};
        d.cutB = Vec3d{cut[3], cut[4], cut[5]};
        d.topA = Vec3d{top[0], top[1], top[2]};
        d.topB = Vec3d{top[3], top[4], top[5]};
        d.direction = getVec3(c, "dir", Vec3d{0.0, 0.0, 0.0});
        d.options = c.attr("options");
        t.diggers.push_back(d);
    }
    if (!t.deform && !t.diggers.empty()) {
        warn("<terrain> has <digger> but not deform=\"true\" - the diggers are ignored");
    }
    return clampTerrain(t);
}

}  // namespace

xml::Element toXml(const SceneDocument& doc) {
    xml::Element root("wizengine");
    if (!doc.model.empty()) root.set("model", doc.model);
    root.setInt("version", kSceneDocVersion);
    root.append(optionElement(doc.sim));
    // 描画品質。MJCF と同じく <option> の次（「どう解くか」の次に
    // 「どう見せるか」）。節を持たない文書は既定値で開くので、書くのは
    // hasVisual のときだけ。
    if (doc.hasVisual) {
        xml::Element v = visualElement(doc.render);
        xml::Element marks = marksElement(doc.marks);
        if (!marks.attributes().empty()) v.append(std::move(marks));
        root.append(std::move(v));
    }

    // <asset>: メッシュ（glTF）とイベントアセット（ノードの中身）。どちらも
    // 「名前で参照される素材」なので MJCF と同じくこの節にまとめる。
    if (!doc.meshes.empty() || !doc.eventAssets.empty() || !doc.formulas.empty() ||
        !doc.prefabs.empty() || !doc.nodebeams.empty() || !doc.fonts.empty() ||
        !doc.uiAssets.empty()) {
        xml::Element asset("asset");
        for (const auto& m : doc.meshes) {
            xml::Element e("mesh");
            e.set("name", m.name);
            e.set("file", m.file);
            e.setNumber("scale", m.scale);
            asset.append(std::move(e));
        }
        for (const auto& a : doc.eventAssets) {
            asset.append(eventAssetElement(a));
        }
        for (const auto& f : doc.formulas) asset.append(formula::formulaElement(f));
        for (const auto& pf : doc.prefabs) asset.append(prefabElement(pf));
        // ノード＆ビーム構造: グローバル（file あり）は参照だけ、ローカルは中身ごと。
        for (const auto& nb : doc.nodebeams) {
            asset.append(nodebeam::nodeBeamElement(nb, nb.file.empty()));
        }
        for (const auto& f : doc.fonts) asset.append(ui::fontElement(f));
        for (const auto& u : doc.uiAssets) asset.append(ui::uiAssetElement(u));
        root.append(std::move(asset));
    }

    xml::Element world("worldbody");
    if (doc.hasEnvironment) {
        xml::Element e("environment");
        e.set("hdr", doc.environment.hdr);
        e.setNumber("intensity", doc.environment.intensity);
        // 背景としても出すか（光としてだけ使うのが既定）。
        e.setBool("skybox", doc.environment.skybox);
        // 背景だけ別のパノラマ（既定 = 無し = 書かない）。
        if (!doc.environment.sky.empty()) e.set("sky", doc.environment.sky);
        if (doc.environment.skyIntensity > 0.0) {
            e.setNumber("skyintensity", doc.environment.skyIntensity);
        }
        world.append(std::move(e));
    }
    if (doc.hasGround) {
        xml::Element g("ground");
        // 削除した地面だけ書く（既定 = ある。書かない文書は従来どおり地面あり）。
        if (!doc.ground.enabled) g.setBool("enabled", false);
        // 置き場所は既定（原点・回転なし）でなければ書く（従来の文書を太らせない）。
        if (!isZero(doc.ground.position)) setVec3(g, "pos", doc.ground.position);
        if (!isZero(doc.ground.rotation)) setVec3(g, "euler", doc.ground.rotation);
        g.setNumber("size", doc.ground.half);
        g.setNumber("visual", doc.ground.visualHalf);
        g.set("texture", doc.ground.texture);
        g.setNumber("tile", doc.ground.tile);
        setColor(g, "rgba", doc.ground.tint);
        g.setNumber("roughness", doc.ground.roughness, 4);
        g.setNumber("metallic", doc.ground.metallic, 4);
        world.append(std::move(g));
    }
    // テレインは持っているときだけ（無い文書の保存ファイルを太らせない）。
    if (doc.hasTerrain) world.append(terrainElement(doc.terrain));
    for (const auto& l : doc.lights) world.append(lightElement(l));
    for (std::size_t i = 0; i < doc.cameras.size(); ++i) {
        world.append(cameraElement(doc.cameras[i], i, doc.bodies));
    }
    for (const auto& b : doc.bodies) world.append(bodyElement(b));
    for (const auto& c : doc.cables) world.append(cableElement(c, doc.bodies));
    for (const auto& m : doc.emitters) world.append(emitterElement(m, doc.bodies));
    for (const auto& c : doc.cloths) world.append(clothElement(c, doc.bodies));
    for (const auto& a : doc.audioSources) world.append(audioSourceElement(a, doc.bodies));
    if (doc.hasAudioListener) world.append(audioListenerElement(doc.audioListener, doc.bodies));
    // 水面と流体粒子（持っているときだけ = 無い文書の保存ファイルを太らせない）。
    if (doc.hasWater) world.append(waterElement(doc.water));
    if (doc.hasFluid) world.append(fluidElement(doc.fluid));
    for (const auto& c : doc.canvases) world.append(ui::canvasElement(c));
    root.append(std::move(world));

    if (!doc.joints.empty()) {
        xml::Element eq("equality");
        for (const auto& j : doc.joints) eq.append(jointElement(j, doc.bodies));
        root.append(std::move(eq));
    }
    if (!doc.shafts.empty()) root.append(shaftsElement(doc.shafts));  // シャフト網（v35）

    // ルートの <events> は「ワールドに付いているイベントアセット」。中身
    // （ノード）は <asset> にあるので、ここには参照だけが並ぶ。節そのものを
    // 書くのは hasEvents のときだけ - 節が無い文書は「指定なし」= 既定の
    // 構成（マウス操作スクリプト）で開く、という意味になる（ライトと同じ）。
    if (doc.hasEvents) {
        xml::Element ev("events");
        for (const auto& name : doc.worldEvents) {
            xml::Element e("event");
            e.set("name", name);
            ev.append(std::move(e));
        }
        root.append(std::move(ev));
    }

    // 制御器。持っているときだけ書く（無い文書を太らせない）。
    if (!doc.controllers.empty() || !doc.params.empty() || !doc.charts.empty() ||
        !doc.tables.empty() || !doc.transmissions.empty() || !doc.jumps.empty()) {
        xml::Element ctl("control");
        for (const auto& c : doc.controllers) {
            xml::Element e("controller");
            e.set("formula", c.formula);
            e.setNumber("period", c.period);
            if (!c.enabled) e.setBool("enabled", false);
            ctl.append(std::move(e));
        }
        for (const auto& p : doc.params) {
            xml::Element e("param");
            e.set("name", p.name);
            e.setNumber("value", p.value);
            e.setNumber("min", p.min);
            e.setNumber("max", p.max);
            if (p.step > 0.0) e.setNumber("step", p.step);
            if (!p.label.empty()) e.set("label", p.label);
            if (!p.options.empty()) e.set("options", p.options);
            ctl.append(std::move(e));
        }
        for (const auto& c : doc.charts) {
            xml::Element e("chart");
            e.set("title", c.title);
            std::string sig;
            for (const auto& x : c.signals) sig += (sig.empty() ? "" : " ") + x;
            e.set("signals", sig);
            e.setNumber("span", c.span);
            ctl.append(std::move(e));
        }
        // 表（CSV）。既定値と同じ属性は書かない。
        for (const auto& t : doc.tables) {
            const TableDesc d;
            xml::Element e("table");
            e.set("name", t.name);
            e.set("file", t.file);
            if (t.rate != d.rate) e.setNumber("rate", t.rate);
            if (!t.time.empty()) e.set("time", t.time);
            if (t.loop != d.loop) e.setBool("loop", t.loop);
            if (t.outside != d.outside) e.set("outside", t.outside);
            if (!t.columns.empty()) e.set("columns", t.columns);
            ctl.append(std::move(e));
        }
        for (const auto& t : doc.transmissions) {
            ctl.append(wizengine::transmission::transmissionElement(t));
        }
        for (const auto& j : doc.jumps) {
            xml::Element e("jump");
            e.setNumber("time", j.time);
            e.set("ref", j.ref);
            if (!j.bodies.empty()) e.set("bodies", j.bodies);
            setVec3(e, "pos", j.pos);
            e.set("quat", xml::formatNumber(j.quat[0]) + " " + xml::formatNumber(j.quat[1]) + " " +
                              xml::formatNumber(j.quat[2]) + " " + xml::formatNumber(j.quat[3]));
            ctl.append(std::move(e));
        }
        root.append(std::move(ctl));
    }
    return root;
}

std::string toXmlText(const SceneDocument& doc) {
    return xml::write(toXml(doc));
}

SceneDocument fromXml(const xml::Element& root,
                      std::vector<std::string>* warnings) {
    Warn warn(warnings);
    SceneDocument doc;
    doc.model = root.attr("model");

    // 新しい版の文書は読める範囲で読む（属性を足すだけなら版は上がらない
    // 約束なので、ここに来るのは意味の変わる変更があったときだけ）。
    const int version = root.integer("version", kSceneDocVersion);
    if (version > kSceneDocVersion) {
        warn("document version " + std::to_string(version) +
             " is newer than this build (" +
             std::to_string(kSceneDocVersion) +
             ") - reading what is understood");
    }

    warnUnknownChildren(
        root, {"option", "visual", "asset", "worldbody", "equality", "events", "control", "shafts"},
        "<wizengine>", warn);

    if (const xml::Element* o = root.first("option")) {
        doc.sim = clampSim(optionFromXml(*o, doc.sim, warn));
        doc.hasSim = true;
    }

    if (const xml::Element* v = root.first("visual")) {
        doc.render = visualFromXml(*v, doc.render, warn);
        if (const xml::Element* m = v->first("marks")) doc.marks = marksFromXml(*m, doc.marks);
        doc.hasVisual = true;
    }

    if (const xml::Element* asset = root.first("asset")) {
        // <event>（イベントアセット）はここでは名前だけ見て、中身は
        // worldbody を読んだあとで取り込む（ノードの対象番号をオブジェクト
        // 一覧と突き合わせて検証するため）。
        warnUnknownChildren(*asset,
                            {"mesh", "event", "formula", "prefab", "nodebeam", ui::kFontTag,
                             ui::kUiAssetTag},
                            "<asset>", warn);
        // UI のフォントと UI アセット（ui/UiXml.h。フォントを先に読む）。
        ui::readUiAssets(*asset, doc.fonts, doc.uiAssets, warn);
        // 計算式アセット。名前はイベントと同じ規則（英数字と _ -）。
        for (const xml::Element* fe : asset->all("formula")) {
            Warn fw(warn, "<asset>: ");  // 上限は文書全体で 1 つ
            formula::FormulaGraphDesc g = formula::formulaFromXml(*fe, fw);
            const std::string name = sanitizeEventName(g.name);
            if (name.empty()) {
                warn("<asset>: <formula> needs name=\"...\" (letters, digits, "
                     "_ and - only) - ignored");
                continue;
            }
            bool dup = false;
            for (const auto& prev : doc.formulas) {
                if (prev.name == name) dup = true;
            }
            if (dup) {
                warn("<asset>: <formula name=\"" + name +
                     "\"> duplicates an earlier one - ignored");
                continue;
            }
            g.name = name;
            if (!g.file.empty() && !assetFileAllowed(g.file)) {
                warn("<asset>: <formula name=\"" + name + "\"> file=\"" + g.file +
                     "\" is not allowed (assets-relative paths only) - ignored");
                continue;
            }
            doc.formulas.push_back(std::move(g));
        }
        for (const xml::Element* me : asset->all("mesh")) {
            MeshAssetDesc m;
            m.name = me->attr("name");
            m.file = me->attr("file");
            m.scale = me->number("scale", 1.0);
            if (m.scale <= 1e-9) m.scale = 1.0;
            if (m.name.empty()) {
                warn("<mesh file=\"" + m.file +
                     "\"> has no name - ignored");
                continue;
            }
            if (!assetFileAllowed(m.file)) {
                warn("<mesh name=\"" + m.name + "\"> file=\"" + m.file +
                     "\" is not allowed (assets-relative paths only) - "
                     "ignored");
                continue;
            }
            bool dup = false;
            for (const auto& prev : doc.meshes) {
                if (prev.name == m.name) { dup = true; break; }
            }
            if (dup) {
                warn("<mesh name=\"" + m.name + "\" file=\"" + m.file +
                     "\"> duplicates an earlier name - ignored");
                continue;
            }
            doc.meshes.push_back(std::move(m));
        }
        // プレハブ。名前の規則はイベントと同じ。メッシュ部品の参照は
        // 上で読み終えたメッシュ一覧と突き合わせる。
        for (const xml::Element* pe : asset->all("prefab")) {
            const std::string name = sanitizeEventName(pe->attr("name"));
            if (name.empty()) {
                warn("<asset>: <prefab> needs name=\"...\" (letters, digits, "
                     "_ and - only) - ignored");
                continue;
            }
            bool dup = false;
            for (const auto& prev : doc.prefabs) dup = dup || prev.name == name;
            if (dup) {
                warn("<asset>: <prefab name=\"" + name + "\"> duplicates an earlier one - ignored");
                continue;
            }
            const std::string label = "<prefab name=\"" + name + "\">";
            PrefabDesc d;
            d.name = name;
            // 参照（グローバルのプレハブ）。中身はファイルから入れる（Scene）。
            if (pe->has("file")) {
                d.file = pe->attr("file");
                if (!assetFileAllowed(d.file)) {
                    warn("<asset>: " + label + " file=\"" + d.file +
                         "\" is not allowed (assets-relative paths only) - ignored");
                    continue;
                }
                if (!pe->children().empty()) {
                    warn("<asset>: " + label + " file=\"" + d.file +
                         "\" - the <part> written here are ignored (the file holds them)");
                }
                doc.prefabs.push_back(std::move(d));
                continue;
            }
            warnUnknownChildren(*pe, {"part"}, label.c_str(), warn);
            for (const xml::Element* part : pe->all("part")) {
                d.parts.push_back(partFromXml(*part, doc.meshes, label, warn));
            }
            doc.prefabs.push_back(std::move(d));
        }
        // ノード＆ビーム構造（nodebeam/NodeBeamXml.h）。名前の規則はプレハブと同じ。
        for (const xml::Element* ne : asset->all("nodebeam")) {
            const std::string name = sanitizeEventName(ne->attr("name"));
            if (name.empty()) {
                warn("<asset>: <nodebeam> needs name=\"...\" (letters, digits, "
                     "_ and - only) - ignored");
                continue;
            }
            bool dup = false;
            for (const auto& prev : doc.nodebeams) dup = dup || prev.name == name;
            if (dup) {
                warn("<asset>: <nodebeam name=\"" + name + "\"> duplicates an earlier one - ignored");
                continue;
            }
            nodebeam::NodeBeamDesc d;
            d.name = name;
            // 参照（グローバルの資産）。中身はファイルから入れる（Scene）。
            if (ne->has("file")) {
                d.file = ne->attr("file");
                if (!assetFileAllowed(d.file)) {
                    warn("<asset>: <nodebeam name=\"" + name + "\"> file=\"" + d.file +
                         "\" is not allowed (assets-relative paths only) - ignored");
                    continue;
                }
                if (!ne->children().empty()) {
                    warn("<asset>: <nodebeam name=\"" + name + "\"> file=\"" + d.file +
                         "\" - the contents written here are ignored (the file holds them)");
                }
                doc.nodebeams.push_back(std::move(d));
                continue;
            }
            nodebeam::nodeBeamFromXml(*ne, d, warn);
            doc.nodebeams.push_back(std::move(d));
        }
    }

    if (const xml::Element* world = root.first("worldbody")) {
        warnUnknownChildren(*world,
                            {"environment", "ground", "terrain", "light", "camera",
                             "body", "cable", "emitter", "cloth", "audiosource", "audiolistener", "water",
                             "fluid", ui::kCanvasTag},
                            "<worldbody>", warn);

        // 環境光と地面は worldbody 直下の単一要素。2 個目以降は警告して無視。
        const auto envs = world->all("environment");
        if (!envs.empty()) {
            doc.hasEnvironment = true;
            const xml::Element& e = *envs[0];
            if (e.has("hdr")) {
                const std::string hdr = e.attr("hdr");
                if (hdr.empty() || assetFileAllowed(hdr)) {
                    doc.environment.hdr = hdr;
                } else {
                    warn("<environment> hdr=\"" + hdr +
                         "\" is not allowed (assets-relative paths only) - "
                         "loading no environment");
                    doc.environment.hdr.clear();
                }
            }
            doc.environment.intensity =
                e.number("intensity", doc.environment.intensity);
            doc.environment.skybox =
                e.boolean("skybox", doc.environment.skybox);
            if (e.has("sky")) {
                const std::string sky = e.attr("sky");
                if (sky.empty() || assetFileAllowed(sky)) {
                    doc.environment.sky = sky;
                } else {
                    warn("<environment> sky=\"" + sky +
                         "\" is not allowed (assets-relative paths only) - "
                         "using the environment map as the background");
                    doc.environment.sky.clear();
                }
            }
            doc.environment.skyIntensity =
                e.number("skyintensity", doc.environment.skyIntensity);
            doc.environment = clampEnvironment(doc.environment);
            if (envs.size() > 1) {
                warn("multiple <environment> elements - using the first");
            }
        }
        const auto grounds = world->all("ground");
        if (!grounds.empty()) {
            doc.hasGround = true;
            const xml::Element& g = *grounds[0];
            doc.ground.enabled = g.boolean("enabled", doc.ground.enabled);
            doc.ground.position = getVec3(g, "pos", doc.ground.position);
            doc.ground.rotation = getVec3(g, "euler", doc.ground.rotation);
            doc.ground.half = g.number("size", doc.ground.half);
            doc.ground.visualHalf = g.number("visual", doc.ground.visualHalf);
            if (g.has("texture")) {
                const std::string tex = g.attr("texture");
                if (tex.empty() || assetFileAllowed(tex)) {
                    doc.ground.texture = tex;
                } else {
                    warn("<ground> texture=\"" + tex +
                         "\" is not allowed (assets-relative paths only) - "
                         "using the checkerboard");
                    doc.ground.texture.clear();
                }
            }
            doc.ground.tile = g.number("tile", doc.ground.tile);
            doc.ground.tint = getColor(g, "rgba", doc.ground.tint);
            doc.ground.roughness = g.number("roughness", doc.ground.roughness);
            doc.ground.metallic = g.number("metallic", doc.ground.metallic);
            doc.ground = clampGround(doc.ground);
            if (grounds.size() > 1) {
                warn("multiple <ground> elements - using the first");
            }
        }
        // テレインも worldbody 直下の単一要素。書いていなければ無し。
        const auto terrains = world->all("terrain");
        if (!terrains.empty()) {
            doc.hasTerrain = true;
            doc.terrain = terrainFromXml(*terrains[0], doc.terrainLegacy, warn);
            if (terrains.size() > 1) {
                warn("multiple <terrain> elements - using the first");
            }
        }
        // ライト・カメラを 1 つも書かない文書は「指定なし」＝初期構成で開く
        // （手書きの最小 XML が真っ暗にならないように）。
        for (const xml::Element* l : world->all("light")) {
            doc.lights.push_back(lightFromXml(*l, warn));
        }
        doc.hasLights = !doc.lights.empty();
        // body は worldbody の直下だけを見る（MJCF の入れ子 body は
        // 親からの相対姿勢なので、姿勢を合成せずに平らへ落とすと物が
        // 別の場所に出てしまう。こちらの剛体一覧は元から平ら。入れ子が
        // 書かれていたら bodyFromXml が警告する）。
        for (const xml::Element* b : world->all("body")) {
            doc.bodies.push_back(bodyFromXml(*b, doc.meshes, warn));
        }
        // カメラ（XR カメラの載る物 body は、body を全部読んだ後で解く）。
        for (const xml::Element* c : world->all("camera")) {
            doc.cameras.push_back(cameraFromXml(*c, doc.bodies, warn));
        }
        doc.hasCameras = !doc.cameras.empty();
        // ケーブル（FEA）。端の参照は body を全部読んだ後で解く。
        for (const xml::Element* c : world->all("cable")) {
            doc.cables.push_back(cableFromXml(*c, doc.bodies, warn));
        }
        // パーティクルのエミッタ（見た目だけ）。付け先も body を全部読んだ後で解く。
        for (const xml::Element* m : world->all("emitter")) {
            doc.emitters.push_back(emitterFromXml(*m, doc.bodies, warn));
        }
        // 布（見た目だけ。document/ClothTypes.h）。付け先も body を全部読んだ後で解く。
        for (const xml::Element* c : world->all("cloth")) {
            if (doc.cloths.size() >= kMaxCloths) {
                warn("more than " + std::to_string(kMaxCloths) + " <cloth> - the rest are ignored");
                break;
            }
            doc.cloths.push_back(clothFromXml(*c, doc.bodies, warn));
        }
        // オーディオ（document/AudioTypes.h）。付け先も body を全部読んだ後で解く。
        for (const xml::Element* a : world->all("audiosource")) {
            if (doc.audioSources.size() >= kMaxAudioSources) {
                warn("more than " + std::to_string(kMaxAudioSources) +
                     " <audiosource> elements - the rest are ignored");
                break;
            }
            doc.audioSources.push_back(audioSourceFromXml(*a, doc.bodies, warn));
        }
        const auto listeners = world->all("audiolistener");
        if (!listeners.empty()) {
            doc.hasAudioListener = true;
            std::vector<std::string> cameraNames;
            for (const xml::Element* c : world->all("camera")) {
                cameraNames.push_back(c->attr("name"));
            }
            doc.audioListener =
                audioListenerFromXml(*listeners[0], doc.bodies, cameraNames, warn);
            if (listeners.size() > 1) {
                warn("multiple <audiolistener> elements - using the first (Unity also "
                     "allows only one active listener)");
            }
        }
        // 水面と流体粒子（document/FluidXml.h）。どちらも単一要素。
        const auto waters = world->all("water");
        if (!waters.empty()) {
            doc.hasWater = true;
            doc.water = waterFromXml(*waters[0], warn);
            if (waters.size() > 1) warn("multiple <water> elements - using the first");
        }
        const auto fluids = world->all("fluid");
        if (!fluids.empty()) {
            doc.hasFluid = true;
            doc.fluid = fluidFromXml(*fluids[0], warn);
            if (fluids.size() > 1) warn("multiple <fluid> elements - using the first");
        }
        // UI の Canvas（ui/UiXml.h）。フォントと UI アセットの宣言は <asset> で読んだ。
        ui::readCanvases(*world, doc.fonts, doc.uiAssets, doc.canvases, warn);
    }

    if (const xml::Element* eq = root.first("equality")) {
        warnUnknownChildren(*eq, {"joint"}, "<equality>", warn);
        for (const xml::Element* j : eq->all("joint")) {
            doc.joints.push_back(jointFromXml(*j, doc.bodies, warn));
        }
    }
    if (const xml::Element* sh = root.first("shafts")) doc.shafts = shaftsFromXml(*sh, warn);

    // ---- プレハブの参照 ----------------------------------------------------
    for (auto& b : doc.bodies) {
        if (b.prefab.empty()) continue;
        bool found = false;
        for (const auto& pf : doc.prefabs) found = found || pf.name == b.prefab;
        if (!found) {
            warn("<body name=\"" + (b.name.empty() ? std::string("(unnamed)") : b.name) +
                 "\">: <prefab name=\"" + b.prefab +
                 "\"> is not declared in <asset> - ignored");
            b.prefab.clear();
        }
    }

    // ---- ノード＆ビーム構造の参照 ------------------------------------------
    // 旧書式の <softcar>（と宣言の無い softcar）は同梱の雛形を参照する宣言を足す。
    for (auto& b : doc.bodies) {
        if (b.nodebeam.empty()) continue;
        bool found = false;
        for (const auto& nb : doc.nodebeams) found = found || nb.name == b.nodebeam;
        if (!found && b.nodebeam == "softcar") {
            nodebeam::NodeBeamDesc d;
            d.name = "softcar";
            d.file = "nodebeams/softcar.xml";
            doc.nodebeams.push_back(std::move(d));
            found = true;
        }
        if (!found) {
            warn("<body name=\"" + (b.name.empty() ? std::string("(unnamed)") : b.name) +
                 "\">: <nodebeam name=\"" + b.nodebeam +
                 "\"> is not declared in <asset> - ignored");
            b.nodebeam.clear();
        }
    }

    // ---- イベントアセットと、その付け先 ------------------------------------
    // 中身（<asset> の <event>）はオブジェクトを読んだ後で取り込む: ノードの
    // 対象番号を、読み終えたオブジェクト・ライトの一覧と突き合わせて検証
    // するため（<asset> 節そのものは上で先に読んでいる - メッシュは body が
    // 参照するので順番を入れ替えられない）。
    auto assetExists = [&doc](const std::string& name) {
        for (const auto& a : doc.eventAssets) {
            if (a.name == name) return true;
        }
        return false;
    };
    if (const xml::Element* asset = root.first("asset")) {
        for (const xml::Element* e : asset->all("event")) {
            const std::string name = sanitizeEventName(e->attr("name"));
            if (name.empty()) {
                warn("<asset>: <event> needs name=\"...\" (letters, digits, "
                     "_ and - only) - ignored");
                continue;
            }
            if (assetExists(name)) {
                warn("<asset>: <event name=\"" + name +
                     "\"> duplicates an earlier one - ignored");
                continue;
            }
            // 共通化したイベント（file = イベントライブラリのファイル）。中身は
            // 読込側（Scene）がファイルから入れる - 文書層はファイルを読まない。
            if (e->has("file")) {
                const std::string file = e->attr("file");
                if (assetFileAllowed(file)) {
                    if (!e->all("node").empty() || !e->all("wire").empty()) {
                        warn("<asset>: <event name=\"" + name + "\" file=\"" + file +
                             "\"> ignores its <node> / <wire> (the file holds them)");
                    }
                    EventAssetDesc a;
                    a.name = name;
                    a.file = file;
                    doc.eventAssets.push_back(std::move(a));
                    doc.hasEvents = true;
                    continue;
                }
                warn("<asset>: <event name=\"" + name + "\" file=\"" + file +
                     "\"> is not allowed (assets-relative paths only) - reading the "
                     "nodes written here");
            }
            EventAssetDesc a =
                eventAssetFromXml(*e, doc.bodies, doc.lights, doc.hasLights,
                                  doc.joints.size(), doc.canvases.size(),
                                  "<event name=\"" + name + "\">", warn);
            a.name = name;
            doc.eventAssets.push_back(std::move(a));
            doc.hasEvents = true;
        }
    }

    // ルートの <events> は「ワールド（シーン全体）に付けるアセット」の一覧。
    // 旧形式（<events> の直下に <node> / <wire> を並べた文書）も読めるように
    // してある: 1 つのアセットにまとめてワールドへ付ける。
    if (const xml::Element* ev = root.first("events")) {
        doc.hasEvents = true;
        warnUnknownChildren(*ev, {"event", "node", "wire"}, "<events>", warn);
        if (ev->first("node") != nullptr || ev->first("wire") != nullptr) {
            std::string name = "events";
            for (int n = 2; assetExists(name); ++n) {
                name = "events" + std::to_string(n);
            }
            EventAssetDesc a = eventAssetFromXml(
                *ev, doc.bodies, doc.lights, doc.hasLights, doc.joints.size(),
                doc.canvases.size(), "<events>", warn);
            a.name = name;
            warn("<events>: <node> / <wire> written directly here is the old "
                 "format - imported as event asset \"" + name +
                 "\" attached to the world");
            doc.eventAssets.push_back(std::move(a));
            doc.worldEvents.push_back(name);
        }
        for (const xml::Element* e : ev->all("event")) {
            const std::string name = sanitizeEventName(e->attr("name"));
            if (name.empty()) {
                warn("<events>: <event> needs name=\"<asset name>\" - ignored");
                continue;
            }
            if (std::find(doc.worldEvents.begin(), doc.worldEvents.end(),
                          name) != doc.worldEvents.end()) {
                warn("<events>: <event name=\"" + name +
                     "\"> is attached twice - ignored");
                continue;
            }
            doc.worldEvents.push_back(name);
        }
    }

    // 付け先の名前がアセットに無いものは落とす（黙って何も起きないより、
    // 打ち間違いが分かるほうがよい）。オブジェクト側も同じ。
    auto pruneAttachments = [&](std::vector<std::string>& list,
                                const std::string& where) {
        for (std::size_t i = 0; i < list.size();) {
            if (assetExists(list[i])) {
                ++i;
                continue;
            }
            warn(where + ": <event name=\"" + list[i] +
                 "\"> is not declared in <asset> - ignored");
            list.erase(list.begin() + std::ptrdiff_t(i));
        }
    };
    pruneAttachments(doc.worldEvents, "<events>");
    for (auto& b : doc.bodies) {
        pruneAttachments(b.events, "<body name=\"" +
                                       (b.name.empty() ? std::string("(unnamed)")
                                                       : b.name) +
                                       "\">");
    }

    // 制御器。参照する計算式が <asset> に無いものは残す（警告だけ）: 式を
    // 後から足せば動き出す。センサ名の検査は実行時（ControlComponent）。
    if (const xml::Element* ctl = root.first("control")) {
        warnUnknownChildren(*ctl, {"controller", "param", "chart", "table", "transmission", "jump"},
                            "<control>", warn);
        for (const xml::Element* e : ctl->all("controller")) {
            ControllerDesc c;
            c.formula = e->attr("formula");
            c.period = e->number("period", c.period);
            c.enabled = e->boolean("enabled", c.enabled);
            if (sanitizeEventName(c.formula) != c.formula || c.formula.empty()) {
                warn("<controller formula=\"" + c.formula +
                     "\">: the name must be letters, digits, _ and - - ignored");
                continue;
            }
            if (c.period < 0.0) {
                warn("<controller formula=\"" + c.formula +
                     "\">: period must be >= 0 - using 0 (every step)");
            }
            bool found = false;
            for (const auto& f : doc.formulas) found = found || f.name == c.formula;
            if (!found) {
                warn("<controller formula=\"" + c.formula +
                     "\">: no <formula> with that name in <asset>");
            }
            doc.controllers.push_back(clampController(c));
        }
        for (const xml::Element* e : ctl->all("param")) {
            ParamDesc p;
            p.name = e->attr("name");
            p.min = e->number("min", p.min);
            p.max = e->number("max", p.max);
            p.value = e->number("value", p.min);
            p.step = e->number("step", 0.0);
            p.label = e->attr("label");
            p.options = e->attr("options");
            if (sanitizeEventName(p.name) != p.name || p.name.empty()) {
                warn("<param name=\"" + p.name +
                     "\">: the name must be letters, digits, _ and - - ignored");
                continue;
            }
            bool dup = false;
            for (const auto& q : doc.params) dup = dup || q.name == p.name;
            if (dup) {
                warn("<param name=\"" + p.name + "\">: duplicate name - ignored");
                continue;
            }
            const ParamDesc c = clampParam(p);
            if (c.options.empty() && (c.value != p.value || c.min != p.min || c.max != p.max)) {
                warn("<param name=\"" + p.name + "\">: value outside min..max (or min > max) "
                     "- clamped");
            }
            doc.params.push_back(c);
        }
        for (const xml::Element* e : ctl->all("chart")) {
            ChartDesc c;
            c.title = e->attr("title");
            c.span = e->number("span", c.span);
            std::istringstream in(e->attr("signals"));
            std::string tok;
            while (in >> tok) {
                if (sanitizeChartSignal(tok) != tok) {
                    warn("<chart title=\"" + c.title + "\">: signal \"" + tok +
                         "\" must be <formula>/<name> - ignored");
                    continue;
                }
                c.signals.push_back(tok);
            }
            doc.charts.push_back(clampChart(c));
        }
        // 表（CSV の時系列）。ファイルは読まない（読むのは実行時 = ControlComponent）。
        for (const xml::Element* e : ctl->all("table")) {
            TableDesc t;
            t.name = e->attr("name");
            t.file = e->attr("file");
            t.rate = e->number("rate", t.rate);
            t.time = e->attr("time");
            t.loop = e->boolean("loop", t.loop);
            if (e->has("outside")) t.outside = e->attr("outside");
            t.columns = e->attr("columns");
            const std::string label = "<table name=\"" + t.name + "\">";
            if (sanitizeEventName(t.name) != t.name || t.name.empty()) {
                warn(label + ": the name must be letters, digits, _ and - - ignored");
                continue;
            }
            bool dup = false;
            for (const auto& q : doc.tables) dup = dup || q.name == t.name;
            if (dup) {
                warn(label + ": duplicate name - ignored");
                continue;
            }
            if (doc.tables.size() >= kMaxTables) {
                warn(label + ": too many tables (max " + std::to_string(kMaxTables) +
                     ") - ignored");
                continue;
            }
            if (!tableFileAllowed(t.file)) {
                warn(label + ": file=\"" + t.file + "\" must be a .csv / .tsv / .txt path "
                     "relative to assets/ (no \"..\", no absolute path) - the table is empty");
            }
            if (t.outside != "hold" && t.outside != "zero") {
                warn(label + ": outside=\"" + t.outside +
                     "\" is unknown (hold, zero) - using hold");
            }
            if (e->has("rate") && !(t.rate >= 0.0)) {
                warn(label + ": rate must be >= 0 (0 = automatic) - using automatic");
            }
            doc.tables.push_back(clampTable(t));
        }
        for (const xml::Element* e : ctl->all("transmission")) {
            wizengine::transmission::AtDesc t = wizengine::transmission::transmissionFromXml(*e, warn);
            if (sanitizeEventName(t.name) != t.name || t.name.empty()) {
                warn("<transmission name=\"" + t.name +
                     "\">: the name must be letters, digits, _ and - - ignored");
                continue;
            }
            bool dup = false;
            for (const auto& q : doc.transmissions) dup = dup || q.name == t.name;
            if (dup) {
                warn("<transmission name=\"" + t.name + "\">: duplicate name - ignored");
                continue;
            }
            doc.transmissions.push_back(std::move(t));
        }
        for (const xml::Element* e : ctl->all("jump")) {
            JumpDesc j;
            j.time = e->number("time", j.time);
            j.ref = e->attr("ref");
            j.bodies = e->attr("bodies");
            j.pos = getVec3(*e, "pos", j.pos);
            double q[4] = {1.0, 0.0, 0.0, 0.0};
            const std::size_t got = e->numbers("quat", q, 4);
            const double n = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
            if (e->has("quat") && (got < 4 || !(n > 1e-12) || !std::isfinite(n))) {
                warn("<jump ref=\"" + j.ref + "\">: quat must be 4 numbers (w x y z) - using identity");
            } else if (got >= 4) {
                for (int k = 0; k < 4; ++k) j.quat[k] = q[k] / n;
            }
            if (j.ref.empty()) {
                warn("<jump>: ref (the body that gets the new pose) is required - ignored");
                continue;
            }
            if (!(j.time >= 0.0) || !std::isfinite(j.time)) {
                warn("<jump ref=\"" + j.ref + "\">: time must be >= 0 - using 0");
                j.time = 0.0;
            }
            doc.jumps.push_back(std::move(j));
        }
    }

    return doc;
}

bool parseXml(const std::string& text, SceneDocument& out, std::string& error,
              std::vector<std::string>* warnings) {
    xml::Element root;
    if (!xml::parse(text, root, error)) return false;
    out = fromXml(root, warnings);
    return true;
}

// ---- 計算式・プレハブのライブラリのファイル ------------------------------------
std::string formulaToLibraryXmlText(const formula::FormulaGraphDesc& graph) {
    formula::FormulaGraphDesc g = graph;
    g.file.clear();  // ファイルの中は中身そのもの
    return xml::write(formula::formulaElement(g));
}

bool parseFormulaLibraryXml(const std::string& text, formula::FormulaGraphDesc& out,
                            std::string& error, std::vector<std::string>* warnings) {
    xml::Element root;
    if (!xml::parse(text, root, error)) return false;
    Warn warn(warnings);
    if (root.name() != "formula") {
        warn("formula file: the root element is <" + root.name() +
             ">, expected <formula> - reading it anyway");
    }
    xml::Element body = root;
    body.erase("file");  // ファイルの中で自分を参照していても中身として読む
    out = formula::formulaFromXml(body, warn);
    out.name = sanitizeEventName(out.name);
    out.file.clear();
    return true;
}

std::string prefabToLibraryXmlText(const PrefabDesc& prefab,
                                   const std::vector<MeshAssetDesc>& sceneMeshes) {
    PrefabDesc d = prefab;
    d.file.clear();
    xml::Element e = prefabElement(d, true);
    // メッシュの部品が使う宣言も入れる = どのシーンで読んでも同じ見た目
    // （読む側は同じ名前の宣言が無ければ足す）。
    std::vector<xml::Element> decls;
    std::set<std::string> done;
    for (const auto& p : d.parts) {
        if (p.kind != PartKind::Mesh || p.mesh.empty() || done.count(p.mesh)) continue;
        done.insert(p.mesh);
        for (const auto& m : sceneMeshes) {
            if (m.name != p.mesh) continue;
            xml::Element me("mesh");
            me.set("name", m.name);
            me.set("file", m.file);
            if (m.scale != 1.0) me.setNumber("scale", m.scale);
            decls.push_back(std::move(me));
        }
    }
    xml::Element out("prefab");
    out.set("name", d.name);
    for (auto& m : decls) out.append(std::move(m));
    for (const auto& c : e.children()) out.append(c);
    return xml::write(out);
}

bool parsePrefabLibraryXml(const std::string& text, PrefabDesc& out,
                           std::vector<MeshAssetDesc>& meshes, std::string& error,
                           std::vector<std::string>* warnings) {
    xml::Element root;
    if (!xml::parse(text, root, error)) return false;
    Warn warn(warnings);
    if (root.name() != "prefab") {
        warn("prefab file: the root element is <" + root.name() +
             ">, expected <prefab> - reading its <part> anyway");
    }
    warnUnknownChildren(root, {"mesh", "part"}, "<prefab>", warn);
    meshes.clear();
    for (const xml::Element* me : root.all("mesh")) {
        MeshAssetDesc m;
        m.name = me->attr("name");
        m.file = me->attr("file");
        m.scale = me->number("scale", 1.0);
        if (m.scale <= 1e-9) m.scale = 1.0;
        if (m.name.empty() || !assetFileAllowed(m.file)) {
            warn("prefab file: <mesh name=\"" + m.name + "\" file=\"" + m.file +
                 "\"> needs a name and an assets-relative file - ignored");
            continue;
        }
        meshes.push_back(std::move(m));
    }
    out = PrefabDesc{};
    out.name = sanitizeEventName(root.attr("name"));
    const std::string label = "<prefab name=\"" + out.name + "\">";
    for (const xml::Element* part : root.all("part")) {
        out.parts.push_back(partFromXml(*part, meshes, label, warn));
    }
    return true;
}

// ---- イベントライブラリのファイル（assets/events/<名前>.xml）----------------
ui::NodeFieldValues uiNodeFields(const NodeDesc& n) {
    ui::NodeFieldValues in;
    in.value = n.value;
    in.vec[0] = n.vec.x;
    in.vec[1] = n.vec.y;
    in.vec[2] = n.vec.z;
    in.color[0] = n.color.r;
    in.color[1] = n.color.g;
    in.color[2] = n.color.b;
    in.text = n.text;
    return in;
}

void setUiNodeFields(NodeDesc& n, const ui::NodeFieldValues& in) {
    n.value = in.value;
    n.vec = Vec3d{in.vec[0], in.vec[1], in.vec[2]};
    n.color = Color3{float(in.color[0]), float(in.color[1]), float(in.color[2])};
    n.text = in.text;
}

std::string eventAssetToXmlText(const EventAssetDesc& asset) {
    EventAssetDesc a = asset;
    a.file.clear();  // ファイルの中は中身そのもの（自分を参照しない）
    return xml::write(eventAssetElement(a, true));
}

bool parseEventAssetXml(const std::string& text, EventAssetDesc& out, std::string& error,
                        std::vector<std::string>* warnings) {
    xml::Element root;
    if (!xml::parse(text, root, error)) return false;
    Warn warn(warnings);
    if (root.name() != "event") {
        warn("event file: the root element is <" + root.name() +
             ">, expected <event> - reading its <node> / <wire> anyway");
    }
    // 番号の範囲はどのシーンで使うかで決まるので見ない（読むシーンが見る）。
    const std::vector<BodyDesc> noBodies;
    const std::vector<LightDesc> noLights;
    out = eventAssetFromXml(root, noBodies, noLights, false, 0, 0, "<event>", warn, false);
    out.name = sanitizeEventName(root.attr("name"));
    out.file.clear();
    return true;
}

SceneDocument fromLegacyJson(const nlohmann::json& doc) {
    SceneDocument out;
    if (!doc.is_object()) return out;
    if (doc.contains("sim")) {
        out.sim = clampSim(simFromJson(doc["sim"], out.sim));
        out.hasSim = true;
    }
    if (doc.contains("lights") && doc["lights"].is_array()) {
        out.hasLights = true;
        for (const auto& l : doc["lights"]) {
            out.lights.push_back(clampLight(lightFromJson(l, LightDesc{})));
        }
    }
    if (doc.contains("cameras") && doc["cameras"].is_array()) {
        out.hasCameras = true;
        for (const auto& c : doc["cameras"]) {
            out.cameras.push_back(cameraPoseFromJson(c, CameraPose{}));
        }
    }
    if (doc.contains("objects") && doc["objects"].is_array()) {
        for (const auto& b : doc["objects"]) {
            out.bodies.push_back(clampBody(bodyFromJson(b, BodyDesc{})));
        }
    }
    if (doc.contains("joints") && doc["joints"].is_array()) {
        for (const auto& j : doc["joints"]) {
            out.joints.push_back(jointFromJson(j, JointDesc{}));
        }
    }
    // 旧 JSON（version 3）のイベントグラフは「シーンに 1 本」だった。
    // いまはアセット + 付け先なので、"events" という名前のアセットに入れて
    // ワールドへ付ける（XML の旧形式 <events><node> と同じ扱い）。
    if ((doc.contains("nodes") && doc["nodes"].is_array()) ||
        (doc.contains("wires") && doc["wires"].is_array())) {
        EventAssetDesc a;
        a.name = "events";
        if (doc.contains("nodes") && doc["nodes"].is_array()) {
            for (const auto& n : doc["nodes"]) {
                a.nodes.push_back(clampNode(nodeFromJson(n, NodeDesc{})));
            }
        }
        if (doc.contains("wires") && doc["wires"].is_array()) {
            for (const auto& w : doc["wires"]) {
                a.wires.push_back(wireFromJson(w, WireDesc{}));
            }
        }
        out.eventAssets.push_back(std::move(a));
        out.worldEvents.push_back("events");
        out.hasEvents = true;
    }
    return out;
}

}  // namespace editor
}  // namespace wizengine
