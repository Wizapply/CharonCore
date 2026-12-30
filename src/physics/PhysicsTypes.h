#pragma once

// PhysicsWorld の窓口でやり取りする値の型（Chrono の系を知らなくても使える）を集めたヘッダ。

#include <array>
#include <cstddef>
#include <string>
#include <memory>
#include <vector>

#include <chrono/core/ChQuaternion.h>
#include <chrono/core/ChVector3.h>

#include "physics/PhysicsBackend.h"

// 直前の物理ステップの中で時間をどこに使ったか（秒）。Chrono 自身のタイマーの
// 値そのまま。何を最適化するかを決めるのに使う: ソルバが大半のステップなら
// 反復回数を減らし、衝突判定が大半なら接触のエンベロープを小さくするか、
// 別の衝突系にする。
struct StepTimers {
    double step = 0.0;
    double solver = 0.0;
    double collision = 0.0;
    double setup = 0.0;
    double update = 0.0;
};

// どの Chrono の系の上に組むか = PhysicsBackend（physics/PhysicsBackend.h。
// 起動設定 app/AppConfig が Chrono 抜きで読めるよう、enum だけ別の軽い
// ヘッダに置いてある）。

// このビルドが PhysicsBackend::Multicore を本当に使えるとき true。
bool multicoreAvailable();

// 接触の解き方（NSC / SMC）。
//   NSC … 相補性（硬い接触。既定。1/60 s でも床を抜けない）
//   SMC … ペナルティ法（ヤング率で決まる柔らかい接触。粒状体・FEA 向け。
//         剛い材質ほど小さな dt が要る）
// Core は ChSystemNSC / ChSystemSMC、Multicore は ChSystemMulticoreNSC /
// ChSystemMulticoreSMC。切替は系の作り直し（recreate）。
enum class ContactMethod { NSC, SMC };

// このビルドで使えるかを答える機能（FEA ケーブル・荷重・直接法ソルバ（Pardiso /
// MUMPS を含む）・モーダル解析。CMake / ヘッダの有無）。どれが Core を要するかの
// 判定は Scene の requiredBackend が持つ（ここは一覧ではない）。Scene が
// 「Core へ切り替えれば使えるか」を判断するのに使う。
struct PhysicsFeatures {
    bool fea = false;         // FEA のケーブル（chrono/fea）
    bool loads = false;       // ChLoad（ブッシュ・定常荷重）
    bool directSolvers = true;  // SparseLU / SparseQR（Eigen、常に有る）
    bool pardiso = false;     // Chrono::PardisoMKL
    bool mumps = false;       // Chrono::MUMPS
    bool modal = false;       // Chrono::Modal
    bool fluid = false;       // Chrono::Multicore の流体粒子（WIZ_USE_MULTICORE のビルド）
};

// 描画側へ渡す剛体の姿勢のスナップショット。
// 位置は m、回転は単位四元数 (w, x, y, z)。
struct BodyTransform {
    double px, py, pz;
    double qw, qx, qy, qz;
};

