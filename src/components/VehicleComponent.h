#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <vector>

#include <nlohmann/json.hpp>

#include "document/EditorTypes.h"
#include "scene/SceneComponent.h"
#include "vehicle/VehicleModel.h"

// 車輪の部品（<wheel> / <powertrain>。BodyDesc::hasVehicle = 車輪のある物）を走らせる
// SceneComponent。
//
//   onCommand     (INPUT)   … "drive" {throttle, brake, steer, handbrake} を
//                             atomic に置く。どのカメラのページからでも可
//                             （運転はシーンの書き換えではない）。
//   onPhysicsStep (PHYSICS) … シミュレート中、車両ごとの VehicleModel を回して
//                             車体（Chrono のボディ）へサス力・タイヤ力・
//                             空気抵抗を「点に掛かる力」として積む。車輪の
//                             ローカル姿勢を描画用のスナップショットへ書く。
//   onEditorStep  (PHYSICS) … 実行状態を捨て、設計値から車輪の置き場を出す
//                             （静的な沈み込みぶん下げた「止まっている車」）。
//   （描画は PrefabComponent: 車輪と車体の飾りはプレハブの部品として描く。
//     ここは車輪の姿勢を wheelLocalPoses で渡すだけ）
//
// 車輪は Chrono の剛体ではない（レイキャスト式）。レイは地面の面・テレイン・シーンの
// 剛体（箱・球・プレハブの collide 部品）に当たる。運転の入力は駆動系（<powertrain>）の
// ある物が全部同じに受ける（無い物は制御器の vehicle:<名前>.* だけ）。
//
// ロック: visMutex_ は葉のロック（この中で他のロックを取らない）。RENDER
// スレッドは objectsMutex_ を持ったまま取り、PHYSICS スレッドは何も持たずに
// 取るので順序の問題は無い。
class VehicleComponent : public SceneComponent {
public:
    VehicleComponent();

    bool onCommand(Scene& scene, std::size_t camIndex,
                   const nlohmann::json& msg) override;
    void onPhysicsStep(Scene& scene, double dt) override;
    void onEditorStep(Scene& scene, double dt) override;
    void onObjectsCleared(Scene& scene) override;
    void onPhysicsPassEnd(Scene& scene) override;

    // RENDER スレッド用: そのオブジェクトの車輪の車体ローカル姿勢。無ければ
    // false。PrefabComponent がソケット付きの部品（タイヤ）をこれに重ねる。
    // alpha は Scene::renderAlpha（0〜1 = 前回 → 今回の物理パスの間を車体と
    // 同じ割合で補間、負 = 物理スレッドが最後に渡したものをそのまま）。
    bool wheelLocalPoses(std::size_t objectIndex,
                         std::vector<wizengine::vehicle::WheelLocalPose>& out,
                         double alpha = -1.0);

    // /stats 用の計測値（最初の車両ぶん）。どのスレッドから読んでもよい。
    struct Snapshot {
        bool present = false;
        int count = 0;
        double rpm = 0.0;
        int gear = 0;
        double speed = 0.0;   // m/s、前向きが +
        double clutch = 0.0;
    };
    Snapshot snapshot() const;

    // ---- 制御器から（PHYSICS スレッド専用。ControlComponent が使う）--------
    // このステップの運転入力を上書きする。mask は kDrive* の論理和で、立てた
    // 項目だけブラウザの入力（WASD・パッド）を置き換える。ControlComponent は
    // 車両より先に登録されていて毎ステップ書き、ここは使ったら消す。
    static constexpr int kDriveThrottle = 1, kDriveBrake = 2, kDriveSteer = 4,
                         kDriveHandbrake = 8;
    void setControlDrive(std::size_t objectIndex, int mask,
                         const wizengine::vehicle::VehicleInput& input);
    // 直前のステップの計測値（無ければ false）。
    bool telemetry(std::size_t objectIndex, wizengine::vehicle::VehicleTelemetry& out) const;
    // ブラウザ・ゲームパッド・窓のキーの運転の入力（drive コマンドの最後の値）。
    // 制御器のセンサ drive:<量> が読む（どのスレッドからでも）。
    struct DriveInput {
        double throttle = 0.0, brake = 0.0, steer = 0.0, handbrake = 0.0;
    };
    DriveInput driveInput() const {
        return DriveInput{throttle_.load(), brake_.load(), steer_.load(), handbrake_.load()};
    }

private:
    struct ControlDrive {
        int mask = 0;
        wizengine::vehicle::VehicleInput input;
    };
    std::map<std::size_t, ControlDrive> controlDrive_;  // PHYSICS 専用

