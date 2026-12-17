#include "app/XrControllerModels.h"

#include "core/AssetError.h"
#include "core/Log.h"
#include "render/Renderer.h"

#include <algorithm>
#include <cmath>

#include <math/mat4.h>

namespace wizengine {

namespace {

// 汎用のモデル（samples/xr_controller/gen_controller.py が作る。動き方の約束もそこの冒頭）。
constexpr const char* kGenericModelPath = "models/xr/generic_controller.glb";
constexpr double kTriggerDeg = 16.0;       // トリガーを引ききったときの回転（X 軸まわり、負の向き）
constexpr double kSqueezeTravel = 0.0025;  // 握りボタンを押しきったときの沈み（+Y、m）
constexpr double kStickDeg = 18.0;         // スティックを倒しきったときの傾き
constexpr double kEaseSeconds = 0.05;      // ボタンの動きのなまし（時定数）

constexpr double kDegToRad = 3.14159265358979323846 / 180.0;

// 回転（四元数）と位置からの 4x4（列優先 = Filament の mat4f）。
filament::math::mat4f poseMatrix(const vehicle::Quat& q, const xr::Vec3& p) {
    const double w = q.w, x = q.x, y = q.y, z = q.z;
    filament::math::mat4f m;
    m[0] = {float(1 - 2 * (y * y + z * z)), float(2 * (x * y + w * z)), float(2 * (x * z - w * y)), 0.0f};
    m[1] = {float(2 * (x * y - w * z)), float(1 - 2 * (x * x + z * z)), float(2 * (y * z + w * x)), 0.0f};
    m[2] = {float(2 * (x * z + w * y)), float(2 * (y * z - w * x)), float(1 - 2 * (x * x + y * y)), 0.0f};
    m[3] = {float(p.x), float(p.y), float(p.z), 1.0f};
    return m;
}

vehicle::Quat quatOf(const double r[4]) {  // x y z w
    return vehicle::Quat{r[3], r[0], r[1], r[2]}.normalized();
}

// 軸（単位ベクトル）まわりに角度（rad）の四元数。
vehicle::Quat axisAngle(double ax, double ay, double az, double rad) {
    const double s = std::sin(rad * 0.5);
    return vehicle::Quat{std::cos(rad * 0.5), ax * s, ay * s, az * s};
}

const filament::math::mat4f kHidden = filament::math::mat4f::scaling(filament::math::float3{0.0f});

// 値 target へ時定数 kEaseSeconds で近づける。
double ease(double v, double target, double dt) {
    const double k = dt <= 0.0 ? 1.0 : 1.0 - std::exp(-dt / kEaseSeconds);
    return v + (target - v) * k;
}

}  // namespace

void XrControllerModels::hide(Renderer& r, std::size_t instance) {
    if (instance != kNone) r.setModelInstanceTransform(instance, kHidden);
}

void XrControllerModels::update(Renderer& r, const openxr::ControllerModel models[2],
                                const openxr::HandPose hands[2], const openxr::ControllerInput& input,
                                const xr::Vec3& stagePos, const vehicle::Quat& stageRot) {
    const auto now = std::chrono::steady_clock::now();
    double dt = last_ == std::chrono::steady_clock::time_point{}
                    ? 0.0
                    : std::chrono::duration<double>(now - last_).count();
    dt = std::min(dt, 0.1);
    last_ = now;
    for (int h = 0; h < 2; ++h) {
        Slot& s = slots_[h];
        s.shown = false;
        if (drawRuntime(r, h, models[h], stagePos, stageRot)) {
            hide(r, s.genericInstance);
            s.shown = models[h].visible;
            continue;
        }
        hide(r, s.instance);
        // スティック: 左手 = 歩く（左スティック）、右手 = 回る / 上下（右スティック）。
        const double sx = h == 0 ? input.moveX : input.turn;
        const double sy = h == 0 ? input.moveZ : input.moveY;
        s.shown = drawGeneric(r, h, hands[h], sx, sy, dt, stagePos, stageRot);
    }
}

bool XrControllerModels::drawRuntime(Renderer& r, int h, const openxr::ControllerModel& m,
                                     const xr::Vec3& stagePos, const vehicle::Quat& stageRot) {
    Slot& s = slots_[h];
    // GLB が替わった（コントローラのつなぎ替え・初めて出た）: 読み直して実体を作り直す。
    if (m.key != s.key) {
        if (s.instance != kNone) {
            r.releaseModelInstance(s.instance);
            s.instance = kNone;
        }
        s.key = m.key;
        if (!m.key.empty() && m.glb && !failed_.count(m.key)) {
            try {
                const std::size_t model =
                    r.loadModelFromMemory("openxr:" + m.key, m.glb->data(), m.glb->size());
                s.instance = r.addModelInstance(model);
                if (s.instance == Renderer::kInvalidModel) s.instance = kNone;
                LOGI("xr", "controller model (%s) for the %s hand: %zu bytes, %zu animated nodes",
                     m.source, h == 0 ? "left" : "right", m.glb->size(), m.nodeNames.size());
            } catch (const AssetError& e) {
                LOGW("xr", "controller model (%s) for the %s hand could not be read: %s - using the "
                           "generic model",
                     m.source, h == 0 ? "left" : "right", e.what());
                failed_.insert(m.key);
            }
        }
    }
    if (s.instance == kNone) return false;
    if (!m.visible) {
        // 本物のモデルはあるが、このフレームは追えていない: 何も描かない（汎用にも替えない）。
        hide(r, s.instance);
        return true;
    }
    // ルート = 空間の置き場所 × ランタイムの姿勢（目・手と同じ変換）。
    const xr::Vec3 wp = stagePos + stageRot.rotate(xr::Vec3{m.pos[0], m.pos[1], m.pos[2]});
    const vehicle::Quat wq = (stageRot * quatOf(m.rot)).normalized();
    r.setModelInstanceTransform(s.instance, poseMatrix(wq, wp));
    // 動くノード（ボタン・トリガー・スティック）。見えないノードは潰す。
    for (std::size_t i = 0; i < m.nodeNames.size() && i < m.nodes.size(); ++i) {
        const openxr::ControllerModelNode& n = m.nodes[i];
        const std::string& parent = i < m.nodeParents.size() ? m.nodeParents[i] : std::string();
        const filament::math::mat4f local =
            n.visible ? poseMatrix(quatOf(n.rot), xr::Vec3{n.pos[0], n.pos[1], n.pos[2]}) : kHidden;
        r.setModelInstanceNodeTransform(s.instance, m.nodeNames[i], parent, local);
    }
    return true;
}

bool XrControllerModels::drawGeneric(Renderer& r, int h, const openxr::HandPose& hp, double stickX,
                                     double stickY, double dt, const xr::Vec3& stagePos,
                                     const vehicle::Quat& stageRot) {
    Slot& s = slots_[h];
    if (s.genericInstance == kNone) {
        if (genericFailed_) return false;
        if (genericModel_ == kNone) {
            try {
                genericModel_ = r.loadModel(kGenericModelPath);
            } catch (const AssetError& e) {
                LOGW("xr", "the generic controller model could not be read: %s - hands are drawn as "
                           "markers",
                     e.what());
                genericFailed_ = true;
                return false;
            }
        }
        s.genericInstance = r.addModelInstance(genericModel_);
        if (s.genericInstance == Renderer::kInvalidModel) {
            s.genericInstance = kNone;
            genericFailed_ = true;
            return false;
        }
    }
    if (!hp.tracked) {
        hide(r, s.genericInstance);
        return false;
    }
    // ルート = 空間の置き場所 × 握りの姿勢（モデルの座標 = 握りの姿勢）。
    const xr::Vec3 wp = stagePos + stageRot.rotate(xr::Vec3{hp.gripPos[0], hp.gripPos[1], hp.gripPos[2]});
    const vehicle::Quat wq = (stageRot * quatOf(hp.gripRot)).normalized();
    r.setModelInstanceTransform(s.genericInstance, poseMatrix(wq, wp));

    // ボタン（なまらせる = 押した瞬間に飛ばない）。置いた姿勢に重ねて動かす。
    s.trigger = ease(s.trigger, hp.teleport ? 1.0 : 0.0, dt);
    s.squeeze = ease(s.squeeze, hp.grab ? 1.0 : 0.0, dt);
    s.stickX = ease(s.stickX, std::clamp(stickX, -1.0, 1.0), dt);
    s.stickY = ease(s.stickY, std::clamp(stickY, -1.0, 1.0), dt);
    const xr::Vec3 zero{0.0, 0.0, 0.0};
    // トリガー: X 軸まわりに負の向き = 下端が握りの方（+Y）へ。
    r.setModelInstanceNodeTransform(s.genericInstance, "trigger", "",
                                    poseMatrix(axisAngle(1, 0, 0, -kTriggerDeg * kDegToRad * s.trigger), zero),
                                    true);
    // 握りボタン: +Y（握りの中）へ沈む。
    r.setModelInstanceNodeTransform(s.genericInstance, "squeeze", "",
                                    poseMatrix(vehicle::Quat{}, xr::Vec3{0.0, kSqueezeTravel * s.squeeze, 0.0}),
                                    true);
    // スティック（ノードの座標 = 上面、-Z が軸）: 右へ倒す = 軸の先が +X へ（Y 軸まわりに負）、
    // 前へ倒す = 軸の先が -Y へ（X 軸まわりに負）。
    const vehicle::Quat tilt = (axisAngle(0, 1, 0, -kStickDeg * kDegToRad * s.stickX) *
                                axisAngle(1, 0, 0, -kStickDeg * kDegToRad * s.stickY))
                                   .normalized();
    r.setModelInstanceNodeTransform(s.genericInstance, "thumbstick", "", poseMatrix(tilt, zero), true);
    return true;
}

}  // namespace wizengine
