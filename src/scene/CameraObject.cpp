#include "scene/CameraObject.h"

#include <algorithm>
#include <cmath>

#include "core/MathConstants.h"
#include "render/Renderer.h"

namespace {
// setPose で受ける距離の上限。注視点の向こう側の物も遠クリップ（Renderer の
// kFarPlane = 2000 m）に収まるよう、その手前で止める。
constexpr double kFarRadius = 1500.0;
}  // namespace

CameraObject::CameraObject(const Config& config)
    : cfg_(config),
      azim_(config.azimuth),
      elev_(config.elevation),
      radius_(config.radius),
      maxRadius_(config.maxRadius),
      tx_(config.targetX),
      ty_(config.targetY),
      tz_(config.targetZ) {}

void CameraObject::addElevation(double delta) {
    double elev = elev_.load() + delta;
    if (elev > cfg_.maxElevation) elev = cfg_.maxElevation;
    if (elev < cfg_.minElevation) elev = cfg_.minElevation;
    elev_.store(elev);
}

void CameraObject::stepOrbit(double yawSteps, double pitchSteps) {
    if (isXr()) {
        // XR は頭を回す（右 = yaw が減る、上 = 上を見る）。
        xrLook(-yawSteps * cfg_.keyStep, pitchSteps * cfg_.keyStep);
        return;
    }
    azim_.store(azim_.load() + yawSteps * cfg_.keyStep);
    addElevation(pitchSteps * cfg_.keyStep);
}

void CameraObject::orbit(double dxRadians, double dyRadians) {
    azim_.store(azim_.load() + dxRadians);
    addElevation(dyRadians);
}

void CameraObject::pan(double dxPixels, double dyPixels) {
    // Move the pivot in the camera's screen plane, scaled by distance so the
    // motion under the cursor feels the same at any zoom.
    const double azim = azim_.load();
    const double elev = elev_.load();
    // 距離は dollyStepRadius を下限に見る（ホイールで前進して注視点が近いままでも
    // 平行移動が鈍くならない）。
    const double k = std::max(radius_.load(), cfg_.dollyStepRadius) * cfg_.panMetresPerPx;

    // Camera right/up in world space for the current orbit angles.
    const double rx = std::cos(azim), rz = -std::sin(azim);
    const double ux = -std::sin(elev) * std::sin(azim);
    const double uy = std::cos(elev);
    const double uz = -std::sin(elev) * std::cos(azim);

    tx_.store(tx_.load() + (-dxPixels * rx + dyPixels * ux) * k);
    double ty = ty_.load() + (dyPixels * uy) * k;
    if (ty < 0.0) ty = 0.0;  // keep the pivot above the floor
    ty_.store(ty);
    tz_.store(tz_.load() + (-dxPixels * rz + dyPixels * uz) * k);
}

void CameraObject::dolly(double wheelDelta) {
    if (!std::isfinite(wheelDelta) || wheelDelta == 0.0) return;
    // 距離が dollyStepRadius 以上なら 1 刻みで同じ倍率（r × e^d）。それより近いときは
    // その距離にいるときと同じ歩幅で進む（倍率で縮めると寄るほど鈍くなるため）。
    const double r = radius_.load();
    const double base = std::max(r, cfg_.dollyStepRadius);
    double rNew = r + base * (std::exp(wheelDelta) - 1.0);
    if (rNew < cfg_.minRadius) {
        // 注視点に届いたぶんは注視点ごと視線の向きへ押す = カメラが前進し続ける。
        const double push = cfg_.minRadius - rNew;
        rNew = cfg_.minRadius;
        const double azim = azim_.load();
        const double elev = elev_.load();
        // 視線の向き = 目 → 注視点 = eye() のオフセットの逆。
        const double fx = -std::cos(elev) * std::sin(azim);
        const double fy = -std::sin(elev);
        const double fz = -std::cos(elev) * std::cos(azim);
        tx_.store(tx_.load() + fx * push);
        ty_.store(ty_.load() + fy * push);
        tz_.store(tz_.load() + fz * push);
    }
    if (rNew > maxRadius_.load()) rNew = maxRadius_.load();
    radius_.store(rNew);
}

void CameraObject::setPose(double azimuthRad, double elevationRad,
                           double radiusMetres) {
    azim_.store(azimuthRad);
    // 既存の操作（orbit / dolly）と同じ制限を通す。エディタの数値入力や
    // ギズモから来た値でも、真上を跨いで裏返ったりはしない。
    double e = elevationRad;
    if (e > cfg_.maxElevation) e = cfg_.maxElevation;
    if (e < cfg_.minElevation) e = cfg_.minElevation;
    elev_.store(e);
    double r = radiusMetres;
    if (r < cfg_.minRadius) r = cfg_.minRadius;
    // 明示の距離は上限より優先する（上限を上げる）。数 km の地形などを映すため。
    // 描画の遠クリップ（Renderer の kFarPlane）は超えない。
    if (r > kFarRadius) r = kFarRadius;
    if (r > maxRadius_.load()) maxRadius_.store(r);
    radius_.store(r);
}

