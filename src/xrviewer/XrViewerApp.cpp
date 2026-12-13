// XR ビューアの本体（XrViewerApp.h の冒頭が全体）。
//
// 流れは CharonCore の xr モード（main.cpp）と同じで、物理・エディタ・ミラーの窓・音を
// 除いたもの:
//   Session::createInstance → Renderer（platform = OpenXR が作る Vulkan）→ Session::start →
//   目のビュー 2 つ → シーン文書を置く → 毎フレーム beginFrame → リグを進める → 目を描く →
//   finishXrFrame → endFrame。
// 終わりは Renderer::releaseXrEyes → Session::releaseEyes → Renderer の破棄 → Session の破棄。
//
// 画面モード（runScreen）: 既定の platform の Renderer を作り、呼び手の窓へ描くビューを
// 「目のビュー」の口（addXrEye に窓を渡す）で 1 つ作る。投影は画面の画角を視野の角度にして
// renderXrEye へ渡す = HMD の目と同じ描画設定・同じ経路で描く。窓が替わる・大きさが変わる
// ときはビューを作り直す。
#include "xrviewer/XrViewerApp.h"
#include "xrviewer/ScreenTestUi.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <exception>
#include <map>
#include <memory>
#include <thread>
#include <utility>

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

// 画面モード: 縦の画角（度）と、見回しの感度（画面の高さぶんドラッグ = 何ラジアン）。
constexpr double kScreenFovDeg = 65.0;
constexpr double kLookPerScreenHeight = 2.0;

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

