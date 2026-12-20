// ソフトボディ車の雛形を書き出す道具（エンジンのビルド・実行には使わない）。
//
// 寸法と硬さ（SoftCarDesc）から、BeamNG 風のノード＆ビームの車の網と見た目を組み、
// エンジンの汎用の資産として書き出す:
//   assets/nodebeams/<名前>.xml          … ノード＆ビーム構造（<nodebeam>。節点・ビーム・
//                                          車輪・駆動系・flexbody の参照）
//   assets/models/<名前>/body.glb        … 車体の見た目（塗装 = 材質 "paint"・窓・樹脂・ライト）
//   assets/models/<名前>/wheels.glb      … タイヤとホイール（4 輪ぶん、車輪に結び付ける）
//
// 使い方（カレント = リポジトリの直下）:
//   cmake -S samples/softcar -B build-softcar && cmake --build build-softcar --config Release
//   build-softcar/Release/gen_softcar [名前] [--key value ...]
//     例: gen_softcar softcar                 （既定の乗用車 = 同梱の雛形）
//         gen_softcar truck --length 6 --width 2.2 --height 2.4 --mass 3500 --torque 900
//   キーは SoftCarTypes.h の名前（length width height floor beltline sections mass
//   stiffness damping deform strength friction wheelbase track wheelradius wheelwidth
//   treadnodes wheelmass tirestiffness tiredamping tirefriction suspstiffness suspdamping
//   travel steer drive torque maxrpm final brake drag rate）。
//
// 書き出した後はエンジンの中（エディタの「🕸 構造を編集」・📄 XML）で節点・ビーム・数値を
// 直せる = この道具は「最初の形」を作るだけ。
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "nodebeam/NodeBeamXml.h"
#include "softcar/SoftCarBuilder.h"
#include "softcar/SoftCarMesh.h"

namespace sc = wizengine::softcar;
namespace nb = wizengine::nodebeam;

