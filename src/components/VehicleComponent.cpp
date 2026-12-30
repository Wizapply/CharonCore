#include "components/VehicleComponent.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <utility>

#include "document/EditorTypes.h"
#include "core/Log.h"
#include "scene/Scene.h"
#include "scene/SceneMath.h"
#include "terrain/HeightField.h"
#include "terrain/TerrainFrame.h"

namespace veh = wizengine::vehicle;

namespace {

veh::Vec3 toVec(const chrono::ChVector3d& v) {
    return veh::Vec3{v.x(), v.y(), v.z()};
}
chrono::ChVector3d toChrono(const veh::Vec3& v) {
    return chrono::ChVector3d(v.x, v.y, v.z);
}

}  // namespace

VehicleComponent::VehicleComponent() = default;

bool VehicleComponent::onCommand(Scene& scene, std::size_t camIndex,
                                 const nlohmann::json& msg) {
    (void)scene;
    (void)camIndex;
    const std::string cmd = msg.value("cmd", "");
    if (cmd != "drive") return false;
    // /input は誰でも叩けるので型を信じない（jsonNumber は型違いで既定値）。
    throttle_.store(wizengine::editor::jsonNumber(msg, "throttle", 0.0));
    brake_.store(wizengine::editor::jsonNumber(msg, "brake", 0.0));
    steer_.store(wizengine::editor::jsonNumber(msg, "steer", 0.0));
    handbrake_.store(wizengine::editor::jsonNumber(msg, "handbrake", 0.0));
    return true;
}

void VehicleComponent::onObjectsCleared(Scene& scene) {
    (void)scene;
    models_.clear();
    controlDrive_.clear();
    rayTargets_.clear();  // 一覧の中を指しているので捨てる（次のステップで集め直す）
    visBuild_.clear();
    std::lock_guard<std::mutex> lk(visMutex_);
    visuals_.clear();
    visPrev_.clear();
    visCur_.clear();
}

void VehicleComponent::onEditorStep(Scene& scene, double dt) {
    (void)dt;
    if (!models_.empty()) {
        models_.clear();
        LOGI("vehicle", "runtime cleared (editor mode)");
    }
    count_.store(0);
    // 設計値から「止まっている車」の車輪位置。毎パス作り直しても数本の
    // ベクタなので安い（置き直し・XML の適用にそのまま追従する）。
    std::map<std::size_t, std::vector<veh::WheelLocalPose>> vis;
    for (std::size_t i = 0; i < scene.objectCount(); ++i) {
        const GameObject& obj = scene.object(i);
        if (!obj.alive || !obj.desc.hasVehicle) continue;
        vis[i] = veh::VehicleModel::designWheelPoses(obj.desc.vehicle, obj.desc.mass);
    }
    std::lock_guard<std::mutex> lk(visMutex_);
    visuals_.swap(vis);
}

