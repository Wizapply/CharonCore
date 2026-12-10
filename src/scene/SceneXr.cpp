// XR カメラ（一人称のリグ）: 文書の値との変換・エディタの編集・RENDER スレッドでの
// 移動（足場と壁の問い合わせ）。リグの計算そのものは xr/XrRig（純粋）。
//
// 足場（xr::World）に入れるもの:
//   * 地面の面（置き場所の面、物理の床と同じ広さ。削除した地面は無し）
//   * テレインの地表（格子のローカルへ直してレイ）
//   * シーンの剛体の箱と球（描画の補間済みの姿勢 = 映像に映っている位置）と、
//     プレハブの collide 部品（階段の段）
// 入れないもの: メッシュの当たり判定（凸包・三角形）・ソフトボディ・ケーブル・水。
// 立っても物に力は返さない（車輪のレイと同じく見るだけ）。
#include "scene/SceneInternal.h"

#include "vehicle/VehicleMath.h"
#include "xr/XrRig.h"

using namespace scene_detail;

namespace {

namespace veh = wizengine::vehicle;
namespace wxr = wizengine::xr;

veh::Quat toVehQuat(const scenemath::Quat& q) { return veh::Quat{q.w(), q.x(), q.y(), q.z()}; }

// 前 = +Z の物の向き（Y まわりの角度、度）。物が傾いていれば水平への射影で見る。
double yawDegOf(const veh::Quat& q) {
    const veh::Vec3 f = q.rotate(veh::Vec3{0.0, 0.0, 1.0});
    if (f.x * f.x + f.z * f.z < 1e-12) return 0.0;
    return std::atan2(f.x, f.z) * kRadToDeg;
}

double wrapDeg(double d) {
    d = std::remainder(d, 360.0);
    return d;
}

}  // namespace

// ---- 文書の値との変換 ---------------------------------------------------------

ed::CameraPose Scene::cameraPose(std::size_t index) const {
    ed::CameraPose p;
    if (index >= cameras_.size()) return p;
    const CameraObject& c = *cameras_[index];
    p.azimuth = c.azimuth();
    p.elevation = c.elevation();
    p.radius = c.radius();
    if (!c.isXr()) {
        const auto t = c.target();
        p.target = {t.x, t.y, t.z};
    } else {
        // XR の間はオービットの注視点を target() で読めない（一人称の注視点が返る）。
        // オービットの値は XR をやめたときに視点から作り直すので、既定のまま書く。
        const CameraObject::XrDesign d = c.xrDesign();
        p.xr = true;
        p.rig = d.rig;
        p.xrPos = {d.x, d.y, d.z};
        p.xrYaw = d.yawDeg;
        p.xrBody = d.body;
    }
    p.active = index < camerasActive_.size() && camerasActive_[index] != 0;
    return p;
}

void Scene::applyCameraPose(std::size_t index, const ed::CameraPose& p) {
    if (index >= cameras_.size()) return;
    CameraObject& c = *cameras_[index];
    if (p.xr) {
        CameraObject::XrDesign d;
        d.rig = p.rig;
        d.x = p.xrPos.x;
        d.y = p.xrPos.y;
        d.z = p.xrPos.z;
        d.yawDeg = p.xrYaw;
        d.body = p.xrBody;
        c.setXr(true, d);
    } else {
        c.setXr(false);
        c.setPose(p.azimuth, p.elevation, p.radius);
        c.setTarget(p.target.x, p.target.y, p.target.z);
    }
}

// ---- エディタの編集（PHYSICS / Op）----------------------------------------------

namespace {

// 載る物の設計の姿勢（エディタでは物は desc の姿勢にいる）。無効なら false。
bool bodyDesignPose(const std::vector<GameObject>& boxes, int body, veh::Vec3& pos,
                    veh::Quat& rot) {
    if (body < 0 || std::size_t(body) >= boxes.size() || !boxes[std::size_t(body)].alive) {
        return false;
    }
    const ed::BodyDesc& d = boxes[std::size_t(body)].desc;
    pos = veh::Vec3{d.position.x, d.position.y, d.position.z};
    rot = toVehQuat(scenemath::quatFromEulerDegrees(d.rotation.x, d.rotation.y, d.rotation.z));
    return true;
}

}  // namespace

