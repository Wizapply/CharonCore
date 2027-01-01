#include "components/PrefabComponent.h"

#include <algorithm>
#include <cmath>

#include <math/mat4.h>
#include <math/vec3.h>

#include "core/Log.h"
#include "scene/PrefabDefaults.h"
#include "render/Renderer.h"
#include "scene/Scene.h"
#include "components/VehicleComponent.h"
#include "scene/MathBridge.h"
#include "scene/RenderBridge.h"
#include "scene/SceneMath.h"
#include "scene/SoftLattice.h"
#include "vehicle/SoftTire.h"
#include "vehicle/VehicleModel.h"

namespace ed = wizengine::editor;
namespace veh = wizengine::vehicle;

namespace {

// 部品ごとの見た目のスケール（単位メッシュに掛ける）。
filament::math::float3 partScale(const ed::PartDesc& p, float meshScale) {
    using filament::math::float3;
    switch (p.kind) {
        case ed::PartKind::Sphere: return float3{float(p.size.x)};
        case ed::PartKind::Cylinder:
            return float3{float(p.size.x), float(p.size.y), float(p.size.y)};
        case ed::PartKind::Mesh: return float3{float(p.size.x) * meshScale};
        case ed::PartKind::Box: break;
    }
    return float3{float(p.size.x), float(p.size.y), float(p.size.z)};
}

filament::math::mat4f rotationEuler(const ed::Vec3d& deg) {
    // scene_math と同じ順序（R = Rz * Ry * Rx）。
    const scenemath::Quat q = scenemath::quatFromEulerDegrees(deg.x, deg.y, deg.z);
    BodyTransform t{0, 0, 0, q.w(), q.x(), q.y(), q.z()};
    return toFilament(t);
}

// この部品がソフトタイヤとして描く車輪か（円柱 + 車輪ソケット + その車輪の
// <tire soft>）。そうなら車輪の番号を返す（違えば -1）。
int softTirePart(const ed::BodyDesc& desc, const ed::PartDesc& p) {
    if (p.kind != ed::PartKind::Cylinder) return -1;
    const int w = ed::wheelSocketIndex(desc, p.socket);
    if (w < 0 || !desc.vehicle.wheels[std::size_t(w)].tire.soft) return -1;
    return w;
}

}  // namespace

void PrefabComponent::release(Scene& scene, Instance& inst) {
    wizengine::Renderer& r = scene.renderer();
    for (const Slot& s : inst.slots) {
        if (s.hidden) continue;
        if (s.model) r.releaseModelInstance(s.id);
        else r.removeShape(s.id);
    }
    inst.slots.clear();
    inst.key.clear();
}

bool PrefabComponent::keyInputsMatch(const KeyMemo& memo, int kind, const ed::BodyDesc& desc,
                                     std::uint64_t version, bool showHidden) {
    // キーに入る値を全部比べる（種類によっては使わない値も比べる = 余計に組み直すだけで、
    // 組み直し漏れは起きない）。
    if (memo.kind == 0 || memo.kind != kind || memo.version != version ||
        memo.hasVehicle != desc.hasVehicle || memo.showHidden != showHidden ||
        memo.prefab != desc.prefab || memo.wheels.size() != desc.vehicle.wheels.size()) {
        return false;
    }
    for (std::size_t k = 0; k < memo.wheels.size(); ++k) {
        const KeyWheel& m = memo.wheels[k];
        const auto& w = desc.vehicle.wheels[k];
        if (m.radius != w.tire.radius || m.width != w.tire.width || m.soft != w.tire.soft ||
            m.segments != w.tire.segments || m.rows != w.tire.rows || m.name != w.name) {
            return false;
        }
    }
    return true;
}

