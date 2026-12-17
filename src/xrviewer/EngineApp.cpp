// XR ビューアのエンジン版（XrViewerApp.h の run を、物理なしの ViewerScene の代わりに
// CharonCore の Scene で実装する）。Android（Quest / Pico・スマホ）が使う。
//
// 流れは CharonCore の xr モード（main.cpp）から、配信・ブラウザ・エディタ・ミラーの窓・
// 音を除いたもの:
//   Session::createInstance → Renderer（platform = OpenXR が作る Vulkan）→ Scene（エディタ
//   無し・シミュレート固定）→ エンジンの係（app/EngineComponents）→ scene.build →
//   Session::start → 目のビュー → 物理のスレッド（app/PhysicsLoop = 本体と同じループ）→
//   毎フレーム beginFrame → 頭とコントローラ → applyToRenderer → 手 → 目を描く → endFrame。
// OpenXR が無いときは画面モード（呼び手の窓へ 1 枚。CharonCore の xr モードが Window モードへ
// 落ちるのと同じ考え）。見るカメラはどちらも Scene::ensureHmdCamera の XR カメラ（無ければ
// カメラ 0 を XR カメラにする）。
//
// 重い処理は遅らせてよい（性能はシーン設計の責任）: 物理が追いつかなければ本体と同じく
// スローモーションになり、描画はそのまま遅くなる。
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <exception>
#include <map>
#include <memory>
#include <string>
#include <thread>

#include <math/vec3.h>

#include "app/EngineComponents.h"
#include "components/ClothComponent.h"
#include "app/PhysicsLoop.h"
#include "app/XrControllerModels.h"
#include "audio/AudioClip.h"
#include "audio/AudioOutput.h"
#include "core/AssetError.h"
#include "core/Log.h"
#include "core/Stats.h"
#include "core/Versions.h"
#include "openxr/OpenXrSession.h"
#include "physics/PhysicsTuning.h"
#include "physics/PhysicsWorld.h"
#include "render/Renderer.h"
#include "scene/BoxController.h"
#include "scene/Scene.h"
#include "scene/SceneSystemConfig.h"
#include "vehicle/VehicleMath.h"
#include "xr/XrHand.h"
#include "xr/XrRig.h"
#include "xrviewer/AudioDevice.h"
#include "xrviewer/XrViewerApp.h"
#include "xrviewer/ScreenTestUi.h"

namespace wizengine::xrviewer {

namespace {

constexpr double kPi = 3.14159265358979323846;

// 目のビュー以外にも Renderer はビュー 0（ヘッドレス）を必ず作るので、小さくしておく。
// ビュー 0 は描かない（カメラの applyTo の受け口 = UI の板の可視を決める番号にだけ使う）。
constexpr int kHeadlessSize = 64;

// 画面モード: 縦の画角（度）と、見回しの感度（画面の高さぶんドラッグ = 何ラジアン）。
constexpr double kScreenFovDeg = 65.0;
constexpr double kLookPerScreenHeight = 2.0;

using Frame = openxr::Session::Frame;

// 回転（四元数）と位置から列優先の 4x4。
void poseMatrix(const vehicle::Quat& q, const xr::Vec3& p, double m[16]) {
    const double w = q.w, x = q.x, y = q.y, z = q.z;
    const double r[16] = {1 - 2 * (y * y + z * z), 2 * (x * y + w * z), 2 * (x * z - w * y), 0,
                          2 * (x * y - w * z), 1 - 2 * (x * x + z * z), 2 * (y * z + w * x), 0,
                          2 * (x * z + w * y), 2 * (y * z - w * x), 1 - 2 * (x * x + y * y), 0,
                          p.x, p.y, p.z, 1};
    std::copy(r, r + 16, m);
}

// エンジン一式（物理・Scene・係・物理のスレッド）。Renderer は呼び手が持つ（OpenXR の
// platform の有無で作り方が違うため）。壊す順は物理のスレッド → Scene → 物理。
class Engine {
public:
    Engine(Renderer& renderer, const std::string& sceneName)
        : physics_(PhysicsBackend::Core), scene_(physics_, renderer, systemConfig(sceneName)) {
        tuning_.substeps.store(scene_.substeps());
        tuning_.physicsHz.store(scene_.physicsHz());
        tuning_.envelope.store(scene_.collisionEnvelope());
        tuning_.recovery.store(scene_.contactRecovery());
        components_ = addEngineComponents(scene_, tuning_);
        scene_.build();
        LOGI("viewer", "scene '%s': %zu physics bodies, %d Hz x %d substeps, backend %s",
             sceneName.c_str(), physics_.bodyCount(), scene_.physicsHz(), scene_.substeps(),
             physics_.backendName());
    }
    ~Engine() { stop(); }