    // ブラウザからの目標値（INPUT → PHYSICS）。
    std::atomic<double> throttle_{0.0};
    std::atomic<double> brake_{0.0};
    std::atomic<double> steer_{0.0};
    std::atomic<double> handbrake_{0.0};

    // 実行状態（PHYSICS スレッド専用）。キーはオブジェクト番号。
    std::map<std::size_t, std::unique_ptr<wizengine::vehicle::VehicleModel>> models_;
    // 診断: 車体が何かに接触していたら 1 秒に 1 回ログに出す（階段で跳ねる、
    // などの切り分け用。レイキャストの車輪は接触しないので、出るなら車体）。
    unsigned contactCheck_ = 0;
    // 車輪のレイを当てるプレハブの collide 部品（階段の段など）。
    // EditorState::prefabAssets のコピーで、prefabVersion が変わったときだけ
    // 取り直す（毎ステップのロックを避ける。イベントの graphVersion と同じ流儀）。
    std::vector<wizengine::editor::PrefabDesc> prefabs_;
    std::uint64_t prefabVersion_ = ~std::uint64_t(0);
    // 取り込んだ車両の設計値の版（EditorState::vehicleVersion）。変わって
    // いたら車両モデルを作り直す = 編集がシミュレート中にもすぐ効く（走行
    // 状態は一度リセットされる）。
    std::uint64_t vehicleVersion_ = ~std::uint64_t(0);
    // 車輪のレイを当てる相手（剛体と、そのプレハブの collide 部品）。車両 1 台の
    // VehicleModel::step の直前に 1 回集め、その step の中のレイ全部が使い回す
    // （レイ 1 本ごとに全オブジェクトの姿勢を引き直さない）。desc / prefab は
    // オブジェクト一覧と prefabs_ の中を指すので、**集めたその step の間だけ有効**
    // （ステップをまたいで使わない。毎回 clear して集め直す）。PHYSICS 専用。
    struct RayTarget {
        const wizengine::editor::BodyDesc* desc = nullptr;
        const wizengine::editor::PrefabDesc* prefab = nullptr;  // 無ければ null
        wizengine::vehicle::Vec3 center;
        wizengine::vehicle::Quat rot;
    };
    std::vector<RayTarget> rayTargets_;
    // 描画へ渡す車輪の写しの下書き（PHYSICS 専用）。毎ステップ visuals_ と swap して
    // 入れ物を使い回す。visKeys_ はそのステップで書いた番号（昇順）。
    std::map<std::size_t, std::vector<wizengine::vehicle::WheelLocalPose>> visBuild_;
    std::vector<std::size_t> visKeys_;

    // 車輪の見た目（PHYSICS → RENDER）。キーはオブジェクト番号。
    std::mutex visMutex_;
    std::map<std::size_t, std::vector<wizengine::vehicle::WheelLocalPose>> visuals_;
    // 描画の補間用: 物理パスの終わりの visuals_（onPhysicsPassEnd で回す）。
    // Scene の姿勢フレームと同じ区切りなので、同じ alpha で補間すれば車体と
    // 車輪が揃う。visMutex_ の下。
    std::map<std::size_t, std::vector<wizengine::vehicle::WheelLocalPose>> visPrev_;
    std::map<std::size_t, std::vector<wizengine::vehicle::WheelLocalPose>> visCur_;


    // 計測値（PHYSICS → HTTP）。
    std::atomic<int> count_{0};
    std::atomic<double> rpm_{0.0};
    std::atomic<int> gear_{0};
    std::atomic<double> speed_{0.0};
    std::atomic<double> clutch_{0.0};
};
