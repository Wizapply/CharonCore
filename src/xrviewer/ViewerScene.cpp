// XR ビューアのシーン（ViewerScene.h の冒頭が全体）。
//
// 姿勢の約束は Scene と同じ:
//   * 物の姿勢 = <body pos euler>、オイラー角は度で R = Rz * Ry * Rx（scene/SceneMath.h の
//     quatFromEulerDegrees と同じ順）。凸包で当たるメッシュも、Scene は「Chrono が寄せた
//     重心 − hullCenter」で描くので、見た目は文書の姿勢そのまま = ここでも文書の姿勢で置く。
//   * 箱は size が全長、球は size.x が直径、メッシュは <mesh scale>（PrefabComponent の
//     partScale と Scene::applyToRenderer と同じ）。
//   * ライトは「回転ゼロ = 真下」（scenemath::lightDirection）。
// scene/SceneMath.h は Chrono（PhysicsWorld.h）を引くので使わず、同じ式を Filament の
// 行列で書く。
#include "core/AssetFind.h"
#include "xrviewer/ViewerScene.h"

#include <cmath>
#include <cstdint>
#include <map>
#include <vector>

#include "core/AssetError.h"
#include "core/FileBytes.h"
#include "core/Log.h"
#include "document/SceneDocument.h"
#include "render/Renderer.h"
#include "scene/RenderBridge.h"

namespace wizengine::xrviewer {

namespace ed = editor;
using filament::math::float3;
using filament::math::mat4f;

namespace {

constexpr double kDegToRad = 3.14159265358979323846 / 180.0;

// R = Rz * Ry * Rx（度）。
mat4f rotationEuler(const ed::Vec3d& deg) {
    return mat4f::rotation(float(deg.z * kDegToRad), float3{0.0f, 0.0f, 1.0f}) *
           mat4f::rotation(float(deg.y * kDegToRad), float3{0.0f, 1.0f, 0.0f}) *
           mat4f::rotation(float(deg.x * kDegToRad), float3{1.0f, 0.0f, 0.0f});
}

mat4f placement(const ed::Vec3d& pos, const ed::Vec3d& deg) {
    return mat4f::translation(float3{float(pos.x), float(pos.y), float(pos.z)}) *
           rotationEuler(deg);
}

bool readText(const std::string& assetRelative, std::string& out, std::string& reason) {
    std::vector<std::uint8_t> bytes;
    if (!readFileBytes(utf8Path(assetPath(assetRelative)), 64u * 1024u * 1024u, bytes,
                       reason)) {
        return false;
    }
    out.assign(bytes.begin(), bytes.end());
    return true;
}

// 文書の <light> をレンダラの語彙へ（scene/SceneInternal.h の toRendererLight と同じ）。
LightDesc toRendererLight(const ed::LightDesc& d) {
    LightDesc r;
    switch (d.kind) {
        case ed::LightKind::Sun: r.type = LightDesc::Type::Directional; break;
        case ed::LightKind::Spot: r.type = LightDesc::Type::Spot; break;
        case ed::LightKind::Point: r.type = LightDesc::Type::Point; break;
    }
    r.color = {d.color.r, d.color.g, d.color.b};
    r.intensity = float(d.intensity);
    const filament::math::float4 down =
        rotationEuler(d.rotation) * filament::math::float4{0.0f, -1.0f, 0.0f, 0.0f};
    r.direction = normalize(down.xyz);
    r.position = {float(d.position.x), float(d.position.y), float(d.position.z)};
    r.castShadows = d.shadows;
    r.falloffRadius = float(d.falloff);
    r.spotInnerRadians = float(d.spotInnerDeg * kDegToRad);
    r.spotOuterRadians = float(d.spotOuterDeg * kDegToRad);
    return r;
}

class Placer {
public:
    Placer(Renderer& r, const ed::SceneDocument& doc) : r_(r), doc_(doc) {
        for (std::size_t i = 0; i < doc.meshes.size(); ++i) meshIndex_[doc.meshes[i].name] = i;
        for (std::size_t i = 0; i < doc.prefabs.size(); ++i) prefabIndex_[doc.prefabs[i].name] = i;
    }

