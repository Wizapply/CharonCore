#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <vector>

#include <math/vec3.h>
#include <nlohmann/json.hpp>

#include "document/EditorTypes.h"
#include "scene/SceneComponent.h"
#include "softcar/SoftCarMesh.h"
#include "softcar/SoftCarSolver.h"
#include "softcar/SoftCarStructure.h"
#include "softcar/SoftCarTypes.h"

// ソフトボディ車（BodyDesc::hasSoftCar のオブジェクト = BeamNG 風のノード＆ビームの車）。
//
//   onCommand     (INPUT)   … "drive" {throttle, brake, steer, handbrake} を atomic に
//                             置く。**消費しない**（false を返す）= VehicleComponent の
//                             剛体の車両も同じ入力で走る。
//   onPhysicsStep (PHYSICS) … シミュレート中、車ごとの softcar::Solver を回す（物理
//                             1 ステップを 2000 Hz 以上のサブステップに割る）。ノードが
//                             当たるのは地面の面・テレイン・シーンの剛体（箱・球・
//                             プレハブの collide 部品）で、動く剛体には接触の力積を
//                             逆向きに返す（applyForceAtPoint + 力の対 = 押せばずれる、
//                             ぶつければ飛ぶ）。最後に Chrono 側の代理のボディ（geom の
//                             無い固定のフレーム）を車体のノードに当てはめた姿勢へ置き
//                             直す = カメラの追従（イベントの cameraLookAt など）・
//                             制御器の body:<名前>.x・選択がそのまま効く。
//                             シミュレートの開始・Reset（runGeneration）・設計値の変更で
//                             設計の姿勢から作り直す（へこみも直る）。
//   onEditorStep  (PHYSICS) … 実行状態を捨てる（エディタは設計の姿勢を描く）。
//   onRender      (RENDER)  … 見た目のメッシュ（softcar/SoftCarMesh = BeamNG の flexbody。
//                             網より細かい車の形で、頂点は網のノードに結び付けてある =
//                             へこめば一緒にへこむ）を、群（塗装・ガラス・樹脂・前照灯・
//                             尾灯・タイヤ・ホイール）ごとの変形メッシュ（Renderer::
//                             addSoftShape、滑らかな法線）で描く。シミュレート中は物理パスの間を補間したノードの位置、
//                             エディタは設計の網を代理の姿勢へ置いたもの。<softcar
//                             beams="true"> ならビームの線（無傷 = 灰、へこんだ = 橙）を
//                             エディタカメラのビューに重ねる。
//
// ロック: visMutex_ は葉のロック（VehicleComponent と同じ約束）。
class SoftCarComponent : public SceneComponent {
public:
    bool onCommand(Scene& scene, std::size_t camIndex, const nlohmann::json& msg) override;
    void onPhysicsStep(Scene& scene, double dt) override;
    void onEditorStep(Scene& scene, double dt) override;
    void onObjectsCleared(Scene& scene) override;
    void onPhysicsPassEnd(Scene& scene) override;
    void onRender(Scene& scene) override;

    // /stats 用（最初の車ぶん）。どのスレッドから読んでもよい。
    struct Snapshot {
        bool present = false;
        int count = 0;
        double rpm = 0.0;
        int gear = 0;
        double speed = 0.0;
        double clutch = 0.0;
        double damage = 0.0;
        int broken = 0;
        int deformed = 0;
        int wheels = 0;
        int nodes = 0;
        int beams = 0;
        int rate = 0;
        double ms = 0.0;  // 物理 1 ステップあたりの計算時間（全車の合計）
    };
    Snapshot snapshot() const;

private:
    struct Car {
        std::unique_ptr<wizengine::softcar::Solver> solver;
        wizengine::softcar::SoftCarDesc desc;
        std::uint64_t generation = 0;
        std::uint64_t serial = 0;  // 作り直すたびに進む（描画の補間の切れ目）
        bool loggedDiag = false;
    };
    // 描画へ渡す 1 台ぶんの写し（ノードのワールド位置と、ビームの状態）。
    struct VisFrame {
        std::uint64_t generation = 0;  // 作ったときの Scene::runGeneration
        std::uint64_t serial = 0;      // 作ったときの Car::serial
        std::shared_ptr<const wizengine::softcar::Structure> structure;
        std::vector<float> nodes;          // 3 個で 1 ノード
        std::vector<std::uint8_t> beams;   // 0 = 無傷、1 = へこんだ、2 = 切れた
    };
    // RENDER スレッドの描画スロット。
    struct Draw {
        // 見た目のメッシュの群ごとの描画スロット（parts と同じ並び）。
        std::vector<std::size_t> slots;
        std::size_t paintSlot = std::size_t(-1);  // 塗装の群のスロット（色を毎回見る）
        std::size_t glassSlot = std::size_t(-1), tireSlot = std::size_t(-1);
        bool colorsApplied = false;
        std::size_t lineOk = std::size_t(-1), lineBent = std::size_t(-1);
        bool linesShown = false;
        std::shared_ptr<const wizengine::softcar::Structure> structure;
        std::shared_ptr<const wizengine::softcar::CarMesh> mesh;
        wizengine::softcar::SoftCarDesc desc;
        float color[3] = {-1.0f, -1.0f, -1.0f};
        wizengine::editor::MaterialDesc material;
    };

    void releaseDraw(Scene& scene, Draw& d);

    // ---- INPUT → PHYSICS ----
    std::atomic<double> throttle_{0.0};
    std::atomic<double> brake_{0.0};
    std::atomic<double> steer_{0.0};
    std::atomic<double> handbrake_{0.0};

    // ---- PHYSICS 専用 ----
    std::map<std::size_t, Car> cars_;
    std::uint64_t buildSerial_ = 0;
    std::vector<wizengine::editor::PrefabDesc> prefabs_;
    std::uint64_t prefabVersion_ = ~std::uint64_t(0);

    // ---- PHYSICS → RENDER（visMutex_ の下）----
    std::mutex visMutex_;
    std::map<std::size_t, VisFrame> visuals_;  // 物理スレッドが最後に書いたもの
    std::map<std::size_t, VisFrame> visPrev_, visCur_;  // 物理パスの区切りの前回 / 今回

    // ---- RENDER 専用 ----
    std::map<std::size_t, Draw> draws_;
    std::uint64_t objectsEpoch_ = 0;  // Scene::objectsEpoch（変わったら draws_ を全部捨てる）
    std::vector<float> pos_, nrm_, nodes_;
    std::vector<filament::math::float3> lines_;
    std::vector<std::size_t> freeLineSets_;  // 預けてある細線セット（灰と橙の組で積む）

    // ---- 計測値（PHYSICS → HTTP）----
    std::atomic<int> count_{0};
    std::atomic<double> rpm_{0.0}, speed_{0.0}, clutch_{0.0}, damage_{0.0}, ms_{0.0};
    std::atomic<int> gear_{0}, broken_{0}, deformed_{0}, wheels_{0}, nodesN_{0}, beamsN_{0},
        rate_{0};
};
