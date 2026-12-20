// ノード＆ビーム構造（汎用のソフトボディの網）のエディタ操作: edit.nodebeam.*（資産の作成・
// 複製・削除・付け外し・構造編集モード・ノード / ビームの追加・変更・削除・役割ごとの一括の
// 倍率・駆動系などの設定）と、ギズモでノードを動かす口、/scene の JSON。
// すべて PHYSICS thread（Op とギズモのドラッグ）、JSON だけ HTTP thread。
#include "scene/SceneInternal.h"

#include "nodebeam/NodeBeamEdit.h"

using namespace scene_detail;
namespace nb = wizengine::nodebeam;

namespace {

nb::Vec3 vecFromJson(const nlohmann::json& j, const nb::Vec3& base) {
    if (!j.is_object()) return base;
    return nb::Vec3{ed::jsonNumber(j, "x", base.x), ed::jsonNumber(j, "y", base.y),
                    ed::jsonNumber(j, "z", base.z)};
}
nlohmann::json vecJson(const nb::Vec3& v) { return {{"x", v.x}, {"y", v.y}, {"z", v.z}}; }

// 送られてきたキーだけノードへ書く。
void nodeFromJson(const nlohmann::json& a, nb::Node& n) {
    if (a.contains("pos")) n.pos = vecFromJson(a["pos"], n.pos);
    n.mass = ed::jsonNumber(a, "mass", n.mass);
    n.friction = ed::jsonNumber(a, "friction", n.friction);
    n.radius = ed::jsonNumber(a, "radius", n.radius);
    n.collides = ed::jsonBool(a, "collide", n.collides);
    if (a.contains("group") && a["group"].is_string()) {
        n.group = nb::sanitizeGroup(a["group"].get<std::string>());
    }
}

void beamFromJson(const nlohmann::json& a, nb::Beam& b) {
    b.k = ed::jsonNumber(a, "k", b.k);
    b.c = ed::jsonNumber(a, "c", b.c);
    b.rest = ed::jsonNumber(a, "rest", b.rest);
    b.deform = ed::jsonNumber(a, "deform", b.deform);
    b.strength = ed::jsonNumber(a, "strength", b.strength);
    if (a.contains("role") && a["role"].is_string()) {
        nb::beamRoleFromName(a["role"].get<std::string>(), b.role);
    }
    if (a.contains("bounded") && a["bounded"].is_boolean()) {
        b.kind = a["bounded"].get<bool>() ? nb::BeamKind::Bounded : nb::BeamKind::Normal;
    }
    b.lo = ed::jsonNumber(a, "lo", b.lo);
    b.hi = ed::jsonNumber(a, "hi", b.hi);
}

nlohmann::json beamJson(const nb::NodeBeamDesc& d, std::size_t i) {
    const nb::Beam& b = d.beams[i];
    const double L = (d.nodes[std::size_t(b.b)].pos - d.nodes[std::size_t(b.a)].pos).length();
    nlohmann::json j = {{"index", int(i)},
                        {"a", b.a},
                        {"b", b.b},
                        {"length", L},
                        {"k", b.k},
                        {"c", b.c},
                        {"rest", b.rest},
                        {"deform", b.deform},
                        {"strength", b.strength},
                        {"role", nb::beamRoleName(b.role)},
                        {"bounded", b.kind == nb::BeamKind::Bounded},
                        {"steer", b.steer}};
    if (b.kind == nb::BeamKind::Bounded) {
        j["lo"] = b.lo;
        j["hi"] = b.hi;
    }
    return j;
}

}  // namespace

std::string Scene::editingNodeBeamName() const {
    const int obj = editor_.nodeBeamEditObject();
    if (obj < 0 || std::size_t(obj) >= boxes_.size() || !boxes_[std::size_t(obj)].alive) {
        return std::string();
    }
    return boxes_[std::size_t(obj)].desc.nodebeam;
}

