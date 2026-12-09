#include "xr/XrRig.h"

#include <algorithm>
#include <cmath>

namespace wizengine {
namespace xr {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kDegToRad = kPi / 180.0;
constexpr double kMaxDrop = 1000.0;  // 足場を探す深さ（実質どこまでも）

double wrapAngle(double a) { return std::remainder(a, 2.0 * kPi); }

// 進もうとしている先 (nx, nz) が壁か。体の半径ぶん進む向きへ前に出た点で、
// 足元 + 段差 〜 頭の高さの縦の線分を見る（段差より低い物は登れるので壁ではない）。
bool blockedAt(const RigDesc& d, const RigState& s, const World& w, double nx, double nz,
               const Vec3& moveDir) {
    if (!w.solid) return false;
    const double px = nx + moveDir.x * d.radius;
    const double pz = nz + moveDir.z * d.radius;
    const double y0 = s.pos.y + d.stepHeight + 0.01;
    const double y1 = s.pos.y + d.eyeHeight;
    if (y1 <= y0) return false;
    const bool hit = w.solid(px, pz, y0, y1);
    return hit;
}

}  // namespace

void look(RigState& s, double dYaw, double dPitch) {
    s.headYaw = wrapAngle(s.headYaw + dYaw);
    s.headPitch = std::clamp(s.headPitch + dPitch, -kMaxPitch, kMaxPitch);
}

StepResult stepRig(const RigDesc& d, RigState& s, const RigInput& inRaw, double dt,
                   const World* world) {
    StepResult r;
    if (!(dt > 0.0)) return r;
    auto clamp1 = [](double v) { return std::isfinite(v) ? std::clamp(v, -1.0, 1.0) : 0.0; };
    RigInput in = inRaw;
    in.moveX = clamp1(in.moveX);
    in.moveZ = clamp1(in.moveZ);
    in.moveY = clamp1(in.moveY);
    in.turn = clamp1(in.turn);

    // ---- 1. 回転（右 = yaw が減る）-----------------------------------------
    if (d.turn == TurnMode::Snap) {
        if (!s.turnLatched && std::fabs(in.turn) > 0.6) {
            s.yaw = wrapAngle(s.yaw - (in.turn > 0.0 ? 1.0 : -1.0) * d.snapDeg * kDegToRad);
            s.turnLatched = true;
        } else if (std::fabs(in.turn) < 0.3) {
            s.turnLatched = false;
        }
    } else {
        s.yaw = wrapAngle(s.yaw - in.turn * d.turnSpeedDeg * kDegToRad * dt);
        s.turnLatched = false;
    }

    // ---- 2. 水平の移動量 ---------------------------------------------------
    const double moveYaw = s.yaw + (d.moveFrame == MoveFrame::Head ? s.headYaw : 0.0);
    Vec3 wish = rightOf(moveYaw) * in.moveX + forwardOf(moveYaw) * in.moveZ;
    const double wishLen = wish.length();
    if (wishLen > 1.0) wish = wish / wishLen;  // 斜めでも速さは同じ
    const double speed = d.speed * (in.run ? d.runFactor : 1.0);
    const Vec3 delta = wish * (speed * dt);
    const Vec3 moveDir = delta.normalized();

    // 段差の目の高さの遅れは毎ステップ縮める。
    s.stepSmooth *= std::exp(-dt / kStepSmoothSeconds);
    if (std::fabs(s.stepSmooth) < 1e-4) s.stepSmooth = 0.0;

    // ---- 物に載っている: 親のフレームの中を自由に動く -------------------------
    if (!world) {
        s.pos += delta;
        if (d.locomotion == Locomotion::Fly) s.pos.y += in.moveY * speed * dt;
        s.fallSpeed = 0.0;
        s.grounded = false;
        return r;
    }
    const World& w = *world;

    // ---- 3. 壁で止める（X / Z の片方だけでも進めれば壁に沿って滑る）----------
    if (delta.x != 0.0 || delta.z != 0.0) {
        const double nx = s.pos.x + delta.x, nz = s.pos.z + delta.z;
        if (!blockedAt(d, s, w, nx, nz, moveDir)) {
            s.pos.x = nx;
            s.pos.z = nz;
        } else if (delta.x != 0.0 &&
                   !blockedAt(d, s, w, nx, s.pos.z, Vec3{moveDir.x > 0 ? 1.0 : -1.0, 0.0, 0.0})) {
            s.pos.x = nx;
        } else if (delta.z != 0.0 &&
                   !blockedAt(d, s, w, s.pos.x, nz, Vec3{0.0, 0.0, moveDir.z > 0 ? 1.0 : -1.0})) {
            s.pos.z = nz;
        }
    }

    // ---- 4. 上下 -----------------------------------------------------------
    double groundY = 0.0;
    bool haveGround = false;
    if (w.ground) {
        const double top = s.pos.y + d.stepHeight + 0.01;
        double g = 0.0;
        const bool hit = w.ground(s.pos.x, s.pos.z, top, kMaxDrop, g);
        if (hit) {
            haveGround = true;
            groundY = g;
        }
    }

    if (d.locomotion == Locomotion::Fly) {
        const double rise = in.moveY * speed * dt;
        double ny = s.pos.y + rise;
        // 上へは頭の上が固い物なら止める（天井を抜けない）。
        if (rise > 0.0 && w.solid) {
            const bool ceiling = w.solid(s.pos.x, s.pos.z, s.pos.y + d.eyeHeight,
                                         ny + d.eyeHeight + 0.05);
            if (ceiling) ny = s.pos.y;
        }
        if (haveGround && ny < groundY) ny = groundY;  // 床より下へは潜らない
        s.pos.y = std::max(ny, kKillY);
        s.fallSpeed = 0.0;
        s.grounded = haveGround && s.pos.y <= groundY + 1e-6;
        return r;
    }

    // walk
    if (haveGround && groundY >= s.pos.y - 1e-6) {
        // 段差以内の段を登る（足場は「足元 + 段差」から下を探したので必ず段差以内）。
        s.stepSmooth -= groundY - s.pos.y;
        s.pos.y = groundY;
        s.fallSpeed = 0.0;
        s.grounded = true;
        return r;
    }
    if (haveGround && s.grounded && groundY >= s.pos.y - d.stepHeight) {
        // 立っていて、足場が段差以内で下: 降りる（階段を下るときに宙に浮かない）。
        s.stepSmooth += s.pos.y - groundY;
        s.pos.y = groundY;
        s.fallSpeed = 0.0;
        return r;
    }
    // 落ちる。
    s.grounded = false;
    s.fallSpeed = std::min(kMaxFallSpeed, s.fallSpeed + kGravity * dt);
    const double ny = s.pos.y - s.fallSpeed * dt;
    if (haveGround && ny <= groundY) {
        s.pos.y = groundY;
        s.fallSpeed = 0.0;
        s.grounded = true;
        return r;
    }
    s.pos.y = ny;
    if (s.pos.y < kKillY) r.fellOut = true;
    return r;
}

void eyePose(const RigDesc& d, const RigState& s, Vec3& eye, Vec3& dir) {
    eye = s.pos + Vec3{0.0, d.eyeHeight + s.stepSmooth, 0.0};
    dir = viewDir(s.yaw + s.headYaw, s.headPitch);
}

}  // namespace xr
}  // namespace wizengine
