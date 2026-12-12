// XR ビューアの本体（XrViewerApp.h の冒頭が全体）。
//
// 流れは CharonCore の xr モード（main.cpp）と同じで、物理・エディタ・ミラーの窓・音を
// 除いたもの:
//   Session::createInstance → Renderer（platform = OpenXR が作る Vulkan）→ Session::start →
//   目のビュー 2 つ → シーン文書を置く → 毎フレーム beginFrame → リグを進める → 目を描く →
//   finishXrFrame → endFrame。
// 終わりは Renderer::releaseXrEyes → Session::releaseEyes → Renderer の破棄 → Session の破棄。
#include "xrviewer/XrViewerApp.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <exception>
#include <memory>
#include <thread>

#include "core/AssetError.h"
#include "core/Log.h"
#include "openxr/OpenXrSession.h"
#include "render/Renderer.h"
#include "vehicle/VehicleMath.h"
#include "xrviewer/ViewerScene.h"

namespace wizengine::xrviewer {

namespace {

constexpr double kPi = 3.14159265358979323846;

// 目のビュー以外にも Renderer はビュー 0（ヘッドレス）を必ず作るので、小さくしておく。
constexpr int kHeadlessSize = 64;

using Frame = openxr::Session::Frame;

int runLoop(const Options& options, openxr::Session& session) {
    Renderer renderer(kHeadlessSize, kHeadlessSize, "shaded.filamat", session.platform());
    std::string why;
    if (!session.start(why)) {
        LOGE("viewer", "could not start the OpenXR session: %s", why.c_str());
        session.releaseEyes();
        return 1;
    }

    Spawn spawn;
    if (!loadScene(options.scene, renderer, spawn, why)) {
        LOGE("viewer", "scene '%s': %s", options.scene.c_str(), why.c_str());
        session.releaseEyes();
        return 1;
    }
    for (int e = 0; e < session.eyeCount(); ++e) {
        renderer.addXrEye(session.eyeSwapChainToken(e), session.eyeWidth(), session.eyeHeight());
    }
    LOGI("viewer", "%d x %d per eye", session.eyeWidth(), session.eyeHeight());

    xr::RigState rig;
    rig.pos = spawn.foot;
    rig.yaw = spawn.yaw;
    rig.grounded = true;

    openxr::EyeView views[2];
    bool floorLevel = true;
    auto last = std::chrono::steady_clock::now();
    long frames = 0;
    auto statSince = last;

    for (;;) {
        if (options.pump && !options.pump()) {
            LOGI("viewer", "asked to quit");
            break;
        }
        const Frame frame = session.beginFrame(views, floorLevel);
        if (frame == Frame::Quit) {
            LOGI("viewer", "the OpenXR session ended");
            break;
        }
        if (frame == Frame::Idle) {
            // セッションが走っていない（起動直後・HMD を外した）: 描かずに少し寝る。
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            last = std::chrono::steady_clock::now();
            continue;
        }

        const auto now = std::chrono::steady_clock::now();
        const double dt = std::min(0.1, std::chrono::duration<double>(now - last).count());
        last = now;

        bool rendered = false;
        if (frame == Frame::Render) {
            // 頭の向き（左目）をリグの頭へ = 「頭の向きに進む」（main.cpp と同じ）。
            const double* q = views[0].rot;  // x y z w
            const vehicle::Quat hq{q[3], q[0], q[1], q[2]};
            const xr::Vec3 d = hq.rotate(xr::Vec3{0.0, 0.0, -1.0});
            rig.headYaw = std::atan2(-d.x, -d.z);
            rig.headPitch = std::asin(std::clamp(d.y, -1.0, 1.0));

            // コントローラで歩く（当たり判定なし = world は null）。
            const openxr::ControllerInput ci = session.controllers();
            xr::RigInput in;
            if (ci.active) {
                in.moveX = ci.moveX;
                in.moveZ = ci.moveZ;
                in.moveY = ci.moveY;
                in.turn = ci.turn;
                in.run = ci.run;
            }
            xr::stepRig(spawn.rig, rig, in, dt, nullptr);

            // トラッキング空間の置き場所 = リグの足元と向き（CameraObject::xrStage と同じ:
            // 空間の -Z = リグの前 = RotY(yaw + π)。LOCAL 空間は原点が目の高さ）。
            const xr::Vec3 stagePos =
                rig.pos + xr::Vec3{0.0, floorLevel ? 0.0 : spawn.rig.eyeHeight, 0.0};
            const vehicle::Quat stageRot =
                vehicle::Quat::fromAxisAngle(xr::Vec3{0.0, 1.0, 0.0}, rig.yaw + kPi);

            rendered = true;
            for (int e = 0; e < 2; ++e) {
                const openxr::EyeView& v = views[e];
                const vehicle::Quat le{v.rot[3], v.rot[0], v.rot[1], v.rot[2]};
                const vehicle::Quat wq = (stageRot * le).normalized();
                const xr::Vec3 wp =
                    stagePos + stageRot.rotate(xr::Vec3{v.pos[0], v.pos[1], v.pos[2]});
                const double w = wq.w, x = wq.x, y = wq.y, z = wq.z;
                const double m[16] = {1 - 2 * (y * y + z * z), 2 * (x * y + w * z),
                                      2 * (x * z - w * y),     0,
                                      2 * (x * y - w * z),     1 - 2 * (x * x + z * z),
                                      2 * (y * z + w * x),     0,
                                      2 * (x * z + w * y),     2 * (y * z - w * x),
                                      1 - 2 * (x * x + y * y), 0,
                                      wp.x,                    wp.y,
                                      wp.z,                    1};
                if (!renderer.renderXrEye(std::size_t(e), m, v.angleLeft, v.angleRight,
                                          v.angleUp, v.angleDown)) {
                    rendered = false;
                }
            }
            renderer.finishXrFrame();
            ++frames;
        }
        session.endFrame(rendered);

        // 描けている速さ（5 秒ごと）。重いシーンは遅れてよいので、知らせるだけ。
        const double since = std::chrono::duration<double>(now - statSince).count();
        if (since >= 5.0) {
            LOGI("viewer", "%.1f fps", double(frames) / since);
            frames = 0;
            statSince = now;
        }
    }

    renderer.releaseXrEyes();
    session.releaseEyes();
    return 0;
}

int checkScene(const Options& options) {
    try {
        Renderer renderer(kHeadlessSize, kHeadlessSize, "shaded.filamat");
        Spawn spawn;
        std::string why;
        if (!loadScene(options.scene, renderer, spawn, why)) {
            LOGE("viewer", "scene '%s': %s", options.scene.c_str(), why.c_str());
            return 1;
        }
        LOGI("viewer", "check passed: the scene, its assets and the materials load");
        return 0;
    } catch (const AssetError& e) {
        LOGE("viewer", "%s", e.what());
    } catch (const std::exception& e) {
        LOGE("viewer", "unexpected error: %s", e.what());
    }
    return 1;
}

}  // namespace

int run(const Options& options) {
    logging::setThreadName("viewer");
    if (options.check) return checkScene(options);
    openxr::Session session;  // Renderer（= Vulkan のデバイス）より後に壊れる
    std::string why;
    if (!session.createInstance(why)) {
        LOGE("viewer", "OpenXR is not available: %s", why.c_str());
        return 1;
    }
    LOGI("viewer", "OpenXR runtime: %s, HMD: %s", session.runtimeName().c_str(),
         session.systemName().c_str());
    try {
        const int code = runLoop(options, session);
        session.shutdown();
        return code;
    } catch (const AssetError& e) {
        LOGE("viewer", "%s", e.what());
    } catch (const std::exception& e) {
        LOGE("viewer", "unexpected error: %s", e.what());
    }
    return 1;
}

}  // namespace wizengine::xrviewer