    // メッシュの宣言の名前 → Renderer のモデル番号（読めなければ false。1 回だけ試す）。
    bool model(const std::string& meshName, std::size_t& modelId, float& scale) {
        const auto it = meshIndex_.find(meshName);
        if (it == meshIndex_.end()) {
            LOGW("viewer", "mesh '%s' is not declared in <asset>", meshName.c_str());
            return false;
        }
        const ed::MeshAssetDesc& m = doc_.meshes[it->second];
        scale = float(m.scale);
        auto cached = models_.find(it->second);
        if (cached == models_.end()) {
            std::size_t id = SIZE_MAX;
            try {
                id = r_.loadModel(m.file);
                LOGI("viewer", "mesh '%s': '%s'", m.name.c_str(), m.file.c_str());
            } catch (const AssetError& e) {
                LOGW("viewer", "mesh '%s': %s", m.name.c_str(), e.what());
            }
            cached = models_.emplace(it->second, id).first;
        }
        if (cached->second == SIZE_MAX) return false;
        modelId = cached->second;
        return true;
    }

    // 組み込みの形（箱・球・円柱）。scaled = 位置・回転・大きさを掛けた変換。
    void shape(ShapeMesh mesh, const mat4f& scaled, const ed::Color3& color,
               const ed::MaterialDesc& material) {
        const std::size_t id = r_.addShape(mesh);
        r_.setShapeColor(id, {color.r, color.g, color.b});
        r_.setShapeMaterial(id, toRendererMaterial(material));
        r_.setBoxTransform(id, scaled);
        ++shapes_;
    }

    void meshInstance(const std::string& meshName, const mat4f& pose, float extraScale,
                      const ed::Color3& fallbackColor, const ed::MaterialDesc& material) {
        std::size_t modelId = 0;
        float scale = 1.0f;
        if (model(meshName, modelId, scale)) {
            const std::size_t id = r_.addModelInstance(modelId);
            r_.setModelInstanceTransform(id, pose * mat4f::scaling(float3{scale * extraScale}));
            ++models_n_;
            return;
        }
        // 読めないモデルは Scene と同じく球で代役（大きさは文書の値から）。
        shape(ShapeMesh::Sphere, pose * mat4f::scaling(float3{0.2f}), fallbackColor, material);
    }

    void body(const ed::BodyDesc& b) {
        if (b.hasSoft) { skipped("soft body"); return; }
        if (!b.nodebeam.empty()) { skipped("node-and-beam structure"); return; }
        const mat4f pose = placement(b.position, b.rotation);
        switch (b.shape) {
            case ed::ShapeKind::Box:
                shape(ShapeMesh::Box,
                      pose * mat4f::scaling(float3{float(b.size.x), float(b.size.y),
                                                   float(b.size.z)}),
                      b.color, b.material);
                break;
            case ed::ShapeKind::Sphere:
                shape(ShapeMesh::Sphere, pose * mat4f::scaling(float3{float(b.size.x)}), b.color,
                      b.material);
                break;
            case ed::ShapeKind::Model:
            case ed::ShapeKind::Trimesh:
                meshInstance(b.mesh, pose, 1.0f, b.color, b.material);
                break;
            case ed::ShapeKind::None:
                break;  // 形の無いボディ（プレハブの部品だけの物）
        }
        if (!b.prefab.empty()) {
            prefab(b.prefab, pose);
        } else if (b.hasVehicle) {
            skipped("implicit vehicle wheels (no prefab)");
        }
    }

    void prefab(const std::string& name, const mat4f& parent) {
        const auto it = prefabIndex_.find(name);
        if (it == prefabIndex_.end()) {
            LOGW("viewer", "prefab '%s' is not declared", name.c_str());
            return;
        }
        for (const ed::PartDesc& p : doc_.prefabs[it->second].parts) {
            if (!p.visible) continue;
            if (!p.socket.empty()) {  // 車輪に付く部品（車両の実行状態が要る）
                skipped("socket part");
                continue;
            }
            const mat4f local = parent * placement(p.position, p.rotation);
            switch (p.kind) {
                case ed::PartKind::Box:
                    shape(ShapeMesh::Box,
                          local * mat4f::scaling(float3{float(p.size.x), float(p.size.y),
                                                        float(p.size.z)}),
                          p.color, p.material);
                    break;
                case ed::PartKind::Sphere:
                    shape(ShapeMesh::Sphere, local * mat4f::scaling(float3{float(p.size.x)}),
                          p.color, p.material);
                    break;
                case ed::PartKind::Cylinder:
                    shape(ShapeMesh::Cylinder,
                          local * mat4f::scaling(float3{float(p.size.x), float(p.size.y),
                                                        float(p.size.y)}),
                          p.color, p.material);
                    break;
                case ed::PartKind::Mesh:
                    // 時刻が進まないビューアなので、glTF のアニメーションは流さず静止の形で描く。
                    if (!p.anim.empty()) skipped("model animation (drawn still)");
                    meshInstance(p.mesh, local, float(p.size.x), p.color, p.material);
                    break;
            }
        }
    }