void CameraObject::setTarget(double x, double y, double z) {
    // pan() と違い y をクランプしない: エディタの「位置をそのまま動かす」は
    // 平行移動なので、成分だけ丸めると向きまで変わってしまう。
    tx_.store(x);
    ty_.store(y);
    tz_.store(z);
}

filament::math::double3 CameraObject::target() const {
    if (isXr()) {
        std::lock_guard<std::mutex> lk(xrMutex_);
        return xrTarget_;
    }
    return {tx_.load(), ty_.load(), tz_.load()};
}

filament::math::double3 CameraObject::eye() const {
    if (isXr()) {
        std::lock_guard<std::mutex> lk(xrMutex_);
        return xrEye_;
    }
    const double azim = azim_.load();
    const double elev = elev_.load();
    const double radius = radius_.load();
    const filament::math::double3 t = target();
    return {t.x + radius * std::cos(elev) * std::sin(azim),
            t.y + radius * std::sin(elev),
            t.z + radius * std::cos(elev) * std::cos(azim)};
}

void CameraObject::applyTo(wizengine::Renderer& renderer,
                           std::size_t viewIndex) const {
    renderer.setCamera(viewIndex, eye(), target());
    viewIndex_.store(int(viewIndex), std::memory_order_relaxed);
}

// ---- XR カメラ ---------------------------------------------------------------

namespace {
using wizengine::kPi;
constexpr double kDegToRad = kPi / 180.0;
}  // namespace

void CameraObject::setXr(bool on, const XrDesign& design) {
    std::lock_guard<std::mutex> lk(xrMutex_);
    if (on) {
        xrDesign_ = design;
        xrDesign_.rig = wizengine::xr::clampRig(design.rig);
        xrResetLocked();
    }
    xrInput_ = {};
    xrInputExpires_ = -1.0;
    xr_.store(on, std::memory_order_relaxed);
}

CameraObject::XrDesign CameraObject::xrDesign() const {
    std::lock_guard<std::mutex> lk(xrMutex_);
    return xrDesign_;
}

void CameraObject::setXrDesign(const XrDesign& design, bool resetRuntime) {
    std::lock_guard<std::mutex> lk(xrMutex_);
    const bool parentChanged = design.body != xrDesign_.body;
    xrDesign_ = design;
    xrDesign_.rig = wizengine::xr::clampRig(design.rig);
    if (resetRuntime || parentChanged) {
        xrResetLocked();
    } else {
        xrUpdateViewLocked(xrLastParent_);
    }
}

void CameraObject::xrResetRuntime() {
    std::lock_guard<std::mutex> lk(xrMutex_);
    xrResetLocked();
}

void CameraObject::xrResetLocked() {
    wizengine::xr::RigState s;
    s.pos = wizengine::xr::Vec3{xrDesign_.x, xrDesign_.y, xrDesign_.z};
    s.yaw = std::remainder(xrDesign_.yawDeg * kDegToRad, 2.0 * kPi);
    xrState_ = s;
    if (xrDesign_.body < 0) xrLastParent_ = XrParent{};
    xrUpdateViewLocked(xrLastParent_);
}

wizengine::xr::RigState CameraObject::xrState() const {
    std::lock_guard<std::mutex> lk(xrMutex_);
    return xrState_;
}

void CameraObject::xrLook(double dYawRad, double dPitchRad) {
    if (!std::isfinite(dYawRad) || !std::isfinite(dPitchRad)) return;
    std::lock_guard<std::mutex> lk(xrMutex_);
    wizengine::xr::look(xrState_, dYawRad, dPitchRad);
    xrUpdateViewLocked(xrLastParent_);
}

void CameraObject::xrSetInput(const wizengine::xr::RigInput& in, double expiresAt) {
    std::lock_guard<std::mutex> lk(xrMutex_);
    xrInput_ = in;
    xrInputExpires_ = expiresAt;
}

bool CameraObject::xrStep(double now, double dt, const wizengine::xr::World* world,
                          const XrParent& parent) {
    std::lock_guard<std::mutex> lk(xrMutex_);
    if (xrInputExpires_ >= 0.0 && now > xrInputExpires_) {
        xrInput_ = {};
        xrInputExpires_ = -1.0;
    }
    xrLastParent_ = parent;
    const wizengine::xr::StepResult r =
        wizengine::xr::stepRig(xrDesign_.rig, xrState_, xrInput_, dt, world);
    if (r.fellOut) xrResetLocked();
    xrUpdateViewLocked(parent);
    return r.fellOut;
}

void CameraObject::xrSetHead(double headYawRad, double headPitchRad) {
    if (!std::isfinite(headYawRad) || !std::isfinite(headPitchRad)) return;
    constexpr double kMaxPitch = 85.0 * kDegToRad;
    std::lock_guard<std::mutex> lk(xrMutex_);
    xrState_.headYaw = std::remainder(headYawRad - xrCalibYaw_, 2.0 * kPi);
    xrState_.headPitch = std::clamp(headPitchRad, -kMaxPitch, kMaxPitch);
    xrUpdateViewLocked(xrLastParent_);
}

