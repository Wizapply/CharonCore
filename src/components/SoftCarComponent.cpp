#include "components/SoftCarComponent.h"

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
#include "softcar/SoftCarBuilder.h"
#include "softcar/SoftCarMesh.h"
#include "terrain/HeightField.h"
#include "terrain/TerrainFrame.h"

namespace sc = wizengine::softcar;
namespace ed = wizengine::editor;
using filament::math::float3;

namespace {

// 設計の網（構造）は重力 9.81 で組む（重力はタイヤの沈みとばねの予圧の見積もりにだけ
// 効く。描画と物理で同じ網になるように、ここは固定値）。
constexpr double kBuildGravity = 9.81;

sc::Vec3 toVec(const chrono::ChVector3d& v) { return sc::Vec3{v.x(), v.y(), v.z()}; }
chrono::ChVector3d toChrono(const sc::Vec3& v) { return chrono::ChVector3d(v.x, v.y, v.z); }

sc::Quat eulerQuat(const ed::Vec3d& deg) {
    const scenemath::Quat q = scenemath::quatFromEulerDegrees(deg.x, deg.y, deg.z);
    return sc::Quat{q.w(), q.x(), q.y(), q.z()};
}

// 力積 J（世界原点まわりのモーメント M = Σ p × J）を、重心 c の剛体へ力と力の対で掛ける。
void applyReaction(PhysicsWorld& physics, std::size_t id, const sc::Vec3& c,
                   const sc::Reaction& r, double dt) {
    const sc::Vec3 F = r.impulse / dt;
    physics.applyForceAtPoint(id, toChrono(F), toChrono(c), dt);
    const sc::Vec3 tau = (r.moment - c.cross(r.impulse)) / dt;
    const double t = tau.length();
    if (t < 1e-9) return;
    // tau に垂直な単位ベクトル u と、c ± 0.5 u に ±f（2 × 0.5 u × f = tau）。
    const sc::Vec3 tn = tau / t;
    sc::Vec3 u = std::fabs(tn.x) < 0.9 ? sc::Vec3{1.0, 0.0, 0.0} : sc::Vec3{0.0, 1.0, 0.0};
    u = (u - tn * u.dot(tn)).normalized();
    const double d = 0.5;
    const sc::Vec3 f = tau.cross(u) / (2.0 * d);
    physics.applyForceAtPoint(id, toChrono(f), toChrono(c + u * d), dt);
    physics.applyForceAtPoint(id, toChrono(-f), toChrono(c - u * d), dt);
}

}  // namespace

