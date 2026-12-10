#pragma once

// ---- 布（<worldbody> の <cloth>）の係 -------------------------------------------
// カーテン・旗のような「一辺を留めて垂らす布」を動かして描く。見た目だけの物で、
// シーンの剛体とは力をやり取りしない（document/ClothTypes.h）。
//
//   PHYSICS（onPhysicsStep）… 布ごとに、付け先（body）の留めた点の加速度から「実効重力」
//       （布のローカルで見た 重力 − 付け先の加速度）を作り、布を解く仕事をワーカーへ渡す。
//       主の物理の積分は待たない: 布 1 枚は Chrono の系 1 つ（physics/ClothSim）で、
//       ワーカースレッドが主の DoStepDynamics と並行に解く。前の仕事が終わっていない布は
//       そのステップを飛ばし、次に渡すとき経過した時間をまとめて進める（陰解法なので
//       刻みが伸びても解ける。主の物理を遅くしない方を選ぶ）。
//   ワーカー … 仕事（布の番号）を取り、ClothSim::step を回し、節点の位置を結果の置き場
//       （mutex_ の下）へ「前回 / 今回」として積む。
//   RENDER（onRender）… 結果を描くフレームのシミュレーション時刻で補間し、解く格子より
//       細かい描画の格子（Catmull-Rom で滑らかに + 見た目だけのひだ）を組んで、付け先の
//       描くフレームの姿勢でワールドへ置く（Renderer::addSoftShape の変形メッシュ）。
//       留めた辺は付け先の姿勢そのものなので、付け先から遅れない。
//
// エディタ中は静止形状（平らに垂れた形）。シミュレートの開始・Reset（世代）で静止形状へ戻す。

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include <Eigen/Core>
#include <nlohmann/json.hpp>

#include "core/Vec3d.h"
#include "document/ClothTypes.h"
#include "scene/SceneComponent.h"

namespace wizengine {
namespace physics {
class ClothSim;
}
}  // namespace wizengine

class ClothComponent : public SceneComponent {
public:
    ClothComponent();
    ~ClothComponent() override;

    void onPhysicsStep(Scene& scene, double dt) override;
    void onEditorStep(Scene& scene, double dt) override;
    void onRender(Scene& scene) override;

    // 計測値（/stats の cloth。枚数・解いた回数・1 回の時間・飛ばした回数・壊れて戻した回数・
    // 静止形状からのずれの最大）。
    nlohmann::json statsJson() const;

private:
    // 物理スレッドが持つ布 1 枚（sim はワーカーも触る: busy の間はワーカーだけ）。
    struct Item {
        wizengine::editor::ClothDesc desc;
        std::unique_ptr<wizengine::physics::ClothSim> sim;
        double simTime = 0.0;      // 布の状態が対応するシミュレーション時刻
        bool haveVelocity = false; // lastVelocity が有効か
        Eigen::Vector3d lastVelocity{0.0, 0.0, 0.0};  // 前に仕事を渡したときの、留めた点の速度（ワールド）
        bool atRest = true;        // 静止形状のままか（エディタで戻し直さないため）
        // 渡した仕事（busy の間はワーカーが読む）
        double jobDt = 0.0;
        wizengine::Vec3d jobGravity;
        double jobDisturbance = 0.0;  // 付け先の加速度の大きさ（刻みの細かさを決める）
        double jobTime = 0.0;
        std::uint64_t jobEpoch = 0;
    };
    // 結果の置き場（mutex_ の下。RENDER が読む）。
    struct Result {
        std::vector<wizengine::Vec3d> prev, cur;  // 節点の位置（布のローカル）
        double tPrev = 0.0, tCur = 0.0;
        bool hasPrev = false, hasCur = false;
    };
    // 描画スレッドが持つ布 1 枚。
    struct Draw {
        wizengine::editor::ClothDesc desc;
        std::size_t slot = std::size_t(-1);
        int rx = 0, ry = 0;                    // 描画の格子の分割
        std::vector<wizengine::Vec3d> nodes;   // 補間した節点（作業用）
        std::vector<float> pos, nrm;           // 送る頂点
        std::vector<double> base;              // ひだを足す前の点（作業用）
    };

    void syncPhysics(Scene& scene);
    void resetAll(double simTime);
    void waitIdle();
    void startWorkers(std::size_t count);
    void stopWorkers();
    void workerLoop();
    void buildDraw(Scene& scene, Draw& d);
    void updateDraw(Scene& scene, std::size_t index, Draw& d);

    // ---- PHYSICS ----
    std::vector<Item> items_;
    std::uint64_t physVersion_ = ~std::uint64_t(0);
    std::uint64_t physGen_ = ~std::uint64_t(0);
    bool warnedUnavailable_ = false;

    // ---- ワーカー ----
    std::vector<std::thread> workers_;
    mutable std::mutex mutex_;             // 下の全部と Result
    std::condition_variable wake_;         // 仕事が来た / 止める
    std::condition_variable idle_;         // 仕事が 1 つ終わった
    std::deque<std::size_t> queue_;        // 解く布の番号
    std::vector<char> busy_;               // 布ごと: 仕事を渡してまだ終わっていない
    bool stop_ = false;
    std::vector<Result> results_;
    std::uint64_t resultVersion_ = ~std::uint64_t(0);  // results_ を作ったときの clothVersion
    std::uint64_t epoch_ = 0;              // 戻す（reset）たびに進む: 古い仕事の結果を捨てる

    // ---- 計測（atomic）----
    std::atomic<std::uint64_t> statSteps_{0};
    std::atomic<std::uint64_t> statSkipped_{0};
    std::atomic<std::uint64_t> statFailed_{0};
    std::atomic<double> statStepMs_{0.0};
    std::atomic<int> statCount_{0};
    std::atomic<int> statSubsteps_{1};
    std::atomic<double> statSway_{0.0};   // 静止形状からのずれの最大 (m、最近の値)

    // ---- RENDER ----
    std::vector<Draw> draws_;
    std::uint64_t renderVersion_ = ~std::uint64_t(0);
};