bool CameraObject::xrTeleport(const wizengine::xr::Vec3& feetWorld,
                              const wizengine::xr::Vec3& headWorld) {
    if (!std::isfinite(feetWorld.x) || !std::isfinite(feetWorld.y) || !std::isfinite(feetWorld.z) ||
        !std::isfinite(headWorld.x) || !std::isfinite(headWorld.z)) {
        return false;
    }
    std::lock_guard<std::mutex> lk(xrMutex_);
    if (xrLastParent_.valid) return false;
    // 物に載っていなければ足元はワールドの座標。頭と足元の水平のずれを保って動かす。
    const double offX = headWorld.x - xrState_.pos.x;
    const double offZ = headWorld.z - xrState_.pos.z;
    xrState_.pos = wizengine::xr::Vec3{feetWorld.x - offX, feetWorld.y, feetWorld.z - offZ};
    xrState_.stepSmooth = 0.0;
    xrState_.fallSpeed = 0.0;
    xrUpdateViewLocked(xrLastParent_);
    return true;
}

void CameraObject::xrRecenter(const double headPos[3], const double headRot[4]) {
    // 視線 = 空間の -Z を頭の向きで回したもの。ヨーは xrSetHead と同じ測り方
    // （RotY(a) が -Z を (-sin a, 0, -cos a) へ写す = ヨー a）。真上 / 真下を向いていて
    // 水平の向きが決まらないときは、頭の上（+Y）の水平成分から取る。
    const wizengine::vehicle::Quat q{headRot[3], headRot[0], headRot[1], headRot[2]};
    wizengine::xr::Vec3 d = q.rotate(wizengine::xr::Vec3{0.0, 0.0, -1.0});
    if (d.x * d.x + d.z * d.z < 1e-4) {
        const wizengine::xr::Vec3 up = q.rotate(wizengine::xr::Vec3{0.0, 1.0, 0.0});
        d = d.y < 0.0 ? up : up * -1.0;
    }
    if (!std::isfinite(headPos[0]) || !std::isfinite(headPos[2]) || !std::isfinite(d.x) ||
        !std::isfinite(d.z) || d.x * d.x + d.z * d.z < 1e-8) {
        return;
    }
    std::lock_guard<std::mutex> lk(xrMutex_);
    xrCalibX_ = headPos[0];
    xrCalibZ_ = headPos[2];
    xrCalibYaw_ = std::atan2(-d.x, -d.z);
}

CameraObject::XrStage CameraObject::xrStage(bool floorLevel) const {
    std::lock_guard<std::mutex> lk(xrMutex_);
    XrStage st;
    const double lift = xrState_.stepSmooth + (floorLevel ? 0.0 : xrDesign_.rig.eyeHeight);
    st.pos = xrState_.pos + wizengine::xr::Vec3{0.0, lift, 0.0};
    // 空間の回転 RotY(θ) は -Z を (-sinθ, 0, -cosθ) へ写す。リグの前は (sin yaw, 0, cos yaw)
    // なので θ = yaw + π（右 +X も (-cos yaw, 0, sin yaw) = リグの右へ写る）。
    st.rot = wizengine::vehicle::Quat::fromAxisAngle(wizengine::xr::Vec3{0.0, 1.0, 0.0},
                                                     xrState_.yaw + kPi);
    // 位置合わせ（xrRecenter）: 空間の点 p を RotY(-ヨー)(p - 頭) へ写してからリグに置く
    // = 合わせた瞬間の頭の真下が足元、頭の向きがリグの前。
    if (xrCalibX_ != 0.0 || xrCalibZ_ != 0.0 || xrCalibYaw_ != 0.0) {
        const auto c = wizengine::vehicle::Quat::fromAxisAngle(
            wizengine::xr::Vec3{0.0, 1.0, 0.0}, -xrCalibYaw_);
        st.rot = (st.rot * c).normalized();
        st.pos = st.pos - st.rot.rotate(wizengine::xr::Vec3{xrCalibX_, 0.0, xrCalibZ_});
    }
    if (xrLastParent_.valid) {
        st.pos = xrLastParent_.pos + xrLastParent_.rot.rotate(st.pos);
        st.rot = (xrLastParent_.rot * st.rot).normalized();
    }
    return st;
}

void CameraObject::xrUpdateViewLocked(const XrParent& parent) {
    wizengine::xr::Vec3 eye, dir;
    wizengine::xr::eyePose(xrDesign_.rig, xrState_, eye, dir);
    if (parent.valid) {
        eye = parent.pos + parent.rot.rotate(eye);
        dir = parent.rot.rotate(dir);
    }
    xrEye_ = {eye.x, eye.y, eye.z};
    xrTarget_ = {eye.x + dir.x, eye.y + dir.y, eye.z + dir.z};
}
