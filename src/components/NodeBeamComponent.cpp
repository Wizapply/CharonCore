#include "components/NodeBeamComponent.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iterator>
#include <string>
#include <utility>

#include "core/Log.h"
#include "document/EditorTypes.h"
#include "render/Renderer.h"
#include "scene/RenderBridge.h"
#include "scene/Scene.h"
#include "scene/SceneMath.h"
#include "terrain/HeightField.h"
#include "terrain/TerrainFrame.h"

namespace nb = wizengine::nodebeam;
namespace ed = wizengine::editor;
using filament::math::float3;

namespace {

nb::Vec3 toVec(const chrono::ChVector3d& v) { return nb::Vec3{v.x(), v.y(), v.z()}; }
chrono::ChVector3d toChrono(const nb::Vec3& v) { return chrono::ChVector3d(v.x, v.y, v.z); }

nb::Quat eulerQuat(const ed::Vec3d& deg) {
    const scenemath::Quat q = scenemath::quatFromEulerDegrees(deg.x, deg.y, deg.z);
    return nb::Quat{q.w(), q.x(), q.y(), q.z()};
}

// 力積 J（世界原点まわりのモーメント M = Σ p × J）を、重心 c の剛体へ力と力の対で掛ける。
void applyReaction(PhysicsWorld& physics, std::size_t id, const nb::Vec3& c,
                   const nb::Reaction& r, double dt) {
    const nb::Vec3 F = r.impulse / dt;
    physics.applyForceAtPoint(id, toChrono(F), toChrono(c), dt);
    const nb::Vec3 tau = (r.moment - c.cross(r.impulse)) / dt;
    const double t = tau.length();
    if (t < 1e-9) return;
    // tau に垂直な単位ベクトル u と、c ± 0.5 u に ±f（2 × 0.5 u × f = tau）。
    const nb::Vec3 tn = tau / t;
    nb::Vec3 u = std::fabs(tn.x) < 0.9 ? nb::Vec3{1.0, 0.0, 0.0} : nb::Vec3{0.0, 1.0, 0.0};
    u = (u - tn * u.dot(tn)).normalized();
    const double d = 0.5;
    const nb::Vec3 f = tau.cross(u) / (2.0 * d);
    physics.applyForceAtPoint(id, toChrono(f), toChrono(c + u * d), dt);
    physics.applyForceAtPoint(id, toChrono(-f), toChrono(c - u * d), dt);
}

// flexbody の結び付けに効く値（ノードの静止位置と群・車輪・flexbody の並び）が同じか。
bool sameBinding(const nb::NodeBeamDesc& a, const nb::NodeBeamDesc& b) {
    if (a.nodes.size() != b.nodes.size() || a.wheels.size() != b.wheels.size() ||
        a.flexbodies.size() != b.flexbodies.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.nodes.size(); ++i) {
        const nb::Node& x = a.nodes[i];
        const nb::Node& y = b.nodes[i];
        if (x.pos.x != y.pos.x || x.pos.y != y.pos.y || x.pos.z != y.pos.z ||
            x.group != y.group || x.wheel != y.wheel) {
            return false;
        }
    }
    for (std::size_t i = 0; i < a.wheels.size(); ++i) {
        if (a.wheels[i].hubIn != b.wheels[i].hubIn || a.wheels[i].hubOut != b.wheels[i].hubOut ||
            a.wheels[i].tread != b.wheels[i].tread || a.wheels[i].rows != b.wheels[i].rows) {
            return false;
        }
    }
    for (std::size_t i = 0; i < a.flexbodies.size(); ++i) {
        const nb::Flexbody& x = a.flexbodies[i];
        const nb::Flexbody& y = b.flexbodies[i];
        if (x.mesh != y.mesh || x.groups != y.groups || x.wheels != y.wheels || x.tint != y.tint) {
            return false;
        }
    }
    return true;
}

}  // namespace

std::shared_ptr<const NodeBeamComponent::Desc> NodeBeamComponent::findAsset(
    const std::vector<std::shared_ptr<const Desc>>& list, const std::string& name) {
    for (const auto& d : list) {
        if (d->name == name) return d;
    }
    return nullptr;
}

