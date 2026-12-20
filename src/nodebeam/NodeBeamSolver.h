#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "nodebeam/NodeBeamTypes.h"
#include "vehicle/Powertrain.h"
#include "vehicle/VehicleTypes.h"

// ノード＆ビーム構造を積分するソルバ（BeamNG の物理と同じ考え方の最小版）。
// 網の形は資産（NodeBeamDesc）が決める = このソルバは何の形かを知らない。
//
// ---- 1 サブステップ（既定 2000 Hz。物理 1 ステップを等分する）--------------------
//   1. 力: 重力・ビーム（ばね + ダンパ、Bounded は範囲の外だけ）・空気抵抗・
//      車輪の駆動 / 制動トルク（トレッドのノードへ接線方向の力、反トルクは
//      車体のノード全体へ剛体を回す形で返す = 加速でしゃがみ、制動で沈む）。
//   2. 半陰的オイラー（v += F/m dt、x += v dt）。陽解法なので刻みは網の硬さで
//      決まる: init が網の最大固有値（べき乗法）から安定な刻みを見積もり、desc.rate より
//      細かくする必要があれば自動で上げる（上限 6000 Hz）。
//   3. 塑性と破断: ひずみが deform を超えたら自然長をその分だけ動かす（へこみが
//      残る）。元の自然長から strength を超えて伸びたビームはちぎれる。
//   4. 接触（速度の段階。位置を進める前）: 当たり形状（地面の面・箱・球・テレイン）へ
//      めり込む向きの法線速度を消し（めり込んでいれば Baumgarte で外へ戻る速度を足す）、
//      その速度変化 × 摩擦係数を上限に接線速度を止める（速度レベルのクーロン摩擦 =
//      止まっている車は坂でも滑らない）。動く形状（tag >= 0）には同じ力積を逆向きに
//      返す（reactions = Chrono の剛体を押す）。質量のある形とは換算質量で分け合う。
//
// 駆動系（資産の <powertrain> = エンジン・クラッチ・変速機・デフ）は vehicle::Powertrain を
// そのまま使う（無ければ車輪は転がるだけで、制動だけ効く）。車輪の角速度はトレッドの
// ノードの速度から測る（剛体の車輪は無い）。
namespace wizengine {
namespace nodebeam {

// ノードが当たる形（ワールド座標）。component が物理 1 ステップに 1 回、構造の
// 近くの物だけを渡す。動く形はサブステップの間、速度で平行移動させて見る。
struct Collider {
    enum class Type : std::uint8_t { Plane, Box, Sphere };
    Type type = Type::Plane;
    Vec3 center;          // Plane: 面上の点
    Quat rot;             // Box
    Vec3 normal{0.0, 1.0, 0.0};  // Plane
    // Plane の広さ（面のローカル X / Z の半寸法 m。軸は rot の X / Z）。0 = 無限。
    // 物理の床は有限の箱なので、その外では車も落ちる。
    double extent = 0.0;
    Vec3 half{0.5, 0.5, 0.5};    // Box: 半寸法
    double radius = 0.5;         // Sphere
    Vec3 velocity;               // 形の速度（並進）
    Vec3 angularVelocity;        // 形の角速度（表面の速度 = v + ω × r）
    double friction = 0.8;
    int tag = -1;                // >= 0 = 反作用を返す相手（component の番号）
    // 動く形の質量 (kg)。0 = 動かない（固定・地面）。> 0 なら、物理 1 ステップの
    // サブステップの間も受けた力積で形の速度を上げ、その速度で位置を進める。
    // これが無いと、ステップの間は形が「無限に重い壁」になってノードの運動量を
    // 全部受け取り、軽い箱が車より速く飛んでいく（実機の見本で 20 kg の箱が 100 m 超）。
    double mass = 0.0;
};

// テレイン: ワールドの点 p が地中なら true と、めり込み depth (m, > 0) と外向きの法線。
using TerrainQuery = std::function<bool(const Vec3& p, double& depth, Vec3& normal)>;

// 動く形へ返す力積（物理 1 ステップの合計）。moment は世界原点まわりの p × J の和
// （component がその形の重心まわりに直す: τ = moment − c × impulse）。
struct Reaction {
    int tag = -1;
    Vec3 impulse;
    Vec3 moment;
};

struct Telemetry {
    double speed = 0.0;     // m/s（前向きが +）
    double rpm = 0.0;
    int gear = 0;
    double clutch = 0.0;
    double steer = 0.0;     // 実際の舵（-1..1）
    int brokenBeams = 0;
    int deformedBeams = 0;  // 自然長が 2% 以上動いたビーム
    double damage = 0.0;    // 0..1（車体のビームのうち、へこんだ / ちぎれた割合）
    int wheelsAttached = 0; // 付け根（arm）が 1 本でも残っている車輪（arm の無い車輪も数える）
    int wheels = 0;
    std::vector<double> wheelOmega;  // rad/s（前へ転がる向きが +）
};

class Solver {
public:
    // 構造を置いた姿勢でワールドへ写して、静止から始める。
    void init(const NodeBeamDesc& desc, const Vec3& position, const Quat& rotation);
    bool ready() const { return !nodes_.empty(); }

