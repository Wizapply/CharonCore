#pragma once
// 物理のスレッドの本体（壁時計駆動の固定タイムステップ）。本体の main と、Android / PC の
// XR ビューア（xrviewer/）が同じループを回す。中身は以前 main.cpp に直書きしていたもの。
//
// 経過した実時間（時間の速さを掛けた分）を積み、dt ごとに Scene::stepPhysics を回す。
// 追いつけない分は kMaxCatchUp で打ち切って捨てる（その間はスローモーション、/stats の
// realtime に出る）。編集操作（applyPendingEdits）・エディタの更新・Reset・パスの終わり
// （endPhysicsPass）もこのスレッド = Chrono を触るのはこのスレッドだけ、の約束を守る。
// Chrono の例外は捕まえて、通算 3 回で物理を止める（CLAUDE.md の「物理スレッドは例外を
// 捕まえる」）。
#include <atomic>
#include <functional>

#include "core/CpuAffinity.h"

class Scene;
class PhysicsWorld;
struct PhysicsTuning;
struct PerfStats;

struct PhysicsLoopContext {
    Scene& scene;
    PhysicsWorld& physics;
    PhysicsTuning& tuning;
    PerfStats& stats;
    // false を返したらループを抜ける（呼び手の終了の合図）。
    std::function<bool()> running;
    // false の間は物理を進めない（視聴者のいない web モード）。null = 常に動く。
    std::atomic<bool>* active = nullptr;
    // 物理のスレッドと Chrono::Multicore の OpenMP のワーカーを置くコア（空 = 固定しない）と
    // ワーカーの数（0 = コアの数）。
    wizengine::CoreSet physicsCores;
    int physicsThreads = 0;
};

// 呼び手が用意したスレッドで回す（戻るのは running() が false になったとき）。
void runPhysicsLoop(const PhysicsLoopContext& ctx);