bool NodeBeamComponent::onCommand(Scene& scene, std::size_t camIndex,
                                 const nlohmann::json& msg) {
    (void)scene;
    (void)camIndex;
    if (msg.value("cmd", "") != "drive") return false;
    // /input は誰でも叩けるので型を信じない（jsonNumber は型違いで既定値）。
    throttle_.store(ed::jsonNumber(msg, "throttle", 0.0));
    brake_.store(ed::jsonNumber(msg, "brake", 0.0));
    steer_.store(ed::jsonNumber(msg, "steer", 0.0));
    handbrake_.store(ed::jsonNumber(msg, "handbrake", 0.0));
    return false;  // 剛体の車両（VehicleComponent）も同じ入力を受ける
}

void NodeBeamComponent::onObjectsCleared(Scene& scene) {
    (void)scene;
    runs_.clear();
    visBuild_.clear();
    std::lock_guard<std::mutex> lk(visMutex_);
    visuals_.clear();
    visPrev_.clear();
    visCur_.clear();
}

void NodeBeamComponent::onEditorStep(Scene& scene, double dt) {
    (void)scene;
    (void)dt;
    if (!runs_.empty()) {
        runs_.clear();
        LOGI("nodebeam", "runtime cleared (editor mode)");
    }
    count_.store(0);
    std::lock_guard<std::mutex> lk(visMutex_);
    visuals_.clear();
    visPrev_.clear();
    visCur_.clear();
}