// PlayAnim がこのオブジェクトに届き得るクリップ。モーフを動かすクリップは、流せる実体を作るのに
// ファイルの読み直しが要る（GltfLoader::createInstance）ので、走り出してから引っかからないよう
// 部品を作るときに知っておく。届かない物まで数えても、余計に作るだけで絵は変わらない。
bool PrefabComponent::refreshClips(Scene& scene, std::size_t object, const ed::BodyDesc& desc,
                                   KeyMemo& memo) {
    EditorState& state = scene.editor();
    if (const std::uint64_t v = state.graphVersion(); v != graphVersion_) {
        graphVersion_ = v;
        animEvents_ = state.eventAssets();
        animEvents_.erase(std::remove_if(animEvents_.begin(), animEvents_.end(),
                                         [](const ed::EventAssetDesc& a) {
                                             return std::none_of(
                                                 a.nodes.begin(), a.nodes.end(), [](const auto& n) {
                                                     return n.kind == ed::NodeKind::PlayAnim;
                                                 });
                                         }),
                          animEvents_.end());
        worldEvents_ = state.worldEvents();
    }
    if (memo.graphVersion == graphVersion_ && memo.events == desc.events) return false;
    memo.graphVersion = graphVersion_;
    memo.events = desc.events;
    const auto has = [](const std::vector<std::string>& list, const std::string& name) {
        return std::find(list.begin(), list.end(), name) != list.end();
    };
    std::vector<std::string> clips;
    for (const ed::EventAssetDesc& a : animEvents_) {
        // 番号を書いていない PlayAnim は、付けた相手かトリガーが渡した物に効く。ワールドに
        // 付けたイベントのトリガーは、どの物でも渡し得る。
        bool reaches = has(worldEvents_, a.name) || has(desc.events, a.name);
        for (const auto& n : a.nodes) {
            reaches = reaches || (ed::nodeIsTrigger(n.kind) &&
                                  ed::nodeTargetKind(n.kind) == ed::NodeTargetKind::Object &&
                                  n.target == int(object));
        }
        for (const auto& n : a.nodes) {
            if (n.kind != ed::NodeKind::PlayAnim || n.text.empty()) continue;
            if (n.target >= 0 ? n.target == int(object) : reaches) clips.push_back(n.text);
        }
    }
    std::sort(clips.begin(), clips.end());
    clips.erase(std::unique(clips.begin(), clips.end()), clips.end());
    if (clips == memo.clips) return false;
    memo.clips = std::move(clips);
    return true;
}

void PrefabComponent::playSlot(Scene& scene, std::size_t object, Slot& s) {
    wizengine::Renderer& r = scene.renderer();
    const auto& motions = scene.object(object).motions;
    // 時刻は描く姿勢と同じシミュレーションの時刻 = 一時停止で止まり、エディタでは進まない。
    const double now = scene.renderSimTime();
    const wizengine::ClipMotion design{s.clip, 0.0, true};  // 設計のモーション（無ければ静止）
    if (s.fresh || (motions.empty() && s.motion != 0)) {
        // 作ったばかり、または止めた・Reset した（上書きが捨てられた）: つながずに設計へ。
        if (s.moves) r.playModelInstance(s.id, design, now, 0.0);
        s.motion = 0;
    }
    for (const GameObject::MotionSwitch& m : motions) {
        if (m.serial <= s.motion) continue;
        // 描画は物理より最大 1 パス遅れている。切り替えの時刻に届くまでは、前の動きのまま。
        if (m.start > now) break;
        s.motion = m.serial;
        wizengine::ClipMotion next = design;
        if (!m.clip.empty()) {
            next.clip = r.modelClip(s.modelId, m.clip);
            next.start = m.start;
            next.loop = m.loop;
            if (next.clip < 0) continue;  // そのクリップを持たない部品は変えない
        }
        s.moves = true;
        r.playModelInstance(s.id, next, m.start, s.fresh ? 0.0 : m.fade);
    }
    s.fresh = false;
    if (s.moves) r.updateModelInstance(s.id, now);
}