// 構造編集モードのノードをワールド座標の点へ（PHYSICS、ギズモから）。エディタの設計の
// 姿勢（desc の位置と回転）で資産のローカルへ直す。
void Scene::moveNodeBeamNode(int node, double x, double y, double z) {
    const int obj = editor_.nodeBeamEditObject();
    const std::string name = editingNodeBeamName();
    nb::NodeBeamDesc d;
    if (name.empty() || !editor_.nodeBeamAsset(name, d)) return;
    if (node < 0 || std::size_t(node) >= d.nodes.size()) return;
    const ed::BodyDesc& body = boxes_[std::size_t(obj)].desc;
    const scenemath::Quat q =
        scenemath::quatFromEulerDegrees(body.rotation.x, body.rotation.y, body.rotation.z);
    const scenemath::Vec3 local =
        q.conjugate() * (scenemath::Vec3(x, y, z) -
                         scenemath::Vec3(body.position.x, body.position.y, body.position.z));
    nb::Vec3& p = d.nodes[std::size_t(node)].pos;
    if (p.x == local.x() && p.y == local.y() && p.z == local.z()) return;
    p = nb::Vec3{local.x(), local.y(), local.z()};
    editor_.replaceNodeBeamAsset(d);
}

bool Scene::applyNodeBeamOp(const EditorState::Op& op) {
    if (op.kind.rfind("nodebeam.", 0) != 0) return false;
    const nlohmann::json& a = op.args;
    const std::string what = op.kind.substr(9);
    auto objectAt = [this](int index) -> GameObject* {
        if (index < 0 || std::size_t(index) >= boxes_.size() || !boxes_[std::size_t(index)].alive) {
            return nullptr;
        }
        return &boxes_[std::size_t(index)];
    };
    auto closeEdit = [this]() {
        editor_.setNodeBeamEditObject(-1);
        if (editor_.selKind() == EditorState::SelKind::Node) editor_.clearSel();
    };

    // ---- 構造編集モード ----------------------------------------------------
    if (what == "open") {
        GameObject* obj = objectAt(ed::jsonInt(a, "index", -1));
        if (!obj || obj->desc.nodebeam.empty() || !editor_.hasNodeBeamAsset(obj->desc.nodebeam)) {
            editor_.setStatus("ノード＆ビーム構造の付いたオブジェクトを選んでください");
            return true;
        }
        editor_.setPrefabEditObject(-1);  // プレハブ編集モードとは排他
        editor_.setNodeBeamEditObject(ed::jsonInt(a, "index", -1));
        for (auto& c : controllers_) c->setSelected(BoxController::kNone);
        editor_.clearSel();
        editor_.setStatus("構造を編集: " + obj->desc.nodebeam +
                          "（ノードをクリックで選び、ギズモで動かす）");
        return true;
    }
    if (what == "close") {
        closeEdit();
        editor_.setStatus("構造の編集を終了");
        return true;
    }
    if (what == "skin") {
        editor_.setNodeBeamShowSkin(ed::jsonBool(a, "on", false));
        return true;
    }

    // ---- 資産そのもの ------------------------------------------------------
    if (what == "add") {
        // 新しい資産: from があればその複製（ローカル = このシーン専用）、無ければ空。
        const std::string name = ed::sanitizeEventName(ed::jsonString(a, "name", ""));
        const std::string from = ed::sanitizeEventName(ed::jsonString(a, "from", ""));
        nb::NodeBeamDesc d;
        if (!from.empty() && !editor_.nodeBeamAsset(from, d)) {
            editor_.setStatus("複製元が見つかりません: " + from);
            return true;
        }
        d.name = name;
        d.file.clear();
        if (name.empty() || !editor_.addNodeBeamAsset(d)) {
            editor_.setStatus("同じ名前のノード＆ビーム構造があります: " + name);
            return true;
        }
        editor_.setStatus(from.empty() ? "ノード＆ビーム構造を作成: " + name
                                       : from + " を複製して " + name + " を作成しました");
        return true;
    }
    if (what == "remove") {
        const std::string name = ed::sanitizeEventName(ed::jsonString(a, "name", ""));
        if (name.empty() || !editor_.removeNodeBeamAsset(name)) return true;
        {
            std::lock_guard<std::mutex> lk(objectsMutex_);
            for (auto& o : boxes_) {
                if (o.desc.nodebeam == name) o.desc.nodebeam.clear();
            }
        }
        if (editingNodeBeamName().empty()) closeEdit();
        editor_.setStatus("ノード＆ビーム構造を削除: " + name);
        return true;
    }
    if (what == "attach" || what == "detach") {
        const int index = ed::jsonInt(a, "index", -1);
        GameObject* obj = objectAt(index);
        if (!obj) return true;
        const std::string name = ed::sanitizeEventName(ed::jsonString(a, "name", ""));
        if (what == "attach" && !editor_.hasNodeBeamAsset(name)) {
            editor_.setStatus("ノード＆ビーム構造が見つかりません: " + name);
            return true;
        }
        {
            std::lock_guard<std::mutex> lk(objectsMutex_);
            obj->desc.nodebeam = what == "attach" ? name : std::string();
            obj->desc = ed::clampBody(obj->desc);  // 代理（geom の無い固定のフレーム）に揃える
            obj->physDirty = true;
        }
        rebuildBody(std::size_t(index));
        if (what == "detach" && editor_.nodeBeamEditObject() == index) closeEdit();
        editor_.setStatus("#" + std::to_string(index) +
                          (what == "attach" ? " に " + name + " を付けました"
                                            : " のノード＆ビーム構造を外しました"));
        return true;
    }

    // ---- 中身の編集（asset 省略時は編集中のもの）---------------------------
    std::string name = ed::sanitizeEventName(ed::jsonString(a, "asset", ""));
    if (name.empty()) name = editingNodeBeamName();
    nb::NodeBeamDesc d;
    if (name.empty() || !editor_.nodeBeamAsset(name, d)) {
        editor_.setStatus("編集中のノード＆ビーム構造がありません");
        return true;
    }
    const int index = ed::jsonInt(a, "index", -1);
    if (what == "set") {
        d.rate = ed::jsonInt(a, "rate", d.rate);
        d.dragArea = ed::jsonNumber(a, "drag", d.dragArea);
        if (a.contains("frame") && a["frame"].is_string()) d.frameGroups = a["frame"].get<std::string>();
        if (a.contains("powertrain") && a["powertrain"].is_object()) {
            const nlohmann::json& p = a["powertrain"];
            nb::Powertrain& pt = d.powertrain;
            pt.enabled = ed::jsonBool(p, "enabled", pt.enabled);
            pt.desc.engine.maxTorque = ed::jsonNumber(p, "torque", pt.desc.engine.maxTorque);
            if (p.contains("maxrpm")) {
                pt.desc.engine.maxRpm = ed::jsonNumber(p, "maxrpm", pt.desc.engine.maxRpm);
                // 変速の上げ線は最高回転の 400 rpm 下まで（以前の作りと同じ）。
                pt.desc.gearbox.shiftUpRpm =
                    std::min(pt.desc.gearbox.shiftUpRpm, pt.desc.engine.maxRpm - 400.0);
            }
            pt.desc.gearbox.finalDrive = ed::jsonNumber(p, "final", pt.desc.gearbox.finalDrive);
            pt.desc.center.bias = ed::jsonNumber(p, "center", pt.desc.center.bias);
        }
        if (a.contains("steering") && a["steering"].is_object()) {
            d.steering.speed = ed::jsonNumber(a["steering"], "speed", d.steering.speed);
            d.steering.rate = ed::jsonNumber(a["steering"], "rate", d.steering.rate);
        }
        if (a.contains("wheel") && a["wheel"].is_object()) {
            const nlohmann::json& w = a["wheel"];
            const int wi = ed::jsonInt(w, "index", -1);
            if (wi >= 0 && std::size_t(wi) < d.wheels.size()) {
                nb::Wheel& wh = d.wheels[std::size_t(wi)];
                wh.driven = ed::jsonBool(w, "driven", wh.driven);
                wh.brake = ed::jsonNumber(w, "brake", wh.brake);
                wh.handbrake = ed::jsonNumber(w, "handbrake", wh.handbrake);
                wh.axle = ed::jsonInt(w, "axle", wh.axle);
            }
        }
        nb::clampNodeBeam(d);
        editor_.replaceNodeBeamAsset(d);
        return true;
    }
    if (what == "node.add") {
        nb::Node n;
        // 既定は選んでいるノードの写し（少しずらす）、無ければ原点。
        if (index >= 0 && std::size_t(index) < d.nodes.size()) {
            n = d.nodes[std::size_t(index)];
            n.pos.x += 0.1;
        }
        nodeFromJson(a, n);
        const int id = nb::addNode(d, n);
        if (id < 0) {
            editor_.setStatus("ノードはこれ以上足せません");
            return true;
        }
        editor_.replaceNodeBeamAsset(d);
        editor_.setSel(EditorState::SelKind::Node, id);
        editor_.setStatus("ノード #" + std::to_string(id) + " を追加しました");
        return true;
    }
    if (what == "node.set") {
        if (index < 0 || std::size_t(index) >= d.nodes.size()) return true;
        nodeFromJson(a, d.nodes[std::size_t(index)]);
        nb::clampNodeBeam(d);
        editor_.replaceNodeBeamAsset(d);
        return true;
    }
    if (what == "node.remove") {
        int rb = 0, rw = 0;
        if (!nb::removeNode(d, index, &rb, &rw)) return true;
        editor_.replaceNodeBeamAsset(d);
        if (editor_.selKind() == EditorState::SelKind::Node) editor_.clearSel();
        editor_.setStatus("ノード #" + std::to_string(index) + " を削除しました（ビーム " +
                          std::to_string(rb) + " 本" +
                          (rw > 0 ? "・車輪 " + std::to_string(rw) + " 個" : std::string()) +
                          "も一緒に）");
        return true;
    }
    if (what == "beam.add") {
        const int b = nb::addBeam(d, ed::jsonInt(a, "a", -1), ed::jsonInt(a, "b", -1));
        if (b < 0) {
            editor_.setStatus("ビームを張れません（同じノード・既にある・番号が無い）");
            return true;
        }
        editor_.replaceNodeBeamAsset(d);
        editor_.setStatus("ビーム #" + std::to_string(b) + " を張りました（#" +
                          std::to_string(d.beams[std::size_t(b)].a) + " ⇄ #" +
                          std::to_string(d.beams[std::size_t(b)].b) + "）");
        return true;
    }
    if (what == "beam.set") {
        if (index < 0 || std::size_t(index) >= d.beams.size()) return true;
        beamFromJson(a, d.beams[std::size_t(index)]);
        nb::clampNodeBeam(d);
        editor_.replaceNodeBeamAsset(d);
        return true;
    }
    if (what == "beam.remove") {
        if (!nb::removeBeam(d, index)) return true;
        editor_.replaceNodeBeamAsset(d);
        editor_.setStatus("ビーム #" + std::to_string(index) + " を削除しました");
        return true;
    }
    if (what == "role") {
        nb::BeamRole role = nb::BeamRole::Body;
        if (!nb::beamRoleFromName(ed::jsonString(a, "role", ""), role)) return true;
        const int n = nb::scaleRole(d, role, ed::jsonNumber(a, "k", 1.0), ed::jsonNumber(a, "c", 1.0),
                                    ed::jsonNumber(a, "deform", 1.0),
                                    ed::jsonNumber(a, "strength", 1.0));
        editor_.replaceNodeBeamAsset(d);
        editor_.setStatus(std::string(nb::beamRoleName(role)) + " のビーム " + std::to_string(n) +
                          " 本に倍率を掛けました");
        return true;
    }
    return true;
}