    void setInput(const vehicle::VehicleInput& in) { input_ = in; }

    // 物理 1 ステップ（dt）ぶん進める。サブステップの数は init が決めた刻みから。
    void step(double dt, const Vec3& gravity, const std::vector<Collider>& colliders,
              const TerrainQuery& terrain, double airDensity, const Vec3& wind);

    // 車体のノードに当てはめた剛体の姿勢（最小二乗の回転 + 原点の位置）。
    // Chrono 側の代理のボディ（カメラの追従・制御器のセンサ・選択）に使う。
    void frame(Vec3& position, Quat& rotation) const {
        position = framePos_;
        rotation = frameRot_;
    }
    Vec3 velocity() const { return bodyVel_; }

    // ノードのワールド位置（3 個で 1 ノード、float）。描画へ渡す写し。
    void positions(std::vector<float>& out) const;
    std::size_t nodeCount() const { return nodes_.size(); }
    std::size_t beamCount() const { return beams_.size(); }
    bool beamBroken(std::size_t i) const { return beams_[i].broken; }
    // 自然長がどれだけ動いたか（|scale − 1|、描画の色分け）。
    double beamPlastic(std::size_t i) const {
        const double s = beams_[i].scale;
        return s > 1.0 ? s - 1.0 : 1.0 - s;
    }
    const NodeBeamDesc& desc() const { return desc_; }

    // ビームを切る（テスト用。物理の外からの破断 = 事故の再現）。
    void breakBeam(std::size_t i) {
        if (i < beams_.size()) beams_[i].broken = true;
    }
    const std::vector<Reaction>& reactions() const { return reactions_; }
    const Telemetry& telemetry() const { return telemetry_; }
    int substepRate() const { return rate_; }
    // 積分が壊れた（NaN・発散）。component は作り直す。
    bool failed() const { return failed_; }
    const std::vector<std::string>& diagnostics() const { return diag_; }

    // 静止位置から見積もった安定な最大の刻み (Hz)。テスト用。
    double stableRate() const { return stableRate_; }

private:
    struct NodeState {
        Vec3 x, v, f;
        double invMass = 1.0;
        double mass = 1.0;
        double friction = 0.5;
        double radius = 0.0;
        bool collides = true;
    };
    struct BeamState {
        int a = 0, b = 0;
        double k = 0.0, c = 0.0;
        double nominal = 0.0;  // 設計の自然長（hydro は舵で変わる）
        double scale = 1.0;    // 塑性の倍率（自然長 = nominal × scale）
        double deform = 0.0, strength = 0.0;
        double lo = 0.0, hi = 0.0;
        BeamKind kind = BeamKind::Normal;
        BeamRole role = BeamRole::Body;
        bool broken = false;
    };

    void substep(double h, const Vec3& gravity, std::vector<Collider>& colliders,
                 const TerrainQuery& terrain, double airDensity, const Vec3& wind);
    void applyWheelTorques(double h);
    void collide(NodeState& n, std::vector<Collider>& colliders,
                 const TerrainQuery& terrain, double h);
    void fitFrame();
    void updateTelemetry();
    void addReaction(int tag, const Vec3& point, const Vec3& impulse);

    NodeBeamDesc desc_;
    std::vector<int> bodyNodes_;     // 姿勢の当てはめ・空気抵抗・反トルクの相手（frameNodes）
    std::vector<int> steerBeams_;    // 舵で長さが変わるビーム
    std::vector<double> restLen_;    // ビームの設計の自然長（rest = 0 なら静止位置の距離）
    std::vector<int> wheelSide_;     // -1 = ハブの外側が -X（左）、+1 = +X（右）
    std::vector<NodeState> nodes_;
    std::vector<BeamState> beams_;
    std::vector<Vec3> restBody_;   // 車体のノードの静止位置（重心からの差）
    Vec3 restCentroid_;
    double bodyMass_ = 0.0;
    std::vector<int> wheelArms_;   // 車輪ごとのアームの数（残っている数を数える）
    std::vector<std::vector<int>> armBeamsOfWheel_;
    std::vector<std::vector<int>> springBeamsOfWheel_;  // ばね・バンプストップ
    std::vector<bool> wheelDetached_;

    vehicle::Powertrain powertrain_;
    bool hasPowertrain_ = false;  // 資産に <powertrain> があり、車輪がある
    vehicle::VehicleInput input_;
    double throttle_ = 0.0, brake_ = 0.0, steer_ = 0.0, handbrake_ = 0.0;
    std::vector<double> wheelOmega_, wheelInertia_, driveTorque_;
    std::vector<double> wheelAngle_, wheelLockAngle_;  // ハブに対する回転角（制動の静止摩擦）
    std::vector<bool> wheelLocked_;

    Vec3 framePos_;
    Quat frameRot_;
    Vec3 bodyVel_;
    std::vector<Reaction> reactions_;
    std::vector<Collider> live_;  // このステップの形（動く形はサブステップごとに進める）
    Telemetry telemetry_;
    int rate_ = 2000;
    double stableRate_ = 0.0;
    bool failed_ = false;
    std::vector<std::string> diag_;
};

}  // namespace nodebeam
}  // namespace wizengine
