#pragma once

// XR カメラのリグと移動（ロコモーション）の計算。純粋（Chrono も Filament も知らない。
// ベクトルは車両の自前の型 = vehicle/VehicleMath.h を使う。nodebeam/ と同じ）。
//
// 座標の約束（エディタのカメラの「回転」の数字と同じ）:
//   yaw   … Y 軸まわり（ラジアン）。前 = (sin yaw, 0, cos yaw)。0 = +Z を向く、
//            π = -Z を向く。正 = 上から見て反時計回り = 左を向く。
//   pitch … 頭の上下（ラジアン、正 = 上を見る）。±85° で止める。
//   右    = (-cos yaw, 0, sin yaw)（前 × 上）。
// リグの状態は**親のフレーム**で持つ（親 = 載っている物。無ければワールド）。
// 頭の姿勢（headYaw / headPitch）はリグからの相対 = OpenXR の HMD の姿勢と同じ位置づけ。
//
// 1 ステップ（stepRig）:
//   1. 回転（snap = 入力が 0.6 を超えた瞬間に 1 刻み、0.3 を下回るまで次は無い。
//      smooth = turnSpeed × 入力）。
//   2. 移動の向き（head = リグ + 頭の yaw、body = リグの yaw）で水平に進む。
//   3. walk: 進んだ先が壁（足元 + 段差 〜 頭の高さの縦の線分が固い物にかかる）なら
//      X / Z の片方だけ進む（壁に沿って滑る）。足場は「足元 + 段差」から下へ探し、
//      段差以下の段は登る（目の高さは stepSmooth でなめらかに追わせる）。前のステップで
//      立っていて足場が段差以内で下にあれば降りる（階段を下るときに跳ねない）。
//      それより低ければ重力で落ちる。足場が無いまま kKillY を下回ったら fellOut
//      （呼び手が設計の位置へ戻す）。
//      fly: 上下の入力でも進み、重力は無い。壁は同じく止め、足場より下へは潜らない。
//   world が null（物に載っている）なら壁も足場も見ない（親のフレームの中を自由に動く）。
#include <functional>

#include "core/MathConstants.h"
#include "vehicle/VehicleMath.h"
#include "xr/XrTypes.h"

namespace wizengine {
namespace xr {

using Vec3 = vehicle::Vec3;

constexpr double kGravity = 9.81;
constexpr double kMaxFallSpeed = 50.0;  // 落ちる速さの上限 m/s
constexpr double kKillY = -50.0;         // これより下へ落ちたら設計の位置へ戻す
constexpr double kMaxPitch = 85.0 * kPi / 180.0;
constexpr double kStepSmoothSeconds = 0.08;  // 段差を登った目の高さの追いつく時定数

// 1 フレームの入力（-1..1。ブラウザ / 窓のキー、OpenXR のスティック）。
struct RigInput {
    double moveX = 0.0;  // 右 +
    double moveZ = 0.0;  // 前 +
    double moveY = 0.0;  // 上 +（fly だけ）
    double turn = 0.0;   // 右 +
    bool run = false;
};

struct RigState {
    Vec3 pos;               // 足元（親のフレーム）
    double yaw = 0.0;       // リグの向き
    double headYaw = 0.0;   // 頭（リグからの相対）
    double headPitch = 0.0;
    double fallSpeed = 0.0;    // 落ちる速さ m/s（下向き正）
    double stepSmooth = 0.0;   // 目の高さの遅れ m（段差を登った直後は負）
    bool grounded = false;
    bool turnLatched = false;  // snap: 刻んだ後、入力が戻るまで次を刻まない
};

// 足場と壁の問い合わせ（ワールド座標。呼び手 = Scene が地面・テレイン・剛体から作る）。
struct World {
    // (x, z) の真下で、高さ topY 以下にある一番高い面の高さ。maxDrop より下は見ない。
    std::function<bool(double x, double z, double topY, double maxDrop, double& groundY)>
        ground;
    // 縦の線分 (x, y0..y1, z) が固い物にかかっているか。
    std::function<bool(double x, double z, double y0, double y1)> solid;
};

struct StepResult {
    bool fellOut = false;  // kKillY より下へ落ちた（呼び手が設計の位置へ戻す）
};

// 前と右（水平、単位）。
inline Vec3 forwardOf(double yaw) { return {std::sin(yaw), 0.0, std::cos(yaw)}; }
inline Vec3 rightOf(double yaw) { return {-std::cos(yaw), 0.0, std::sin(yaw)}; }
// 見ている向き（単位）。
inline Vec3 viewDir(double yaw, double pitch) {
    return {std::cos(pitch) * std::sin(yaw), std::sin(pitch), std::cos(pitch) * std::cos(yaw)};
}

// 頭を回す（マウスで見回す・OpenXR では使わない = HMD が直接入れる）。pitch は ±85°。
void look(RigState& s, double dYaw, double dPitch);

// 1 ステップ進める。dt は秒（呼び手が 0.1 までに丸める）。
StepResult stepRig(const RigDesc& d, RigState& s, const RigInput& in, double dt,
                   const World* world);

// 目の位置と見ている向き（親のフレーム）。eye = 足元 + (eyeHeight + stepSmooth) の高さ。
void eyePose(const RigDesc& d, const RigState& s, Vec3& eye, Vec3& dir);

}  // namespace xr
}  // namespace wizengine