void NodeBeamComponent::onPhysicsStep(Scene& scene, double dt) {
    const auto t0 = std::chrono::steady_clock::now();
    PhysicsWorld& physics = scene.physics();
    const std::uint64_t generation = scene.runGeneration();

    wizengine::vehicle::VehicleInput input;
    input.throttle = throttle_.load();
    input.brake = brake_.load();
    input.steer = steer_.load();
    input.handbrake = handbrake_.load();

    // 重力と空気（1 ステップに 1 回）。
    const ed::SimSettings sim = scene.editor().sim();
    const nb::Vec3 gravity{sim.gravityX, sim.gravity, sim.gravityZ};
    double airDensity = 1.225;
    nb::Vec3 wind;
    {
        const wizengine::fluid::AirState air = scene.airNow();
        if (air.density > 0.0 || air.scripted) {
            airDensity = air.density;
            wind = nb::Vec3{air.wind.x, air.wind.y, air.wind.z};
        }
    }

    // 地面の面（地面があるときだけ）。
    std::vector<nb::Collider> shared;
    if (scene.groundEnabled()) {
        const ed::Vec3d& gp = scene.groundPosition();
        const ed::Vec3d& gr = scene.groundRotation();
        const scenemath::Vec3 up =
            scenemath::quatFromEulerDegrees(gr.x, gr.y, gr.z) * scenemath::Vec3(0.0, 1.0, 0.0);
        nb::Collider g;
        g.type = nb::Collider::Type::Plane;
        g.center = nb::Vec3{gp.x, gp.y, gp.z};
        g.normal = nb::Vec3{up.x(), up.y(), up.z()};
        g.rot = eulerQuat(gr);
        g.extent = scene.groundHalf();  // 物理の床と同じ広さ（外では落ちる）
        g.friction = 1.0;
        shared.push_back(g);
    }
    // テレイン（当たり判定があるときだけ = 剛体と同じ条件）。格子のローカルで高さを引く。
    std::shared_ptr<const wizengine::terrain::HeightField> field;
    wizengine::terrain::TerrainFrame terrainFrame;
    if (scene.hasTerrainCollision()) {
        field = scene.terrainField(&terrainFrame);
        if (field && !field->valid()) field.reset();
    }
    nb::TerrainQuery terrain;
    if (field) {
        const wizengine::terrain::HeightField* f = field.get();
        terrain = [f, &terrainFrame](const nb::Vec3& p, double& depth, nb::Vec3& normal) {
            const wizengine::terrain::Vec3 lo =
                terrainFrame.toLocal(wizengine::terrain::Vec3{p.x, p.y, p.z});
            if (!f->contains(lo.x(), lo.z())) return false;
            const double h = f->heightAt(lo.x(), lo.z());
            if (lo.y() >= h) return false;
            const wizengine::terrain::Vec3 ln = f->normalAt(lo.x(), lo.z());
            const wizengine::terrain::Vec3 wn = terrainFrame.dirToWorld(ln);
            // 面に垂直なめり込み（鉛直の深さ × 法線の y）。
            depth = (h - lo.y()) * std::max(0.05, ln.y());
            normal = nb::Vec3{wn.x(), wn.y(), wn.z()};
            return true;
        };
    }
    // プレハブの collide 部品の一覧。変わったときだけコピーする（毎ステップのロックを避ける）。
    if (scene.editor().prefabVersion() != prefabVersion_) {
        prefabVersion_ = scene.editor().prefabVersion();
        prefabs_ = scene.editor().prefabAssets();
    }
    const std::vector<ed::PrefabDesc>& prefabs = prefabs_;
    // ノード＆ビーム構造の資産の写し（変わったときだけ取り直す）。
    if (scene.editor().nodeBeamVersion() != physAssetVersion_) {
        physAssetVersion_ = scene.editor().nodeBeamVersion();
        physAssets_.clear();
        for (auto& d : scene.editor().nodeBeamAssets()) {
            physAssets_.push_back(std::make_shared<const Desc>(std::move(d)));
        }
    }

    int count = 0;
    bool first = true;
    // 描画へ渡す写しの下書き。入れ物（map の節とノード / ビームの vector）は使い回す:
    // 下で visuals_ と swap するので、手元に残るのは 1 つ前に渡した中身。このステップで
    // 書いた番号を visKeys_ に覚え、書かなかった番号は swap の前に消す = 渡す中身は
    // 毎ステップ作り直していたときと同じ。
    std::map<std::size_t, VisFrame>& vis = visBuild_;
    visKeys_.clear();
    // 物理スレッドはオブジェクト一覧の唯一の書き手なのでロックは要らない。
    for (std::size_t i = 0; i < scene.objectCount(); ++i) {
        GameObject& obj = scene.object(i);
        if (!obj.alive || obj.desc.nodebeam.empty() || obj.physId == GameObject::kInvalidId) continue;
        const std::shared_ptr<const Desc> asset = findAsset(physAssets_, obj.desc.nodebeam);
        if (!asset || asset->nodes.empty()) {
            runs_.erase(i);
            continue;
        }
        Run& run = runs_[i];
        const bool rebuild = !run.solver || run.generation != generation || !run.desc ||
                             (run.desc != asset && !nb::samePhysics(*run.desc, *asset)) ||
                             run.solver->failed();
        if (rebuild) {
            if (run.solver && run.solver->failed()) {
                LOGW("nodebeam", "object %zu '%s': integration failed - rebuilt at the design pose",
                     i, obj.desc.name.c_str());
            }
            run.solver = std::make_unique<nb::Solver>();
            const ed::Vec3d& p = obj.desc.position;
            run.solver->init(*asset, nb::Vec3{p.x, p.y, p.z}, eulerQuat(obj.desc.rotation));
            run.generation = generation;
            run.serial = ++buildSerial_;  // 描画が「別の実体のノード」を補間しないための印
            nb::Vec3 lo, hi;
            nb::restBounds(*asset, lo, hi);
            run.center = (lo + hi) * 0.5;
            run.reach = (hi - lo).length() * 0.5;
            const bool first = !run.desc || run.desc->name != asset->name;
            if (first) {
                LOGI("nodebeam", "object %zu '%s': '%s' built (%zu nodes, %zu beams, %zu wheels, %d Hz)",
                     i, obj.desc.name.c_str(), asset->name.c_str(), run.solver->nodeCount(),
                     run.solver->beamCount(), asset->wheels.size(), run.solver->substepRate());
                for (const std::string& d : run.solver->diagnostics()) {
                    LOGI("nodebeam", "  %s", d.c_str());
                }
            }
        }
        run.desc = asset;
        nb::Solver& solver = *run.solver;
        // 近くの剛体だけを当たり形状にする（外接球 + この刻みで進む距離 + 1 m）。
        nb::Vec3 carPos;
        nb::Quat carRot;
        solver.frame(carPos, carRot);
        const nb::Vec3 carCenter = carPos + carRot.rotate(run.center);
        const double carReach = run.reach + solver.velocity().length() * dt + 1.0;
        // 入れ物はメンバを使い回す（中身は物ごとに作り直す）。
        std::vector<nb::Collider>& colliders = colliders_;
        colliders = shared;
        std::vector<std::size_t>& tagObject = tagObject_;  // Collider::tag → オブジェクト番号
        tagObject.clear();
        for (std::size_t j = 0; j < scene.objectCount(); ++j) {
            if (j == i) continue;
            const GameObject& o = scene.object(j);
            if (!o.alive || o.physId == GameObject::kInvalidId || o.lattice ||
                !o.desc.nodebeam.empty()) {
                continue;
            }
            const BodyTransform t = physics.bodyTransform(o.physId);
            const nb::Vec3 center{t.px, t.py, t.pz};
            const nb::Quat rot{t.qw, t.qx, t.qy, t.qz};
            const bool dynamic = !physics.bodyFixed(o.physId);
            nb::Vec3 vel, angVel;
            if (dynamic) {
                vel = toVec(physics.bodyVelocity(o.physId));
                angVel = toVec(physics.bodyAngularVelocity(o.physId));
            }
            auto push = [&](nb::Collider c, double boundRadius) {
                const nb::Vec3 d = c.center - carCenter;
                const double r = boundRadius + carReach;
                if (d.dot(d) > r * r) return;
                c.velocity = vel + angVel.cross(c.center - center);
                c.angularVelocity = angVel;
                c.friction = 0.8;
                if (dynamic) {
                    c.tag = int(tagObject.size());
                    c.mass = std::max(0.01, physics.bodyMass(o.physId));
                    tagObject.push_back(j);
                }
                colliders.push_back(c);
            };
            if (o.desc.collision == ed::ShapeKind::Box) {
                nb::Collider c;
                c.type = nb::Collider::Type::Box;
                c.center = center;
                c.rot = rot;
                c.half = nb::Vec3{o.desc.size.x * 0.5, o.desc.size.y * 0.5, o.desc.size.z * 0.5};
                push(c, c.half.length());
            } else if (o.desc.collision == ed::ShapeKind::Sphere) {
                nb::Collider c;
                c.type = nb::Collider::Type::Sphere;
                c.center = center;
                c.radius = o.desc.radius();
                push(c, c.radius);
            } else if (o.desc.collision == ed::ShapeKind::Model ||
                       o.desc.collision == ed::ShapeKind::Trimesh) {
                // メッシュの当たり判定（凸包 / 三角メッシュ）は、その外接箱で受ける（空気抵抗と
                // 同じ近似。凹形状のトンネルの中は通れない = 箱で塞がる）。外接箱が取れなければ
                // 当てない（原点の見えない球にぶつかるよりはよい）。
                ed::Vec3d half;
                const bool ok = scene.meshHalfExtents(
                    o.meshIndex, o.desc.collision == ed::ShapeKind::Trimesh, half);
                if (ok) {
                    nb::Collider c;
                    c.type = nb::Collider::Type::Box;
                    c.center = center;
                    c.rot = rot;
                    c.half = nb::Vec3{half.x, half.y, half.z};
                    push(c, c.half.length());
                }
            }
            // プレハブの collide 部品（階段の段など。車両のレイと同じ形）。
            if (o.desc.prefab.empty()) continue;
            for (const ed::PrefabDesc& pf : prefabs) {
                if (pf.name != o.desc.prefab) continue;
                for (const ed::PartDesc& part : pf.parts) {
                    if (!part.collide || !part.socket.empty()) continue;
                    if (part.kind != ed::PartKind::Box && part.kind != ed::PartKind::Sphere) continue;
                    nb::Collider c;
                    c.center = center + rot.rotate(nb::Vec3{part.position.x, part.position.y,
                                                            part.position.z});
                    if (part.kind == ed::PartKind::Sphere) {
                        c.type = nb::Collider::Type::Sphere;
                        c.radius = part.size.x * 0.5;
                        push(c, c.radius);
                    } else {
                        c.type = nb::Collider::Type::Box;
                        c.rot = rot * eulerQuat(part.rotation);
                        c.half = nb::Vec3{part.size.x * 0.5, part.size.y * 0.5, part.size.z * 0.5};
                        push(c, c.half.length());
                    }
                }
                break;
            }
        }

        solver.setInput(input);
        solver.step(dt, gravity, colliders, terrain, airDensity, wind);

        // 動く剛体へ接触の力積を返す（作用・反作用）。
        for (const nb::Reaction& r : solver.reactions()) {
            if (r.tag < 0 || std::size_t(r.tag) >= tagObject.size()) continue;
            const GameObject& o = scene.object(tagObject[std::size_t(r.tag)]);
            const BodyTransform t = physics.bodyTransform(o.physId);
            applyReaction(physics, o.physId, nb::Vec3{t.px, t.py, t.pz}, r, dt);
        }

        // 代理のボディを当てはめた姿勢へ（カメラの追従・センサ・選択のため）。
        nb::Vec3 fp;
        nb::Quat fq;
        solver.frame(fp, fq);
        physics.placeBody(obj.physId, toChrono(fp),
                          chrono::ChQuaternion<>(fq.w, fq.x, fq.y, fq.z));

        // 描画へ渡す写し（全部の欄を書き直す。nodes は positions が大きさごと詰め直し、
        // beams は下のループが全要素を書く）。
        VisFrame& f = vis[i];
        f.generation = run.generation;
        f.serial = run.serial;
        solver.positions(f.nodes);
        f.beams.resize(solver.beamCount());
        for (std::size_t b = 0; b < f.beams.size(); ++b) {
            f.beams[b] = solver.beamBroken(b) ? 2 : (solver.beamPlastic(b) > 0.02 ? 1 : 0);
        }
        visKeys_.push_back(i);

        ++count;
        if (first) {
            const nb::Telemetry& tm = solver.telemetry();
            rpm_.store(tm.rpm);
            gear_.store(tm.gear);
            speed_.store(tm.speed);
            clutch_.store(tm.clutch);
            damage_.store(tm.damage);
            broken_.store(tm.brokenBeams);
            deformed_.store(tm.deformedBeams);
            wheels_.store(tm.wheelsAttached);
            wheelCount_.store(tm.wheels);
            powertrain_.store(asset->powertrain.enabled && !asset->wheels.empty());
            nodesN_.store(int(solver.nodeCount()));
            beamsN_.store(int(solver.beamCount()));
            rate_.store(solver.substepRate());
            first = false;
        }
    }
    // 消えたオブジェクトの実行状態を片付ける。
    for (auto it = runs_.begin(); it != runs_.end();) {
        const std::size_t i = it->first;
        if (!scene.objectAlive(i) || scene.object(i).desc.nodebeam.empty()) {
            it = runs_.erase(it);
        } else {
            ++it;
        }
    }
    count_.store(count);
    ms_.store(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0)
                  .count());
    // このステップで書かなかった番号（使い回しの残り）を消す。visKeys_ は番号の昇順
    // （上のループの順）で、map も昇順なので並べて歩く。
    {
        std::size_t k = 0;
        for (auto it = vis.begin(); it != vis.end();) {
            while (k < visKeys_.size() && visKeys_[k] < it->first) ++k;
            if (k < visKeys_.size() && visKeys_[k] == it->first) {
                ++it;
            } else {
                it = vis.erase(it);
            }
        }
    }
    std::lock_guard<std::mutex> lk(visMutex_);
    visuals_.swap(vis);
}

