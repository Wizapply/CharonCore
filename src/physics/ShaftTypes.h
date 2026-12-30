#pragma once

#include <cstddef>
#include <vector>

// 1 次元のシャフト網（Chrono の ChShaft と、それをつなぐ拘束・力）の設計と計測値。
// Chrono を含まない値型（PhysicsWorld の口で受け渡す）。AT の駆動系はこの語彙で組む
// （components/AtDriveline）。番号はすべて shafts の並び、-1 はケース（網ごとに 1 本、
// 内部で作る）。ケースはふつう固定の軸だが、housingBody を与えるとその剛体の回転
// （housingDir まわり）に ChShaftBodyRotation で結ぶ = 走る車の車体に載せた変速機:
// ブレーキ・ステータ・速度モータの反トルクが車体へ返り、車体が回ればケースも回る。
namespace wizengine {
namespace physics {

struct ShaftNetworkSpec {
    struct Shaft {
        double inertia = 0.01;  // kg m²
        double w0 = 0.0;        // 初めの角速度 (rad/s)
        double damping = 0.0;   // 角速度の減衰 (1/s)（約束 v36。物理プラグインだけ）
    };
    // 単純遊星: ωs + k ωr − (1 + k) ωc = 0（ChShaftsPlanetary、shaft1 = キャリヤ）。
    struct Planetary {
        int carrier = -1, sun = -1, ring = -1;
        double k = 2.0;
    };
    // 摩擦クラッチ / ブレーキ（ChShaftsClutch。b = -1 でケース = ブレーキ）。伝えられる
    // トルクの上限は毎ステップ setShaftClutchLimits で与える（初めは 0 = 切れている）。
    struct Clutch {
        int a = -1, b = -1;
        // 約束 v39（物理プラグインだけ）: 上限 (N·m) と粘性 (N·m·s/rad) の時刻の折れ線。空 = 上限なし /
        // 固い（粘性の表の値 0 = 伝えない）。Chrono の網はこれを読まず、上限は setShaftClutchLimits で与える。
        std::vector<double> torqueTime, torque, viscosityTime, viscosity;
    };
    // ねじりばね（ChShaftsTorsionSpring）。
    struct Spring {
        int a = -1, b = -1;
        double stiffness = 1000.0, damping = 1.0;
    };
    // 歯車（ChShaftsGear）: ωb = ratio ωa。
    struct Gear {
        int a = -1, b = -1;
        double ratio = 1.0;
        // 約束 v40（物理プラグインだけ）: 比の時刻の階段（ratioTime[i] 以後 ratioValue[i]）。空 = ratio の一定。
        // Chrono の網はこれを読まない。
        std::vector<double> ratioTime, ratioValue;
    };
    // トルクコンバータ（ChShaftsTorqueConverter。ステータはケース）。表は速度比 SR の
    // 折れ線: 容量係数 K = ω_pump / √T_pump（(rad/s)/√(N·m)）とトルク比 TR。
    struct Converter {
        int pump = -1, turbine = -1;
        std::vector<double> sr, k, tr;
    };
    // 速度モータ（ChShaftsMotorSpeed、軸 ⇄ ケース）。速度は毎ステップ setShaftMotorSpeeds。
    struct SpeedMotor {
        int shaft = -1;
    };
    // 3D の剛体へ直結（ChShaftBodyRotation）。dir は剛体のローカルの回転軸。
    struct BodyLink {
        int shaft = -1;
        std::size_t body = static_cast<std::size_t>(-1);
        double dir[3] = {0.0, 0.0, 1.0};
    };
    // 向きの違う 2 軸の歯車（ChShaftsGearboxAngled = 傘歯車・ハイポイドの終減速）。
    // body（ケース = 3D の剛体）から見た相対回転で ωb_rel = ratio ωa_rel、dirA / dirB は
    // その剛体のローカルでの軸の向き。向きが変わるぶんの反トルクは剛体へ返る。
    struct AngledGear {
        int a = -1, b = -1;
        std::size_t body = static_cast<std::size_t>(-1);
        double dirA[3] = {0.0, 0.0, 1.0};
        double dirB[3] = {1.0, 0.0, 0.0};
        double ratio = 1.0;
    };

    // ヒンジ（Revolute）の相対回転へ結ぶ（約束 v35。物理プラグインだけ）。joint は物理の番号。
    struct JointLink {
        int shaft = -1;
        std::size_t joint = static_cast<std::size_t>(-1);
    };
    // 直流の電気モータ（約束 v35。物理プラグインだけ）: L di/dt = V − R i − Ke ω、トルク Kt i。
    struct ElectricMotor {
        int shaft = -1;
        double voltage = 0.0, resistance = 1.0, inductance = 0.0;
        double torqueConstant = 1.0, emfConstant = 1.0;
    };
    // 燃焼エンジン（約束 v51。物理プラグインだけ）: 平均値エンジンモデル。値の意味は EditorTypes.h と同じ。
    struct CombustionEngine {
        int shaft = -1;
        double displacement = 0.0, maxTorque = 0.0, maxTorqueRpm = 0.0, idleRpm = 0.0, maxRpm = 0.0;
        double cfr0 = 0.97, cfr1 = 0.15, cfr2 = 0.05, airFuel = 14.6, heatValue = 42.5e6;
        double volumetric = 0.92, volumetricCurve = 0.9, idleAngle = 10.0, maxAngle = 90.0, revolutions = 2.0;
        std::vector<double> throttleTime, throttle;
    };
    // トルク表のエンジン（約束 v36。物理プラグインだけ）: トルク = throttle × T(rpm)。
    struct Engine {
        int shaft = -1;
        std::vector<double> rpm, torque;
        double defaultTorque = 0.0, throttle = 1.0;
        // 回転数の制御器（v37）: targetRpm > 0 で有効。
        double targetRpm = 0.0, pGain = 0.0, dGain = 0.0, iGain = 0.0, iRange = 0.0;
    };