    Scene& scene() { return scene_; }
    PerfStats& stats() { return stats_; }

    // 物理のスレッドを始める（見るカメラを決めた後 = ensureHmdCamera が編集を積むので、
    // その前に物理を回すと最初の Reset と取り合う）。
    void start() {
        if (thread_.joinable()) return;
        startAudio();
        running_.store(true);
        thread_ = std::thread([this] {
            runPhysicsLoop(PhysicsLoopContext{scene_, physics_, tuning_, stats_,
                                              [this] { return running_.load(); }, nullptr,
                                              wizengine::CoreSet{}, 0});
        });
    }
    void stop() {
        running_.store(false);
        if (thread_.joinable()) thread_.join();
        if (audioOut_) audioOut_->stop();
    }

    // 音: このフレームに描く状態（耳 = 見ているカメラ。HMD なら頭の位置と向き =
    // Scene::buildAudioFrame が setHmdHead の頭を使う）をミキサーへ。HMD も画面も描いた絵が
    // すぐ出るので映像の遅れは 0。applyToRenderer の後に呼ぶ。
    void submitAudio(std::size_t camera) {
        if (!audioOut_) return;
        audio::AudioFrame af;
        scene_.buildAudioFrame(camera, af);
        af.paused = tuning_.paused.load();
        audioOut_->submit(0, std::move(af));
    }
    // バックグラウンド（窓が無い・HMD のセッションが止まっている）の間は音を止める。
    void pauseAudio(bool paused) {
        if (audioDevice_) audioDevice_->setPaused(paused);
    }

    // 他のスレッドが積んだコマンド（イベントの操作など）。INPUT のスレッドは持たないので
    // 描画のループから流す（ブラウザのコマンドと同じ口）。
    void dispatchPosted() {
        for (const auto& posted : scene_.takePostedCommands()) {
            try {
                scene_.dispatchCommand(posted.first, posted.second);
            } catch (const std::exception& e) {
                LOGW("viewer", "command dropped: %s", e.what());
            }
        }
    }

    // 5 秒ごとの速さ（描画と物理）。重いシーンは遅れてよいので、知らせるだけ。
    void report(long& frames, std::chrono::steady_clock::time_point& since,
                std::chrono::steady_clock::time_point now) {
        const double sec = std::chrono::duration<double>(now - since).count();
        if (sec < 5.0) return;
        LOGI("viewer", "%.1f fps, physics %.0f Hz (%.2f ms) x%.2f realtime, sim %.1f s",
             double(frames) / sec, stats_.physicsHz.load(), stats_.physicsMs.load(),
             stats_.realtime.load(), stats_.simTime.load());
        // 布（カーテンなど）があれば: 振れの最大（静止形状からのずれ m）・1 回の時間・飛ばし・失敗。
        if (components_.cloth) {
            const nlohmann::json c = components_.cloth->statsJson();
            if (c.value("count", 0) > 0) {
                LOGI("viewer", "cloth x%d: sway %.3f m, %.1f ms, skipped %d, failed %d",
                     c.value("count", 0), c.value("sway", 0.0), c.value("stepMs", 0.0),
                     c.value("skipped", 0), c.value("failed", 0));
            }
        }
        frames = 0;
        since = now;
    }

private:
    // 音の出口（AudioDevice.h）と、本体と同じクリップの読み込み・ミキサー（耳は 1 つ = スロット 0）。
    // 出口が作れなければ音なしで続ける。
    void startAudio() {
        if (audioOut_) return;
        std::string why;
        audioDevice_ = createAudioDevice(why);
        if (!audioDevice_) {
            LOGW("audio", "no audio output: %s", why.c_str());
            return;
        }
        audioClips_ = std::make_unique<audio::AudioClipCache>(kAssetRoot);
        if (audio::ClipDecoder d = audioClipDecoder()) audioClips_->setFallbackDecoder(d);
        audioOut_ = std::make_unique<audio::AudioOutput>(1, *audioClips_);
        AudioDevice* dev = audioDevice_.get();
        audioOut_->setSink(0, [dev](const std::int16_t* pcm, std::size_t frames, double latency) {
            dev->push(pcm, frames, latency);
        });
        audioOut_->setVideoLatency(0, 0.0);
        audioOut_->start();
        LOGI("audio", "audio output: %s", audioDevice_->name());
    }