// 拘束の種類。エディタの editor::JointKind と一対一だが、PhysicsWorld を
// エディタの型から独立させるため別の enum にしてある（変換は Scene 側）。
//   Fixed      … 完全固定（溶接）
//   Revolute   … ちょうつがい。軸まわりの回転だけ許す
//   Spherical  … ボールジョイント。回転は自由、位置だけ拘束
//   Prismatic  … 直動。軸方向のスライドだけ許す
//   Distance   … 2点間の距離を一定に保つ（棒・ロープの芯）
//   Universal  … 自在継手（ChLinkUniversal。axis = シャフトの向き、十字軸は
//                その直交 2 軸）
//   Cylindrical… 軸まわりの回転 + 軸方向のスライド（ChLinkLockCylindrical）
//   Planar     … 面内の移動と面内の回転（ChLinkLockPlanar。axis = 面の法線）
//   PointLine  … 点を線に載せる（ChLinkLockPointLine。axis = 線の向き）
//   PointPlane … 点を面に載せる（ChLinkLockPointPlane。axis = 面の法線）
//   Gear       … 歯車（ChLinkLockGear。2 本のシャフトの角速度比 ratio、epicyclic =
//                シャフト 2 が内歯車）
//   Screw      … ねじ（ChLinkLockScrew。1 回転で pitch [m] 進む）
//   Spring     … 2 点間のばね・ダンパ（ChLinkTSDA。拘束ではなく力）
//   Bushing    … ゴムブッシュ（ChLoadBodyBodyBushingMate。並進・回転の
//                剛性と減衰を持つ荷重。Core 専用 - Multicore は荷重
//                コンテナを積分に取り込まない）
//   SlideUniversal … 直動 + 自在継手（axis に沿った並進と axis に直交する 2 つの回転が
//                自由、axis まわりのねじれと軸に直交する並進を止める。並進は「b から見た a」が
//                a と一緒に回した axis の向きで正、range は m。Chrono は 6 向きを個別に止める
//                ChLinkLock で並進 X・Y と回転 Z を止める = ねじれは四元数で測る）
//   Spline     … 点列（points、ワールド）を通る 3 次の補間曲線に沿って A を動かす（A の anchor が
//                曲線の上、A の axis が接線の向き。自由なのは曲線に沿う並進と接線まわりの回転、
//                twistLocked でその回転も止める）。曲線は B（地面・固定のボディ）に付く。並進は axis の
//                向きで正、range は曲線の端から外へ出られる長さ (m)。外部の物理プラグイン向けで、
//                Chrono には無く 1 度警告して張らない（Joints.cpp）
//   Rope       … 点列（points、ワールド）を順に通る縄。点ごとに ropeVia（0 = 世界・1 = A・2 = B）の
//                ものに付き、区間の長さの和が distance（0 = 張ったときの和）を超えないよう引くだけ。
//                途中の点は摩擦なしで滑るアイ / 滑車。外部の物理プラグイン向けで、Chrono には無く
//                1 度警告して張らない（Joints.cpp）
enum class JointType {
    Fixed, Revolute, Spherical, Prismatic, Distance,
    Universal, Cylindrical, Planar, PointLine, PointPlane, Gear, Screw, Spring,
    Bushing, SlideUniversal, Spline, Rope
};

// ジョイントの駆動。Revolute → ChLinkMotorRotationSpeed / Angle / Torque、
// Prismatic → ChLinkMotorLinearSpeed / Position / Force に置き換わる。
// Chrono のモータは拘束型（速度・位置モータのトルクは無制限）なので、
// リミットとは併用できない。
enum class MotorType { None, Speed, Position, Force };

struct JointWrench {
    chrono::ChVector3d point, force, torque;  // ワールド座標、指定した端に働く荷重
};