    void skipped(const char* what) { ++skipped_[what]; }

    void report() const {
        LOGI("viewer", "placed %d built-in shapes and %d model instances", shapes_, models_n_);
        for (const auto& [what, n] : skipped_) {
            LOGI("viewer", "not drawn in the viewer: %s x%d", what.c_str(), n);
        }
    }

private:
    Renderer& r_;
    const ed::SceneDocument& doc_;
    std::map<std::string, std::size_t> meshIndex_;
    std::map<std::string, std::size_t> prefabIndex_;
    std::map<std::size_t, std::size_t> models_;  // 宣言の番号 → モデル番号（SIZE_MAX = 読めない）
    std::map<std::string, int> skipped_;
    int shapes_ = 0;
    int models_n_ = 0;
};

// グローバルのプレハブ（<prefab name file="prefabs/x.xml"/>）の中身を読む
// （Scene::resolveLibraryAssets と同じ: 中身の無い参照だけ、メッシュの宣言も足す）。
void resolvePrefabFiles(ed::SceneDocument& doc) {
    for (ed::PrefabDesc& p : doc.prefabs) {
        if (p.file.empty() || !p.parts.empty()) continue;
        std::string text, reason;
        if (!readText(p.file, text, reason)) {
            LOGW("viewer", "prefab '%s': cannot read '%s' (%s)", p.name.c_str(), p.file.c_str(),
                 reason.c_str());
            continue;
        }
        ed::PrefabDesc loaded;
        std::vector<ed::MeshAssetDesc> meshes;
        std::string error;
        if (!ed::parsePrefabLibraryXml(text, loaded, meshes, error)) {
            LOGW("viewer", "prefab '%s': %s", p.name.c_str(), error.c_str());
            continue;
        }
        p.parts = std::move(loaded.parts);
        for (const ed::MeshAssetDesc& m : meshes) {
            bool known = false;
            for (const ed::MeshAssetDesc& have : doc.meshes) known = known || have.name == m.name;
            if (!known) doc.meshes.push_back(m);
        }
    }
}

// HMD の立ち位置: 最初の有効な XR カメラ（物に載っていない）。無ければカメラ 0 の視点の
// 真下の地面に、注視点の方を向いて立つ（main の ensureHmdCamera と同じ考え方）。
Spawn spawnFrom(const ed::SceneDocument& doc) {
    Spawn s;
    for (const ed::CameraPose& c : doc.cameras) {
        if (!c.active || !c.xr) continue;
        if (c.xrBody >= 0) {
            LOGW("viewer", "the XR camera rides a body - the viewer places it in the world");
        }
        s.foot = {c.xrPos.x, c.xrPos.y, c.xrPos.z};
        s.yaw = c.xrYaw * kDegToRad;
        s.rig = c.rig;
        return s;
    }
    const ed::CameraPose c = doc.cameras.empty() ? ed::CameraPose{} : doc.cameras.front();
    // CameraObject::eye と同じ式（方位角・仰角・距離 → 視点）。
    const double ex = c.target.x + c.radius * std::cos(c.elevation) * std::sin(c.azimuth);
    const double ez = c.target.z + c.radius * std::cos(c.elevation) * std::cos(c.azimuth);
    s.foot = {ex, doc.ground.enabled ? doc.ground.position.y : 0.0, ez};
    s.yaw = std::atan2(c.target.x - ex, c.target.z - ez);
    LOGI("viewer", "no XR camera in the scene - standing below camera 0");
    return s;
}

}  // namespace

bool loadScene(const std::string& sceneName, Renderer& renderer, Spawn& spawn,
               std::string& error) {
    // サブフォルダに置いたシーンも名前で引く（core/AssetFind）。
    std::string file = resolveAssetByStem("scenes", sceneName, ".xml");
    if (file.empty()) file = "scenes/" + sceneName + ".xml";
    std::string text, reason;
    if (!readText(file, text, reason)) {
        error = "cannot read " + assetPath(file) + " (" + reason + ")";
        return false;
    }
    ed::SceneDocument doc;
    std::vector<std::string> warnings;
    if (!ed::parseXml(text, doc, error, &warnings)) return false;
    for (const std::string& w : warnings) LOGW("viewer", "%s: %s", file.c_str(), w.c_str());
    resolvePrefabFiles(doc);

    // 描画設定と環境光（Scene::applyToRenderer の末尾と同じ順）。
    renderer.setRenderSettings(toRendererSettings(doc.render));
    renderer.setSkyboxEnabled(doc.environment.skybox);
    if (doc.environment.hdr.empty()) {
        renderer.clearEnvironment();
    } else {
        try {
            renderer.loadEnvironment(doc.environment.hdr, float(doc.environment.intensity));
        } catch (const AssetError& e) {
            LOGW("viewer", "environment '%s': %s", doc.environment.hdr.c_str(), e.what());
        }
    }
    {
        const std::string sky = doc.environment.skybox ? doc.environment.sky : std::string();
        const double lightIntensity =
            doc.environment.hdr.empty() ? 30000.0 : doc.environment.intensity;
        const double skyIntensity = doc.environment.skyIntensity > 0.0
                                        ? doc.environment.skyIntensity
                                        : lightIntensity;
        try {
            renderer.loadSky(sky, lightIntensity > 1e-6 ? float(skyIntensity / lightIntensity)
                                                        : 1.0f);
        } catch (const AssetError& e) {
            LOGW("viewer", "environment sky '%s': %s", sky.c_str(), e.what());
        }
    }

    // 地面。
    if (doc.ground.enabled) {
        ShapeMaterial gm;
        gm.roughness = float(doc.ground.roughness);
        gm.metallic = float(doc.ground.metallic);
        renderer.setGroundTransform(placement(doc.ground.position, doc.ground.rotation));
        try {
            renderer.addGround(float(doc.ground.visualHalf),
                               {doc.ground.tint.r, doc.ground.tint.g, doc.ground.tint.b},
                               float(doc.ground.tile), doc.ground.texture, gm);
        } catch (const AssetError& e) {
            LOGW("viewer", "ground: %s", e.what());
        }
    }

    // ライト（書かない文書は太陽 1 灯 = 真っ暗にしない）。
    if (doc.lights.empty()) {
        LightDesc sun;
        sun.type = LightDesc::Type::Directional;
        sun.intensity = 100000.0f;
        sun.direction = normalize(float3{0.4f, -1.0f, -0.6f});
        sun.castShadows = true;
        renderer.addLight(sun);
    }
    for (const ed::LightDesc& l : doc.lights) renderer.addLight(toRendererLight(l));

    Placer placer(renderer, doc);
    for (const ed::BodyDesc& b : doc.bodies) placer.body(b);
    if (doc.hasTerrain) placer.skipped("terrain");
    if (doc.hasWater) placer.skipped("water");
    if (doc.hasFluid) placer.skipped("fluid particles");
    for (std::size_t i = 0; i < doc.cloths.size(); ++i) placer.skipped("cloth");
    for (std::size_t i = 0; i < doc.cables.size(); ++i) placer.skipped("cable");
    for (std::size_t i = 0; i < doc.emitters.size(); ++i) placer.skipped("particle emitter");
    for (std::size_t i = 0; i < doc.canvases.size(); ++i) placer.skipped("UI canvas");
    for (std::size_t i = 0; i < doc.audioSources.size(); ++i) placer.skipped("audio source");
    if (!doc.joints.empty()) {
        LOGI("viewer", "%zu joints: no physics in the viewer - everything stays at its design pose",
             doc.joints.size());
    }
    placer.report();

    spawn = spawnFrom(doc);
    LOGI("viewer", "scene '%s': %zu bodies, %zu lights, standing at (%.2f, %.2f, %.2f)",
         sceneName.c_str(), doc.bodies.size(), doc.lights.size(), spawn.foot.x, spawn.foot.y,
         spawn.foot.z);
    return true;
}

}  // namespace wizengine::xrviewer