bool SoftCarComponent::onCommand(Scene& scene, std::size_t camIndex,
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

void SoftCarComponent::onObjectsCleared(Scene& scene) {
    (void)scene;
    cars_.clear();
    std::lock_guard<std::mutex> lk(visMutex_);
    visuals_.clear();
    visPrev_.clear();
    visCur_.clear();
}

void SoftCarComponent::onEditorStep(Scene& scene, double dt) {
    (void)scene;
    (void)dt;
    if (!cars_.empty()) {
        cars_.clear();
        LOGI("softcar", "runtime cleared (editor mode)");
    }
    count_.store(0);
    std::lock_guard<std::mutex> lk(visMutex_);
    visuals_.clear();
    visPrev_.clear();
    visCur_.clear();
}

void SoftCarComponent::onPhysicsStep(Scene& scene, double dt) {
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
    const sc::Vec3 gravity{sim.gravityX, sim.gravity, sim.gravityZ};
    double airDensity = 1.225;
    sc::Vec3 wind;
    {
        const wizengine::fluid::AirState air = scene.airNow();
        if (air.density > 0.0 || air.scripted) {
            airDensity = air.density;
            wind = sc::Vec3{air.wind.x, air.wind.y, air.wind.z};
        }
    }

    // 地面の面（地面があるときだけ）。
    std::vector<sc::Collider> shared;
    if (scene.groundEnabled()) {
        const ed::Vec3d& gp = scene.groundPosition();
        const ed::Vec3d& gr = scene.groundRotation();
        const scenemath::Vec3 up =
            scenemath::quatFromEulerDegrees(gr.x, gr.y, gr.z) * scenemath::Vec3(0.0, 1.0, 0.0);
        sc::Collider g;
        g.type = sc::Collider::Type::Plane;
        g.center = sc::Vec3{gp.x, gp.y, gp.z};
        g.normal = sc::Vec3{up.x(), up.y(), up.z()};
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
    sc::TerrainQuery terrain;
    if (field) {
        const wizengine::terrain::HeightField* f = field.get();
        terrain = [f, &terrainFrame](const sc::Vec3& p, double& depth, sc::Vec3& normal) {
            const wizengine::terrain::Vec3 lo =
                terrainFrame.toLocal(wizengine::terrain::Vec3{p.x, p.y, p.z});
            if (!f->contains(lo.x(), lo.z())) return false;
            const double h = f->heightAt(lo.x(), lo.z());
            if (lo.y() >= h) return false;
            const wizengine::terrain::Vec3 ln = f->normalAt(lo.x(), lo.z());
            const wizengine::terrain::Vec3 wn = terrainFrame.dirToWorld(ln);
            // 面に垂直なめり込み（鉛直の深さ × 法線の y）。
            depth = (h - lo.y()) * std::max(0.05, ln.y());
            normal = sc::Vec3{wn.x(), wn.y(), wn.z()};
            return true;
        };
    }
    // プレハブの collide 部品の一覧。変わったときだけコピーする（毎ステップのロックを避ける）。
    if (scene.editor().prefabVersion() != prefabVersion_) {
        prefabVersion_ = scene.editor().prefabVersion();
        prefabs_ = scene.editor().prefabAssets();
    }
    const std::vector<ed::PrefabDesc>& prefabs = prefabs_;

    int count = 0;
    bool first = true;
    std::map<std::size_t, VisFrame> vis;
    // 物理スレッドはオブジェクト一覧の唯一の書き手なのでロックは要らない。
    for (std::size_t i = 0; i < scene.objectCount(); ++i) {
        GameObject& obj = scene.object(i);
        if (!obj.alive || !obj.desc.hasSoftCar || obj.physId == GameObject::kInvalidId) continue;
        Car& car = cars_[i];
        const bool rebuild = !car.solver || car.generation != generation ||
                             !car.desc.samePhysics(obj.desc.softcar) || car.solver->failed();
        if (rebuild) {
            if (car.solver && car.solver->failed()) {
                LOGW("softcar", "object %zu '%s': integration failed - rebuilt at the design pose",
                     i, obj.desc.name.c_str());
            }
            auto structure = sc::buildCar(obj.desc.softcar, kBuildGravity);
            car.solver = std::make_unique<sc::Solver>();
            const ed::Vec3d& p = obj.desc.position;
            car.solver->init(structure, obj.desc.softcar, sc::Vec3{p.x, p.y, p.z},
                             eulerQuat(obj.desc.rotation), kBuildGravity);
            car.desc = obj.desc.softcar;
            car.generation = generation;
            car.serial = ++buildSerial_;  // 描画が「別の実体のノード」を補間しないための印
            LOGI("softcar", "object %zu '%s': soft car built (%zu nodes, %zu beams, %d Hz)", i,
                 obj.desc.name.c_str(), car.solver->nodeCount(), car.solver->beamCount(),
                 car.solver->substepRate());
            if (!car.loggedDiag) {
                for (const std::string& d : car.solver->diagnostics()) {
                    LOGI("softcar", "  %s", d.c_str());
                }
                car.loggedDiag = true;
            }
        }
        sc::Solver& solver = *car.solver;

        // 近くの剛体だけを当たり形状にする（車の外接球 + この刻みで進む距離 + 1 m）。
        sc::Vec3 carPos;
        sc::Quat carRot;
        solver.frame(carPos, carRot);
        const sc::Vec3 carCenter =
            carPos + carRot.rotate(sc::Vec3{0.0, car.desc.height * 0.5, 0.0});
        const double carReach = 0.5 * std::sqrt(car.desc.length * car.desc.length +
                                                car.desc.width * car.desc.width +
                                                car.desc.height * car.desc.height) +
                                solver.velocity().length() * dt + 1.0;
        std::vector<sc::Collider> colliders = shared;
        std::vector<std::size_t> tagObject;  // Collider::tag → オブジェクト番号
        for (std::size_t j = 0; j < scene.objectCount(); ++j) {
            if (j == i) continue;
            const GameObject& o = scene.object(j);
            if (!o.alive || o.physId == GameObject::kInvalidId || o.lattice ||
                o.desc.hasSoftCar) {
                continue;
            }
            const BodyTransform t = physics.bodyTransform(o.physId);
            const sc::Vec3 center{t.px, t.py, t.pz};
            const sc::Quat rot{t.qw, t.qx, t.qy, t.qz};
            const bool dynamic = !physics.bodyFixed(o.physId);
            sc::Vec3 vel, angVel;
            if (dynamic) {
                vel = toVec(physics.bodyVelocity(o.physId));
                angVel = toVec(physics.bodyAngularVelocity(o.physId));
            }
            auto push = [&](sc::Collider c, double boundRadius) {
                const sc::Vec3 d = c.center - carCenter;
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
                sc::Collider c;
                c.type = sc::Collider::Type::Box;
                c.center = center;
                c.rot = rot;
                c.half = sc::Vec3{o.desc.size.x * 0.5, o.desc.size.y * 0.5, o.desc.size.z * 0.5};
                push(c, c.half.length());
            } else if (o.desc.collision == ed::ShapeKind::Sphere) {
                sc::Collider c;
                c.type = sc::Collider::Type::Sphere;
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
                    sc::Collider c;
                    c.type = sc::Collider::Type::Box;
                    c.center = center;
                    c.rot = rot;
                    c.half = sc::Vec3{half.x, half.y, half.z};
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
                    sc::Collider c;
                    c.center = center + rot.rotate(sc::Vec3{part.position.x, part.position.y,
                                                            part.position.z});
                    if (part.kind == ed::PartKind::Sphere) {
                        c.type = sc::Collider::Type::Sphere;
                        c.radius = part.size.x * 0.5;
                        push(c, c.radius);
                    } else {
                        c.type = sc::Collider::Type::Box;
                        c.rot = rot * eulerQuat(part.rotation);
                        c.half = sc::Vec3{part.size.x * 0.5, part.size.y * 0.5, part.size.z * 0.5};
                        push(c, c.half.length());
                    }
                }
                break;
            }
        }

        solver.setInput(input);
        solver.step(dt, gravity, colliders, terrain, airDensity, wind);

        // 動く剛体へ接触の力積を返す（作用・反作用）。
        for (const sc::Reaction& r : solver.reactions()) {
            if (r.tag < 0 || std::size_t(r.tag) >= tagObject.size()) continue;
            const GameObject& o = scene.object(tagObject[std::size_t(r.tag)]);
            const BodyTransform t = physics.bodyTransform(o.physId);
            applyReaction(physics, o.physId, sc::Vec3{t.px, t.py, t.pz}, r, dt);
        }

        // 代理のボディを当てはめた姿勢へ（カメラの追従・センサ・選択のため）。
        sc::Vec3 fp;
        sc::Quat fq;
        solver.frame(fp, fq);
        physics.placeBody(obj.physId, toChrono(fp),
                          chrono::ChQuaternion<>(fq.w, fq.x, fq.y, fq.z));

        // 描画へ渡す写し。
        VisFrame f;
        f.generation = car.generation;
        f.serial = car.serial;
        solver.positions(f.nodes);
        f.beams.resize(solver.beamCount());
        for (std::size_t b = 0; b < f.beams.size(); ++b) {
            f.beams[b] = solver.beamBroken(b) ? 2 : (solver.beamPlastic(b) > 0.02 ? 1 : 0);
        }
        vis[i] = std::move(f);

        ++count;
        if (first) {
            const sc::Telemetry& tm = solver.telemetry();
            rpm_.store(tm.rpm);
            gear_.store(tm.gear);
            speed_.store(tm.speed);
            clutch_.store(tm.clutch);
            damage_.store(tm.damage);
            broken_.store(tm.brokenBeams);
            deformed_.store(tm.deformedBeams);
            wheels_.store(tm.wheelsAttached);
            nodesN_.store(int(solver.nodeCount()));
            beamsN_.store(int(solver.beamCount()));
            rate_.store(solver.substepRate());
            first = false;
        }
    }
    // 消えたオブジェクトの実行状態を片付ける。
    for (auto it = cars_.begin(); it != cars_.end();) {
        const std::size_t i = it->first;
        if (!scene.objectAlive(i) || !scene.object(i).desc.hasSoftCar) {
            it = cars_.erase(it);
        } else {
            ++it;
        }
    }
    count_.store(count);
    ms_.store(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0)
                  .count());
    std::lock_guard<std::mutex> lk(visMutex_);
    visuals_.swap(vis);
}

