#pragma once

// ---- 車輪の剛体のソフトタイヤ（<body> の <softtire>）の係 ------------------------------
// 車両のソフトタイヤ（vehicle/SoftTire）を、ジョイントで組んだ車の「車輪の剛体」に付けて
// 解いて描く。見た目だけの物で、物理には力を返さない（document/EditorTypes.h の SoftTireDesc）。
//
//   PHYSICS（onPhysicsPassEnd）… 物理の 1 パスの終わりに、車輪の剛体の姿勢（中心と車軸）と
//       路面（地面の面）、force を書いたタイヤは制御器の変数 var:<force>.x/.y/.z（路面が
//       タイヤに掛けている力）から接地面のずれ（横の力 ÷ lateral・前後の力 ÷ longitudinal、
//       横は幅の 25 %・前後は半径の 15 % で頭打ち）を取り、前に渡したときからの区間を解く
//       仕事をワーカーへ渡す。
//       前の仕事が終わっていないタイヤは飛ばし、次に経過をまとめて渡す（物理を待たせない）。
//   ワーカー … 区間の姿勢を補間しながら SoftTire::step を細かく回す（路面が 1 刻みに進む
//       距離 3 cm・車輪の回転 10° 以下、最低 1000 Hz）。結果は「車軸の枠」（車軸 + 路面の
//       法線で組む、車輪の回転を含まない向き）での粒子の位置にして置き場へ。接地面は
//       この枠でいつも下にあるので、描画は最新の結果を描く車輪の姿勢へ置くだけでよい
//       （タイヤは一様な色なので、粒子が車輪と一緒に回る位置まで合わせなくてよい）。
//   RENDER（onRender）… 描く車輪の姿勢（補間した姿勢）に結果を置いて変形メッシュを組む
//       （Renderer::addSoftShape）。結果がまだ無いときは静止形状。
//
// エディタでも解く（onEditorStep。置いた姿勢 = 静止荷重で潰れた形を見せる。路面の力は読まず、
// 姿勢が変わらないまま 0.5 s 解いたタイヤはもう渡さない）。シミュレートの開始・Reset（世代）・
// モードの切り替えで静止形状からやり直す。

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "document/EditorTypes.h"
#include "scene/SceneComponent.h"
#include "vehicle/SoftTire.h"

class ControlComponent;

class SoftTireComponent : public SceneComponent {
public:
    explicit SoftTireComponent(ControlComponent* control) : control_(control) {}
    ~SoftTireComponent() override;

    void onEditorStep(Scene& scene, double dt) override;
    void onPhysicsPassEnd(Scene& scene) override;
    void onObjectsCleared(Scene& scene) override;
    void onRender(Scene& scene) override;

    // 計測値（/stats の softtire。タイヤごとの名前・接地した粒子の数・垂直の力・接線の力・
    // 接地面のずれ = 車軸の向き（横）と前後、m）。どのスレッドからでも。
    nlohmann::json statsJson();

private:
    using Vec3 = wizengine::vehicle::Vec3;
    using Quat = wizengine::vehicle::Quat;
    struct Sample {
        Vec3 center;
        Quat rot;    // タイヤの向き（X = 車軸）
        double time = 0.0;
    };
    // 物理スレッドが持つタイヤ 1 本（sim と job はワーカーも触る: busy の間はワーカーだけ）。
    struct Item {
        std::size_t object = 0;
        std::string name;
        wizengine::editor::SoftTireDesc desc;
        std::unique_ptr<wizengine::vehicle::SoftTire> sim;
        bool haveLast = false;
        Sample last;
        bool atRest = true;
        double stillTime = 0.0;   // エディタで姿勢が変わらないまま解いた時間 (s)
        // 渡した仕事
        Sample from, to;
        bool grounded = false;
        Vec3 groundPoint, groundNormal{0.0, 1.0, 0.0};
        bool haveShift = false;
        Vec3 shift;   // 接地面のずれ（ワールド、m）= 路面の力 ÷ 横・前後の剛性
        std::uint64_t epoch = 0;
    };
    // 結果（mutex_ の下。RENDER が読む）。offsets は車軸の枠での粒子の位置（3 個で 1 粒子）。
    struct Result {
        std::vector<float> offsets;
        std::uint64_t epoch = 0;
        std::string name;
        int contacts = 0;
        double normal = 0.0, tangential = 0.0;   // N
        double shiftLat = 0.0, shiftLong = 0.0;  // 接地面のずれ（m、車軸の向き・前後）
    };
    // 描画スレッドが持つタイヤ 1 本。
    struct Draw {
        std::string key;   // 形（頂点の並び）が同じか
        std::size_t slot = std::size_t(-1);
        std::shared_ptr<const wizengine::vehicle::SoftTireTopology> topology;
        wizengine::editor::Color3 color;
        wizengine::editor::MaterialDesc material;
    };

    void sync(Scene& scene);
    // 仕事をワーカーへ渡す（simulating = 路面の力を読む・止まっていても解き続ける）。
    void schedule(Scene& scene, double now, bool simulating);
    void resetAll();
    void waitIdle();
    void startWorkers(std::size_t count);
    void stopWorkers();
    void workerLoop();
    void release(Scene& scene, Draw& d);

    ControlComponent* control_;

    // ---- PHYSICS ----
    std::vector<Item> items_;
    std::uint64_t physGen_ = ~std::uint64_t(0);
    bool lastEditor_ = false;     // 前に呼ばれたのがエディタか（モードが変わったらやり直す）
    double editorClock_ = 0.0;    // エディタでの時計 (s)

    // ---- ワーカー ----
    std::vector<std::thread> workers_;
    std::mutex mutex_;                     // 下の全部
    std::condition_variable wake_, idle_;
    std::deque<std::size_t> queue_;
    std::vector<char> busy_;
    bool stop_ = false;
    std::map<std::size_t, Result> results_;   // キーはオブジェクト番号
    std::uint64_t epoch_ = 1;              // やり直すたびに進む（古い仕事の結果を捨てる）

    // ---- RENDER ----
    std::map<std::size_t, Draw> draws_;    // キーはオブジェクト番号
    std::uint64_t objectsEpoch_ = ~std::uint64_t(0);
    std::vector<float> rest_, verts_, normals_, world_;
};