    // トルクコンバータ（約束 v47。物理プラグインだけ）: ポンプ M_p = geometry(ν) density diameter^5 ω_p|ω_p|、
    // タービン M_t = efficiency(ν) M_p、ν = ω_turbine / ω_pump。表は (ν, 値) の組。
    struct TorqueConverter {
        int pump = -1, turbine = -1;
        std::vector<double> geometryRatio, geometry, efficiencyRatio, efficiency;
        double density = 890.0, diameter = 0.0;
    };

    // 油圧の網（約束 v48。物理プラグインだけ）。端の番号 -1 はタンク（圧力 tankPressure）。
    struct HydraulicNode {
        double compliance = 1.0e-10;  // m^3/Pa
        double pressure = 0.0;        // 初めの圧力 (Pa)
    };
    struct Pipe {
        int from = -1, to = -1;
        double length = 1.0, diameter = 0.01, density = 800.0, viscosity = 1.0e-5, flow = 0.0;
        double maxFlow = 0.0;  // v49
        bool pumping = false;  // v49
    };
    struct Cylinder {  // v49
        std::size_t joint = static_cast<std::size_t>(-1);
        int in = -1, out = -1;
        double areaIn = 0.0, areaOut = 0.0;
    };
    struct ReliefValve {  // v49
        int node = -1, to = -1;
        double cracking = 0.0, fullOpen = 0.0, area = 0.0;
        int drains = 6;
        double length = 0.1, density = 800.0, viscosity = 1.0e-5;
    };
    struct SpoolValve {  // v50: groups は stage 数 x ports 数（-1 = 閉じる）
        std::vector<int> ports;
        std::vector<double> times;
        std::vector<int> groups;
    };
    struct Pump {
        int shaft = -1, from = -1, to = -1;
        double displacement = 0.0;  // m^3/rad
    };

    std::vector<Shaft> shafts;
    std::vector<HydraulicNode> hydraulicNodes;
    std::vector<Pipe> pipes;
    std::vector<Pump> pumps;
    std::vector<Cylinder> cylinders;        // v49
    std::vector<ReliefValve> reliefValves;  // v49
    std::vector<SpoolValve> spoolValves;    // v50
    double tankPressure = 0.0;
    std::vector<TorqueConverter> torqueConverters;
    std::vector<JointLink> jointLinks;
    std::vector<ElectricMotor> electricMotors;
    std::vector<Engine> engines;
    std::vector<CombustionEngine> combustionEngines;  // v51
    std::vector<Planetary> planetaries;
    std::vector<Clutch> clutches;
    std::vector<Spring> springs;
    std::vector<Gear> gears;
    std::vector<Converter> converters;
    std::vector<SpeedMotor> motors;
    std::vector<BodyLink> bodyLinks;
    std::vector<AngledGear> angledGears;
    // ケースを剛体に結ぶ（kNone = 固定のケース）。housingDir は剛体のローカルの軸。
    std::size_t housingBody = static_cast<std::size_t>(-1);
    double housingDir[3] = {0.0, 0.0, 1.0};
};

// 直前のステップの結果。トルクは「その軸に掛かる」向き（N·m）。
struct ShaftNetworkState {
    std::vector<double> w;             // 軸の角速度 (rad/s)
    std::vector<double> angle;         // 軸の初めからの回転角 (rad)（物理プラグインの網だけ）
    std::vector<double> motorCurrent;  // 電気モータの電流 (A)（electricMotors の並び）
    std::vector<double> electricTorque;  // 電気モータが軸に掛けたトルク Kt i (N·m)
    std::vector<double> clutchTorque;  // クラッチが軸 a に掛けたトルク
    std::vector<double> sunTorque;     // 遊星が太陽に掛けたトルク（かみ合いの損失の見積もり）
    std::vector<double> springTorque;  // ばねが軸 b に掛けたトルク
    std::vector<double> gearTorque;    // 歯車が軸 b に掛けたトルク
    std::vector<double> motorTorque;   // モータが軸に掛けたトルク
    std::vector<double> bodyTorque;    // 剛体との結合が軸に掛けたトルク
    std::vector<double> angledTorque;  // 傘歯車が軸 b に掛けたトルク
    struct ConverterState {
        double pumpTorque = 0.0, turbineTorque = 0.0;  // 羽根車 / タービンに掛かるトルク
        double speedRatio = 0.0;
    };
    std::vector<ConverterState> converters;
    // 油圧の網（v48）: 節点の圧力 (Pa)、パイプの流量 (m^3/s)、ポンプの流量と軸へのトルク。
    std::vector<double> nodePressure, pipeFlow, pumpFlow, pumpTorque;
    // v49: シリンダの力 (N)・伸びの速さ (m/s)、リリーフ弁の逃がした流量 (m^3/s)・開いた逃がし道の数。
    std::vector<double> cylinderForce, cylinderVelocity, reliefFlow;
    std::vector<int> reliefOpen;
};

}  // namespace physics
}  // namespace wizengine
