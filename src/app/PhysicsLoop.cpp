// 物理のスレッドの本体（PhysicsLoop.h の冒頭が全体）。
#include "app/PhysicsLoop.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <string>
#include <thread>

#include "core/Log.h"
#include "core/Stats.h"
#include "document/EditorTypes.h"
#include "physics/PhysicsTuning.h"
#include "physics/PhysicsWorld.h"
#include "scene/Scene.h"

void runPhysicsLoop(const PhysicsLoopContext& ctx) {
    Scene& scene = ctx.scene;
    PhysicsWorld& physics = ctx.physics;
    PhysicsTuning& tuning = ctx.tuning;
    PerfStats& stats = ctx.stats;
    const wizengine::CoreSet& physicsCores = ctx.physicsCores;
    const int physicsThreads = ctx.physicsThreads;

    wizengine::logging::setThreadName("physics");
    if (!physicsCores.empty()) {
        if (!wizengine::pinCurrentThread(physicsCores)) {
            LOGW("cpu", "could not pin the physics thread");
        }
        // Chrono::Multicore solves on OpenMP workers, which are separate
        // threads: pinning this one does not constrain them. Pin them from
        // here, on the thread that will drive the solver, before the first
        // step so the pool is already in place and bound.
        wizengine::pinOpenMpWorkers(
            physicsCores,
            physicsThreads > 0 ? physicsThreads : physicsCores.count());
    }
    // Wall-clock-driven fixed timestep. Simulated time follows real time:
    // each pass consumes the elapsed wall time and runs as many fixed dt
    // updates as it covers. When a burst is expensive we catch up over the
    // next passes instead of silently running in slow motion.
    //
    // If the machine simply cannot keep up, we cap the catch-up
    // (kMaxCatchUp) and drop the backlog - the sim then does run slower
    // than real time, which the "speed" figure in the overlay reports.
    //
    // 時間の速さ（PhysicsTuning::timeScale、0.01〜1）を掛けた実時間を積む
    // = スローモーション。dt は変えない（物理の結果は速さによらず同じ）。
    constexpr int kMaxCatchUp = 4;

    auto prev = std::chrono::steady_clock::now();
    double accumulator = 0.0;

    auto window = prev;
    double lastRate = 1.0;  // 速送りで前のパスに測った「シミュレーション秒 / 実時間の秒」
    int updates = 0;
    double busyMs = 0.0;
    double solverMs = 0.0;
    double collisionMs = 0.0;
    // 時間の速さを掛けた実時間（= 進めるはずだったシミュレーション時間）と、
    // 追いつけずに捨てた時間（どちらもこの窓の中、シミュレーション秒）。
    // 速度表示は (scaledWall - dropped) / 窓の実時間 で出す: 0.01 倍では
    // 0.5 秒の窓に 1 ステップ入るか入らないかなので、進んだステップを
    // 数えると 0 と 0.02 の間でばたつく。
    double scaledWall = 0.0;
    double dropped = 0.0;
    double simTotal = 0.0;     // simulated seconds since start (see PerfStats)
    // 今の走行（runGeneration = シミュレートの開始・Reset で進む）が変わったら simTotal を 0 から
    // 数え直す = 表示の t と制御器の time と runto の時刻が同じ物差しになる。
    std::uint64_t runGen = ~std::uint64_t(0);

    // Chrono が投げた例外（未実装の口・壊れた拘束など）はこのスレッドで
    // 捕まえないとプロセスごと落ちて、原因がコンソールにも残らない。
    // 捕まえたら理由をログとステータスに出してエディタへ戻す（拘束を外して
    // 設計状態へ）。それでも続けて投げるなら物理を止めて描画だけ続ける。
    int physicsFailures = 0;
    auto guarded = [&](const char* what, auto&& fn) {
        try {
            fn();
            return true;
        } catch (const std::exception& e) {
            ++physicsFailures;
            LOGE("physics", "exception in %s: %s", what, e.what());
            scene.editor().setStatus(std::string("物理で例外: ") + e.what());
        } catch (...) {
            ++physicsFailures;
            LOGE("physics", "unknown exception in %s", what);
            scene.editor().setStatus("物理で例外（詳細不明）");
        }
        if (physicsFailures < 3) {
            // エディタの無い起動（Window モード）は置いた姿勢から始め直す。
            if (scene.editorEnabled()) {
                scene.editor().requestMode(wizengine::editor::AppMode::Editor);
            } else {
                tuning.reset.store(true);
            }
        } else {
            LOGE("physics", "physics keeps throwing - stepping stopped (reload a "
                            "scene or restart)");
        }
        return false;
    };

    while (ctx.running()) {
        if (ctx.active && !ctx.active->load()) {
            // Nobody is watching: no stepping at all, and no backlog to
            // catch up on when a viewer returns.
            accumulator = 0.0;
            prev = std::chrono::steady_clock::now();
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            continue;
        }
        if (physicsFailures >= 3) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            continue;
        }

        // 編集操作とモード切替はどちらのモードでも処理する（シミュレート
        // 中に設定を変えたり、物を足したりできるように）。Chrono を触る
        // のはこのスレッドだけ、という約束はここで守られる。
        if (!guarded("edit / mode switch", [&] { scene.applyPendingEdits(); })) continue;

        // 調整値の反映と表示用の写しは、エディタの折り返しより前で行う（どちらのモードでも）。
        // 以前はシミュレート中だけだったので、エディタで値を変えても画面の数字が変わらず、
        // 変えてから別のシーンを読むと、残っていた保留の値がそのシーンの値を上書きした。
        // 当てる値はシーン設定（SimSettings）から読む = 保留は「変わった」の合図だけ
        // （edit.sim と読込は applySimSettings も当てる）。
        if (tuning.pendingIterations.exchange(0) > 0) {
            physics.setSolverIterations(scene.solverIterations());
        }
        if (tuning.pendingRecovery.exchange(0.0) > 0.0) {
            // How fast existing overlap is pushed out (m/s).
            physics.setContactRecoverySpeed(scene.contactRecovery());
        }
        if (tuning.pendingEnvelope.exchange(0.0) > 0.0) {
            // Speculative contacts: a bigger envelope starts resolving the
            // contact before the shapes actually overlap.
            scene.applyCollisionEnvelope();
            if (scene.mode() == wizengine::editor::AppMode::Simulate) {
                scene.editor().setStatus("envelope を変更しました（今ある物にはリセットか"
                                         "次のシミュレート開始から効きます）");
            }
        }
        // レートとサブステップはシーン設定（SimSettings）が正: System タブ
        // （PhysicsControlComponent）も Physics タブ（edit.sim）も同じ値を
        // ミラーしているし、シーンの読込（<option rate substeps>）はそこに
        // しか書かない。以前は起動時に 1 回だけ tuning へ写していたので、
        // rate="120" のシーンを読んでも 30 Hz のまま回っていた（ケーブルの
        // ような硬い系が暴れる原因）。tuning にも写して /stats の目標値を揃える。
        // windows.h の max マクロと衝突するので std::max は使わない。
        int substeps = scene.substeps();
        if (substeps < 1) substeps = 1;
        int hz = scene.physicsHz();
        if (hz < 1) hz = 1;
        tuning.substeps.store(substeps);
        tuning.physicsHz.store(hz);
        const double stepDt = 1.0 / hz;  // physics timestep, not the frame time
        const double subDt = stepDt / substeps;
        stats.substeps.store(substeps);
        // 残りの 3 つも読込（applySimSettings）で変わるので毎パス写す。
        stats.iterations.store(scene.solverIterations());
        tuning.envelope.store(scene.collisionEnvelope());
        tuning.recovery.store(scene.contactRecovery());

        if (scene.mode() == wizengine::editor::AppMode::Editor) {
            tuning.stepRequests.store(0);  // 1 ステップ実行はシミュレート中だけ
            // エディタモード: 物理は進めない。掴んだ物の置き直しと姿勢の
            // 更新だけを、描画と同じくらいの間隔で回す。
            accumulator = 0.0;
            prev = std::chrono::steady_clock::now();
            // 置き直しや作り直しで Chrono を触る（投げれば下のステップと同じ扱い）。
            guarded("editor step", [&] { scene.stepEditor(1.0 / 60.0); });
            stats.physicsHz.store(0.0);
            stats.physicsMs.store(0.0);
            stats.realtime.store(1.0);
            stats.bodies.store(int(physics.bodyCount()));
            std::this_thread::sleep_for(std::chrono::milliseconds(16));
            continue;
        }

        const auto now = std::chrono::steady_clock::now();
        double elapsed = std::chrono::duration<double>(now - prev).count();
        prev = now;
        if (elapsed > 0.25) elapsed = 0.25;  // ignore huge stalls
        // 時間の速さ（スローモーション）: 実時間にこれを掛けて積む。
        double timeScale = tuning.timeScale.load();
        if (!(timeScale >= 0.01)) timeScale = 0.01;  // NaN も弾く
        if (timeScale > 64.0) timeScale = 64.0;
        // 一時停止は 1 回だけ読む（UI のクリックの扱いと積分の判定を同じ値で揃える）。
        const bool paused = tuning.paused.load();
        // 最速（turbo）と「指定時刻まで」は実時間を見ずに回せるだけ回す（1 パス 30 ms まで）。
        // 一時停止中の 1 ステップ実行も同じ道（ステップの数だけ）。
        const double runUntil = tuning.runUntil.load();
        const bool fast = !paused && (tuning.turbo.load() || runUntil >= 0.0);
        int stepBudget = paused ? tuning.stepRequests.exchange(0) : 0;
        if (scene.runGeneration() != runGen) {
            runGen = scene.runGeneration();
            simTotal = 0.0;
        }
        // 描画の補間は「1 パスのシミュレーション時間 ÷ 速さ」の実時間で描く。速送りでは
        // 前のパスで測った速さ（下の lastRate）を渡す。
        scene.setTimeScale(fast ? (std::max)(timeScale, lastRate) : timeScale);
        scene.setPaused(paused && stepBudget == 0);
        if (!paused && !fast) {
            accumulator += elapsed * timeScale;
            scaledWall += elapsed * timeScale;
        }

        // Reset の頼みは 2 つの口: ブラウザ / 窓の reset コマンド（tuning）と、制御器の
        // scene:reset（Scene::requestReset）。両方を下ろす（| は短絡しない）。
        const bool resetCmd = tuning.reset.exchange(false);
        if (resetCmd | scene.takeResetRequest()) {
            // 置き直しと、流体があれば系ごとの作り直し（Chrono を触る）。
            const bool resetOk = guarded("reset", [&] { scene.reset(); });
            simTotal = 0.0;  // the sim clock restarts with the scene
            stats.simTime.store(0.0);
            if (!resetOk) continue;
        }

        const auto t0 = std::chrono::steady_clock::now();
        int stepped = 0;
        bool stepOk = true;
        // 実時間より速い速さは、追いつく上限もその倍だけ広げる（間に合わなければ捨てる）。
        const int maxCatchUp = (std::max)(kMaxCatchUp, int(std::ceil(kMaxCatchUp * timeScale)));
        if (fast || stepBudget > 0) {
            // 最速 / 指定時刻まで / 1 ステップ実行: 実時間を見ずに回す。
            bool reached = false;
            while (stepOk) {
                if (stepBudget <= 0 && !fast) break;
                if (runUntil >= 0.0 && simTotal + stepDt * 0.5 > runUntil) {
                    reached = true;
                    break;
                }
                stepOk = guarded("physics step", [&] {
                    for (int i = 0; i < substeps; ++i) {
                        scene.stepPhysics(subDt);
                        const StepTimers t = physics.timers();
                        solverMs += t.solver * 1000.0;
                        collisionMs += t.collision * 1000.0;
                    }
                });
                if (!stepOk) break;
                simTotal += stepDt;
                scaledWall += stepDt;
                ++stepped;
                if (stepBudget > 0) --stepBudget;
                if (std::chrono::steady_clock::now() - t0 > std::chrono::milliseconds(30)) break;
            }
            if (stepBudget > 0) tuning.stepRequests.fetch_add(stepBudget);  // 残りは次のパスで
            if (reached) {
                tuning.runUntil.store(-1.0);
                tuning.paused.store(true);
                char buf[64];
                std::snprintf(buf, sizeof(buf), "t = %.3f s まで進めて一時停止しました", simTotal);
                scene.editor().setStatus(buf);
                LOGI("physics", "ran to t = %.3f s - paused", simTotal);
            }
            accumulator = 0.0;
        }
        while (!fast && stepOk && accumulator >= stepDt && stepped < maxCatchUp) {
            stepOk = guarded("physics step", [&] {
                for (int i = 0; i < substeps; ++i) {
                    scene.stepPhysics(subDt);
                    const StepTimers t = physics.timers();  // seconds
                    solverMs += t.solver * 1000.0;
                    collisionMs += t.collision * 1000.0;
                }
            });
            if (!stepOk) {
                dropped += accumulator;
                accumulator = 0.0;
                break;
            }
            accumulator -= stepDt;
            simTotal += stepDt;
            ++stepped;
        }
        if (accumulator >= stepDt) {
            dropped += accumulator;
            accumulator = 0.0;  // behind and out of catch-up budget
        }
        {
            // このパスの実時間あたりの進み（速送りの描画の補間に使う）。
            const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            if (fast && stepped > 0) lastRate = (std::min)(1e4, stepped * stepDt / (std::max)(wall, 1e-3));
        }
        // このパスの終わりの姿勢を描画の補間用に公開する（描画は前回と
        // 今回のパスの間を補間する = 物理 30 Hz でも 60 fps で滑らか）。
        if (stepped > 0) guarded("end of pass", [&] { scene.endPhysicsPass(); });
        else if (paused) guarded("paused pass", [&] { scene.pausedPhysicsPass(); });
        // ステップの無い周回（一時停止・スローモーションの合間）もキーとボタンを見る。
        if (stepped == 0) guarded("idle input", [&] { scene.runIdleInput(); });
        const auto t1 = std::chrono::steady_clock::now();

        if (stepped > 0) {
            stats.simTime.store(simTotal);
            busyMs += std::chrono::duration<double, std::milli>(t1 - t0).count() / stepped;
            updates += stepped;
        }

        // Publish averages twice a second.
        const double windowMs =
            std::chrono::duration<double, std::milli>(t1 - window).count();
        if (windowMs >= 500.0) {
            const double windowSec = windowMs / 1000.0;
            stats.physicsHz.store(updates / windowSec);
            stats.physicsMs.store(updates > 0 ? busyMs / updates : 0.0);
            stats.solverMs.store(updates > 0 ? solverMs / updates : 0.0);
            stats.collisionMs.store(updates > 0 ? collisionMs / updates : 0.0);
            // 実時間に対する速さ（時間の速さ込み）。間に合っていれば
            // timeScale と同じ値、遅れていればそれより小さい。
            double rt = (scaledWall - dropped) / windowSec;
            if (rt < 0.0) rt = 0.0;
            stats.realtime.store(tuning.paused.load() ? timeScale : rt);
            // Same thread that steps Chrono, so this read is safe.
            stats.asleep.store(static_cast<int>(physics.sleepingCount()));
            stats.bodies.store(static_cast<int>(physics.bodyCount()));
            window = t1;
            updates = 0;
            busyMs = 0.0;
            solverMs = 0.0;
            collisionMs = 0.0;
            scaledWall = 0.0;
            dropped = 0.0;
        }

        // Nothing to do until the next step is due; keep the thread from
        // spinning while still waking up promptly. 最速で回している間は眠らない（他のスレッドに
        // 譲るだけ）。
        if (fast) {
            std::this_thread::yield();
        } else if (accumulator < stepDt) {
            // 次のステップまでの実時間 = 足りないシミュレーション時間 ÷ 速さ。
            // スローモーションでも編集・Pause・速さの変更に素早く応じる
            // よう、1 回の眠りは 20 ms まで。
            double waitSec = (stepDt - accumulator) / timeScale;
            if (waitSec > 0.04) waitSec = 0.04;
            std::this_thread::sleep_for(std::chrono::duration<double>(
                waitSec > 0.002 ? waitSec * 0.5 : 0.0005));
        }
    }
}