void VehicleComponent::onPhysicsStep(Scene& scene, double dt) {
    PhysicsWorld& physics = scene.physics();
    // 車輪のレイを当てるプレハブ（collide 部品）の一覧。変わったときだけコピー。
    if (scene.editor().prefabVersion() != prefabVersion_) {
        prefabVersion_ = scene.editor().prefabVersion();
        prefabs_ = scene.editor().prefabAssets();
    }
    bool airRead = false;  // シーンの空気は車両があるときだけ 1 回読む
    double airDensity = 1.225;
    veh::Vec3 airWind;
    veh::VehicleInput input;
    input.throttle = throttle_.load();
    input.brake = brake_.load();
    input.steer = steer_.load();
    input.handbrake = handbrake_.load();

    // 車両の設計値（タイヤの設定・読込など）が変わっていたら作り直す。
    // これが Inspector / XML の編集を走行中の車へ届ける経路。
    const std::uint64_t vv = scene.editor().vehicleVersion();
    if (vv != vehicleVersion_) {
        if (!models_.empty()) LOGI("vehicle", "vehicle settings changed - rebuilding vehicles");
        models_.clear();
        vehicleVersion_ = vv;
    }

    // テレインの高さ格子。共有ポインタをステップに 1 回だけ取り（末端の
    // terrainFieldMutex_ を 1 回）、車輪のレイはロックの外でこれを辿る
    // （レイごとに格子を取り直すと 扇 × 車輪 × 車両 回ロックを取る）。
    // 差し替えられても手元の格子は生きている。
    // 当たり判定（自前の接触のゴースト）が無いとき（作れなかった・Multicore）は
    // 使わない: 車輪だけが乗って車体と他の物は抜ける、という
    // 「レイと接触の食い違い」を作らないため（プレハブの collide 部品と同じ考え）。
    std::shared_ptr<const wizengine::terrain::HeightField> terrain;
    // 格子は原点基準で、置き場所（位置 + 回転）はフレーム。姿勢と格子を組で
    // 取る（フレームはロックの外で組む）。
    wizengine::terrain::TerrainFrame terrainFrame;
    if (scene.hasTerrainCollision()) {
        terrain = scene.terrainField(&terrainFrame);
        if (terrain && !terrain->valid()) terrain.reset();
    }
    // 地面の面（置き場所の原点を通り、回転した +Y が法線）。物理スレッドは
    // ground の唯一の書き手なのでロックは要らない。
    const bool groundOn = scene.groundEnabled();
    veh::Vec3 groundPoint{0.0, 0.0, 0.0};
    veh::Vec3 groundNormal{0.0, 1.0, 0.0};
    {
        const wizengine::editor::Vec3d& gp = scene.groundPosition();
        const wizengine::editor::Vec3d& gr = scene.groundRotation();
        const scenemath::Vec3 up =
            scenemath::quatFromEulerDegrees(gr.x, gr.y, gr.z) * scenemath::Vec3(0.0, 1.0, 0.0);
        groundPoint = veh::Vec3{gp.x, gp.y, gp.z};
        groundNormal = veh::Vec3{up.x(), up.y(), up.z()};
    }

    int count = 0;
    bool first = true;
    // 描画へ渡す車輪の写しの下書き。入れ物（map の節と車輪の vector）は使い回す:
    // 下で visuals_ と swap するので、手元に残るのは 1 つ前に渡した中身。このステップで
    // 書いた番号を visKeys_ に覚え、書かなかった番号は swap の前に消す = 渡す中身は
    // 毎ステップ作り直していたときと同じ。
    std::map<std::size_t, std::vector<veh::WheelLocalPose>>& vis = visBuild_;
    visKeys_.clear();
    // 物理スレッドはオブジェクト一覧の唯一の書き手なのでロックは要らない。
    for (std::size_t i = 0; i < scene.objectCount(); ++i) {
        GameObject& obj = scene.object(i);
        if (!obj.alive || !obj.desc.hasVehicle ||
            obj.physId == GameObject::kInvalidId) {
            continue;
        }
        if (obj.desc.fixed) {
            // 固定した車体は走らせないが、車輪は設計位置に出しておく。
            vis[i] = veh::VehicleModel::designWheelPoses(obj.desc.vehicle,
                                                         obj.desc.mass);
            visKeys_.push_back(i);
            continue;
        }
        auto it = models_.find(i);
        if (it == models_.end()) {
            it = models_.emplace(i, std::make_unique<veh::VehicleModel>(obj.desc.vehicle))
                     .first;
            LOGI("vehicle", "object %zu '%s': wheels created (%zu wheels, %s, %d ticks)", i,
                 obj.desc.name.c_str(), it->second->wheelCount(),
                 it->second->desc().hasPowertrain ? "powertrain" : "no powertrain",
                 it->second->desc().powertrain.ticks);
            for (const std::string& d : it->second->diagnostics()) {
                LOGI("vehicle", "  %s", d.c_str());
            }
        }
        veh::VehicleModel& model = *it->second;
        // ブラウザ・ゲームパッド・窓のキーの運転は、駆動系のある物だけが受ける（駆動系の
        // 無い車輪 = トレーラー・台車は、制御器が書いた分だけで動く）。
        // 制御器が書いた項目だけ置き換える（このステップ限り）。
        veh::VehicleInput in = obj.desc.vehicle.hasPowertrain ? input : veh::VehicleInput{};
        if (const auto cd = controlDrive_.find(i); cd != controlDrive_.end()) {
            const ControlDrive& c = cd->second;
            if (c.mask & kDriveThrottle) in.throttle = c.input.throttle;
            if (c.mask & kDriveBrake) in.brake = c.input.brake;
            if (c.mask & kDriveSteer) in.steer = c.input.steer;
            if (c.mask & kDriveHandbrake) in.handbrake = c.input.handbrake;
        }
        model.setInput(in);

        const BodyTransform t = physics.bodyTransform(obj.physId);
        veh::ChassisState chassis;
        chassis.position = veh::Vec3{t.px, t.py, t.pz};
        chassis.rotation = veh::Quat{t.qw, t.qx, t.qy, t.qz};
        chassis.velocity = toVec(physics.bodyVelocity(obj.physId));
        chassis.angularVelocity = toVec(physics.bodyAngularVelocity(obj.physId));
        chassis.mass = physics.bodyMass(obj.physId);

        // 車輪のレイは地面の面（置き場所の平面）だけでなく、シーンの剛体（箱・球。ソフト
        // ボディと自分自身は除く）にも当てる = 階段や坂の上を走れる。
        // レイキャスト式なので乗った物に力は返さない（固定の段差向き）。
        // 物理スレッドはオブジェクト一覧の唯一の書き手なのでロックは要らない。
        const std::size_t self = i;
        const wizengine::terrain::HeightField* const field = terrain.get();
        // レイを当てる剛体の姿勢と、そのプレハブ（collide 部品）を、この車両の step の
        // 直前に 1 回だけ集める。レイ 1 本ごとに全オブジェクトの姿勢を物理から引き直すと
        // 扇 × 車輪 × オブジェクト数 回になる。model.step は物理を触らない純粋な計算で、
        // その間は姿勢も一覧も変わらないので、レイごとに引いたときと同じ値・同じ並び。
        // 車両ごとに集め直す（前の車両へ掛けた力の後の状態を読む = 従来と同じ時点）。
        rayTargets_.clear();
        for (std::size_t j = 0; j < scene.objectCount(); ++j) {
            if (j == self) continue;
            const GameObject& o = scene.object(j);
            if (!o.alive || o.physId == GameObject::kInvalidId || o.lattice) continue;
            const BodyTransform bt = physics.bodyTransform(o.physId);
            RayTarget target;
            target.desc = &o.desc;
            target.center = veh::Vec3{bt.px, bt.py, bt.pz};
            target.rot = veh::Quat{bt.qw, bt.qx, bt.qy, bt.qz};
            // プレハブは名前の合う最初の 1 つ（レイごとに名前で探していたのと同じ規則）。
            if (!o.desc.prefab.empty()) {
                for (const wizengine::editor::PrefabDesc& p : prefabs_) {
                    if (p.name != o.desc.prefab) continue;
                    target.prefab = &p;
                    break;
                }
            }
            rayTargets_.push_back(target);
        }
        const veh::GroundQuery query = [this, field, &terrainFrame,
                                        groundOn, groundPoint, groundNormal](
                                           const veh::Vec3& origin, const veh::Vec3& dir,
                                           double maxDist) {
            // テレインはそのローカル（格子の座標）で問い合わせ、法線をワールドへ
            // 戻す（回転していなければ平行移動だけ）。
            const wizengine::terrain::Vec3 lo =
                terrainFrame.toLocal(wizengine::terrain::Vec3{origin.x, origin.y, origin.z});
            const wizengine::terrain::Vec3 ld =
                terrainFrame.dirToLocal(wizengine::terrain::Vec3{dir.x, dir.y, dir.z});
            // テレイン。始点（車体の取り付け点）が地中にあるときは、片面の
            // レイが何にも当たらず車輪が抜けて車体が落ちる（斜面の谷で前輪の
            // 取り付け点が登り坂に潜った場合など）。そのときは「距離 0 で
            // 当たった」= サスが縮みきった扱いにして押し上げる（力は
            // WheelController の上限 = 静止荷重の 8 倍で頭打ち）。地中かは
            // 取り付け点の真上 reach の高さから真下へのレイで見る（レイと
            // 同じ面・同じ片面の規則 = 後の段階の穴にもそのまま従う）。
            // reach より深く潜っていたら救わない（地中に置いた車を毎ステップ
            // 押し続けない）。深さの上限はレイの長さを鉛直に直したもの: 扇の
            // 斜めのレイは長い（reach / cosθ）ので、そのままだと扇の中で上限が
            // ばらつく。鉛直に直すと上限が揃うのは車体が水平のときだけで、
            // 傾いた車体では扇の中で少しずつ違う（どのレイも救済の可否が
            // 変わるだけで、採るのは一番高い円 = 結果は距離 0 の当たり）。
            // 返す法線は地表の面法線だが、扇（rays > 1）では WheelController が
            // 「当たり点 → 円の中心」= ストラットの上向きに置き換えるので、
            // 使われるのは rays = 1 のときだけ。
            // 「上」「下」はテレインのローカル（回したテレインの面の上向き）。
            // **下を向いたレイだけ**救う（dir.y < -1e-9、planeGroundQuery の
            // 「下を向いていない」と同じしきい値）。上向き・水平のレイは平面も
            // テレインの片面のレイも当たらない約束で、救済だけがそれを破ると、
            // 横転しかけ・裏返りの車で取り付け点がわずかに埋まったとき、
            // 下や横を向いたストラットの上向きに沿って車体を地面へ押し込む。
            if (field && ld.y() < -1e-9) {
                // maxDist は dir の倍数（planeGroundQuery と同じ単位）なので、
                // 鉛直の長さは maxDist * (-dir.y)。
                const double reach = std::isfinite(maxDist) ? maxDist * (-ld.y()) : 0.0;
                if (reach > 0.0) {
                    const wizengine::terrain::Vec3 top{lo.x(), lo.y() + reach, lo.z()};
                    const wizengine::terrain::Vec3 down{0.0, -1.0, 0.0};
                    double above = 0.0;
                    wizengine::terrain::Vec3 an = wizengine::terrain::Vec3::Zero();
                    // 戻り値は一度変数に受けてから使う（出力引数と同じ式に並べない規約）。
                    const bool covered = field->raycast(top, down, reach, above, an);
                    if (covered && above < reach) {
                        const wizengine::terrain::Vec3 wn = terrainFrame.dirToWorld(an);
                        veh::GroundHit buried;
                        buried.hit = true;
                        buried.distance = 0.0;
                        buried.point = origin;
                        buried.normal = veh::Vec3{wn.x(), wn.y(), wn.z()};
                        return buried;  // 距離 0 より近い当たりは無い
                    }
                }
            }
            // 地面の平面は地面があるときだけ（削除した地面 = 物理の床も無い）。
            // 地面は動かせる・傾けられるので、置き場所の面（groundPlane）で当てる。
            veh::GroundHit best =
                groundOn ? veh::planeQuery(origin, dir, maxDist, groundPoint, groundNormal)
                         : veh::GroundHit{};
            // 当たり判定の結果（dist / normal は出力引数）を採用するかは、必ず
            // 判定を呼び終えてから決める。consider(rayHits...(.., dist, normal),
            // dist, normal) の一行書きは引数の評価順が未規定で、MSVC は右から
            // 左に評価するため dist が判定前の古い値でコピーされ、前の部品の
            // 距離が使われて階段で車が跳ねた（GCC のテストでは再現しない）。
            double dist = 0.0;
            veh::Vec3 normal;
            auto consider = [&](bool hit) {
                if (hit && (!best.hit || dist < best.distance)) {
                    best.hit = true;
                    best.distance = dist;
                    best.point = origin + dir * dist;
                    best.normal = normal;
                }
            };
            // テレインの地表。y = 0 の平面とは「近い方」で決まる: 丘（平面より
            // 上）はテレインが先に当たり、平面より低い谷や格子の外は平面
            // （= 物理の床。テレインの下にも床は残っている）が当たる。法線は
            // 当たった三角形の面法線（HeightField::normalAt と同じ割り方）。
            // 扇のレイでは WheelController が「当たり点 → 円の中心」に置き換える。
            if (field) {
                // raycast の距離は dir を正規化した m 単位、ここの maxDist / dist は
                // dir の倍数（planeGroundQuery と同じ）。WheelController の dir は
                // 正規化済みで両者は一致するが、単位は dir の長さで揃えておく。
                const double len = dir.length();
                double tt = 0.0;
                wizengine::terrain::Vec3 tn = wizengine::terrain::Vec3::Zero();
                const bool hit = len > 1e-12 && field->raycast(lo, ld, maxDist * len, tt, tn);
                if (hit) {
                    const wizengine::terrain::Vec3 wn = terrainFrame.dirToWorld(tn);
                    dist = tt / len;
                    normal = veh::Vec3{wn.x(), wn.y(), wn.z()};
                }
                consider(hit);
            }
            // 相手は step の直前に集めてある（rayTargets_。オブジェクトの番号順）。
            for (const RayTarget& target : rayTargets_) {
                const wizengine::editor::BodyDesc& od = *target.desc;
                const veh::Vec3& center = target.center;
                const veh::Quat& rot = target.rot;
                if (od.collision == wizengine::editor::ShapeKind::Box) {
                    const bool hit = veh::rayHitsOrientedBox(
                        origin, dir, center, rot,
                        veh::Vec3{od.size.x * 0.5, od.size.y * 0.5,
                                  od.size.z * 0.5},
                        maxDist, dist, normal);
                    consider(hit);
                } else if (od.collision != wizengine::editor::ShapeKind::None) {
                    const bool hit = veh::rayHitsSphereSurface(
                        origin, dir, center, od.radius(), maxDist, dist, normal);
                    consider(hit);
                }
                // プレハブの collide 部品（階段の段など）。物理でも複合形状として
                // 本体に付いているので、レイも同じ形に当てる。部品はボディの
                // ローカル座標（clampPart により socket 無しの箱 / 球だけ）。
                if (!target.prefab) continue;
                for (const wizengine::editor::PartDesc& part : target.prefab->parts) {
                    if (!part.collide) continue;
                    const veh::Vec3 pc = center + rot.rotate(veh::Vec3{
                                             part.position.x, part.position.y,
                                             part.position.z});
                    if (part.kind == wizengine::editor::PartKind::Sphere) {
                        const bool hit = veh::rayHitsSphereSurface(
                            origin, dir, pc, part.size.x * 0.5, maxDist, dist, normal);
                        consider(hit);
                        continue;
                    }
                    const auto pq = scenemath::quatFromEulerDegrees(
                        part.rotation.x, part.rotation.y, part.rotation.z);
                    const veh::Quat prot = rot * veh::Quat{pq.w(), pq.x(), pq.y(), pq.z()};
                    const bool hit = veh::rayHitsOrientedBox(
                        origin, dir, pc, prot,
                        veh::Vec3{part.size.x * 0.5, part.size.y * 0.5, part.size.z * 0.5},
                        maxDist, dist, normal);
                    consider(hit);
                }
            }
            return best;
        };
        // 空気はシーンの <option>（密度は直接か気象条件から）+ 制御器の air:<量>。
        // 密度 0（空気抵抗なし）は従来の 1.225 kg/m³・無風 = 車両は <vehicle drag> の
        // 空気抵抗を持つ。
        if (!airRead) {
            const wizengine::fluid::AirState air = scene.airNow();
            // スクリプトが密度を書いていれば 0（真空）でもそれに従う。
            if (air.density > 0.0 || air.scripted) {
                airDensity = air.density;
                airWind = veh::Vec3{air.wind.x, air.wind.y, air.wind.z};
            }
            airRead = true;
        }
        model.setAir(airDensity, airWind);
        const auto& forces = model.step(chassis, dt, query);
        for (const veh::ForceAtPoint& f : forces) {
            physics.applyForceAtPoint(obj.physId, toChrono(f.force),
                                      toChrono(f.point), dt);
        }
        // 診断: 車体（箱）が何かに触れていたら、相手の名前を 1 秒に 1 回。
        // 車輪はレイなので接触しない = 出たら車体が段や壁に当たっている。
        if (first && (contactCheck_++ % 60) == 0) {
            for (const auto& pr : physics.activeContactPairs()) {
                if (pr.first != obj.physId && pr.second != obj.physId) continue;
                const std::size_t other = pr.first == obj.physId ? pr.second : pr.first;
                std::string name = "body " + std::to_string(other);
                // テレインも出す（丘は車輪のレイが受けるので、車体が触れるのは
                // 段や壁と同じく「車輪で支えきれていない」印）。
                if (scene.isTerrainBody(other)) name = "terrain";
                for (std::size_t j = 0; j < scene.objectCount(); ++j) {
                    const GameObject& o = scene.object(j);
                    if (!o.alive || o.physId != other) continue;
                    name = "object " + std::to_string(j) + " '" + o.desc.name + "'";
                    break;
                }
                LOGI("vehicle", "object %zu '%s': chassis is in contact with %s", i,
                     obj.desc.name.c_str(), name.c_str());
            }
        }
        model.wheelLocalPoses(vis[i]);  // 前の中身を捨てて詰め直す（vector は使い回し）
        visKeys_.push_back(i);
        ++count;
        // /stats の car 欄は駆動系のある最初の物（トレーラーの計測値は出さない）。
        if (first && obj.desc.vehicle.hasPowertrain) {
            const veh::VehicleTelemetry& tm = model.telemetry();
            rpm_.store(tm.rpm);
            gear_.store(tm.gear);
            speed_.store(tm.speed);
            clutch_.store(tm.clutch);
            first = false;
        }
    }
    // 消えたオブジェクトの実行状態を片付ける。
    for (auto it = models_.begin(); it != models_.end();) {
        const std::size_t i = it->first;
        if (!scene.objectAlive(i) || !scene.object(i).desc.hasVehicle) {
            it = models_.erase(it);
        } else {
            ++it;
        }
    }
    count_.store(count);
    controlDrive_.clear();  // 制御器は毎ステップ書き直す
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

void VehicleComponent::setControlDrive(std::size_t objectIndex, int mask,
                                       const veh::VehicleInput& input) {
    ControlDrive& c = controlDrive_[objectIndex];
    c.mask |= mask;
    if (mask & kDriveThrottle) c.input.throttle = input.throttle;
    if (mask & kDriveBrake) c.input.brake = input.brake;
    if (mask & kDriveSteer) c.input.steer = input.steer;
    if (mask & kDriveHandbrake) c.input.handbrake = input.handbrake;
}

bool VehicleComponent::telemetry(std::size_t objectIndex, veh::VehicleTelemetry& out) const {
    const auto it = models_.find(objectIndex);
    if (it == models_.end()) return false;
    out = it->second->telemetry();
    return true;
}

void VehicleComponent::onPhysicsPassEnd(Scene& scene) {
    (void)scene;
    std::lock_guard<std::mutex> lk(visMutex_);
    std::swap(visPrev_, visCur_);
    visCur_ = visuals_;
}

bool VehicleComponent::wheelLocalPoses(std::size_t objectIndex,
                                       std::vector<veh::WheelLocalPose>& out,
                                       double alpha) {
    std::lock_guard<std::mutex> lk(visMutex_);
    if (alpha < 0.0) {
        const auto it = visuals_.find(objectIndex);
        if (it == visuals_.end()) return false;
        out = it->second;
        return true;
    }
    // 補間: 今回のパスの値を土台に、前回にも同じ車輪があればその間を取る
    // （車輪の数が変わった直後などは今回のまま）。
    const auto cur = visCur_.find(objectIndex);
    if (cur == visCur_.end()) return false;
    out = cur->second;
    const auto prev = visPrev_.find(objectIndex);
    if (prev == visPrev_.end() || prev->second.size() != out.size()) return true;
    auto mix = [alpha](double a, double b) { return a + (b - a) * alpha; };
    for (std::size_t w = 0; w < out.size(); ++w) {
        const veh::WheelLocalPose& a = prev->second[w];
        veh::WheelLocalPose& o = out[w];
        o.attach = veh::Vec3{mix(a.attach.x, o.attach.x), mix(a.attach.y, o.attach.y),
                             mix(a.attach.z, o.attach.z)};
        o.drop = mix(a.drop, o.drop);
        o.steerRad = mix(a.steerRad, o.steerRad);
        o.spinAngle = mix(a.spinAngle, o.spinAngle);  // 累積の角度なので折り返し無し
        o.radius = mix(a.radius, o.radius);
        o.width = mix(a.width, o.width);
        o.deflection = mix(a.deflection, o.deflection);
        // ソフトタイヤの粒子はワールド座標。点ごとに補間する（数が違えば今回）。
        if (a.softMesh && o.softMesh && a.softMesh->size() == o.softMesh->size()) {
            auto mesh = std::make_shared<std::vector<float>>(*o.softMesh);
            const float ft = float(alpha);
            const std::vector<float>& pa = *a.softMesh;
            for (std::size_t k = 0; k < mesh->size(); ++k) {
                (*mesh)[k] = pa[k] + ((*mesh)[k] - pa[k]) * ft;
            }
            o.softMesh = std::move(mesh);
        }
    }
    return true;
}

VehicleComponent::Snapshot VehicleComponent::snapshot() const {
    Snapshot s;
    s.count = count_.load();
    s.present = s.count > 0;
    s.rpm = rpm_.load();
    s.gear = gear_.load();
    s.speed = speed_.load();
    s.clutch = clutch_.load();
    return s;
}