    static SceneSystemConfig systemConfig(const std::string& sceneName) {
        SceneSystemConfig sys;
        sys.startupScene = sceneName;
        sys.startMode = editor::AppMode::Simulate;
        sys.editorEnabled = false;      // エディタは無い（Window / xr モードと同じ）
        sys.idleWhenUnwatched = false;  // 視聴者の概念が無い
        sys.backend = PhysicsBackend::Core;
        return sys;
    }

    PhysicsWorld physics_;
    Scene scene_;
    PhysicsTuning tuning_;
    PerfStats stats_;
    EngineComponents components_;
    std::atomic<bool> running_{false};
    std::thread thread_;
    // 壊す順は ミキサー → クリップ → 出口（ミキサーの sink が出口を指す）。
    std::unique_ptr<AudioDevice> audioDevice_;
    std::unique_ptr<audio::AudioClipCache> audioClips_;
    std::unique_ptr<audio::AudioOutput> audioOut_;
};

int runLoop(const Options& options, openxr::Session& session) {
    Renderer renderer(kHeadlessSize, kHeadlessSize, "shaded.filamat", session.platform());
    std::string why;
    if (!session.start(why)) {
        LOGE("viewer", "could not start the OpenXR session: %s", why.c_str());
        session.releaseEyes();
        return 1;
    }
    // Engine は目のビュー（Renderer）とセッションより先に壊れる（下の後始末の順）。
    auto engine = std::make_unique<Engine>(renderer, options.scene);
    Scene& scene = engine->scene();
    std::size_t xrCam = scene.ensureHmdCamera();
    for (int e = 0; e < session.eyeCount(); ++e) {
        renderer.addXrEye(session.eyeSwapChainToken(e), session.eyeWidth(), session.eyeHeight());
    }
    LOGI("viewer", "HMD view: camera %zu, %d x %d per eye", xrCam, session.eyeWidth(),
         session.eyeHeight());
    engine->start();

    openxr::EyeView views[2];
    bool floorLevel = true;
    bool padActive = false;
    // コントローラの本物のモデル（main.cpp と同じ）。
    XrControllerModels controllerModels;
    // HMD の位置合わせ（Scene::hmdRecenterSerial）の番号。起動時の値から（main.cpp と同じ）。
    std::uint64_t recenterSeen = scene.hmdRecenterSerial();
    long frames = 0;
    auto statSince = std::chrono::steady_clock::now();

    for (;;) {
        if (options.pump && !options.pump()) {
            LOGI("viewer", "asked to quit");
            break;
        }
        engine->dispatchPosted();
        // イベントでシーンを切り替えると、HMD のカメラは新しいシーンの XR カメラになる。
        const std::size_t hmd = scene.hmdCamera();
        if (hmd != xrCam) {
            LOGI("viewer", "HMD view: camera %zu (the scene changed)", hmd);
            xrCam = hmd;
        }
        const Frame frame = session.beginFrame(views, floorLevel);
        if (frame == Frame::Quit) {
            LOGI("viewer", "the OpenXR session ended");
            break;
        }
        if (frame == Frame::Idle) {
            // セッションが走っていない（起動直後・HMD を外した）: 描かずに少し寝る。音も止める。
            engine->pauseAudio(true);
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            continue;
        }
        engine->pauseAudio(false);
        CameraObject& xc = scene.camera(xrCam);
        if (frame == Frame::Render) {
            // 視線（左目）をリグの頭へ = 「頭の向きに進む」（main.cpp と同じ）。
            const double* q = views[0].rot;  // x y z w
            const vehicle::Quat hq{q[3], q[0], q[1], q[2]};
            const xr::Vec3 d = hq.rotate(xr::Vec3{0.0, 0.0, -1.0});
            const double headPos[3] = {(views[0].pos[0] + views[1].pos[0]) * 0.5,
                                       (views[0].pos[1] + views[1].pos[1]) * 0.5,
                                       (views[0].pos[2] + views[1].pos[2]) * 0.5};
            // Reset の後の最初のフレームで、今の頭をリグの足元と前へ合わせる（main.cpp と同じ）。
            const std::uint64_t recenter = scene.hmdRecenterSerial();
            if (recenter != recenterSeen) {
                recenterSeen = recenter;
                xc.xrRecenter(headPos, views[0].rot);
            }
            xc.xrSetHead(std::atan2(-d.x, -d.z), std::asin(std::clamp(d.y, -1.0, 1.0)));
            scene.setHmdHead(xrCam, headPos, views[0].rot, floorLevel);
        }
        // コントローラ: 触っている間だけ入れ、離した瞬間に 0 を 1 回。
        const openxr::ControllerInput ci = session.controllers();
        if (ci.active || padActive) {
            xr::RigInput in;
            if (ci.active) {
                in.moveX = ci.moveX;
                in.moveZ = ci.moveZ;
                in.moveY = ci.moveY;
                in.turn = ci.turn;
                in.run = ci.run;
            }
            xc.xrSetInput(in, -1.0);
            padActive = ci.active;
        }

        scene.applyToRenderer();
        engine->submitAudio(xrCam);

        bool rendered = false;
        if (frame == Frame::Render) {
            const CameraObject::XrStage st = xc.xrStage(floorLevel);
            // 手（コントローラ）: ステージの値をワールドへ直して Scene へ（掴む・テレポート・
            // 手の印。main.cpp と同じ）。
            {
                openxr::HandPose hp[2];
                session.hands(hp);
                {
                    openxr::ControllerModel cm[2];
                    session.controllerModels(cm);
                    controllerModels.update(renderer, cm, hp, session.controllers(), st.pos, st.rot);
                }
                xr::HandInput hands[2];
                auto toWorld = [&st](const double p[3]) {
                    return st.pos + st.rot.rotate(xr::Vec3{p[0], p[1], p[2]});
                };
                auto rotWorld = [&st](const double r[4]) {  // x y z w
                    return (st.rot * vehicle::Quat{r[3], r[0], r[1], r[2]}).normalized();
                };
                for (int h = 0; h < 2; ++h) {
                    xr::HandInput& hi = hands[h];
                    hi.tracked = hp[h].tracked;
                    hi.gripPos = toWorld(hp[h].gripPos);
                    hi.gripRot = rotWorld(hp[h].gripRot);
                    hi.aimTracked = hp[h].aimTracked;
                    hi.aimPos = toWorld(hp[h].aimPos);
                    hi.aimRot = rotWorld(hp[h].aimRot);
                    if (hp[h].hasVelocity) {
                        hi.vel = st.rot.rotate(xr::Vec3{hp[h].vel[0], hp[h].vel[1], hp[h].vel[2]});
                        hi.angVel = st.rot.rotate(
                            xr::Vec3{hp[h].angVel[0], hp[h].angVel[1], hp[h].angVel[2]});
                    }
                    hi.grab = hp[h].grab;
                    hi.teleport = hp[h].teleport;
                    hi.modelShown = controllerModels.shown(h);
                }
                const xr::Vec3 head = toWorld(views[0].pos) * 0.5 + toWorld(views[1].pos) * 0.5;
                scene.updateXrHands(xrCam, hands, head);
            }
            // UI の板の可視はカメラのビュー番号で決まる: カメラをビュー 0（描かない）へ当てて、
            // その番号を目に使わせる。
            xc.applyTo(renderer, 0);
            renderer.setXrUiView(0);
            rendered = true;
            for (int e = 0; e < 2; ++e) {
                const openxr::EyeView& v = views[e];
                const vehicle::Quat le{v.rot[3], v.rot[0], v.rot[1], v.rot[2]};
                double m[16];
                poseMatrix((st.rot * le).normalized(),
                           st.pos + st.rot.rotate(xr::Vec3{v.pos[0], v.pos[1], v.pos[2]}), m);
                if (!renderer.renderXrEye(std::size_t(e), m, v.angleLeft, v.angleRight,
                                          v.angleUp, v.angleDown)) {
                    rendered = false;
                }
            }
            renderer.finishXrFrame();
            ++frames;
        }
        session.endFrame(rendered);
        engine->report(frames, statSince, std::chrono::steady_clock::now());
    }

    engine->stop();
    engine.reset();
    renderer.releaseXrEyes();
    session.releaseEyes();
    return 0;
}

// 画面モードの指 / マウスのボタン（ScreenPointer）を、掴み（ブラウザ・Window モードと同じ
// pick / drag / release のコマンド）か見回しに振り分ける。押した所に動く物があればその指で
// 掴み（離すまで動かした先へ引く。引くのはイベントアセット = 既定の pickup / pickup_touch）、
// 無ければその指は見回し。掴めるのは同時に 1 本（BoxController の選択はカメラごとに 1 つ）。
class ScreenGrab {
public:
    // 窓の px → Scene の pick が使う正規化座標。画面モードは視野 kScreenFovDeg・窓の縦横比で
    // 描くが、Scene::cameraRay は Renderer の主のビューの視野と縦横比でレイを作るので、同じ
    // 向きのレイになる値へ直す（1 を超えてよい）。
    void setView(int w, int h, double screenHalfV, const Renderer& r) {
        w_ = std::max(1, w);
        h_ = std::max(1, h);
        const double tanMain = std::tan(double(r.verticalFovDegrees()) * kPi / 360.0);
        const double tanScreen = std::tan(screenHalfV);
        sx_ = tanScreen * (double(w_) / double(h_)) / (tanMain * r.aspect());
        sy_ = tanScreen / tanMain;
    }