// 画面モード（OpenXR が無いとき）。呼び手の窓へ 1 枚の絵を描く。
int runScreen(const Options& options) {
    const Screen& screen = options.screen;
    Renderer renderer(kHeadlessSize, kHeadlessSize, "shaded.filamat");
    Spawn spawn;
    std::string why;
    if (!loadScene(options.scene, renderer, spawn, why)) {
        LOGE("viewer", "scene '%s': %s", options.scene.c_str(), why.c_str());
        return 1;
    }

    xr::RigState rig;
    rig.pos = spawn.foot;
    rig.yaw = spawn.yaw;
    rig.grounded = true;

    // 窓へ描くビュー（無い間は null）。呼び手が窓を手放す直前に releaseNow で壊す。
    void* current = nullptr;
    int curW = 0, curH = 0;
    auto releaseView = [&]() {
        if (!current) return;
        renderer.releaseXrEyes();
        current = nullptr;
        LOGI("viewer", "screen view released");
    };
    *screen.releaseNow = releaseView;

    auto last = std::chrono::steady_clock::now();
    long frames = 0;
    auto statSince = last;
    int code = 0;
    std::map<int, std::pair<double, double>> lookFingers;  // 押している指 / ボタンの前の位置
    for (;;) {
        if (options.pump && !options.pump()) {
            LOGI("viewer", "asked to quit");
            break;
        }
        int w = 0, h = 0;
        void* win = screen.window ? screen.window(w, h) : nullptr;
        if (win != current || (win && (w != curW || h != curH))) {
            releaseView();
            if (win && w > 0 && h > 0) {
                renderer.addXrEye(win, w, h);
                current = win;
                curW = w;
                curH = h;
                LOGI("viewer", "drawing to the screen: %d x %d", w, h);
            }
        }
        const auto now = std::chrono::steady_clock::now();
        if (!current) {
            // 窓が無い（Android のバックグラウンド）: 描かずに少し寝る。
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
            last = std::chrono::steady_clock::now();
            continue;
        }
        const double dt = std::min(0.1, std::chrono::duration<double>(now - last).count());
        last = now;

        // 見回し（右へ動かす = 右を向く = yaw は減る。下へ = 下を向く）と移動。
        ScreenInput si = screen.input ? screen.input() : ScreenInput{};
        // 物理なしの版は掴む物が無い = マウスのボタンはいつも見回し。タッチは何もしない
        // （見回しは回転スティック）。
        for (const ScreenPointer& p : si.pointers) {
            if (p.touch) continue;
            if (p.phase == ScreenPointer::Phase::Down) {
                lookFingers[p.id] = {p.x, p.y};
                continue;
            }
            const auto it = lookFingers.find(p.id);
            if (it == lookFingers.end()) continue;
            si.lookDx += p.x - it->second.first;
            si.lookDy += p.y - it->second.second;
            if (p.phase == ScreenPointer::Phase::Up) lookFingers.erase(it);
            else it->second = {p.x, p.y};
        }
        const double radPerPx = kLookPerScreenHeight / double(std::max(1, curH));
        double dYaw = 0.0, dPitch = 0.0;
        stickLook(si, dt, dYaw, dPitch);  // 回転スティック（速さ）
        xr::look(rig, dYaw - si.lookDx * radPerPx, dPitch - si.lookDy * radPerPx);
        xr::RigInput in;
        in.moveX = si.moveX;
        in.moveZ = si.moveZ;
        in.moveY = si.moveY;
        in.run = si.run;
        xr::stepRig(spawn.rig, rig, in, dt, nullptr);

        // カメラの姿勢: -Z = 見ている向き、+Y = 上（ピッチは ±85° までなので外積は潰れない）。
        xr::Vec3 eye, dir;
        xr::eyePose(spawn.rig, rig, eye, dir);
        const xr::Vec3 right = dir.cross(xr::Vec3{0.0, 1.0, 0.0}).normalized();
        const xr::Vec3 up = right.cross(dir);
        const double m[16] = {right.x, right.y, right.z, 0, up.x,  up.y,  up.z,  0,
                              -dir.x,  -dir.y,  -dir.z,  0, eye.x, eye.y, eye.z, 1};
        const double halfV = kScreenFovDeg * kPi / 360.0;
        const double halfH = std::atan(std::tan(halfV) * double(curW) / double(curH));
        renderer.setScreenDiscs(screenStickDiscs(si));  // テスト UI（仮想スティック）
        if (renderer.renderXrEye(0, m, -halfH, halfH, halfV, -halfV, true)) ++frames;

        const double since = std::chrono::duration<double>(now - statSince).count();
        if (since >= 5.0) {
            LOGI("viewer", "%.1f fps", double(frames) / since);
            frames = 0;
            statSince = now;
        }
    }
    releaseView();
    *screen.releaseNow = nullptr;
    return code;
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

int screenOrFail(const Options& options) {
    try {
        return runScreen(options);
    } catch (const AssetError& e) {
        LOGE("viewer", "%s", e.what());
    } catch (const std::exception& e) {
        LOGE("viewer", "unexpected error: %s", e.what());
    }
    *options.screen.releaseNow = nullptr;
    return 1;
}

int run(const Options& options) {
    logging::setThreadName("viewer");
    if (options.check) return checkScene(options);
    const bool canScreen = bool(options.screen.window);
    if (options.forceScreen && canScreen) {
        LOGI("viewer", "screen mode (OpenXR skipped)");
        return screenOrFail(options);
    }
    // Session は Renderer（= Vulkan のデバイス）より後に壊れる。画面モードへ落ちるときは
    // OpenXR の物を先に片付ける（画面モードの Renderer は OpenXR を使わない）。
    auto session = std::make_unique<openxr::Session>();
    std::string why;
    if (!session->createInstance(why)) {
        session.reset();
        if (canScreen) {
            LOGW("viewer", "OpenXR is not available (%s) - drawing to the screen instead",
                 why.c_str());
            return screenOrFail(options);
        }
        LOGE("viewer", "OpenXR is not available: %s", why.c_str());
        return 1;
    }
    LOGI("viewer", "OpenXR runtime: %s, HMD: %s", session->runtimeName().c_str(),
         session->systemName().c_str());
    try {
        const int code = runLoop(options, *session);
        session->shutdown();
        return code;
    } catch (const AssetError& e) {
        LOGE("viewer", "%s", e.what());
    } catch (const std::exception& e) {
        LOGE("viewer", "unexpected error: %s", e.what());
    }
    return 1;
}

}  // namespace wizengine::xrviewer