namespace {

// ---- 最小の GLB 書き出し ------------------------------------------------------
struct GlbMaterial {
    std::string name;
    float color[3];
    float roughness;
    float metallic;
    float emissive;  // 0 = 光らない
};
struct GlbMesh {
    GlbMaterial material;
    std::vector<float> positions;  // 3 個で 1 頂点
    std::vector<float> normals;
    std::vector<std::uint32_t> indices;
};

std::string fmt(double v) {
    char buf[64];
    std::snprintf(buf, sizeof buf, "%.6g", v);
    return buf;
}

bool writeGlb(const std::string& path, const std::vector<GlbMesh>& meshes) {
    std::vector<std::uint8_t> bin;
    auto align4 = [&]() {
        while (bin.size() % 4) bin.push_back(0);
    };
    auto append = [&](const void* data, std::size_t bytes) {
        const std::size_t at = bin.size();
        bin.resize(at + bytes);
        std::memcpy(bin.data() + at, data, bytes);
        return at;
    };
    std::string views, accessors, gmeshes, materials, nodes, nodeList;
    int viewCount = 0, accCount = 0;
    bool anyEmissive = false;
    for (std::size_t m = 0; m < meshes.size(); ++m) {
        const GlbMesh& mesh = meshes[m];
        const std::size_t vcount = mesh.positions.size() / 3;
        float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
        for (std::size_t i = 0; i < vcount; ++i) {
            for (int k = 0; k < 3; ++k) {
                lo[k] = std::min(lo[k], mesh.positions[i * 3 + k]);
                hi[k] = std::max(hi[k], mesh.positions[i * 3 + k]);
            }
        }
        align4();
        const std::size_t pOff = append(mesh.positions.data(), mesh.positions.size() * 4);
        align4();
        const std::size_t nOff = append(mesh.normals.data(), mesh.normals.size() * 4);
        align4();
        const std::size_t iOff = append(mesh.indices.data(), mesh.indices.size() * 4);
        auto view = [&](std::size_t off, std::size_t len, int target) {
            if (!views.empty()) views += ",";
            views += "{\"buffer\":0,\"byteOffset\":" + std::to_string(off) +
                     ",\"byteLength\":" + std::to_string(len) +
                     ",\"target\":" + std::to_string(target) + "}";
            return viewCount++;
        };
        const int vp = view(pOff, mesh.positions.size() * 4, 34962);
        const int vn = view(nOff, mesh.normals.size() * 4, 34962);
        const int vi = view(iOff, mesh.indices.size() * 4, 34963);
        auto acc = [&](int v, int comp, std::size_t count, const char* type, const std::string& extra) {
            if (!accessors.empty()) accessors += ",";
            accessors += "{\"bufferView\":" + std::to_string(v) +
                         ",\"componentType\":" + std::to_string(comp) +
                         ",\"count\":" + std::to_string(count) + ",\"type\":\"" + type + "\"" +
                         extra + "}";
            return accCount++;
        };
        const int ap = acc(vp, 5126, vcount, "VEC3",
                           ",\"min\":[" + fmt(lo[0]) + "," + fmt(lo[1]) + "," + fmt(lo[2]) +
                               "],\"max\":[" + fmt(hi[0]) + "," + fmt(hi[1]) + "," + fmt(hi[2]) + "]");
        const int an = acc(vn, 5126, vcount, "VEC3", "");
        const int ai = acc(vi, 5125, mesh.indices.size(), "SCALAR", "");
        if (!gmeshes.empty()) gmeshes += ",";
        gmeshes += "{\"name\":\"" + mesh.material.name + "\",\"primitives\":[{\"attributes\":{\"POSITION\":" +
                   std::to_string(ap) + ",\"NORMAL\":" + std::to_string(an) + "},\"indices\":" +
                   std::to_string(ai) + ",\"material\":" + std::to_string(m) + "}]}";
        const GlbMaterial& mt = mesh.material;
        if (!materials.empty()) materials += ",";
        materials += "{\"name\":\"" + mt.name + "\",\"pbrMetallicRoughness\":{\"baseColorFactor\":[" +
                     fmt(mt.color[0]) + "," + fmt(mt.color[1]) + "," + fmt(mt.color[2]) +
                     ",1],\"metallicFactor\":" + fmt(mt.metallic) + ",\"roughnessFactor\":" +
                     fmt(mt.roughness) + "}";
        if (mt.emissive > 0.0f) {
            anyEmissive = true;
            materials += ",\"emissiveFactor\":[1,1,1],\"extensions\":{\"KHR_materials_emissive_strength\":"
                         "{\"emissiveStrength\":" + fmt(mt.emissive) + "}}";
        }
        materials += "}";
        if (!nodes.empty()) nodes += ",";
        nodes += "{\"name\":\"" + mt.name + "\",\"mesh\":" + std::to_string(m) + "}";
        if (!nodeList.empty()) nodeList += ",";
        nodeList += std::to_string(m);
    }
    align4();
    std::string json = "{\"asset\":{\"version\":\"2.0\",\"generator\":\"charon gen_softcar\"},";
    if (anyEmissive) json += "\"extensionsUsed\":[\"KHR_materials_emissive_strength\"],";
    json += "\"scene\":0,\"scenes\":[{\"nodes\":[" + nodeList + "]}],\"nodes\":[" + nodes +
            "],\"meshes\":[" + gmeshes + "],\"materials\":[" + materials + "],\"accessors\":[" +
            accessors + "],\"bufferViews\":[" + views + "],\"buffers\":[{\"byteLength\":" +
            std::to_string(bin.size()) + "}]}";
    while (json.size() % 4) json.push_back(' ');
    std::ofstream f(path, std::ios::binary);
    if (!f) return false;
    auto u32 = [&](std::uint32_t v) { f.write(reinterpret_cast<const char*>(&v), 4); };
    u32(0x46546C67);  // "glTF"
    u32(2);
    u32(std::uint32_t(12 + 8 + json.size() + 8 + bin.size()));
    u32(std::uint32_t(json.size()));
    u32(0x4E4F534A);  // "JSON"
    f.write(json.data(), std::streamsize(json.size()));
    u32(std::uint32_t(bin.size()));
    u32(0x004E4942);  // "BIN\0"
    f.write(reinterpret_cast<const char*>(bin.data()), std::streamsize(bin.size()));
    return bool(f);
}

GlbMaterial materialOf(sc::MeshGroup g, const sc::SoftCarDesc& d) {
    switch (g) {
        case sc::MeshGroup::Paint: return {"paint", {0.55f, 0.04f, 0.03f}, 0.35f, 0.0f, 0.0f};
        case sc::MeshGroup::Glass:
            return {"glass", {float(d.glassColor[0]), float(d.glassColor[1]), float(d.glassColor[2])},
                    0.12f, 0.0f, 0.0f};
        case sc::MeshGroup::Trim: return {"trim", {0.03f, 0.03f, 0.032f}, 0.7f, 0.0f, 0.0f};
        case sc::MeshGroup::HeadLight: return {"headlight", {0.95f, 0.95f, 0.9f}, 0.1f, 0.0f, 1.5f};
        case sc::MeshGroup::TailLight: return {"taillight", {0.8f, 0.02f, 0.02f}, 0.15f, 0.0f, 1.2f};
        case sc::MeshGroup::Tire:
            return {"tire", {float(d.tireColor[0]), float(d.tireColor[1]), float(d.tireColor[2])},
                    0.9f, 0.0f, 0.0f};
        case sc::MeshGroup::Rim: return {"rim", {0.62f, 0.63f, 0.65f}, 0.3f, 1.0f, 0.0f};
        default: return {"part", {0.5f, 0.5f, 0.5f}, 0.7f, 0.0f, 0.0f};
    }
}

// 網（車の Structure）を汎用のノード＆ビーム構造へ。
nb::NodeBeamDesc toNodeBeam(const sc::SoftCarDesc& d, const sc::Structure& st,
                            const std::string& name, const std::string& modelDir) {
    nb::NodeBeamDesc out;
    out.name = name;
    std::vector<bool> shell(st.nodes.size(), false);
    for (int id : st.shellNodes) shell[std::size_t(id)] = true;
    for (std::size_t i = 0; i < st.nodes.size(); ++i) {
        const sc::Node& n = st.nodes[i];
        nb::Node o;
        o.pos = n.pos;
        o.mass = n.mass;
        o.friction = n.friction;
        o.radius = n.radius;
        o.collides = n.collides;
        if (n.group == sc::NodeGroup::Tread) o.group = "tread";
        else if (n.group == sc::NodeGroup::Hub) o.group = n.wheel >= 0 ? "hub" : "body";
        else o.group = shell[i] ? "shell" : "body";
        out.nodes.push_back(o);
    }
    std::vector<int> hydroOf(st.beams.size(), -1);
    for (std::size_t h = 0; h < st.hydros.size(); ++h) hydroOf[std::size_t(st.hydros[h].beam)] = int(h);
    for (std::size_t i = 0; i < st.beams.size(); ++i) {
        const sc::Beam& b = st.beams[i];
        nb::Beam o;
        o.a = b.a;
        o.b = b.b;
        o.k = b.k;
        o.c = b.c;
        const double dist = (st.nodes[std::size_t(b.b)].pos - st.nodes[std::size_t(b.a)].pos).length();
        o.rest = std::fabs(b.rest - dist) > 1e-9 * std::max(dist, 1e-6) ? b.rest : 0.0;
        o.deform = b.deform;
        o.strength = b.strength;
        o.kind = b.kind == sc::BeamKind::Bounded ? nb::BeamKind::Bounded : nb::BeamKind::Normal;
        o.role = nb::BeamRole(int(b.role));
        o.lo = b.lo;
        o.hi = b.hi;
        if (hydroOf[i] >= 0) {
            const sc::Hydro& h = st.hydros[std::size_t(hydroOf[i])];
            o.steer = true;
            o.rest = std::fabs(h.len[1] - dist) > 1e-9 ? h.len[1] : 0.0;
            o.steerLen[0] = h.len[0];
            o.steerLen[1] = h.len[2];
        }
        out.beams.push_back(o);
    }
    for (const sc::Wheel& w : st.wheels) {
        nb::Wheel o;
        o.hubIn = w.hubIn;
        o.hubOut = w.hubOut;
        o.tread = w.tread;
        o.rows = w.rows;
        o.axle = w.axle;
        o.driven = w.driven;
        o.brake = d.brakeTorque;
        o.handbrake = w.axle == 1 ? d.brakeTorque * 1.5 : 0.0;
        out.wheels.push_back(o);
    }
    out.powertrain.enabled = true;
    out.powertrain.desc.engine.maxTorque = d.maxTorque;
    out.powertrain.desc.engine.maxRpm = d.maxRpm;
    out.powertrain.desc.gearbox.finalDrive = d.finalDrive;
    out.powertrain.desc.gearbox.shiftUpRpm =
        std::min(out.powertrain.desc.gearbox.shiftUpRpm, d.maxRpm - 400.0);
    out.powertrain.desc.center.bias = 0.4;
    // 後輪（axle 1）は LSD、前輪（axle 0）は open。
    out.powertrain.desc.diffs = {wizengine::vehicle::GroupDiffDesc{
        "1", wizengine::vehicle::DifferentialDesc{wizengine::vehicle::DiffKind::Lsd}}};
    out.rate = d.rate;
    out.dragArea = d.dragArea;
    nb::Flexbody body;
    body.mesh = modelDir + "/body.glb";
    body.groups = "shell";
    body.tint = "paint";
    nb::Flexbody wheels;
    wheels.mesh = modelDir + "/wheels.glb";
    wheels.wheels = true;
    out.flexbodies = {body, wheels};
    std::vector<std::string> warnings;
    nb::clampNodeBeam(out, &warnings);
    for (const auto& w : warnings) std::fprintf(stderr, "warning: %s\n", w.c_str());
    return out;
}

bool setKey(sc::SoftCarDesc& d, const std::string& k, const char* v) {
    const double x = std::atof(v);
    if (k == "length") d.length = x;
    else if (k == "width") d.width = x;
    else if (k == "height") d.height = x;
    else if (k == "floor") d.floor = x;
    else if (k == "beltline") d.beltline = x;
    else if (k == "sections") d.sections = int(x);
    else if (k == "mass") d.bodyMass = x;
    else if (k == "stiffness") d.stiffness = x;
    else if (k == "damping") d.damping = x;
    else if (k == "deform") d.deform = x;
    else if (k == "strength") d.strength = x;
    else if (k == "friction") d.bodyFriction = x;
    else if (k == "wheelbase") d.wheelbase = x;
    else if (k == "track") d.track = x;
    else if (k == "wheelradius") d.wheelRadius = x;
    else if (k == "wheelwidth") d.wheelWidth = x;
    else if (k == "treadnodes") d.treadNodes = int(x);
    else if (k == "wheelmass") d.wheelMass = x;
    else if (k == "tirestiffness") d.tireStiffness = x;
    else if (k == "tiredamping") d.tireDamping = x;
    else if (k == "tirefriction") d.tireFriction = x;
    else if (k == "suspstiffness") d.suspStiffness = x;
    else if (k == "suspdamping") d.suspDamping = x;
    else if (k == "travel") d.suspTravel = x;
    else if (k == "steer") d.steerDeg = x;
    else if (k == "drive") return sc::driveFromName(v, d.drive);
    else if (k == "torque") d.maxTorque = x;
    else if (k == "maxrpm") d.maxRpm = x;
    else if (k == "final") d.finalDrive = x;
    else if (k == "brake") d.brakeTorque = x;
    else if (k == "drag") d.dragArea = x;
    else if (k == "rate") d.rate = int(x);
    else return false;
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    std::string name = "softcar";
    sc::SoftCarDesc desc;
    int i = 1;
    if (i < argc && argv[i][0] != '-') name = argv[i++];
    for (; i + 1 < argc; i += 2) {
        const std::string key = argv[i];
        if (key.size() < 3 || key[0] != '-' || key[1] != '-' || !setKey(desc, key.substr(2), argv[i + 1])) {
            std::fprintf(stderr, "unknown option %s\n", argv[i]);
            return 2;
        }
    }
    desc = sc::clampSoftCar(desc);
    const sc::Structure st = sc::buildCar(desc, 9.81);
    const sc::CarMesh mesh = sc::buildCarMesh(desc, st);

    // 静止位置で見た目のメッシュを評価して、GLB の頂点にする（網に結び付けるのは
    // エンジンの flexbody が読むときにやり直す）。
    std::vector<float> nodes(st.nodes.size() * 3);
    for (std::size_t n = 0; n < st.nodes.size(); ++n) {
        nodes[n * 3 + 0] = float(st.nodes[n].pos.x);
        nodes[n * 3 + 1] = float(st.nodes[n].pos.y);
        nodes[n * 3 + 2] = float(st.nodes[n].pos.z);
    }
    std::vector<GlbMesh> body, wheels;
    for (const sc::MeshPart& part : mesh.parts) {
        GlbMesh g;
        g.material = materialOf(part.group, desc);
        sc::evaluateMeshPart(part, st, nodes.data(), g.positions, g.normals);
        g.indices = part.indices;
        const bool wheel = part.group == sc::MeshGroup::Tire || part.group == sc::MeshGroup::Rim;
        (wheel ? wheels : body).push_back(std::move(g));
    }
    const std::string modelDir = "models/" + name;
    std::filesystem::create_directories("assets/" + modelDir);
    std::filesystem::create_directories("assets/nodebeams");
    if (!writeGlb("assets/" + modelDir + "/body.glb", body) ||
        !writeGlb("assets/" + modelDir + "/wheels.glb", wheels)) {
        std::fprintf(stderr, "could not write the .glb files (run from the repository root)\n");
        return 1;
    }
    const nb::NodeBeamDesc nbd = toNodeBeam(desc, st, name, modelDir);
    const std::string xmlPath = "assets/nodebeams/" + name + ".xml";
    std::ofstream xf(xmlPath, std::ios::binary);
    xf << nb::nodeBeamToLibraryXmlText(nbd);
    if (!xf) {
        std::fprintf(stderr, "could not write %s\n", xmlPath.c_str());
        return 1;
    }
    std::printf("%s: %zu nodes, %zu beams, %zu wheels, %.0f kg; %zu triangles (body + wheels)\n",
                xmlPath.c_str(), nbd.nodes.size(), nbd.beams.size(), nbd.wheels.size(),
                st.totalMass, mesh.triangleCount());
    return 0;
}