    // 押す / 動かす / 離すを 1 つずつ。物の上で押したら掴み、空振りは何もしない（見回しは
    // スマホの回転スティックと PC の窓の右ドラッグ = 窓が lookDx / lookDy に入れる。空振りの
    // ドラッグで見回すと、掴もうとした指 / マウスがずれて画面が動いてしまうため）。
    void apply(Scene& scene, std::size_t cam, const ScreenPointer& p) {
        using Phase = ScreenPointer::Phase;
        if (p.phase == Phase::Down) {
            if (grabId_ < 0 && send(scene, cam, "pick", p) &&
                scene.boxController(cam).selected() != BoxController::kNone) {
                grabId_ = p.id;
                send(scene, cam, "drag", p);
                return;
            }
            return;
        }
        if (p.id == grabId_) {
            if (p.phase == Phase::Up) {
                send(scene, cam, "release", p);
                grabId_ = -1;
            } else {
                send(scene, cam, "drag", p);
            }
            return;
        }
    }

    // 窓を失った・カメラが替わった: 掴みを離す。
    void reset(Scene& scene, std::size_t cam) {
        if (grabId_ >= 0) send(scene, cam, "release", ScreenPointer{});
        grabId_ = -1;
    }

private:
    bool send(Scene& scene, std::size_t cam, const char* cmd, const ScreenPointer& p) {
        nlohmann::json msg = {{"cmd", cmd}};
        if (std::string(cmd) != "release") {
            msg["x"] = (2.0 * p.x / double(w_) - 1.0) * sx_;
            msg["y"] = (1.0 - 2.0 * p.y / double(h_)) * sy_;
            msg["touch"] = p.touch;
        }
        try {
            scene.dispatchCommand(cam, msg);
            return true;
        } catch (const std::exception& e) {
            LOGW("viewer", "%s dropped: %s", cmd, e.what());
            return false;
        }
    }