void NodeBeamComponent::onPhysicsPassEnd(Scene& scene) {
    (void)scene;
    std::lock_guard<std::mutex> lk(visMutex_);
    std::swap(visPrev_, visCur_);
    visCur_ = visuals_;
}

void NodeBeamComponent::releaseDraw(Scene& scene, Draw& d) {
    wizengine::Renderer& r = scene.renderer();
    for (std::size_t id : d.slots) {
        if (id != std::size_t(-1)) r.removeShape(id);
    }
    d.slots.clear();
    d.parts.clear();
    d.bound = false;
    d.hidden = false;
    d.color[0] = -1.0f;
}

std::shared_ptr<const nb::FlexMeshData> NodeBeamComponent::flexMesh(const std::string& file) {
    const auto it = meshes_.find(file);
    if (it != meshes_.end()) return it->second;
    auto data = std::make_shared<nb::FlexMeshData>();
    std::string reason;
    if (!nb::loadFlexMesh(file, *data, reason)) {
        if (!meshWarned_[file]) {
            LOGW("nodebeam", "flexbody: %s - not drawn", reason.c_str());
            meshWarned_[file] = true;
        }
        data.reset();
    }
    meshes_[file] = data;
    return data;
}

// 資産の flexbody を読んで網に結び付け、部品ごとの描画スロットを作る（RENDER）。
void NodeBeamComponent::bindDraw(Scene& scene, Draw& d, const std::shared_ptr<const Desc>& desc) {
    releaseDraw(scene, d);
    d.desc = desc;
    d.bound = true;
    wizengine::Renderer& r = scene.renderer();
    for (const nb::Flexbody& f : desc->flexbodies) {
        const auto mesh = flexMesh(f.mesh);
        if (!mesh) continue;
        std::vector<nb::FlexPart> parts = nb::bindFlexbody(*desc, f, *mesh);
        for (nb::FlexPart& part : parts) {
            if (part.verts.empty()) continue;
            const std::size_t id = r.addSoftShape(part.verts.size(), part.indices);
            if (!part.tint) {
                const nb::FlexMaterial& m = part.material;
                r.setShapeColor(id, float3(m.color[0], m.color[1], m.color[2]));
                wizengine::ShapeMaterial sm;
                sm.roughness = m.roughness;
                sm.metallic = m.metallic;
                sm.emissive = m.emissive;
                r.setShapeMaterial(id, sm);
            }
            d.slots.push_back(id);
            d.parts.push_back(std::move(part));
        }
    }
}