// XR の設計の足元と向きをワールドで（載る物があればその物の設計の姿勢で直す）。
static void xrDesignWorld(const std::vector<GameObject>& boxes, const CameraObject::XrDesign& d,
                          veh::Vec3& feet, double& yawDeg) {
    feet = veh::Vec3{d.x, d.y, d.z};
    yawDeg = d.yawDeg;
    veh::Vec3 bp;
    veh::Quat bq;
    if (bodyDesignPose(boxes, d.body, bp, bq)) {
        feet = bp + bq.rotate(feet);
        yawDeg = wrapDeg(yawDeg + yawDegOf(bq));
    }
}

// その逆（ワールドの足元・向き → 設計値のフレーム）。
static void xrDesignFromWorld(const std::vector<GameObject>& boxes, CameraObject::XrDesign& d,
                              const veh::Vec3& feet, double yawDeg) {
    veh::Vec3 local = feet;
    double localYaw = yawDeg;
    veh::Vec3 bp;
    veh::Quat bq;
    if (bodyDesignPose(boxes, d.body, bp, bq)) {
        local = bq.rotateBack(feet - bp);
        localYaw = yawDeg - yawDegOf(bq);
    }
    d.x = local.x;
    d.y = local.y;
    d.z = local.z;
    d.yawDeg = wrapDeg(localYaw);
}

void Scene::editXrCamera(std::size_t index, const nlohmann::json& x) {
    // 有効かどうかは呼び手（camera.set）が見る（物を消したときは予備のスロットも降ろす）。
    if (index >= cameras_.size() || !x.is_object()) return;
    CameraObject& c = *cameras_[index];

    // オービット ⇄ XR（今の視点を保つ）。
    const auto en = x.find("enabled");
    if (en != x.end() && en->is_boolean()) {
        const bool want = en->get<bool>();
        if (want && !c.isXr() && editorEnabled() && index == editorCamera()) {
            // エディタカメラはオービットのまま（ギズモ・選択・配置の視点なので）。
            editor_.setStatus("エディタカメラは XR カメラにできません");
        } else if (want && !c.isXr()) {
            const auto eye = c.eye();
            CameraObject::XrDesign d;
            d.rig = wxr::rigFromJson(x, d.rig);
            // 足元 = 視点の真下（目の高さぶん下。床より下にはしない）。
            xrDesignFromWorld(boxes_, d,
                              veh::Vec3{eye.x, std::max(0.0, eye.y - d.rig.eyeHeight), eye.z},
                              cameraYawDeg(c));
            c.setXr(true, d);
            editor_.setStatus("カメラ " + std::to_string(index) + " を XR カメラにしました");
        } else if (!want && c.isXr()) {
            const auto eye = c.eye();
            const auto tgt = c.target();
            double dx = tgt.x - eye.x, dy = tgt.y - eye.y, dz = tgt.z - eye.z;
            const double len = std::sqrt(dx * dx + dy * dy + dz * dz);
            if (len > 1e-9) { dx /= len; dy /= len; dz /= len; }
            const double r = std::max(c.config().minRadius, std::min(5.0, c.config().maxRadius));
            // eye = target + r v（v = 注視点 → 視点 = -見ている向き）。
            const double azim = std::atan2(-dx, -dz);
            const double elev = std::asin(std::clamp(-dy, -1.0, 1.0));
            c.setXr(false);
            c.setPose(azim, elev, r);
            // setPose は仰角を丸めるので、実際に入った値で注視点を置く。
            const scenemath::Vec3 v = orbitVector(c.azimuth(), c.elevation());
            c.setTarget(eye.x - r * v.x(), eye.y - r * v.y(), eye.z - r * v.z());
            editor_.setStatus("カメラ " + std::to_string(index) + " を通常のカメラに戻しました");
        }
    }
    if (!c.isXr()) return;

    CameraObject::XrDesign d = c.xrDesign();
    bool resetRuntime = false;

    // 今歩いている位置と向きを設計にする（ワールドで歩いていれば、載る物は無い）。
    const auto cap = x.find("capture");
    if (cap != x.end() && cap->is_boolean() && cap->get<bool>()) {
        const wxr::RigState s = c.xrState();
        d.x = s.pos.x;
        d.y = s.pos.y;
        d.z = s.pos.z;
        d.yawDeg = wrapDeg((s.yaw + s.headYaw) * kRadToDeg);
        resetRuntime = true;
        editor_.setStatus("XR カメラの今の位置を設計にしました");
    }

    // 載る物（-1 = ワールド）。今の見た目の位置を保ったままフレームを替える。
    const auto body = x.find("body");
    if (body != x.end() && body->is_number()) {
        int b = ed::jsonInt(x, "body", -1);
        if (b >= 0 && (std::size_t(b) >= boxes_.size() || !boxes_[std::size_t(b)].alive)) b = -1;
        if (b != d.body) {
            veh::Vec3 feet;
            double yawDeg = 0.0;
            xrDesignWorld(boxes_, d, feet, yawDeg);
            d.body = b;
            xrDesignFromWorld(boxes_, d, feet, yawDeg);
            resetRuntime = true;
        }
    }

    d.rig = wxr::rigFromJson(x, d.rig);
    c.setXrDesign(d, resetRuntime);
}