void SoftCarComponent::onPhysicsPassEnd(Scene& scene) {
    (void)scene;
    std::lock_guard<std::mutex> lk(visMutex_);
    std::swap(visPrev_, visCur_);
    visCur_ = visuals_;
}

void SoftCarComponent::releaseDraw(Scene& scene, Draw& d) {
    wizengine::Renderer& r = scene.renderer();
    for (std::size_t id : d.slots) {
        if (id != std::size_t(-1)) r.removeShape(id);
    }
    d.slots.clear();
    d.paintSlot = std::size_t(-1);
    // 細線セットは消す口が無いので空にして預ける（次の車が使い回す）。
    for (std::size_t* id : {&d.lineOk, &d.lineBent}) {
        if (*id == std::size_t(-1)) continue;
        r.setLineSet(*id, {});
        freeLineSets_.push_back(*id);
        *id = std::size_t(-1);
    }
    d.linesShown = false;
}

void SoftCarComponent::onRender(Scene& scene) {
    wizengine::Renderer& r = scene.renderer();
    const bool simulate = scene.mode() == ed::AppMode::Simulate;
    const double alpha = scene.renderAlpha();
    // 一覧が空にされた（読込・全消し）= 番号が振り直されたので、描画の実体を全部片付ける。
    if (scene.objectsEpoch() != objectsEpoch_) {
        objectsEpoch_ = scene.objectsEpoch();
        for (auto& kv : draws_) releaseDraw(scene, kv.second);
        draws_.clear();
    }

    // このフレームに描くノード（シミュレート中で写しがあれば）。今の世代（開始・停止・
    // Reset で進む）の写しだけを使う: 一時停止中の Reset では物理のステップが来ないので、
    // 前の走行の潰れた車が残って描かれてしまう（代理の姿勢だけ戻り、選択の箱や追従
    // カメラと見た目がずれる）。古い世代なら設計の網を代理の姿勢へ置いて描く。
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
                // 作り直した車（serial が違う）は前の実体のノードと補間しない（一瞬にじむ）。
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

    // RENDER スレッドは applyToRenderer がオブジェクト一覧のロックを持った中で呼ぶ。
    std::vector<std::size_t> seen;
    for (std::size_t i = 0; i < scene.objectCount(); ++i) {
        const GameObject& obj = scene.object(i);
        if (!obj.alive || !obj.desc.hasSoftCar) continue;
        seen.push_back(i);
        Draw& d = draws_[i];
        // 設計の網と見た目のメッシュ。設計値が変わったら作り直す。
        if (!d.structure || !d.desc.samePhysics(obj.desc.softcar)) {
            releaseDraw(scene, d);
            auto st = std::make_shared<sc::Structure>(sc::buildCar(obj.desc.softcar, kBuildGravity));
            auto mesh = std::make_shared<sc::CarMesh>(sc::buildCarMesh(obj.desc.softcar, *st));
            d.structure = st;
            d.mesh = mesh;
            d.desc = obj.desc.softcar;
            d.color[0] = -1.0f;
            d.glassSlot = d.tireSlot = std::size_t(-1);
            d.colorsApplied = false;
            for (const sc::MeshPart& part : mesh->parts) {
                const std::size_t id = r.addSoftShape(part.verts.size(), part.indices);
                d.slots.push_back(id);
                wizengine::ShapeMaterial m;
                switch (part.group) {
                    case sc::MeshGroup::Paint:
                        d.paintSlot = id;  // 色と材質は下で毎回見る
                        continue;
                    case sc::MeshGroup::Glass:
                        d.glassSlot = id;  // 色は下で（設計値の変更に追従）
                        m.roughness = 0.12f;
                        m.reflectance = 0.5f;
                        break;
                    case sc::MeshGroup::Trim:
                        r.setShapeColor(id, float3(0.03f, 0.03f, 0.032f));
                        m.roughness = 0.7f;
                        break;
                    case sc::MeshGroup::HeadLight:
                        r.setShapeColor(id, float3(0.95f, 0.95f, 0.9f));
                        m.roughness = 0.1f;
                        m.emissive = 1.5f;
                        break;
                    case sc::MeshGroup::TailLight:
                        r.setShapeColor(id, float3(0.8f, 0.02f, 0.02f));
                        m.roughness = 0.15f;
                        m.emissive = 1.2f;
                        break;
                    case sc::MeshGroup::Tire:
                        d.tireSlot = id;  // 色は下で
                        m.roughness = 0.9f;
                        break;
                    case sc::MeshGroup::Rim:
                        r.setShapeColor(id, float3(0.62f, 0.63f, 0.65f));
                        m.roughness = 0.3f;
                        m.metallic = 1.0f;
                        break;
                    default:
                        break;
                }
                r.setShapeMaterial(id, m);
            }
        }
        const sc::Structure& st = *d.structure;
        // ガラスとタイヤの色（見た目だけの値 = 網を作り直さずに変える）。
        {
            const sc::SoftCarDesc& cur = obj.desc.softcar;
            auto same = [](const double* a, const double* b) {
                return a[0] == b[0] && a[1] == b[1] && a[2] == b[2];
            };
            if (!d.colorsApplied || !same(d.desc.glassColor, cur.glassColor) ||
                !same(d.desc.tireColor, cur.tireColor)) {
                if (d.glassSlot != std::size_t(-1)) {
                    r.setShapeColor(d.glassSlot, float3(float(cur.glassColor[0]),
                                                        float(cur.glassColor[1]),
                                                        float(cur.glassColor[2])));
                }
                if (d.tireSlot != std::size_t(-1)) {
                    r.setShapeColor(d.tireSlot, float3(float(cur.tireColor[0]),
                                                       float(cur.tireColor[1]),
                                                       float(cur.tireColor[2])));
                }
                d.colorsApplied = true;
            }
            d.desc = cur;  // 見た目だけの値（色・ビームの表示）は毎回写す
        }
        // 塗装の色と材質（Inspector の色・材質の欄、イベントの SetColor がそのまま効く）。
        const ed::Color3& col = obj.hasRuntimeColor ? obj.runtimeColor : obj.desc.color;
        if (d.paintSlot != std::size_t(-1) &&
            (d.color[0] != col.r || d.color[1] != col.g || d.color[2] != col.b ||
             !(d.material == obj.desc.material))) {
            r.setShapeColor(d.paintSlot, float3(col.r, col.g, col.b));
            r.setShapeMaterial(d.paintSlot, wizengine::toRendererMaterial(obj.desc.material));
            d.color[0] = col.r;
            d.color[1] = col.g;
            d.color[2] = col.b;
            d.material = obj.desc.material;
        }

        // ノードの位置: シミュレートの写し（同じ網のときだけ）か、設計の網を代理の姿勢へ。
        const VisFrame* frame = nullptr;
        if (simulate) {
            const auto it = live.find(i);
            if (it != live.end() && it->second.nodes.size() == st.nodes.size() * 3) {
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
                const sc::Quat q = eulerQuat(obj.desc.rotation);
                t.qw = q.w;
                t.qx = q.x;
                t.qy = q.y;
                t.qz = q.z;
            }
            const sc::Quat q{t.qw, t.qx, t.qy, t.qz};
            const sc::Vec3 p{t.px, t.py, t.pz};
            nodes_.resize(st.nodes.size() * 3);
            for (std::size_t k = 0; k < st.nodes.size(); ++k) {
                const sc::Vec3 w = p + q.rotate(st.nodes[k].pos);
                nodes_[k * 3 + 0] = float(w.x);
                nodes_[k * 3 + 1] = float(w.y);
                nodes_[k * 3 + 2] = float(w.z);
            }
        }
        // ビームを表示している間は車体の外板（塗装・ガラス・樹脂・ライト）を隠して網を見せる
        // （網は外板の内側にあるので、不透明な外板があると線が見えない。BeamNG のビーム表示と
        // 同じ）。隠すのは頂点を 1 点に潰すだけ（スロットは残す = 外せばすぐ戻る）。
        const bool hideSkin = d.desc.showBeams;
        for (std::size_t k = 0; k < d.slots.size() && k < d.mesh->parts.size(); ++k) {
            const sc::MeshPart& part = d.mesh->parts[k];
            const bool wheelPart =
                part.group == sc::MeshGroup::Tire || part.group == sc::MeshGroup::Rim;
            if (hideSkin && !wheelPart) {
                pos_.assign(part.verts.size() * 3, 0.0f);
                for (std::size_t v = 0; v < part.verts.size(); ++v) {
                    pos_[v * 3 + 0] = nodes_[0];
                    pos_[v * 3 + 1] = nodes_[1];
                    pos_[v * 3 + 2] = nodes_[2];
                }
                nrm_.assign(part.verts.size() * 3, 0.0f);
                for (std::size_t v = 0; v < part.verts.size(); ++v) nrm_[v * 3 + 1] = 1.0f;
            } else {
                sc::evaluateMeshPart(part, st, nodes_.data(), pos_, nrm_);
            }
            r.setSoftShapeVertices(d.slots[k], pos_.data(), nrm_.data(), pos_.size() / 3);
        }

        // ビームの線（壊れ方の確認用。エディタカメラのビューだけ = 細線セットのレイヤ）。
        if (d.desc.showBeams) {
            // 色はセットを作るときに決まるので、預けてあるセットは「灰と橙の組」で使い回す。
            if (d.lineOk == std::size_t(-1) || d.lineBent == std::size_t(-1)) {
                if (freeLineSets_.size() >= 2) {
                    d.lineBent = freeLineSets_.back();
                    freeLineSets_.pop_back();
                    d.lineOk = freeLineSets_.back();
                    freeLineSets_.pop_back();
                } else {
                    d.lineOk = r.addLineSet(float3(0.55f, 0.6f, 0.65f));
                    d.lineBent = r.addLineSet(float3(1.0f, 0.45f, 0.1f));
                }
            }
            for (int pass = 0; pass < 2; ++pass) {
                lines_.clear();
                for (std::size_t b = 0; b < st.beams.size(); ++b) {
                    const std::uint8_t state =
                        frame && b < frame->beams.size() ? frame->beams[b] : 0;
                    if (state == 2) continue;  // 切れたビームは描かない
                    if ((pass == 0) != (state == 0)) continue;
                    const float* a = &nodes_[std::size_t(st.beams[b].a) * 3];
                    const float* c = &nodes_[std::size_t(st.beams[b].b) * 3];
                    lines_.emplace_back(a[0], a[1], a[2]);
                    lines_.emplace_back(c[0], c[1], c[2]);
                }
                r.setLineSet(pass == 0 ? d.lineOk : d.lineBent, lines_);
            }
            d.linesShown = true;
        } else if (d.linesShown) {
            r.setLineSet(d.lineOk, {});
            r.setLineSet(d.lineBent, {});
            d.linesShown = false;
        }
    }
    // 消えた（または softcar を外した）オブジェクトの描画を片付ける。
    for (auto it = draws_.begin(); it != draws_.end();) {
        if (std::find(seen.begin(), seen.end(), it->first) == seen.end()) {
            releaseDraw(scene, it->second);
            it = draws_.erase(it);
        } else {
            ++it;
        }
    }
}

SoftCarComponent::Snapshot SoftCarComponent::snapshot() const {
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
    s.nodes = nodesN_.load();
    s.beams = beamsN_.load();
    s.rate = rate_.load();
    s.ms = ms_.load();
    return s;
}
