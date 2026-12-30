#include "app/XrControllerModels.h"

#include "core/AssetError.h"
#include "core/Log.h"
#include "render/Renderer.h"

#include <algorithm>
#include <cmath>
#include <string_view>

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

// Steam Frame の部品は全長約 14 cm の筐体の中で動く。位置や回転が壊れた場合は
// モデル全体を消さず、その部品だけ入力から補う。位置と回転は親ノード基準。
bool validFramePart(const openxr::ControllerModelNode& n) {
    if (!n.visible) return false;
    const double distance2 = n.pos[0] * n.pos[0] + n.pos[1] * n.pos[1] + n.pos[2] * n.pos[2];
    double norm2 = 0;
    for (double v : n.rot) norm2 += v * v;
    return distance2 <= 0.20 * 0.20 && std::abs(norm2 - 1.0) < 0.01;
}

// SteamVR の Frame Controller は各部品の頂点が筐体基準。支点 p を中心に回すには
// 回転 R と同時に p - R p だけ移す。毎フレーム GLB の初期姿勢に重ね、変位を累積しない。
// 寸法と可動域は SteamVR の frame_controller_left/right.json に合わせた近似値（m、度）。
bool frameMotion(std::string_view name, int h, const openxr::HandPose& hand,
                 const openxr::ControllerInput& input, filament::math::mat4f& local) {
    using vehicle::Quat;
    using vehicle::Vec3;
    const auto has = [&](std::string_view part) { return name.find(part) != std::string_view::npos; };
    const auto& b = input.buttons;
    const double side = h == 0 ? 1.0 : -1.0;
    const Vec3 normal{side * 0.1654, 0.8063, -0.5679};
    const Vec3 right{0.9811, -side * 0.0757, side * 0.1783};
    const Vec3 back = right.cross(normal).normalized();
    Vec3 pivot, shift;
    Quat rot;
    if (has("thumbstick") || has("joystick") || has("dpad")) {
        const bool pad = has("dpad");
        const double x = pad ? double(b.right) - b.left : (h == 0 ? input.moveX : input.turn);
        const double y = pad ? double(b.up) - b.down : (h == 0 ? input.moveZ : input.moveY);
        const bool click = pad ? (b.up || b.down || b.right || b.left) : (h == 0 ? input.run : b.rightStick);
        if (!std::isfinite(x) || !std::isfinite(y) || (!click && x == 0 && y == 0)) return false;
        pivot = pad ? Vec3{-0.00345, 0.00099, 0.04031} : Vec3{side * 0.02177, -0.00488, 0.05646};
        const double magnitude = std::min(1.0, std::hypot(x, y));
        const Vec3 axis = (back * -x - right * y).normalized();
        rot = Quat::fromAxisAngle(axis, magnitude * (pad ? 7.0 : 20.0) * kDegToRad);
        if (click) shift = normal * (pad ? -0.00093 : -0.0005);
    } else if (has("trigger") && (hand.triggerValue > 0 || hand.teleport)) {
        // 途中は連続値、最後のクリックは機構の遊びの分だけさらに沈む。
        pivot = {side * 0.00851, -0.02510, 0.04321};
        const Vec3 axis = h == 0 ? Vec3{0.9861, -0.1265, 0.1076} : right;
        const double degrees = hand.teleport ? 14.0 : 12.5 * hand.triggerValue;
        rot = Quat::fromAxisAngle(axis, -degrees * kDegToRad);
    } else if ((name == "button_grip" || name == "squeeze") && (hand.squeezeValue > 0 || hand.grab)) {
        pivot = {side * 0.01514, -0.00216, 0.05658};
        const double degrees = hand.grab ? 11.0 : 9.5 * hand.squeezeValue;
        rot = Quat::fromAxisAngle(normal, -side * degrees * kDegToRad);
    } else if (has("bumper") && (h == 0 ? b.leftBumper : b.rightBumper)) {
        pivot = {side * 0.03939, -0.01058, 0.05170};
        rot = Quat::fromAxisAngle(normal, side * 2.6 * kDegToRad);
    } else if (h == 1 && ((b.a && (has("button_a") || has("a_button"))) ||
                          (b.b && (has("button_b") || has("b_button"))) ||
                          (b.x && (has("button_x") || has("x_button"))) ||
                          (b.y && (has("button_y") || has("y_button"))))) {
        shift = normal * -0.0014;
    } else if ((b.view && (has("button_view") || has("view_button"))) ||
               (b.menu && (has("button_menu") || has("menu_button")))) {
        shift = normal * -0.00085;
    } else {
        return false;
    }
    rot = rot.normalized();
    local = poseMatrix(rot, pivot - rot.rotate(pivot) + shift);
    return true;
}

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
        Display display = Display::Hidden;
        if (drawRuntime(r, h, models[h], hands[h], input, stagePos, stageRot)) {
            hide(r, s.genericInstance);
            display = Display::Runtime;
        } else {
            // GLB を保持していてもモデルの空間だけを見失うことがある。手の姿勢があれば代用する。
            hide(r, s.instance);
            const double sx = h == 0 ? input.moveX : input.turn;
            const double sy = h == 0 ? input.moveZ : input.moveY;
            if (drawGeneric(r, h, hands[h], sx, sy, dt, stagePos, stageRot)) {
                display = hands[h].tracked ? Display::Grip : Display::Aim;
            }
        }
        if (display != s.display) {
            s.display = display;
            const char* source = display == Display::Runtime ? models[h].source
                                : display == Display::Grip ? "generic/grip"
                                : display == Display::Aim ? "generic/aim" : "hidden";
            LOGI("xr", "controller display (%s): %s (model=%d grip=%d aim=%d)",
                 h == 0 ? "left" : "right", source, models[h].visible, hands[h].tracked, hands[h].aimTracked);
        }
    }
}