void NodeBeamComponent::onRender(Scene& scene) {
    wizengine::Renderer& r = scene.renderer();
    const bool simulate = scene.mode() == ed::AppMode::Simulate;
    const double alpha = scene.renderAlpha();
    // 一覧が空にされた（読込・全消し）= 番号が振り直されたので、描画の実体を全部片付ける。
    if (scene.objectsEpoch() != objectsEpoch_) {
        objectsEpoch_ = scene.objectsEpoch();
        for (auto& kv : draws_) releaseDraw(scene, kv.second);
        draws_.clear();
    }
    if (scene.editor().nodeBeamVersion() != renderAssetVersion_) {
        renderAssetVersion_ = scene.editor().nodeBeamVersion();
        renderAssets_.clear();
        for (auto& d : scene.editor().nodeBeamAssets()) {
            renderAssets_.push_back(std::make_shared<const Desc>(std::move(d)));
        }
    }
    const int editObject = simulate ? -1 : scene.editor().nodeBeamEditObject();
    const bool showSkinWhileEditing = scene.editor().nodeBeamShowSkin();

    // このフレームに描くノード（シミュレート中で写しがあれば）。今の世代（開始・停止・
    // Reset で進む）の写しだけを使う: 一時停止中の Reset では物理のステップが来ないので、
    // 前の走行の潰れた形が残って描かれてしまう。古い世代なら設計の網を代理の姿勢へ置いて描く。
    std::map<std::size_t, VisFrame> live;
    if (simulate) {
        const std::uint64_t generation = scene.runGeneration();
        std::lock_guard<std::mutex> lk(visMutex_);
        if (alpha < 0.0 || visCur_.empty()) {
            live = visuals_;
        } else {
            live = visCur_;
            for (auto& kv : live) {
                const auto prev = visPrev_.find(kv.first);
                // 作り直した物（serial が違う）は前の実体のノードと補間しない（一瞬にじむ）。
                if (prev == visPrev_.end() || prev->second.serial != kv.second.serial ||
                    prev->second.nodes.size() != kv.second.nodes.size()) {
                    continue;
                }
                const float a = float(alpha);
                std::vector<float>& n = kv.second.nodes;
                const std::vector<float>& p = prev->second.nodes;
                for (std::size_t k = 0; k < n.size(); ++k) n[k] = p[k] + (n[k] - p[k]) * a;
            }
        }
        for (auto it = live.begin(); it != live.end();) {
            it = it->second.generation != generation ? live.erase(it) : std::next(it);
        }
    }

    bool drewLines = false;
    // RENDER スレッドは applyToRenderer がオブジェクト一覧のロックを持った中で呼ぶ。
    std::vector<std::size_t> seen;
    for (std::size_t i = 0; i < scene.objectCount(); ++i) {
        const GameObject& obj = scene.object(i);
        if (!obj.alive || obj.desc.nodebeam.empty()) continue;
        const std::shared_ptr<const Desc> asset = findAsset(renderAssets_, obj.desc.nodebeam);
        if (!asset || asset->nodes.empty()) continue;
        seen.push_back(i);
        Draw& d = draws_[i];
        const bool editing = int(i) == editObject;
        const bool skinVisible = !editing || showSkinWhileEditing;
        // 資産が替わったら結び付け直す（ノードの静止位置・群・車輪・flexbody が変わったときだけ。
        // ビームの硬さだけの変更は見た目に関係ない）。隠している間は結び付けを遅らせる
        // （構造編集のドラッグのたびに結び付け直さない）。
        if (d.desc != asset) {
            if (d.desc && sameBinding(*d.desc, *asset) && d.bound) {
                d.desc = asset;
            } else {
                releaseDraw(scene, d);
                d.desc = asset;
            }
        }
        if (!d.bound && skinVisible) bindDraw(scene, d, asset);
        const Desc& desc = *asset;

        // ノードの位置: シミュレートの写し（同じ網のときだけ）か、設計の網を代理の姿勢へ。
        const VisFrame* frame = nullptr;
        if (simulate) {
            const auto it = live.find(i);
            if (it != live.end() && it->second.nodes.size() == desc.nodes.size() * 3) {
                frame = &it->second;
            }
        }
        if (frame) {
            nodes_ = frame->nodes;
        } else {
            BodyTransform t;
            if (!scene.latestPose(i, t)) {
                t.px = obj.desc.position.x;
                t.py = obj.desc.position.y;
                t.pz = obj.desc.position.z;
                const nb::Quat q = eulerQuat(obj.desc.rotation);
                t.qw = q.w;
                t.qx = q.x;
                t.qy = q.y;
                t.qz = q.z;
            }
            const nb::Quat q{t.qw, t.qx, t.qy, t.qz};
            const nb::Vec3 p{t.px, t.py, t.pz};
            nodes_.resize(desc.nodes.size() * 3);
            for (std::size_t k = 0; k < desc.nodes.size(); ++k) {
                const nb::Vec3 w = p + q.rotate(desc.nodes[k].pos);
                nodes_[k * 3 + 0] = float(w.x);
                nodes_[k * 3 + 1] = float(w.y);
                nodes_[k * 3 + 2] = float(w.z);
            }
        }

        // tint の部品の色と材質（Inspector の色・材質の欄、イベントの SetColor がそのまま効く）。
        const ed::Color3& col = obj.hasRuntimeColor ? obj.runtimeColor : obj.desc.color;
        if (d.color[0] != col.r || d.color[1] != col.g || d.color[2] != col.b ||
            !(d.material == obj.desc.material)) {
            for (std::size_t k = 0; k < d.parts.size(); ++k) {
                if (!d.parts[k].tint) continue;
                r.setShapeColor(d.slots[k], float3(col.r, col.g, col.b));
                r.setShapeMaterial(d.slots[k], wizengine::toRendererMaterial(obj.desc.material));
            }
            d.color[0] = col.r;
            d.color[1] = col.g;
            d.color[2] = col.b;
            d.material = obj.desc.material;
        }

        // 見た目（flexbody）。構造編集中は既定で隠す（網は見た目の内側にあるので、不透明な
        // 見た目があると線が見えない）。隠すのは頂点を 1 点に潰すだけ（スロットは残す）。
        if (d.bound) {
            const bool hide = !skinVisible;
            for (std::size_t k = 0; k < d.parts.size(); ++k) {
                const nb::FlexPart& part = d.parts[k];
                if (hide) {
                    if (d.hidden) continue;
                    pos_.assign(part.verts.size() * 3, 0.0f);
                    for (std::size_t v = 0; v < part.verts.size(); ++v) {
                        pos_[v * 3 + 0] = nodes_[0];
                        pos_[v * 3 + 1] = nodes_[1];
                        pos_[v * 3 + 2] = nodes_[2];
                    }
                    nrm_.assign(part.verts.size() * 3, 0.0f);
                    for (std::size_t v = 0; v < part.verts.size(); ++v) nrm_[v * 3 + 1] = 1.0f;
                } else {
                    nb::evaluateFlexPart(part, desc, nodes_.data(), pos_, nrm_);
                }
                r.setSoftShapeVertices(d.slots[k], pos_.data(), nrm_.data(), pos_.size() / 3);
            }
            d.hidden = hide;
        }

        // 構造編集モード: ビームの線とノードの印（エディタカメラのビューだけ = 細線セット）。
        if (editing) {
            // 床（明るい市松）でも空（暗い）でも見える色: ビーム = 青、選んだノードのビーム = 水色、
            // ノード = 橙、選んだノード = 黄。
            static const float3 kColors[4] = {float3(0.15f, 0.4f, 0.95f), float3(0.1f, 0.95f, 1.0f),
                                              float3(1.0f, 0.4f, 0.1f), float3(1.0f, 0.9f, 0.1f)};
            for (int s = 0; s < 4; ++s) {
                if (lineSets_[s] == std::size_t(-1)) lineSets_[s] = r.addLineSet(kColors[s]);
            }
            const EditorState::Selection sel = scene.editor().selection();
            const int selNode = sel.kind == EditorState::SelKind::Node ? sel.index : -1;
            auto pt = [&](int id) {
                const float* a = &nodes_[std::size_t(id) * 3];
                return float3(a[0], a[1], a[2]);
            };
            for (int pass = 0; pass < 2; ++pass) {
                lines_.clear();
                for (const nb::Beam& b : desc.beams) {
                    const bool touches = b.a == selNode || b.b == selNode;
                    if ((pass == 1) != touches) continue;
                    lines_.push_back(pt(b.a));
                    lines_.push_back(pt(b.b));
                }
                r.setLineSet(lineSets_[pass], lines_);
            }
            // ノードの印: 3 軸の小さな十字（選んだノードは大きく）。
            for (int pass = 0; pass < 2; ++pass) {
                lines_.clear();
                for (std::size_t k = 0; k < desc.nodes.size(); ++k) {
                    const bool selected = int(k) == selNode;
                    if ((pass == 1) != selected) continue;
                    const float h = selected ? 0.05f : 0.015f;
                    const float3 c = pt(int(k));
                    lines_.push_back(c - float3(h, 0, 0));
                    lines_.push_back(c + float3(h, 0, 0));
                    lines_.push_back(c - float3(0, h, 0));
                    lines_.push_back(c + float3(0, h, 0));
                    lines_.push_back(c - float3(0, 0, h));
                    lines_.push_back(c + float3(0, 0, h));
                }
                r.setLineSet(lineSets_[2 + pass], lines_);
            }
            drewLines = true;
        }
    }
    if (!drewLines && linesShown_) {
        for (std::size_t id : lineSets_) {
            if (id != std::size_t(-1)) r.setLineSet(id, {});
        }
    }
    linesShown_ = drewLines;
    // 消えた（またはノード＆ビーム構造を外した）オブジェクトの描画を片付ける。
    for (auto it = draws_.begin(); it != draws_.end();) {
        if (std::find(seen.begin(), seen.end(), it->first) == seen.end()) {
            releaseDraw(scene, it->second);
            it = draws_.erase(it);
        } else {
            ++it;
        }
    }
}

NodeBeamComponent::Snapshot NodeBeamComponent::snapshot() const {
    Snapshot s;
    s.count = count_.load();
    s.present = s.count > 0;
    s.rpm = rpm_.load();
    s.gear = gear_.load();
    s.speed = speed_.load();
    s.clutch = clutch_.load();
    s.damage = damage_.load();
    s.broken = broken_.load();
    s.deformed = deformed_.load();
    s.wheels = wheels_.load();
    s.wheelCount = wheelCount_.load();
    s.powertrain = powertrain_.load();
    s.nodes = nodesN_.load();
    s.beams = beamsN_.load();
    s.rate = rate_.load();
    s.ms = ms_.load();
    return s;
}