// /scene の nodebeams（アセットパネルのタイル）と nodebeamEdit（構造編集モードの中身）。
// HTTP thread（オブジェクト一覧のロックは呼び手 = sceneJson が持つ）。
void Scene::nodeBeamJson(nlohmann::json& j) const {
    nlohmann::json list = nlohmann::json::array();
    for (const auto& d : editor_.nodeBeamAssets()) {
        list.push_back({{"name", d.name},
                        {"file", d.file},
                        {"nodes", int(d.nodes.size())},
                        {"beams", int(d.beams.size())},
                        {"wheels", int(d.wheels.size())},
                        {"powertrain", d.powertrain.enabled}});
    }
    j["nodebeams"] = list;
    const int obj = editor_.nodeBeamEditObject();
    if (obj < 0 || std::size_t(obj) >= boxes_.size() || !boxes_[std::size_t(obj)].alive) return;
    nb::NodeBeamDesc d;
    if (!editor_.nodeBeamAsset(boxes_[std::size_t(obj)].desc.nodebeam, d)) return;
    nlohmann::json e;
    e["index"] = obj;
    e["name"] = d.name;
    e["file"] = d.file;
    e["objectName"] = boxes_[std::size_t(obj)].desc.name;
    e["skin"] = editor_.nodeBeamShowSkin();
    e["rate"] = d.rate;
    e["drag"] = d.dragArea;
    e["frame"] = d.frameGroups;
    e["powertrain"] = {{"enabled", d.powertrain.enabled},
                       {"torque", d.powertrain.desc.engine.maxTorque},
                       {"maxrpm", d.powertrain.desc.engine.maxRpm},
                       {"final", d.powertrain.desc.gearbox.finalDrive},
                       {"center", d.powertrain.desc.center.bias}};
    e["steering"] = {{"speed", d.steering.speed}, {"rate", d.steering.rate}};
    double mass = 0.0;
    for (const auto& n : d.nodes) mass += n.mass;
    e["mass"] = mass;
    e["nodeCount"] = int(d.nodes.size());
    e["beamCount"] = int(d.beams.size());
    // 役割ごとの本数（一括の倍率の表）。
    nlohmann::json roles = nlohmann::json::object();
    for (const auto& b : d.beams) {
        const char* r = nb::beamRoleName(b.role);
        roles[r] = roles.value(r, 0) + 1;
    }
    e["roles"] = roles;
    nlohmann::json wheels = nlohmann::json::array();
    for (std::size_t w = 0; w < d.wheels.size(); ++w) {
        const nb::Wheel& wh = d.wheels[w];
        wheels.push_back({{"index", int(w)},
                          {"axle", wh.axle},
                          {"driven", wh.driven},
                          {"brake", wh.brake},
                          {"handbrake", wh.handbrake},
                          {"tread", int(wh.tread.size())}});
    }
    e["wheels"] = wheels;
    nlohmann::json flex = nlohmann::json::array();
    for (const auto& f : d.flexbodies) {
        flex.push_back({{"mesh", f.mesh}, {"groups", f.groups}, {"wheels", f.wheels},
                        {"tint", f.tint}});
    }
    e["flexbodies"] = flex;
    // 選んでいるノードの中身と、つながったビーム。
    const EditorState::Selection sel = editor_.selection();
    if (sel.kind == EditorState::SelKind::Node && sel.index >= 0 &&
        std::size_t(sel.index) < d.nodes.size()) {
        const nb::Node& n = d.nodes[std::size_t(sel.index)];
        nlohmann::json nj = {{"index", sel.index},
                             {"pos", vecJson(n.pos)},
                             {"mass", n.mass},
                             {"friction", n.friction},
                             {"radius", n.radius},
                             {"collide", n.collides},
                             {"group", n.group},
                             {"wheel", n.wheel}};
        nlohmann::json bl = nlohmann::json::array();
        for (std::size_t i = 0; i < d.beams.size() && bl.size() < 64; ++i) {
            if (d.beams[i].a == sel.index || d.beams[i].b == sel.index) bl.push_back(beamJson(d, i));
        }
        nj["beams"] = bl;
        e["node"] = nj;
    }
    j["nodebeamEdit"] = e;
}