bool XrControllerModels::drawRuntime(Renderer& r, int h, const openxr::ControllerModel& m,
                                     const openxr::HandPose& hp, const openxr::ControllerInput& input,
                                     const xr::Vec3& stagePos, const vehicle::Quat& stageRot) {
    Slot& s = slots_[h];
    // GLB が替わった（コントローラのつなぎ替え・初めて出た）: 読み直して実体を作り直す。
    const bool newModel = m.key != s.key;
    if (newModel) {
        s.reportedStick = s.reportedButton = false;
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
                if (s.instance != kNone && m.steamFrame) {
                    // この実体だけ地色を 1.5 倍にし、影の中でも形が読めるよう無彩色を少し足す。
                    r.setModelInstanceTint(s.instance, {0.02f, 0.02f, 0.02f}, 1.0f);
                }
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
    if (s.instance == kNone || !m.visible) return false;
    // モデルの原点は通常、握りの原点と少しずれているので OpenXR の位置合わせを優先する。
    xr::Vec3 pos{m.pos[0], m.pos[1], m.pos[2]};
    const double* rot = m.rot;
    if (m.steamFrame && hp.tracked) {
        // Steam Frame の全長は約 14 cm。手から丸ごと外れる場合だけ握りの姿勢を使う。
        const xr::Vec3 grip{hp.gripPos[0], hp.gripPos[1], hp.gripPos[2]};
        const double distance = (pos - grip).length();
        const bool useGrip = !std::isfinite(distance) || distance > 0.20;
        if (s.display != Display::Runtime) {
            LOGI("xr", "controller origin (%s): %.3f m from grip, using %s",
                 h == 0 ? "left" : "right", distance, useGrip ? "grip" : "model");
        }
        if (useGrip) {
            pos = grip;
            rot = hp.gripRot;
        }
    }
    const xr::Vec3 wp = stagePos + stageRot.rotate(pos);
    const vehicle::Quat wq = (stageRot * quatOf(rot)).normalized();
    r.setModelInstanceTransform(s.instance, poseMatrix(wq, wp));
    // Steam Frame は非表示の親を縮めると子も含めて消える。姿勢が無ければ入力で補う。
    // 他のランタイムは従来どおり非表示のノードを縮める。
    const std::string noParent;
    std::size_t matched = 0, active = 0;
    for (std::size_t i = 0; i < m.nodeNames.size() && i < m.nodes.size(); ++i) {
        const openxr::ControllerModelNode& n = m.nodes[i];
        const std::string& parent = i < m.nodeParents.size() ? m.nodeParents[i] : noParent;
        const auto& name = m.nodeNames[i];
        const bool fallback = m.steamFrame && !validFramePart(n);
        filament::math::mat4f local;
        bool moved = false;
        if (fallback) {
            moved = frameMotion(name, h, hp, input, local);
        } else {
            local = n.visible ? poseMatrix(quatOf(n.rot), {n.pos[0], n.pos[1], n.pos[2]}) : kHidden;
        }
        if (r.setModelInstanceNodeTransform(s.instance, name, parent, local, fallback)) {
            ++matched;
            if (!fallback && n.visible) ++active;
            if (moved) {
                bool& reported = name.find("stick") != std::string::npos ? s.reportedStick : s.reportedButton;
                if (!reported) LOGI("xr", "controller input motion (%s): %s", h ? "right" : "left", name.c_str());
                reported = true;
            }
        }
    }
    if (m.steamFrame && newModel) {
        std::string names;
        for (const auto& name : m.nodeNames) names += " " + name;
        LOGI("xr", "controller nodes (%s):%s", h ? "right" : "left", names.c_str());
    }
    if (m.steamFrame && (newModel || s.display != Display::Runtime)) {
        LOGI("xr", "controller parts (%s): %zu/%zu matched, %zu with live poses",
             h == 0 ? "left" : "right", matched, m.nodeNames.size(), active);
    }
    return true;
}

bool XrControllerModels::drawGeneric(Renderer& r, int h, const openxr::HandPose& hp, double stickX,
                                     double stickY, double dt, const xr::Vec3& stagePos,
                                     const vehicle::Quat& stageRot) {
    Slot& s = slots_[h];
    if (!hp.tracked && !hp.aimTracked) {
        hide(r, s.genericInstance);
        return false;
    }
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
    // 照準は表示だけの近似。掴み・投げの判定に渡す握りの姿勢には触らない。
    const double* p = hp.tracked ? hp.gripPos : hp.aimPos;
    const xr::Vec3 wp = stagePos + stageRot.rotate(xr::Vec3{p[0], p[1], p[2]});
    const vehicle::Quat wq = (stageRot * quatOf(hp.tracked ? hp.gripRot : hp.aimRot)).normalized();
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