// addJoint への指定をひとまとめにしたもの。角度は**ラジアン**、長さは m、
// 力は N（文書の度からの変換は Scene 側）。
struct JointSpec {
    JointType type = JointType::Revolute;
    std::size_t bodyA = 0;
    std::size_t bodyB = 0;
    chrono::ChVector3d anchor{0.0, 0.0, 0.0};  // ワールド座標
    chrono::ChVector3d axis{0.0, 1.0, 0.0};    // ワールド座標（正規化不要）
    // Distance: 保つ距離。Spring: 自然長。0 = 現在の間隔。
    // Distance の端点は hasAnchor2 なら anchor（A の上）と anchor2（B の上）、無ければ各中心。
    double distance = 0.0;
    // 可動範囲（Revolute / Cylindrical / Universal は rad、Prismatic は m）。
    // Distance は「距離 - 保つ長さ」(m)。上限 0・下限 <= -長さ で縄（長くはなれない）。
    bool limited = false;
    double limitLo = 0.0;
    double limitHi = 0.0;
    // 駆動（Revolute / Prismatic のみ）。target は rad/s・rad・N·m または
    // m/s・m・N。
    MotorType motor = MotorType::None;
    double motorTarget = 0.0;
    // Universal の 2 本目の十字軸の目標（rad/s・rad）。
    double motorTarget2 = 0.0;
    // speed / position モータの力の大きさの上限（N·m または N）。負 = 上限なし。
    double motorMaxForce = -1.0;
    // speed / position モータの柔らかさ（目標からのずれ / 力）。負 = エンジンの既定。
    double motorCompliance = -1.0;
    // 解き方の希望（0 = エンジン任せ・1 = 直接法・2 = 反復法・3 = 両方）。外部の物理プラグインへ渡すだけ。
    int solve = 0;
    // 戻したときに今の姿勢でつなぎ直す（約束 v44）。外部の物理プラグインへ渡す。組み込みの物理には無い。
    bool capture = false;
    // ばね・ダンパ。Spring は 2 点間（N/m, N·s/m）。Revolute は回転ばね
    // （N·m/rad, N·m·s/rad）、Prismatic は両体の中心間の直線ばね。0 = 無し。
    double stiffness = 0.0;
    double damping = 0.0;
    // 反力の大きさ (N) がこれを超えたステップで外す。0 = 切れない。
    double breakForce = 0.0;
    // true なら反力から軸（axis を体と一緒に回した向き）方向の成分を除いた大きさで比べる。
    bool breakLateral = false;
    // Gear: 変速比。Screw: 1 回転あたりの前進 (m)。
    double ratio = 1.0;
    double pitch = 0.01;
    // Gear: シャフト 2 の歯車が内歯車（ChLinkLockGear::SetEpicyclic。遊星歯車の
    // プラネット ⇄ リングギヤ）。
    bool epicyclic = false;
    // Gear の 2 本目のシャフト（ワールド座標）。hasAnchor2 = false なら B の
    // 中心、hasAxis2 = false なら axis と同じ向き。
    bool hasAnchor2 = false;
    bool hasAxis2 = false;
    chrono::ChVector3d anchor2{0.0, 0.0, 0.0};
    chrono::ChVector3d axis2{0.0, 0.0, 1.0};
    // Bushing: 回転の剛性 (N·m/rad) と減衰 (N·m·s/rad)。並進は stiffness /
    // damping を 3 軸に同じ値で使う。
    double rotStiffness = 0.0;
    double rotDamping = 0.0;
    // 拘束の柔らかさ: 止めている並進 (m/N)・回転 (rad/(N·m)) の譲りやすさと、
    // その減衰の時定数 (s)。負 = バックエンドの既定（Chrono は柔らかさを持たない）。
    double linCompliance = -1.0;
    double rotCompliance = -1.0;
    // 軸の向きだけの柔らかさ: 軸に沿った並進・軸まわりの回転に上の値の代わりに掛ける。
    // 負 = 上の値と同じ。Chrono で効くのは Fixed だけ（Joints.cpp）。
    double linComplianceAxial = -1.0;
    double rotComplianceAxial = -1.0;
    double complianceDamping = -1.0;
    // 拘束の遊び: 止めている並進 (m)・回転 (rad) を張った姿勢から ±この量まで自由に。
    // 負 = 遊びなし。Chrono は遊びの向きを外して片側拘束の可動範囲で止める（Joints.cpp）。
    double linSlack = -1.0;
    double rotSlack = -1.0;
    // 球ジョイントのコーン制限の半角 (rad、負 = 無し)。1 = フレームの X へ倒れる向き、2 = Y へ。
    // Spherical の limited / limitLo / limitHi は axis まわりのねじれの幅 (rad)。Chrono は
    // ChLinkLock の LimitRy / LimitRx / LimitRz（相対の四元数の成分で測る）で、コーンを
    // 箱の形（X と Y を別々に止める）で近似する（Joints.cpp）。
    double coneAngle1 = -1.0;
    double coneAngle2 = -1.0;
    // ジョイントの摩擦の係数（負 = 無し）。自由な向きの摩擦の上限 = friction x |反力|（回転は m を
    // 含めたトルクの上限）、coneFriction はコーンの縁の摩擦。外部の物理プラグイン向けで、
    // Chrono には無く 1 度警告して無視する（Joints.cpp）。
    double friction = -1.0;
    double coneFriction = -1.0;
    // Spline の点列（ワールド座標、2 点以上）・補間の張り（0..1）・接線まわりの回転を止めるか。
    std::vector<chrono::ChVector3d> points;
    double tension = 0.0;
    bool twistLocked = false;
    // Rope の点の持ち主（points と同じ数。0 = 世界・1 = A・2 = B）。
    std::vector<int> ropeVia;
};