void PrefabComponent::onRender(Scene& scene) {
    using filament::math::float3;
    using filament::math::mat4f;
    wizengine::Renderer& r = scene.renderer();
    EditorState& ed_ = scene.editor();

    // プレハブアセットは版が変わったときだけ取り直す（毎フレームのコピーと
    // ロックを避ける）。
    const std::uint64_t ver = ed_.prefabVersion();
    if (ver != cachedVersion_) {
        cache_ = ed_.prefabAssets();
        cachedVersion_ = ver;
    }

    // 一覧が空にされた（読込・全消し）= 番号が振り直されたので、全部片付ける。
    if (scene.objectsEpoch() != objectsEpoch_) {
        objectsEpoch_ = scene.objectsEpoch();
        for (auto& kv : instances_) release(scene, kv.second);
        instances_.clear();
        warnedClips_.clear();
    }
    // 消えたオブジェクトの実体を片付ける。
    for (auto it = instances_.begin(); it != instances_.end();) {
        if (!scene.objectAlive(it->first)) {
            release(scene, it->second);
            it = instances_.erase(it);
        } else {
            ++it;
        }
    }

    for (std::size_t i = 0; i < scene.objectCount(); ++i) {
        if (!scene.objectAlive(i)) continue;
        const ed::BodyDesc& desc = scene.object(i).desc;

        // どのプレハブを描くか。
        const ed::PrefabDesc* prefab = nullptr;
        ed::PrefabDesc builtin;
        int keyKind = 0;  // 1 = アセット、2 = 組み込みの車輪（KeyMemo::kind）
        if (!desc.prefab.empty()) {
            for (const auto& p : cache_) {
                if (p.name == desc.prefab) prefab = &p;
            }
            if (prefab) keyKind = 1;
        } else if (desc.hasVehicle) {
            // プレハブを付けていない車両は車輪（タイヤの円柱）だけを描く。
            builtin = ed::vehicleWheelPrefab(desc);
            prefab = &builtin;
            keyKind = 2;
        }
        auto it = instances_.find(i);
        if (!prefab) {
            if (it != instances_.end()) {
                release(scene, it->second);
                instances_.erase(it);
            }
            continue;
        }
        // 見えない部品（visible="false"）は、このオブジェクトのプレハブを編集して
        // いる間だけ描く（選んで動かせるように）。切り替わったら作り直す。
        const bool showHidden = ed_.prefabEditObject() == int(i);
        BodyTransform pose;
        if (!scene.latestPose(i, pose)) continue;  // 置いた直後のフレーム

        if (it == instances_.end()) it = instances_.emplace(i, Instance{}).first;
        Instance& inst = it->second;
        // キー（何を描くか）は入力が前のフレームと同じなら組み直さない（数値の文字列化と
        // 連結は毎フレームやるには重い）。入力は今の値と直接比べる。
        const bool clipsChanged = refreshClips(scene, i, desc, inst.memo);
        if (clipsChanged || !keyInputsMatch(inst.memo, keyKind, desc, ver, showHidden)) {
            std::string key;
            if (keyKind == 1) {
                key = "asset:" + desc.prefab + "#" + std::to_string(ver);
            } else {
                // 軸数・タイヤの大きさが変わったら作り直す（部品の数・寸法が変わる）。
                key = "wheels:" + std::to_string(desc.vehicle.wheels.size());
                for (const auto& w : desc.vehicle.wheels) {
                    key += ";" + w.name + "=" + std::to_string(w.tire.radius) + "/" +
                           std::to_string(w.tire.width);
                }
            }
            // ソフトタイヤの有無と分割はスロットの種類（円柱 / 変形メッシュ）を
            // 決めるので、どちらのプレハブでもキーに含める。
            if (desc.hasVehicle) {
                for (const auto& w : desc.vehicle.wheels) {
                    key += ";" + w.name +
                           (w.tire.soft ? ":soft" + std::to_string(w.tire.segments) + "x" +
                                              std::to_string(w.tire.rows)
                                        : ":rigid");
                }
            }
            // 見えない部品を描くか（編集中だけ）が切り替わったら作り直す。
            if (showHidden) key += ";edit";
            // イベントが流すクリップが変わったら、それを流せる実体に作り直す。
            for (const auto& clip : inst.memo.clips) key += ";anim:" + clip;
            inst.wantKey = std::move(key);
            KeyMemo& m = inst.memo;
            m.kind = keyKind;
            m.prefab = desc.prefab;
            m.version = ver;
            m.hasVehicle = desc.hasVehicle;
            m.showHidden = showHidden;
            m.wheels.clear();
            for (const auto& w : desc.vehicle.wheels) {
                KeyWheel kw;
                kw.name = w.name;
                kw.radius = w.tire.radius;
                kw.width = w.tire.width;
                kw.soft = w.tire.soft;
                kw.segments = w.tire.segments;
                kw.rows = w.tire.rows;
                m.wheels.push_back(std::move(kw));
            }
        }
        const std::string& key = inst.wantKey;
        if (inst.key != key) {
            release(scene, inst);
            for (const ed::PartDesc& p : prefab->parts) {
                Slot s;
                if (!p.visible && !showHidden) {
                    s.hidden = true;
                    inst.slots.push_back(s);
                    continue;
                }
                if (const int sw = softTirePart(desc, p); sw >= 0) {
                    // ソフトタイヤ: 円柱の代わりに変形メッシュ。部品の寸法・位置は
                    // 使わず、タイヤの設計値（半径・幅・分割）と車輪の姿勢で描く。
                    const veh::TireDesc& tire = desc.vehicle.wheels[std::size_t(sw)].tire;
                    auto topo = std::make_shared<const veh::SoftTireTopology>(
                        veh::SoftTire::topology(tire));
                    s.id = r.addSoftShape(topo->vertexCount, topo->indices);
                    s.soft = true;
                    s.topology = topo;
                    s.softRadius = veh::SoftTire::particleRadius(tire);
                    r.setShapeColor(s.id, {p.color.r, p.color.g, p.color.b});
                    r.setShapeMaterial(s.id, wizengine::toRendererMaterial(p.material));
                    inst.slots.push_back(s);
                    continue;
                }
                if (p.kind == ed::PartKind::Mesh) {
                    const int mi = scene.meshIndexFor(p.mesh);
                    const std::size_t model = scene.meshModelId(mi);
                    if (model != GameObject::kInvalidId) {
                        // クリップの名前は実体を作るときに 1 回だけ引く（毎フレームは番号と時刻だけ）。
                        if (!p.anim.empty()) {
                            s.clip = r.modelClip(model, p.anim);
                            if (s.clip < 0 && warnedClips_.emplace(p.mesh, p.anim).second) {
                                LOGW("prefab",
                                     "mesh '%s' has no playable animation '%s' (missing or zero "
                                     "length) - drawing it still",
                                     p.mesh.c_str(), p.anim.c_str());
                            }
                        }
                        bool morphs = false;
                        for (const auto& clip : inst.memo.clips) {
                            const int c = r.modelClip(model, clip);
                            // イベントで動かすかもしれない部品は、静止のうちも glTF のノードの
                            // 姿勢で描く（動き出しと、戻ったときに形が変わらない）。
                            s.moves = s.moves || c >= 0;
                            morphs = morphs || r.modelClipMovesMorphs(model, c);
                        }
                        s.moves = s.moves || s.clip >= 0;
                        s.id = r.addModelInstance(model, s.clip, morphs);
                        s.modelId = model;
                        s.model = true;
                    }
                }
                if (!s.model) {
                    wizengine::ShapeMesh mesh = wizengine::ShapeMesh::Box;
                    if (p.kind == ed::PartKind::Sphere || p.kind == ed::PartKind::Mesh) {
                        mesh = wizengine::ShapeMesh::Sphere;  // 読めないモデルは球で代役
                    } else if (p.kind == ed::PartKind::Cylinder) {
                        mesh = wizengine::ShapeMesh::Cylinder;
                    }
                    s.id = r.addShape(mesh);
                    r.setShapeColor(s.id, {p.color.r, p.color.g, p.color.b});
                    // 部品の材質（車の塗装なら clearCoat、ホイールなら金属）。
                    r.setShapeMaterial(s.id, wizengine::toRendererMaterial(p.material));
                }
                inst.slots.push_back(s);
            }
            inst.key = key;
        }

        // 車輪のソケット姿勢（車両なら VehicleComponent のスナップショット）。
        std::vector<veh::WheelLocalPose> wheels;
        bool haveWheels = false;
        // 車体（latestPose = 補間した姿勢）と同じ割合で補間した車輪。
        if (desc.hasVehicle && vehicle_) {
            haveWheels = vehicle_->wheelLocalPoses(i, wheels, scene.renderAlpha());
        }
        if (desc.hasVehicle && !haveWheels) {
            wheels = veh::VehicleModel::designWheelPoses(desc.vehicle, desc.mass);
        }

        // 休ませた物（約束 v22）は本体の形と同じくごく小さく描く = 見えない
        // （0 は法線の行列が作れないので避ける。Scene::applyToRenderer と同じ）。
        const mat4f chassis = scene.renderHidden(i)
                                  ? toFilament(pose) * mat4f::scaling(float3{1e-6f})
                                  : toFilament(pose);
        for (std::size_t k = 0; k < prefab->parts.size() && k < inst.slots.size(); ++k) {
            const ed::PartDesc& p = prefab->parts[k];
            if (inst.slots[k].hidden) continue;
            if (inst.slots[k].soft) {
                // ソフトタイヤ: 物理スレッドのスナップショット（粒子のワールド
                // 位置）から表面を組む。走らせていない（エディタ中・作った直後）
                // ときは静止形状を車輪の姿勢に置いて描く。
                const Slot& s = inst.slots[k];
                const int swi = ed::wheelSocketIndex(desc, p.socket);
                if (swi < 0 || !s.topology || std::size_t(swi) >= wheels.size()) continue;
                const veh::WheelLocalPose& w = wheels[std::size_t(swi)];
                const veh::TireDesc& tire = desc.vehicle.wheels[std::size_t(swi)].tire;
                const float* pts = nullptr;
                double radius = s.softRadius;
                if (w.softMesh && w.softMesh->size() == s.topology->vertexCount * 3) {
                    pts = w.softMesh->data();
                    radius = w.softRadius > 0.0 ? w.softRadius : radius;
                } else {
                    // 静止形状: 車体の姿勢 × 車輪のローカル姿勢（PrefabComponent の
                    // 剛タイヤと同じ合成 = VehicleModel::wheelRotation）。
                    const veh::Quat chassisQ{pose.qw, pose.qx, pose.qy, pose.qz};
                    const veh::Vec3 chassisP{pose.px, pose.py, pose.pz};
                    const veh::Vec3 localCenter{w.attach.x, w.attach.y - w.drop, w.attach.z};
                    const veh::Quat rot =
                        (chassisQ * veh::Quat::fromAxisAngle(veh::Vec3{0.0, 1.0, 0.0}, w.steerRad) *
                         veh::Quat::fromAxisAngle(veh::Vec3{-1.0, 0.0, 0.0}, w.spinAngle))
                            .normalized();
                    veh::SoftTire::restParticles(tire, chassisP + chassisQ.rotate(localCenter),
                                                 rot, softRest_);
                    if (softRest_.size() != s.topology->vertexCount * 3) continue;
                    pts = softRest_.data();
                }
                wizengine::softlattice::buildSurfaceMesh(
                    nullptr, s.topology->vertexCount, s.topology->indices.data(),
                    s.topology->indices.size(), radius, pts, softVerts_, softNormals_);
                r.setSoftShapeVertices(s.id, softVerts_.data(), softNormals_.data(),
                                       s.topology->vertexCount);
                continue;
            }
            mat4f parent = chassis;
            if (const int wsi = ed::wheelSocketIndex(desc, p.socket); wsi >= 0) {
                const std::size_t wi = std::size_t(wsi);
                if (wi < wheels.size()) {
                    const veh::WheelLocalPose& w = wheels[wi];
                    parent = chassis *
                             mat4f::translation(float3{float(w.attach.x),
                                                       float(w.attach.y - w.drop),
                                                       float(w.attach.z)}) *
                             mat4f::rotation(float(w.steerRad), float3{0.0f, 1.0f, 0.0f}) *
                             mat4f::rotation(float(-w.spinAngle), float3{1.0f, 0.0f, 0.0f});
                }
            }
            float meshScale = 1.0f;
            if (inst.slots[k].model) {
                const int mi = scene.meshIndexFor(p.mesh);
                if (mi >= 0) meshScale = float(scene.meshScale(mi));
            }
            const mat4f m =
                parent *
                mat4f::translation(float3{float(p.position.x), float(p.position.y),
                                          float(p.position.z)}) *
                rotationEuler(p.rotation) * mat4f::scaling(partScale(p, meshScale));
            if (inst.slots[k].model) {
                r.setModelInstanceTransform(inst.slots[k].id, m);
                // アニメーションは姿勢の後（骨の行列が今の姿勢の逆行列を使う）。
                if (!scene.renderHidden(i)) playSlot(scene, i, inst.slots[k]);
            } else {
                r.setBoxTransform(inst.slots[k].id, m);
            }
        }
    }
}