    int w_ = 1, h_ = 1;
    double sx_ = 1.0, sy_ = 1.0;
    int grabId_ = -1;                                  // 掴んでいる指（-1 = 無し）
};

// 画面モード（OpenXR が無いとき）。呼び手の窓へ 1 枚の絵を描く。
int runScreen(const Options& options) {
    const Screen& screen = options.screen;
    Renderer renderer(kHeadlessSize, kHeadlessSize, "shaded.filamat");
    auto engine = std::make_unique<Engine>(renderer, options.scene);
    Scene& scene = engine->scene();
    std::size_t cam = scene.ensureHmdCamera();
    LOGI("viewer", "screen view: camera %zu", cam);
    engine->start();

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

    long frames = 0;
    auto statSince = std::chrono::steady_clock::now();
    ScreenGrab grab;
    auto lastLook = std::chrono::steady_clock::now();
    for (;;) {
        if (options.pump && !options.pump()) {
            LOGI("viewer", "asked to quit");
            break;
        }
        engine->dispatchPosted();
        const std::size_t prevCam = cam;
        cam = scene.hmdCamera();
        if (cam != prevCam) grab.reset(scene, prevCam);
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
        if (!current) {
            // 窓が無い（Android のバックグラウンド）: 描かずに少し寝る（物理は回り続ける）。音は止める。
            grab.reset(scene, cam);
            engine->pauseAudio(true);
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
            continue;
        }
        engine->pauseAudio(false);

        // 見回し（右へ動かす = 右を向く = yaw は減る。下へ = 下を向く）と移動。
        CameraObject& xc = scene.camera(cam);
        ScreenInput si = screen.input ? screen.input() : ScreenInput{};
        const double halfV = kScreenFovDeg * kPi / 360.0;
        grab.setView(curW, curH, halfV, renderer);
        for (const ScreenPointer& p : si.pointers) grab.apply(scene, cam, p);
        const double radPerPx = kLookPerScreenHeight / double(std::max(1, curH));
        {  // 回転スティックは速さ（このフレームの経過ぶん回す）
            const auto tnow = std::chrono::steady_clock::now();
            const double dt =
                std::min(0.1, std::chrono::duration<double>(tnow - lastLook).count());
            lastLook = tnow;
            double dYaw = 0.0, dPitch = 0.0;
            stickLook(si, dt, dYaw, dPitch);
            dYaw -= si.lookDx * radPerPx;
            dPitch -= si.lookDy * radPerPx;
            if (dYaw != 0.0 || dPitch != 0.0) xc.xrLook(dYaw, dPitch);
        }
        xr::RigInput in;
        in.moveX = si.moveX;
        in.moveZ = si.moveZ;
        in.moveY = si.moveY;
        in.run = si.run;
        xc.xrSetInput(in, -1.0);

        scene.applyToRenderer();  // リグの積分もここ（updateXrRigs）
        engine->submitAudio(cam);

        // カメラの姿勢: -Z = 見ている向き、+Y = 上（ピッチは ±85° までなので外積は潰れない）。
        const filament::math::double3 e = xc.eye();
        const filament::math::double3 t = xc.target();
        const xr::Vec3 eye{e.x, e.y, e.z};
        const xr::Vec3 dir = (xr::Vec3{t.x, t.y, t.z} - eye).normalized();
        const xr::Vec3 right = dir.cross(xr::Vec3{0.0, 1.0, 0.0}).normalized();
        const xr::Vec3 up = right.cross(dir);
        const double m[16] = {right.x, right.y, right.z, 0, up.x,  up.y,  up.z,  0,
                              -dir.x,  -dir.y,  -dir.z,  0, eye.x, eye.y, eye.z, 1};
        xc.applyTo(renderer, 0);
        renderer.setXrUiView(0);
        const double halfH = std::atan(std::tan(halfV) * double(curW) / double(curH));
        renderer.setScreenDiscs(screenStickDiscs(si));  // テスト UI（仮想スティック）
        if (renderer.renderXrEye(0, m, -halfH, halfH, halfV, -halfV, true)) {
            ++frames;
        } else {
            // Filament が「このフレームは飛ばせ」と言った（GPU が前のフレームを描き終えていない）。
            // すぐ回り直すと applyToRenderer が毎回バッファの更新（線・粒子・UI）をドライバへ
            // 積み、1 秒に数万回まわってドライバのスレッドが追いつかず 1〜3 fps になった（PC）。
            // 少し待ってから次を試す。
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        engine->report(frames, statSince, std::chrono::steady_clock::now());
    }
    engine->stop();
    releaseView();
    *screen.releaseNow = nullptr;
    engine.reset();
    return 0;
}

int checkScene(const Options& options) {
    try {
        Renderer renderer(kHeadlessSize, kHeadlessSize, "shaded.filamat");
        Engine engine(renderer, options.scene);
        LOGI("viewer", "check passed: the scene, its assets and the materials load");
        return 0;
    } catch (const AssetError& e) {
        LOGE("viewer", "%s", e.what());
    } catch (const std::exception& e) {
        LOGE("viewer", "unexpected error: %s", e.what());
    }
    return 1;
}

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

}  // namespace

int run(const Options& options) {
    logging::setThreadName("viewer");
    LOGI("viewer", "%s %s (engine: Chrono physics)", productName(), engineVersion());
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