std::size_t Scene::ensureHmdCamera() {
    hmdMode_ = true;
    std::size_t found = cameras_.size();
    for (std::size_t i = 0; i < cameras_.size(); ++i) {
        if (cameraActive(i) && cameras_[i]->isXr()) {
            found = i;
            break;
        }
    }
    if (found == cameras_.size()) {
        editXrCamera(0, nlohmann::json{{"enabled", true}});
        // 足元はオービットの視点の真下（宙のことがある）。HMD のカメラは当たり判定も
        // 重力も使わないので、地面の高さへ下ろしておく（地面が無ければ y = 0）。
        CameraObject::XrDesign d = cameras_[0]->xrDesign();
        if (d.body < 0) {
            d.y = groundEnabled() ? groundPosition().y : 0.0;
            cameras_[0]->setXrDesign(d, true);
        }
        LOGI("xr", "the scene has no XR camera - camera 0 became one");
        found = 0;
    }
    // HMD のカメラだけ当たり判定を切る（頭は実際に動くので、リグだけが段差を登る・壁で
    // 止まると体の感覚と食い違う）。前のシーンで HMD だったスロットは既定（当たる）へ。
    for (std::size_t i = 0; i < cameras_.size(); ++i) {
        cameras_[i]->setXrCollision(i != found);
    }
    hmdCamera_.store(found);
    return found;
}

// ---- RENDER: リグを 1 フレーム進める -------------------------------------------

void Scene::updateXrRigs(const std::vector<BodyTransform>& poses, std::uint64_t generation) {
    const double now = wizengine::steadyNowSeconds();
    double dt = xrLastTime_ < 0.0 ? 0.0 : now - xrLastTime_;
    xrLastTime_ = now;
    if (!(dt >= 0.0)) dt = 0.0;
    dt = std::min(dt, 0.1);  // 久しぶりのフレームで壁を抜けない

    if (xrGeneration_.size() < cameras_.size()) xrGeneration_.resize(cameras_.size(), generation);
    bool any = false;
    for (std::size_t i = 0; i < cameras_.size(); ++i) {
        if (camerasActive_[i] != 0 && cameras_[i]->isXr()) {
            any = true;
            break;
        }
    }
    if (!any) return;

    // 足場の材料（このフレームで 1 回だけ集める）。物（剛体・プレハブの部品）とは
    // 当たらない = 地面とテレインだけ（物に引っかかる・押し上げられるのがおかしく見えたため）。
    wizengine::terrain::TerrainFrame terrainFrame;
    std::shared_ptr<const wizengine::terrain::HeightField> field;
    if (hasTerrain_) {
        field = terrainField(&terrainFrame);
        if (field && !field->valid()) field.reset();
    }
    const bool groundOn = ground_.enabled;
    const veh::Vec3 groundPoint{ground_.position.x, ground_.position.y, ground_.position.z};
    const veh::Quat groundRot = toVehQuat(scenemath::quatFromEulerDegrees(
        ground_.rotation.x, ground_.rotation.y, ground_.rotation.z));
    const veh::Vec3 groundUp = groundRot.rotate(veh::Vec3{0.0, 1.0, 0.0});
    const double groundHalf = ground_.half;

    // 地面の面の (x, z) での高さ（面の広さの外・ほぼ垂直なら false）。
    auto groundHeight = [&](double x, double z, double& y) {
        if (!groundOn || groundUp.y < 1e-3) return false;
        y = groundPoint.y - (groundUp.x * (x - groundPoint.x) + groundUp.z * (z - groundPoint.z)) /
                                groundUp.y;
        const veh::Vec3 local = groundRot.rotateBack(veh::Vec3{x, y, z} - groundPoint);
        return std::fabs(local.x) <= groundHalf && std::fabs(local.z) <= groundHalf;
    };
    // テレインの地表へ (x, topY, z) から真下へ。
    auto terrainHit = [&](double x, double z, double topY, double maxDrop, double& y) {
        if (!field) return false;
        const wizengine::terrain::Vec3 lo = terrainFrame.toLocal(wizengine::terrain::Vec3{x, topY, z});
        const wizengine::terrain::Vec3 ld =
            terrainFrame.dirToLocal(wizengine::terrain::Vec3{0.0, -1.0, 0.0});
        double t = 0.0;
        wizengine::terrain::Vec3 n = wizengine::terrain::Vec3::Zero();
        const bool hit = field->raycast(lo, ld, maxDrop, t, n);
        if (!hit) return false;
        y = topY - t;
        return true;
    };
    const std::size_t n = std::min(poses.size(), boxes_.size());

    wxr::World world;
    world.ground = [&](double x, double z, double topY, double maxDrop, double& groundY) {
        bool found = false;
        double best = -std::numeric_limits<double>::infinity();
        auto consider = [&](double y) {
            if (y <= topY + 1e-9 && y >= topY - maxDrop && y > best) {
                best = y;
                found = true;
            }
        };
        double gy = 0.0;
        if (groundHeight(x, z, gy)) consider(gy);
        double ty = 0.0;
        if (terrainHit(x, z, topY, maxDrop, ty)) consider(ty);
        if (found) groundY = best;
        return found;
    };
    world.solid = [&](double x, double z, double y0, double y1) {
        // 段差より高い地面・テレイン（急な斜面・崖）も壁。
        double gy = 0.0;
        if (groundHeight(x, z, gy) && gy > y0) return true;
        // テレインは高さ格子（張り出しが無い）なので、ずっと上から地表の高さを取る
        // （頭より高い丘の中から下へ撃つと、片面のレイは当たらない）。
        constexpr double kAbove = 10000.0;
        double ty = 0.0;
        if (terrainHit(x, z, y1 + kAbove, kAbove + (y1 - y0) + kAbove, ty) && ty > y0) return true;
        return false;
    };

    for (std::size_t i = 0; i < cameras_.size(); ++i) {
        if (camerasActive_[i] == 0) continue;
        CameraObject& c = *cameras_[i];
        if (!c.isXr()) continue;
        if (xrGeneration_[i] != generation) {
            xrGeneration_[i] = generation;
            c.xrResetRuntime();
        }
        const CameraObject::XrDesign d = c.xrDesign();
        CameraObject::XrParent parent;
        if (d.body >= 0 && std::size_t(d.body) < n && boxes_[std::size_t(d.body)].alive) {
            const BodyTransform& t = poses[std::size_t(d.body)];
            parent.valid = true;
            parent.pos = wxr::Vec3{t.px, t.py, t.pz};
            parent.rot = veh::Quat{t.qw, t.qx, t.qy, t.qz};
        }
        // 物に載っている・当たり判定を切った（OpenXR の HMD のカメラ）なら足場と壁を見ない。
        const bool collide = !parent.valid && c.xrCollision();
        c.xrStep(now, dt, collide ? &world : nullptr, parent);
    }
}