// ボディの追加時に渡す、接触の物性・衝突レイヤ・重力。負の値は「シーンの
// 設定（setSurfaceMaterial / setRollingFriction）を使う」。どれかを指定した
// ボディだけ専用の ChContactMaterialNSC を持つ（他は共有の 1 個）。
struct BodyOptions {
    float friction = -1.0f;
    float restitution = -1.0f;
    float rolling = -1.0f;   // 転がり摩擦（スピン摩擦も同じ値）
    float cohesion = 0.0f;   // 粘着力 (N)
    float cohesionDist = 0.0f;  // 粘着が効く重なりの距離 (m)。0 = エンジンの既定（約束 v56）
    // 衝突レイヤ（Chrono の衝突ファミリ 0〜7）と、当たらないレイヤのビット
    // マスク（bit i = レイヤ i）。8〜15 はソフトボディの粒子が使う。
    int layer = 0;
    unsigned nocollide = 0;
    bool gravity = true;     // false = このボディだけ無重力
    // SMC（ペナルティ法）の材質。負 = シーン設定（setSmcDefaults）。NSC では無視。
    float young = -1.0f;
    float poisson = -1.0f;
    // 定常荷重（ワールド座標。ChLoadBodyForce / ChLoadBodyTorque = 荷重
    // コンテナ）。Core 専用。零 = 無し。
    chrono::ChVector3d force{0.0, 0.0, 0.0};
    chrono::ChVector3d torque{0.0, 0.0, 0.0};
    // 面の速度（m/s、ボディの座標。コンベア）。物理プラグインだけが効かせる。零 = 無し。
    chrono::ChVector3d surfaceVelocity{0.0, 0.0, 0.0};
    // 折れ線に沿う面の速度（ボディの座標の点 2 個以上 + 速さ m/s）。物理プラグインだけが効かせる。
    // 2 点以上ある間は surfaceVelocity の代わりに効く。
    std::vector<chrono::ChVector3d> surfacePath;
    double surfacePathSpeed = 0.0;
    // 回転の面の速度（角速度 rad/s・中心 m・半径 m、どれもボディの座標）。物理プラグインだけが効かせる。
    // 角速度が零でない間は surfaceVelocity の代わりに効く（surfacePath があればそちらが先）。
    chrono::ChVector3d surfaceSpin{0.0, 0.0, 0.0};
    chrono::ChVector3d surfaceSpinCenter{0.0, 0.0, 0.0};
    double surfaceSpinRadius = 0.0;
    // 摩擦モデル（意味は PhysicsPlugin.h の FrictionModel、値は SurfaceDesc と同じ番号）。
    // 物理プラグインだけが効かせる。全部 既定 = 無し。
    int frictionModel = 0;
    int frictionSolve = 0;
    float frictionNormal = -1.0f;
    chrono::ChVector3d frictionDir{0.0, 0.0, 0.0};
    // 向きで違う摩擦（約束の任意の機能 AnisotropicFriction）。負 = 既定。
    float friction2 = -1.0f;
    float slipVisc = -1.0f;
    float slipVisc2 = -1.0f;
    bool hasAnisotropicFriction() const {
        return friction2 >= 0.0f || slipVisc >= 0.0f || slipVisc2 >= 0.0f;
    }
    bool hasFrictionModel() const {
        return frictionModel != 0 || frictionSolve != 0 || frictionNormal > 0.0f ||
               frictionDir.Length2() > 0.0 || hasAnisotropicFriction();
    }
    // 接触点の間引きの細かさ（意味は PhysicsPlugin.h の setBodyContactReduction）。物理プラグイン
    // だけが効かせる。0 = 間引かない。
    int contactReduce = 0;
    // 主慣性モーメント（kg m^2、ボディの軸）。0 以下の成分 = 形と質量から自動。
    chrono::ChVector3d inertia{0.0, 0.0, 0.0};
    // 重心のずらし（ボディのローカル、m）。物理プラグインだけが効かせる。零 = 無し。
    chrono::ChVector3d comOffset{0.0, 0.0, 0.0};
};

