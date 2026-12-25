#pragma once

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "vehicle/Powertrain.h"
#include "vehicle/SoftTire.h"
#include "vehicle/VehicleMath.h"
#include "vehicle/VehicleTypes.h"
#include "vehicle/WheelController.h"

// 1 つの物の車輪一式（NWH の VehicleController に相当）。車体の状態を受け取り、
// パワートレインを N ティック回し、車輪ごとの WheelController から「車体へ
// 掛ける力の一覧」を作る。車輪は何本でもよく（<wheel>）、駆動系（<powertrain>）は
// 無くてもよい（無ければ車輪は転がるだけ = トレーラー・台車）。Chrono を知らないので、単体で回してテストできる
// （tests/vehicle/vehicle_test.cpp）。
//
// 1 ステップの流れ:
//   1. 入力の追従（舵・ペダルの速さ制限）
//   2. 変速と方向の判断（Powertrain::updateShifting）
//   3. 各輪の接地・サス力（WheelController::updateContact）、アンチロールバー
//   4. パワートレイン N ティック: 駆動トルク → 車輪の ω を積分 → ブレーキ・
//      転がり抵抗のクランプ → タイヤ力の更新（反作用は次のティックへ）
//   5. 各輪の力を平均して、サス力（取り付け点）とタイヤ力（接地点）を出す
//   6. 空気抵抗（重心）
namespace wizengine {
namespace vehicle {

struct ForceAtPoint {
    Vec3 force;   // N、ワールド
    Vec3 point;   // 作用点、ワールド
};

// 見た目用の車輪の姿勢（ワールド）。
struct WheelPose {
    Vec3 center;
    Quat rotation;
    double radius = 0.3;
    double width = 0.2;
};

// 見た目用の車輪の姿勢（車体ローカル）。描画側は「描いている車体の姿勢」に
// これを重ねるので、物理スナップショットとの 1 ステップのずれが出ない。
//   中心 = attach - (0, drop, 0)、回転 = Ry(steer) * Rx(-spin)
struct WheelLocalPose {
    Vec3 attach;             // 取り付け点（車体ローカル）
    double drop = 0.0;       // 取り付け点から車輪中心までの下がり（m）
    double steerRad = 0.0;
    double spinAngle = 0.0;  // rad、前へ転がるほど増える
    double radius = 0.3;
    double width = 0.2;
    // ソフトタイヤ（<tire soft>）: 径方向の潰れと、変形メッシュの粒子位置
    // （ワールド、3 個で 1 粒子、並びは SoftTire::topology）。走らせていない
    // とき（設計値からの姿勢）は null で、描画側が静止形状を組む。
    double deflection = 0.0;
    std::shared_ptr<const std::vector<float>> softMesh;
    double softRadius = 0.0;  // 粒子の当たり半径（表面の押し出し量）
};

class VehicleModel {
public:
    explicit VehicleModel(const VehicleDesc& desc);

    // 生成時の診断。呼び出し側（VehicleComponent）がログへ出す。
    const std::vector<std::string>& diagnostics() const { return diagnostics_; }

    void reset();
    void setInput(const VehicleInput& input) { target_ = input; }
    // 空気（シーン全体の <option density wind>）。空気抵抗は <vehicle drag> の CdA で
    // 0.5 ρ CdA |u| u、u = 車体の速度 − 風。シーンの密度が 0（空気抵抗なし）なら
    // 呼び出し側が従来の値（1.225 kg/m³・無風）を渡す = 古い文書の走りは変わらない。
    void setAir(double density, const Vec3& wind) {
        airDensity_ = density;
        wind_ = wind;
    }
    const VehicleInput& input() const { return target_; }

    // 物理 1 ステップ。返す力は「この dt のあいだ掛け続ける力」。
    const std::vector<ForceAtPoint>& step(const ChassisState& chassis, double dt,
                                          const GroundQuery& ground);

    const VehicleTelemetry& telemetry() const { return telemetry_; }
    const VehicleDesc& desc() const { return desc_; }
    std::size_t wheelCount() const { return wheels_.size(); }
    std::vector<WheelPose> wheelPoses(const ChassisState& chassis) const;
    std::vector<WheelLocalPose> wheelLocalPoses() const;
    // 同じ中身を out へ詰め直す（前の中身は捨てる。毎ステップ呼ぶ側が入れ物を使い回す）。
    void wheelLocalPoses(std::vector<WheelLocalPose>& out) const;
    // 設計値だけから（走らせる前・エディタ中の表示用）。静的な沈み込みを
    // 車体質量から見積もって drop に入れる。
    static std::vector<WheelLocalPose> designWheelPoses(const VehicleDesc& desc,
                                                        double chassisMass);

private:
    struct Wheel {
        WheelController controller;
        WheelSpec spec;
        double omega = 0.0;
        double brakeTorque = 0.0;
        double driveTorque = 0.0;
        // ソフトタイヤの変形メッシュ（<tire soft> のときだけ）。見た目専用で、
        // 車体へ力は返さない（物理は controller の径方向ばね）。
        std::unique_ptr<SoftTire> soft;
    };
    // 車輪のワールド姿勢（中心と回転。X = 車軸）。wheelPoses と SoftTire が使う。
    static Quat wheelRotation(const Quat& chassis, const WheelController& w);

    // この車輪の舵角（rad）。アッカーマンは舵を切らない一番後ろの車輪までの距離から。
    double wheelSteer(const WheelDesc& wheel) const;

    VehicleDesc desc_;
    double airDensity_ = 1.225;  // kg/m³（setAir）
    Vec3 wind_;                  // m/s（setAir）
    Powertrain powertrain_;
    std::vector<Wheel> wheels_;  // desc_.wheels と同じ並び
    std::vector<std::pair<int, int>> antiRolls_;  // desc_.antiRolls の車輪の番号
    std::vector<std::string> diagnostics_;
    VehicleInput target_;
    VehicleInput smoothed_;
    double wheelbase_ = 2.6;
    double rearMost_ = 0.0;  // 舵を切らない一番後ろの車輪の前向きの距離
    double speed_ = 0.0;    // 前向き速度（舵角の絞りに使う）
    double tcsCut_ = 0.0;   // トラクションコントロールが絞っている割合 0..1
    std::vector<ForceAtPoint> forces_;
    VehicleTelemetry telemetry_;
    std::vector<double> scratchOmega_;
    std::vector<double> scratchTorque_;
};

}  // namespace vehicle
}  // namespace wizengine