// ---- エディタの姿勢表現（cameraEditPose / moveCamera / rotateCamera の XR 版）--------
// 位置 = 設計の目の位置（足元 + 目の高さ。ワールド）、回転 = (0, yaw, 0)。ギズモと
// Inspector の数字がこの 1 つの表現で揃う。

bool Scene::xrEditPose(std::size_t index, ed::Vec3d& pos, ed::Vec3d& rot) const {
    const CameraObject& c = *cameras_[index];
    if (!c.isXr()) return false;
    const CameraObject::XrDesign d = c.xrDesign();
    veh::Vec3 feet;
    double yawDeg = 0.0;
    xrDesignWorld(boxes_, d, feet, yawDeg);
    pos = {feet.x, feet.y + d.rig.eyeHeight, feet.z};
    rot = {0.0, yawDeg, 0.0};
    return true;
}

bool Scene::xrMove(std::size_t index, double x, double y, double z) {
    CameraObject& c = *cameras_[index];
    if (!c.isXr()) return false;
    CameraObject::XrDesign d = c.xrDesign();
    veh::Vec3 feet;
    double yawDeg = 0.0;
    xrDesignWorld(boxes_, d, feet, yawDeg);
    xrDesignFromWorld(boxes_, d, veh::Vec3{x, y - d.rig.eyeHeight, z}, yawDeg);
    c.setXrDesign(d, true);
    return true;
}

bool Scene::xrRotate(std::size_t index, double yawDeg) {
    CameraObject& c = *cameras_[index];
    if (!c.isXr()) return false;
    CameraObject::XrDesign d = c.xrDesign();
    veh::Vec3 feet;
    double oldYaw = 0.0;
    xrDesignWorld(boxes_, d, feet, oldYaw);
    xrDesignFromWorld(boxes_, d, feet, yawDeg);
    c.setXrDesign(d, true);
    return true;
}