// ---- ケーブル（FEA の ANCF 梁）---------------------------------------------
// ANCF ケーブル要素（ChBuilderCableANCF）を a → b の直線に segments 本
// 並べる。端は「固定点」「ボディに留める」「自由」のどれか。Core 専用
// （Multicore のデータマネージャは FEA 要素を持たない）。
struct CableSpec {
    enum class End { Free, Fixed, Body };
    chrono::ChVector3d a{0.0, 2.0, 0.0};
    chrono::ChVector3d b{1.0, 2.0, 0.0};
    End endA = End::Fixed;
    End endB = End::Free;
    std::size_t bodyA = 0;  // endA == Body のとき
    std::size_t bodyB = 0;
    int segments = 16;
    double diameter = 0.02;   // m
    double density = 1000.0;  // kg/m^3
    double young = 1.0e7;     // Pa
    double damping = 0.01;    // Rayleigh 減衰
    bool collide = true;      // 節点の球で接触する
    BodyOptions options;      // 接触の物性（collide のとき）
    // 留め先のボディの中心からこの距離 (m) 以内にある節点は接触面に入れない。
    // 端の節点はボディの中心に留まるので、そのまま接触させるとケーブルが
    // 自分の留め先と深くめり込んだ接触を作り、留め先が弾き飛ばされる
    // （実機で確認: おもりが暴れた）。呼び出し側がボディの大きさから決める。
    double clearA = 0.0;
    double clearB = 0.0;
};

// ---- 流体粒子（Chrono::Multicore の ChFluidContainer）---------------------------
// 回転を持たない粒子（3 自由度）の集まりを系に足し、SPH のカーネルで測った密度を
// 「静止密度に等しい」という拘束として NSC のソルバに入れて解く（剛体との接触も同じ
// ソルバ = 双方向）。Multicore + NSC 専用。位置・速度は 3 個で 1 粒子（ワールド）。
// 粒子の配置と値の決め方は fluid/FluidSeed.h（Scene が文書から作る）。
struct FluidSpec {
    std::vector<float> positions;
    std::vector<float> velocities;
    double kernelRadius = 0.044;     // m（粒子の間隔 / 0.9）
    double particleMass = 0.045;     // kg（静止密度 × 1 粒子の体積）
    double density = 1000.0;         // kg/m^3
    double viscosity = 0.0;          // 0 = 切る
    double artificialPressure = 0.01;  // 人工圧力の係数（0 = 切る）
    double friction = 0.0;           // 剛体との摩擦
    double cohesion = 0.0;           // 剛体との付着
    double maxVelocity = 20.0;       // m/s
    double recovery = 10.0;          // 剛体へのめり込みを押し戻す速さ (m/s)
    double tau = 0.004;              // 密度拘束の緩和時間 (s)
    double epsilon = 1.0e-3;         // 拘束の正則化
};

// 直前の step() が作った接触 1 点ぶん（activeContacts）。
struct ContactInfo {
    std::size_t a = 0, b = 0;      // physId（a < b）
    double force = 0.0;            // 接触力の大きさ (N)
    double normalForce = 0.0;      // 法線方向の成分 (N)
    double nx = 0.0, ny = 0.0, nz = 0.0;  // 接触の法線（a から b へ向く）
    double depth = 0.0;            // めり込み (m、正 = 重なっている)
    // 接触点（ワールド）と、b がその点で受ける力（摩擦込み、N）。画面の目印用。
    // 物理プラグインは点を返さない（hasPoint = false）。
    bool hasPoint = false;
    double px = 0.0, py = 0.0, pz = 0.0;
    double fx = 0.0, fy = 0.0, fz = 0.0;
};

// 当たり判定の形の輪郭（PhysicsWorld::colliderBodies）。画面の目印用。
struct ColliderBody {
    std::size_t id = 0;  // physId（プレハブの部品など、Scene が知らない番号も出る）
    BodyTransform pose{0, 0, 0, 1, 0, 0, 0};
    bool fixed = false;
    // ボディのローカルの線分（xyz × 2 で 1 本）。形が変わるまで同じ物を指す。
    std::shared_ptr<const std::vector<float>> lines;
};

// 線分の当たり（PhysicsWorld::rayCast の結果）。
struct RayResult {
    double distance = 0.0;                 // 始点から当たった点まで (m)
    double px = 0.0, py = 0.0, pz = 0.0;   // 当たった点（ワールド）
    double nx = 0.0, ny = 0.0, nz = 0.0;   // 当たった面の外向きの単位法線（始点の側）
    std::size_t body = static_cast<std::size_t>(-1);  // 当たったボディの physId（持ち主へ寄せた後）
};

// 掘れる地面（約束 v34。PhysicsWorld::setDeformableTerrain）。格子点 (i, j) は地面のフレーム
// （position・rotation。Y が上）で (minX + i * cell, heights[j * countX + i], minZ + j * cell)。
// maxDepth <= 0 = エンジンの既定。soil は土の種類の名前（空 = エンジンの既定）。
struct DeformableTerrainSpec {
    chrono::ChVector3d position{0, 0, 0};
    chrono::ChQuaternion<> rotation{1, 0, 0, 0};
    double minX = 0.0, minZ = 0.0, cell = 1.0;
    int countX = 0, countZ = 0;
    std::vector<double> heights;
    double maxDepth = 0.0;
    std::string soil;
};
// 掘る道具（v34）。点・向きはボディの座標。cutA-cutB = 刃先、topA-topB = 受ける面の上の縁、
// direction = 刃が土に入る向き（零 = エンジン任せ）。
struct DiggingToolSpec {
    chrono::ChVector3d cutA, cutB, topA, topB, direction;
    std::string options;  // エンジン固有の設定（"名前=値" の空白区切り）
};
// 道具の状態（v34。直前の step の値）。力はワールドの向き (N)、質量は kg。
struct DiggingToolStats {
    chrono::ChVector3d separationForce, deformationForce, contactForce;
    double soilMass = 0.0;
    double looseMass = 0.0;
    std::size_t looseCount = 0;
};

// 2 つの材質から接触の摩擦・反発・粘着をどう合成するか。
enum class CombineMode { Min, Average, Max };

// 衝突レイヤの数（ファミリ 0〜7。8〜15 はソフトボディの粒子用）。
inline constexpr int kCollisionLayerCount = 8;

// PhysicsWorld の入れ子として使う型と定数（PhysicsWorld に同じ名前の別名がある）。
namespace wizengine {
namespace physics {

// 本体の形に足す追加の当たり形状（プレハブの <part collide="true">）。
// ボディのローカル座標で、Chrono の複合形状として 1 ボディに入る。
// 質量・慣性には入らない（本体の geom のまま）。階段のように「固定の箱を
// 並べた物」を 1 オブジェクトにする用途。
struct ExtraShape {
    bool sphere = false;                          // false = 箱（cylinder も false）
    bool cylinder = false;                        // 円柱: x = 長さ（軸 X）、y = 直径
    chrono::ChVector3d size{0.5, 0.5, 0.5};       // 箱: 各辺の長さ、球: x = 直径
    chrono::ChVector3d pos{0.0, 0.0, 0.0};
    chrono::ChQuaternion<> rot{1.0, 0.0, 0.0, 0.0};
};

// physId やケーブル番号が無いことを表す値（add* / addCable / setTerrain が
// 作れなかったとき、テレインが無いときの terrainBodyId など）。
inline constexpr std::size_t kInvalidId = static_cast<std::size_t>(-1);

// PhysicsWorld::addSoftBody への指定。
struct SoftBodySpec {
    std::vector<chrono::ChVector3d> rest;  // 粒子の静止位置（ローカル）
    double radius = 0.05;                  // 粒子の当たり半径
    double particleMass = 0.01;            // 粒子 1 個の質量
    struct Spring {
        std::size_t a = 0, b = 0;
        double rest = 0.0;  // 自然長
        double k = 0.0;     // ばね定数 (N/m)
        double c = 0.0;     // 減衰係数 (N·s/m)
    };
    std::vector<Spring> springs;
    int iterations = 2;
    bool fixed = false;
    BodyOptions options;  // 物性・レイヤ・重力（全粒子に同じ）
    // 四面体の連続体（v46。空でなければ rest = 頂点、ばね・半径・粒子の質量は使わない）。
    // 物理プラグインだけが作れる（組み込みの物理は kInvalidId を返す）。
    std::vector<std::array<int, 4>> tetrahedra;
    double young = 1.0e6;       // ヤング率 (Pa)
    double poisson = 0.3;       // ポアソン比
    double density = 1000.0;    // kg/m^3
    double dampingTime = -1.0;  // 内部の減衰の時間 (s)。負 = エンジンの既定
};

// addJoint が作れなかったときに返す番号。
inline constexpr std::size_t kInvalidJoint = static_cast<std::size_t>(-1);

// PhysicsWorld::terrainContactShape の戻り値（意味はその宣言のコメント）。
enum class TerrainContactShape { None, Exact, BoundingBox };

}
}
