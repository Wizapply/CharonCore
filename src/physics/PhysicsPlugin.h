#pragma once

// 外部の物理エンジンを差し込むプラグインの約束（API）。
//
// config.json の physics.backend = "plugin" と physics.plugin = "<DLL / .so のパス>" で、
// 剛体と接触の計算を Chrono の代わりにプラグインへ任せる（描画・エディタ・イベントは
// 今までどおり Charon が持つ）。プラグインはこのヘッダだけを見て作る = Charon の
// 他のヘッダ（Chrono・Filament）に依存しない。
//
// 約束:
// - プラグインは C の名前で `wiz_physics_plugin_create` を出す（WIZ_PHYSICS_PLUGIN_EXPORT）。
//   Charon は自分の kApiVersion を渡し、合わなければプラグインは nullptr と理由を返す。
// - 境界を渡る値は下の POD 型と素の配列だけ（STL を渡さない = コンパイラや CRT の
//   版がずれても壊れにくい）。文字列はプラグインが持ち続けるもの（name など）か、
//   呼び手が渡す固定長のバッファ。
// - 座標は Charon と同じ: 右手系・Y が上・m・kg・s・rad。四元数は (w, x, y, z)。
// - ボディ番号は 0 から追加順。消しても詰めない（disableBody の後も番号は生きていて、
//   bodyPose は最後の姿勢を返す）。
// - スレッド: Charon は構築・シーンの読込を main スレッドで、step と実行中の操作を
//   物理スレッドで呼ぶ（同時には呼ばない）。読み取り（bodyPose など）は描画・
//   HTTP のスレッドからも来る。エンジンにスレッドの制約があればプラグインの中で吸収する。
// - 壊すのは World::destroy（プラグインの中で delete する = 割り当てと解放を同じ
//   モジュールで行う）。DLL は読んだら外さない（プロセスの終わりまで残す）。
// - 足りない機能（ソフトボディ・ケーブル・テレイン・流体など）は Charon の側で作らずに
//   断る。ジョイントは種類ごとにプラグインが受けるか決める（受けない種類は
//   kInvalidJoint を返す = Charon はそのジョイントを張らずに続ける）。
//   約束を広げたら kApiVersion を上げる。
//
// 版の履歴: 1 = 剛体と接触、2 = ジョイント（addJoint など）とボディごとの重力、
//           3 = ジョイントの柔らかさ（JointDesc の linCompliance など）、
//           4 = モータの力の上限（JointDesc の motorMaxForce）、
//           5 = 拘束の遊び（JointDesc の linSlack / rotSlack）、
//           6 = 重力場（World::setGravityField。点へ向かう重力・距離に比例する重力）、
//           7 = ボディごとの接触材質（World::setBodySurface）と 2 体の値の合わせ方（setSurfaceCombine）、
//           8 = 面の速度（World::setBodySurfaceVelocity。コンベア）、
//           9 = 質量の分布（World::setBodyMassProperties。慣性・重心のずらし）、
//           10 = 衝突レイヤ（World::setBodyCollisionLayer。当たらない組）、
//           11 = ボディごとの接触の固さ（World::setBodyContactStiffness。ヤング率）、
//           12 = 破断の判定から軸方向の力を除く（JointDesc の breakLateral）、
//           13 = 軸の向きだけ別の柔らかさ（JointDesc の linComplianceAxial / rotComplianceAxial）。
//           14 = キネマティックのボディ（World::setBodyKinematic）、
//           15 = 自在継手の十字軸 2 本のモータ（JointDesc の motorTarget2）、
//           16 = 距離ジョイントの端点（anchor / anchor2）と距離の範囲（片側だけの縄）、
//           17 = 三角メッシュのボディ（World::addTriangleMesh。凹形状のまま当てる）、
//           18 = 直動 + 自在継手のジョイント（JointKind::SlideUniversal）、
//           19 = 球ジョイントのコーン制限（JointDesc の coneAngle1 / coneAngle2）とねじれの範囲、
//           20 = ジョイントの摩擦（JointDesc の friction / coneFriction）、
//           21 = 凸包の部品を複数持つボディ（World::addConvexParts。凸分解した形）、
//           22 = ボディを休ませる / 戻す（World::setBodyEnabled。disableBody と違って戻せる）、
//           23 = 摩擦モデル（World::setBodyFrictionModel。円錐 / 箱 / 法線力に合わせる箱・法線力の固定・主方向）、
//           24 = 接触点の間引き（World::setBodyContactReduction。ボディの全部の形の接触点をまとめて間引く）、
//           25 = ジョイントを実行中に外す / 戻す（World::setJointEnabled。破断と違って戻せる）、
//           26 = 線分の当たり（World::rayCast。始点から向きへ長さまでで一番近い当たり）、
//           27 = 曲線に沿うジョイント（JointKind::Spline。JointDesc の points / pointCount / tension / twistLocked）、
//           28 = 折れ線に沿う面の速度（World::setBodySurfacePath。接触点ごとに一番近い線分の向き x 速さ）、
//           29 = 向きで違う摩擦（FrictionModel の secondaryFriction / slipViscosity / slipViscosity2）と
//                任意の機能の宣言（World::supports。持たない機能は false を返して無視してよい）、
//           30 = 2 体の接触を実行中に切る / 戻す（World::setPairContactEnabled。その組だけ当たらない）、
//           31 = 回転の面の速度（World::setBodySurfaceSpin。接触点ごとに 角速度 x 中心からの位置、半径の外は 0）、
//           32 = モータの柔らかさ（JointDesc の motorCompliance。速度 / 位置モータが目標を守る固さ）、
//           33 = 点列を通る縄（JointKind::Rope。JointDesc の points / pointCount と pointOwners）、
//           34 = 掘れる地面（Feature::DeformableTerrain。World::setDeformableTerrain / terrainHeights /
//                setDiggingTool / diggingToolState）、
//           35 = 1 次元のシャフト網（Feature::ShaftNetwork。World::setShaftNetwork / shaftNetworkState。
//                軸・歯車・ヒンジの相対回転への接続・直流の電気モータ）、
//           36 = シャフト網の軸の速度減衰（ShaftDesc の damping）とトルク表のエンジン（ShaftEngineDesc）、
//           37 = エンジンの回転数の制御器（ShaftEngineDesc の targetRpm / pGain / dGain / iGain / iRange）、
//           41 = ジョイントの解き方の希望（JointDesc の solve。直接法 / 反復法 / 両方）、
//           42 = 触れたら外す（World::addContactRelease / clearContactReleases。2 つの組の接触が
//                その刻みの衝突判定で見つかったら、同じ刻みの解く前にジョイントを外す）、
//           43 = 触れたら動かす（addContactRelease の wake。同じ刻みの解く前にキネマティックの
//                ボディを動く物へ戻す。文書の <body kinematic="true" release="<名前>:<名前>">）、
//           44 = 戻したときに今の姿勢でつなぎ直す（JointDesc の captureOnEnable。文書の <joint capture="true">）、
//           45 = 三角メッシュの大きさを実行中に変える（World::scaleTriangleMesh。制御器の
//                body:<名前>.meshscale）、
//           46 = 四面体のソフトボディ（World::addSoftTetra・softNodePositions。文書の
//                <soft type="tetra">）、
//           47 = シャフト網のトルクコンバータ（ShaftTorqueConverterDesc）、
//           48 = シャフト網の油圧（HydraulicNodeDesc / HydraulicPipeDesc / HydraulicPumpDesc と
//                World::hydraulicState。文書の <shafts><hydraulicnode> / <pipe> / <pump>）、
//           49 = 油圧のシリンダ・流量を抑えるパイプ・リリーフ弁（HydraulicCylinderDesc /
//                HydraulicReliefValveDesc、HydraulicPipeDesc::maxFlow / pumping と World::hydraulicDeviceState。
//                文書の <shafts><cylinder> / <reliefvalve>、<pipe maxflow pumping>）、
//           50 = 油圧のスプール弁（HydraulicSpoolValveDesc。文書の <shafts><spoolvalve><stage>）、
//           51 = 燃焼エンジン（平均値エンジンモデル、ShaftCombustionEngineDesc。文書の <shafts><combustionengine>）、
//           52 = シャフト網の部品へ実行中に値を書く（ShaftInput と World::setShaftInput。制御器の
//                shaft:<部品>.ratio / torque / throttle と、軸のセンサ shaft:<軸>.w / angle）、
//           53 = 向きで違う円錐の摩擦（kind が Cone で secondaryFriction があるとき、1 本目 μ・2 本目
//                secondaryFriction の楕円の円錐。任意の機能 Feature::AnisotropicCone。持たないエンジンは箱へ倒す）、
//           54 = ねじ（Screw）の範囲と速度モータ（range = 軸方向の位置 m、motor="speed" = 回転の速さ rad/s と
//                トルクの上限 N·m。下の約束。持たないエンジンは log で知らせて無視してよい）、
//           55 = 掘れる地面から離れた粒の位置（World::looseParticles。見せる用。持たないエンジンは 0）、
//           56 = 制御器の body:<名前>.kinematic（実行中に速度 0 のキネマティックに固める。中継は
//                setBodyVelocity(0) + setBodyKinematic）と接触の粘り（setBodyCohesion。任意の機能
//                Feature::Cohesion。文書の <geom cohesion cohesiondist>）。

#include <cstddef>

#if defined(_WIN32)
#define WIZ_PHYSICS_PLUGIN_EXPORT extern "C" __declspec(dllexport)
#else
#define WIZ_PHYSICS_PLUGIN_EXPORT extern "C" __attribute__((visibility("default")))
#endif

namespace wizengine {
namespace physics {
namespace plugin {

constexpr int kApiVersion = 56;

// 接触する 2 体の材質の値の合わせ方（v7。Charon の <option combine> と同じ。既定は Min）。
enum SurfaceCombine : int { CombineMin = 0, CombineAverage = 1, CombineMax = 2 };

struct Vec3 {
    double x = 0, y = 0, z = 0;
};

// 摩擦モデル（v23。World::setBodyFrictionModel）。μ は接触の摩擦係数（setBodySurface と合わせ方の後の値）、
// N は接触の法線力。
// - Cone: 接平面のどの向きにも摩擦の大きさ <= μ N（クーロンの円錐。多くのエンジンの既定）。
// - Box: 接平面の直交する 2 軸それぞれで <= μ N（斜めには最大 √2 μ N まで持つ）。N は推定・前の
//   ステップの値でよい（軽い）。
// - ScaledBox: Box と同じ 2 軸の上限で、N を同じステップで解いた法線力に合わせる（重いが正しい乾いた摩擦）。
// - Default: エンジンの既定（他の欄も既定なら呼ばれない）。
// solve: 摩擦を直接法 / 反復法 / 両方（Split）のどれで解くかのエンジンへの希望（Default = エンジン任せ。
//        持たないエンジンは無視してよい）。
// normalForce > 0: 上限に使う N を解いた法線力でなくこの値（N、2 体の接触点ぜんぶで合わせて）に固定する。
//        Box の上限として使う（kind が Default / Cone でも Box として扱う）。<= 0 = 解いた法線力。
// primaryDir: Box / ScaledBox の 1 本目の軸（このボディの座標。ボディと一緒に回る）。接平面に投影して使い、
//        2 本目は法線 x 1 本目。零（または法線に平行）= エンジンが決める（世界の軸にそろえるのを勧める）。
// secondaryFriction >= 0（v29）: 2 本目の軸の摩擦係数。合わせ方の後の μ の代わりにこの値を 2 本目の軸だけに
//        使う（1 本目は μ のまま）。履帯・スキー・タイヤのように前後と横で滑りやすさが違う物。
//        kind が Default なら Box として扱う（v29 からの意味のまま）。kind が Cone なら（v53）1 本目 μ・
//        2 本目 secondaryFriction の、向きで違う円錐（楕円: (f1/μ)^2 + (f2/secondaryFriction)^2 <= N^2）と
//        して扱う。円錐で 2 本の係数を持たないエンジンは Box へ倒してよく、そのことを
//        World::supports(Feature::AnisotropicCone) に false を返して宣言する。< 0 = 2 本目も μ。
// slipViscosity / slipViscosity2 >= 0（v29）: 1 本目 / 2 本目の軸の摩擦の柔らかさ。摩擦の上限に届く前でも、
//        接触点 1 つが受ける摩擦力 1 N あたりこの速さ（m/s）だけ滑る（m/(N s)、刻みの長さによらない）。
//        0 = 固い。< 0 = エンジンの既定。上限（μN）は変えない。
// secondaryFriction / slipViscosity / slipViscosity2 は任意の機能 Feature::AnisotropicFriction。持たない
// エンジンは World::supports でそれに false を返し、これらの欄を無視してよい（他の欄は今までどおり）。
enum class FrictionModelKind : int { Default = 0, Cone = 1, Box = 2, ScaledBox = 3 };
enum class FrictionSolve : int { Default = 0, Direct = 1, Iterative = 2, Split = 3 };
struct FrictionModel {
    FrictionModelKind kind = FrictionModelKind::Default;
    FrictionSolve solve = FrictionSolve::Default;
    double normalForce = -1.0;
    Vec3 primaryDir;
    double secondaryFriction = -1.0;  // v29
    double slipViscosity = -1.0;      // v29
    double slipViscosity2 = -1.0;     // v29
};

// 任意の機能（v29。World::supports で聞く）。持たない機能を使う文書には Charon が 1 度警告する。
// - AnisotropicFriction: FrictionModel の secondaryFriction / slipViscosity / slipViscosity2。
// - DeformableTerrain（v34）: 掘れる地面（World::setDeformableTerrain ほか）。
// - AnisotropicCone（v53）: kind Cone + secondaryFriction を向きで違う円錐として解ける（false = Box へ倒す）。
enum class Feature : int {
    AnisotropicFriction = 1,
    DeformableTerrain = 2,
    ShaftNetwork = 3,
    AnisotropicCone = 4,
    Cohesion = 5,  // v56: setBodyCohesion（接触の粘り）
};

// 重力場（v6）。Uniform は setGravity の一様な重力（場が無い = 既定）。
// Point: 重心から center へ向かう大きさ strength（m/s^2）の加速度。距離によらず一定。
//        重心が center に重なったら 0。
// Linear: 加速度 = -strength x (重心 - center)（strength は 1/s^2。中心に引くばねと同じ形）。
// Point / Linear のあいだ setGravity の一様な重力は掛けない（場で置き換える）。
// setBodyGravity で切ったボディには場も掛けない。固定の物には掛からない。
enum class GravityFieldKind : int { Uniform = 0, Point = 1, Linear = 2 };
struct GravityField {
    GravityFieldKind kind = GravityFieldKind::Uniform;
    Vec3 center;
    double strength = 0.0;
};
struct Quat {
    double w = 1, x = 0, y = 0, z = 0;
};
struct Pose {
    Vec3 p;
    Quat q;
};

// ボディに足す当たり形状（ボディのローカル）。
enum class ShapeKind : int {
    Box = 0,       // size = 各辺の長さ
    Sphere = 1,    // size.x = 直径
    Cylinder = 2,  // 軸はローカル X。size.x = 長さ、size.y = 直径
};
struct Shape {
    ShapeKind kind = ShapeKind::Box;
    Vec3 size;
    Pose local;
};

struct Contact {
    std::size_t a = 0, b = 0;  // a < b のボディ番号
    double force = 0.0;        // 接触点の力の大きさ (N)
    double normalForce = 0.0;  // その法線成分 (N)
    Vec3 normal;               // a から b へ向く単位ベクトル
    double depth = 0.0;        // めり込み (m、正 = 重なり)
};

constexpr std::size_t kInvalidBody = static_cast<std::size_t>(-1);
constexpr std::size_t kInvalidJoint = static_cast<std::size_t>(-1);

// 線分の当たり（v26、World::rayCast の結果）。
// 掘れる地面（v34。World::setDeformableTerrain）。高さ格子は地面のフレーム（pose。Y が上）で、
// 格子点 (i, j) の位置 = (minX + i * cell, heights[j * countX + i], minZ + j * cell)（i は +X、j は +Z の向き。
// 行優先）。countX / countZ は格子点の数（セルの数 + 1）。heights は呼ぶ間だけ有効（エンジンが写す）。
// maxDepth (m): 各格子点の高さから下へ掘れる深さ（0 以下 = エンジンの既定）。soil: 土の種類の名前
// （エンジンが知っている名前。空・知らない名前 = エンジンの既定の土。知らなければ log で知らせる）。
// 摩擦・反発などの物性はエンジンの土の値を使う（Charon の材質は渡さない）。
struct DeformableTerrainDesc {
    Pose pose;
    double minX = 0.0, minZ = 0.0, cell = 1.0;
    int countX = 0, countZ = 0;
    const double* heights = nullptr;
    double maxDepth = 0.0;
    const char* soil = "";
};

// 掘る道具（v34。World::setDiggingTool）。点も向きもボディの座標（ボディの原点・向きから見た値）。
// cutA-cutB: 刃先（土を切る一番下の線）、topA-topB: 掘る面の上の縁、direction: 刃が土に入る向き
// （刃の底の板に沿う。零 = エンジンが決める）。刃先と上の縁の間が土を受ける面になる。
// options: エンジン固有の設定（"名前=値" を空白区切り。空 = 既定。知らない名前は log で知らせて無視）。
struct DiggingToolDesc {
    Vec3 cutA, cutB, topA, topB, direction;
    const char* options = "";
};

// 道具の状態（v34。World::diggingToolState）。力はワールドの向き (N)、道具が土から受ける力。
// separationForce: 刃の前で切り離した土の塊から受ける力、deformationForce: 刃の前で押し固め・押しのける
// 土から受ける力、contactForce: それ以外の地面との接触の力。持たない量は 0 のまま。
// soilMass (kg): 道具が今かかえている・押している土の量（受ける面の中と前の土）。
// looseMass (kg) / looseCount: 地面全体で、固い地面から外れて動いている土（粒など）の量と数。
struct DiggingToolState {
    Vec3 separationForce, deformationForce, contactForce;
    double soilMass = 0.0;
    double looseMass = 0.0;
    std::size_t looseCount = 0;
};

// 1 次元のシャフト網（v35）。軸は回転の 1 自由度（慣性と角速度）を持つ部品で、剛体ではない。
// 番号は shafts の並び（0 から）。
struct ShaftDesc {
    double inertia = 0.0;  // kg m²。0 以下 = エンジンの既定
    double w0 = 0.0;       // 初めの角速度 (rad/s)
    double damping = 0.0;  // 角速度の減衰 (1/s): dω/dt = −damping ω（v36。剛体の速度減衰と同じ意味）
};
// 歯車: ω_b = ratio ω_a（負 = 逆回転）。角速度の拘束（角度の比をどこまで保つかはエンジンに任せる）。
// 段の切り替え（v40、変速機）: ratioCount > 0 なら比は時刻の階段 ratioValue[i]（時刻 ratioTime[i] 以後、
// 時刻は増える順で網を張ってからの秒。最初の時刻より前は ratio）。刻みの初めの時刻で引く。比が変わる刻みで
// 角速度は拘束の撃力で新しい比へ飛ぶ（慣性の分け方はエンジンに任せる）。
struct ShaftGearDesc {
    int a = -1, b = -1;
    double ratio = 1.0;
    const double* ratioTime = nullptr;   // v40
    const double* ratioValue = nullptr;  // v40（0 は使えない）
    std::size_t ratioCount = 0;
};
// 単純遊星（v38）: ω_sun + k ω_ring − (1 + k) ω_carrier = 0（k = 内歯車の歯数 / 太陽の歯数）。
// k = 1 は差動（carrier = 入力、sun・ring = 左右の出力: 入力の速度 = 出力の平均、出力のトルクは等しい）。
// 角速度の 1 行の拘束（3 本の軸）。
struct ShaftPlanetaryDesc {
    int carrier = -1, sun = -1, ring = -1;
    double k = 1.0;
};
// クラッチ（v39）: ω_a − ω_b = 0 の角速度の 1 行（b = -1 は動かない世界 = ブレーキ）。伝えるトルクは
// |τ| ≤ torque(t)（表が空なら上限なし）。viscosity の表があれば τ = viscosity(t) (ω_a − ω_b) の柔らかい行
// （値 0 = 伝えない、表が空なら固い）。表は時刻（増える順、網を張ってからの秒）と値の組の折れ線で、端の外は端の値。
struct ShaftClutchDesc {
    int a = -1, b = -1;
    const double* torqueTime = nullptr;
    const double* torque = nullptr;
    std::size_t torqueCount = 0;
    const double* viscosityTime = nullptr;
    const double* viscosity = nullptr;
    std::size_t viscosityCount = 0;
};
// 軸を Revolute のジョイント joint の相対回転（a が b に対して軸まわりに回る角速度、角度の向きは
// jointAngle と同じ）に結ぶ: 軸の角速度 = ジョイントの相対角速度。軸に掛かるトルクはジョイントの
// 2 体へ反対向きに返る。
struct ShaftJointLinkDesc {
    int shaft = -1;
    std::size_t joint = static_cast<std::size_t>(-1);
};
// 直流の電気モータ（軸 shaft を回す）: L di/dt = V - R i - Ke ω、軸へのトルク Kt i（反トルクは固定の
// ケース = 世界へ）。i は初め 0。
struct ElectricMotorDesc {
    int shaft = -1;
    double voltage = 0.0, resistance = 1.0, inductance = 0.0;
    double torqueConstant = 1.0, emfConstant = 1.0;
};
// トルク表のエンジン（v36。軸 shaft を回す）: 軸へのトルク = throttle × T(rpm)、rpm = ω 60 / 2π。
// T は (rpm[i], torque[i]) の折れ線（rpm は増える順、端の外は端の値）。tableCount = 0 なら
// T = defaultTorque の一定。反トルクは固定のケース = 世界へ。
struct ShaftEngineDesc {
    int shaft = -1;
    const double* rpm = nullptr;
    const double* torque = nullptr;
    std::size_t tableCount = 0;
    double defaultTorque = 0.0;
    double throttle = 1.0;
    // 回転数の制御器（v37）: targetRpm > 0 なら刻みの前に throttle を計算し直す（throttle は初めの値）。
    // e = targetRpm - 今の rpm、要るトルク (N m) = pGain e + dGain (e - 前の刻みの e)
    //   + iGain clamp(Σ e dt, -iRange, iRange)、throttle = clamp(要るトルク / T(rpm), 0, 1)
    // （T(rpm) が 0 以下なら 1）。単位は rpm と N m。
    double targetRpm = 0.0;
    double pGain = 0.0, dGain = 0.0, iGain = 0.0, iRange = 0.0;
};
// トルクコンバータ（v47）: 流体でつなぐ 2 本の軸（pump が入力、turbine が出力）。速度比 ν = ω_turbine / ω_pump
// で、ポンプへの反トルク M_p = geometry(ν) density diameter^5 ω_pump |ω_pump|（pump に −M_p）、タービンへの
// トルク M_t = efficiency(ν) M_p（turbine に +M_t）。ω は rad/s。表は (ν, 値) の折れ線（ν は増える順）で、
// 端の外は端の 2 点の直線で延ばす。|ω_pump| が十分小さい刻みはどちらも 0。刻みの前の角速度で計算して掛ける。
struct ShaftTorqueConverterDesc {
    int pump = -1, turbine = -1;
    const double* geometryRatio = nullptr;
    const double* geometry = nullptr;
    std::size_t geometryCount = 0;
    const double* efficiencyRatio = nullptr;
    const double* efficiency = nullptr;
    std::size_t efficiencyCount = 0;
    double density = 890.0;  // 油の密度 (kg/m^3)
    double diameter = 0.0;   // ポンプの径 (m)
};
// 油圧の網（v48）: 圧力を持つ節点と、流量を持つパイプ・ポンプでできた 1 次元の流れの網。端の番号は
// hydraulicNodes の並び、-1 はタンク（圧力 ShaftNetworkDesc::tankPressure で一定）。式（エンジンは同じ意味を
// 自分の解き方で満たす。刻みごとに陰に解くのが望ましい）:
//   節点: compliance dP/dt = 入る流量の和 − 出る流量の和（compliance = 溜まる体積 / 圧力）
//   パイプ: (ρ L / A) dQ/dt = P_from − P_to − R Q、R = 128 ρ ν L / (π d^4)（層流）、A = π d^2 / 4
//   ポンプ: 流量 Q = displacement ω（from → to）、軸へのトルク −displacement (P_to − P_from)
// キャビテーション（負圧の禁止）は扱わない。
struct HydraulicNodeDesc {
    double compliance = 1.0e-10;  // m^3/Pa（> 0）
    double pressure = 0.0;        // 初めの圧力 (Pa)
};
struct HydraulicPipeDesc {
    int from = -1, to = -1;
    double length = 1.0, diameter = 0.01;  // m
    double density = 800.0;                // kg/m^3
    double viscosity = 1.0e-5;             // 動粘度 (m^2/s)
    double flow = 0.0;                     // 初めの流量 (m^3/s、from → to が正)
    // v49: 流量を抑えるパイプ（定流量の弁）。maxFlow > 0 なら |Q| <= maxFlow（それを超える加速だけを止める）。
    // pumping なら必要なだけの圧力を足して Q = maxFlow（from → to）に保つ（流れを作る源になる）。
    double maxFlow = 0.0;
    bool pumping = false;
};
// 油圧のシリンダ（v49）: 直動ジョイント joint（body1 が body2 に対して axis の正へ動く向きが伸び）の
// 2 つの部屋を節点 in / out に結ぶ。伸びの速さ v で in の部屋の体積が areaIn v 増え（節点 in から
// areaIn v が出る）、out の部屋が areaOut v 減る（節点 out へ areaOut v が入る）。ジョイントの向きの力
// F = P_in areaIn − P_out areaOut を body1 に +、body2 に −。部屋の閉じた側にタンクの圧力は掛けない。
struct HydraulicCylinderDesc {
    std::size_t joint = static_cast<std::size_t>(-1);
    int in = -1, out = -1;  // 節点の番号（-1 はタンク）
    double areaIn = 0.0, areaOut = 0.0;  // m^2（> 0）
};
// リリーフ弁（v49）: 節点 node から to（-1 はタンク）へ drains 本の逃がし道。k 本目（0 始まり）は
// 圧力差 P_node − P_to が p_k = cracking + k (fullOpen − cracking) / (drains − 1)（drains = 1 なら cracking）を
// 超えている間だけ開き、(ρ L / a) dQ/dt = (P_node − P_to − p_k) − R Q、Q >= 0（a = area / drains、
// R は径 a の層流）。閉じている間 Q = 0。全部開くのは fullOpen で、それより上の圧力の上がりは止めない。
struct HydraulicReliefValveDesc {
    int node = -1, to = -1;
    double cracking = 0.0, fullOpen = 0.0;  // Pa（cracking < fullOpen、drains = 1 なら fullOpen は使わない）
    double area = 0.0;                      // 全部開いたときの面積 m^2（> 0）
    int drains = 6;
    double length = 0.1, density = 800.0, viscosity = 1.0e-5;
};
// スプール弁（v50）: 口（節点 ports）どうしの繋ぎ方を時刻で切り替える弁。段 s は時刻 times[s] から次の段の
// 時刻まで（times は増える順）。段 s では groups[s * portCount + k] が同じ非負の値の口どうしがつながり、
// 1 つの圧力を持つ（損失も慣性も無い合流。体積は保つので、つないだ刻みの圧力は柔らかさで重みを付けた平均）。
// -1 の口と、仲間の無い口は閉じている（その節点へ入るパイプは行き止まり）。times[0] より前はすべて閉じる。
// 段の切り替えは刻みの始めの時刻で決める（時刻 t から始まる刻みは t の段）。口にタンク（-1）は使えない。
struct HydraulicSpoolValveDesc {
    const int* ports = nullptr;  // 節点の番号
    std::size_t portCount = 0;
    const double* times = nullptr;  // 段の始まりの時刻 (s)
    std::size_t stageCount = 0;
    const int* groups = nullptr;  // stageCount * portCount
};
struct HydraulicPumpDesc {
    int shaft = -1;  // 回す軸（shafts の番号）
    int from = -1, to = -1;
    double displacement = 0.0;  // m^3/rad（> 0）
};
// 直前の step の後の値。
struct HydraulicPipeState {
    double flow = 0.0;  // m^3/s
};
struct HydraulicPumpState {
    double flow = 0.0;    // m^3/s
    double torque = 0.0;  // 軸に掛けたトルク (N m)
};
struct HydraulicCylinderState {  // v49
    double force = 0.0;     // ジョイントの向きの力 (N、伸ばす向きが正)
    double velocity = 0.0;  // 伸びの速さ (m/s)
};
struct HydraulicReliefValveState {  // v49
    double flow = 0.0;  // 逃がした流量の和 (m^3/s)
    int open = 0;       // 開いている逃がし道の数
};
// 燃焼エンジン（v51。軸 shaft を回す、反トルクは固定のケース = 世界へ）: 平均値エンジンモデル。状態は
// 吸気の圧力 p（Pa）と軸の角速度 ω（rad/s）。rpm = 60 ω / 2π、n = ω / 2π（回転/s）。定数は p_a = 101325 Pa・
// T_a = 298 K（外気）、T_im = 300 K、R = 287 J/(kg K)、γ = 1.4、吸気の容積 V_im = 1.1 displacement。
//   dp/dt = R T_im / V_im (m_at - m_ac)
//   m_at = p_a / sqrt(R T_a) A_max (1 - cos α) Ψ(p / p_a)（絞りを通る空気）
//     Ψ(Π) = sqrt(2γ/(γ-1) (Π^(2/γ) - Π^((γ+1)/γ)))、Π < (2/(γ+1))^(γ/(γ-1)) は臨界の値、
//     Π > 0.99 は Ψ(0.99) から Π = 1 で 0 になる直線（Π ≥ 1 は 0）
//   m_ac = ν(rpm) displacement n p / (revolutions R T_im)（シリンダへ入る空気）
//     ν(rpm) = volumetric max(0.05, 1 - volumetricCurve (rpm / maxTorqueRpm - 1)^2)
//   軸へのトルク M = m_ac heatValue η / (airFuel ω)（= ω に依らない形で計算する）
//                    - displacement / (2π revolutions) (1e5 (cfr0 + cfr1 k + cfr2 k^2) + p_a - p)、k = rpm / 1000
//   絞りの開き α = idleAngle + throttle(t) (maxAngle - idleAngle)（度で与える、throttle は 0〜1 に丸める）
// 公開しない係数 A_max（絞りの最大の面積）と η（熱効率）は、網を張るときに次の 2 つの釣り合いから決める:
//   (1) α = idleAngle・rpm = idleRpm で dp/dt = 0 の p のとき M = 0（スロットル 0・負荷なしで idleRpm に釣り合う）
//   (2) α = maxAngle・rpm = maxTorqueRpm で dp/dt = 0 の p のとき M = maxTorque
// p は初め (1) の圧力。刻みごとに刻みの前の ω で p を陰的 Euler で進め、新しい p の M を陽に掛ける。
// ω の初めは軸の w0（ふつう idleRpm に合わせる）。rpm > maxRpm（> 0 のとき）になったら止まり、以後 M = 0。
// throttle は (throttleTime[i], throttle[i]) の折れ線（時刻は網を張ってからの秒・増える順、端の外は端の値、
// 空なら 0）。
struct ShaftCombustionEngineDesc {
    int shaft = -1;
    double displacement = 0.0;  // m^3
    double maxTorque = 0.0, maxTorqueRpm = 0.0, idleRpm = 0.0, maxRpm = 0.0;
    double cfr0 = 0.97, cfr1 = 0.15, cfr2 = 0.05;  // bar
    double airFuel = 14.6, heatValue = 42.5e6;
    double volumetric = 0.92, volumetricCurve = 0.9;
    double idleAngle = 10.0, maxAngle = 90.0;  // 度
    double revolutions = 2.0;
    const double* throttleTime = nullptr;
    const double* throttle = nullptr;
    std::size_t throttleCount = 0;
};
// 配列は呼び出しの間だけ有効。
struct ShaftNetworkDesc {
    const ShaftDesc* shafts = nullptr;
    std::size_t shaftCount = 0;
    const ShaftGearDesc* gears = nullptr;
    std::size_t gearCount = 0;
    const ShaftJointLinkDesc* jointLinks = nullptr;
    std::size_t jointLinkCount = 0;
    const ElectricMotorDesc* motors = nullptr;
    std::size_t motorCount = 0;
    const ShaftEngineDesc* engines = nullptr;  // v36
    std::size_t engineCount = 0;
    const ShaftPlanetaryDesc* planetaries = nullptr;  // v38
    std::size_t planetaryCount = 0;
    const ShaftClutchDesc* clutches = nullptr;  // v39
    std::size_t clutchCount = 0;
    const ShaftTorqueConverterDesc* torqueConverters = nullptr;  // v47
    std::size_t torqueConverterCount = 0;
    const HydraulicNodeDesc* hydraulicNodes = nullptr;  // v48
    std::size_t hydraulicNodeCount = 0;
    const HydraulicPipeDesc* pipes = nullptr;  // v48
    std::size_t pipeCount = 0;
    const HydraulicPumpDesc* pumps = nullptr;  // v48
    std::size_t pumpCount = 0;
    const HydraulicCylinderDesc* cylinders = nullptr;  // v49
    std::size_t cylinderCount = 0;
    const HydraulicReliefValveDesc* reliefValves = nullptr;  // v49
    std::size_t reliefValveCount = 0;
    const HydraulicSpoolValveDesc* spoolValves = nullptr;  // v50
    std::size_t spoolValveCount = 0;
    const ShaftCombustionEngineDesc* combustionEngines = nullptr;  // v51
    std::size_t combustionEngineCount = 0;
    double tankPressure = 0.0;  // v48（Pa）
};
// 実行中に書くシャフト網の値（v52）。index は setShaftNetwork に渡した配列の並び。
//   GearRatio      = 歯車 gears[index] の比（ω_b = ratio ω_a。0 は無視してよい）
//   ClutchTorque   = クラッチ clutches[index] の伝えるトルクの上限 N m（0 以上。b の無いクラッチ = ブレーキも同じ）
//   EngineThrottle = 燃焼エンジン combustionEngines[index] のスロットル（0〜1）
// 書いた値は次の step から、書き直すか網を張り直すまで、文書の時刻表（ratios / torque / throttle）に代わって効く。
enum class ShaftInput : int { GearRatio = 0, ClutchTorque = 1, EngineThrottle = 2 };

struct ShaftState {
    double angle = 0.0;  // 初めからの回転角 (rad)
    double w = 0.0;      // 角速度 (rad/s)
};
struct ElectricMotorState {
    double current = 0.0;  // 電流 (A)
    double torque = 0.0;   // 軸へのトルク Kt i (N m)
};

// 四面体のソフトボディ（v46、addSoftTetra）。配列は呼び出しの間だけ有効。
struct SoftTetraDesc {
    const Vec3* vertices = nullptr;  // 頂点（ボディのローカル）
    std::size_t vertexCount = 0;
    const int* tetrahedra = nullptr;  // 4 個で 1 つの四面体の頂点番号（向きはエンジンが揃える）
    std::size_t tetraCount = 0;
    double youngsModulus = 1.0e6;  // Pa
    double poissonsRatio = 0.3;
    double density = 1000.0;  // kg/m^3（質量 = 密度 x 四面体の体積の和）
    double dampingTime = -1.0;  // 内部の減衰の時間 (s)。負 = エンジンの既定
};

struct RayHit {
    double distance = 0.0;           // 始点から当たった点までの距離 (m)
    Vec3 point;                      // 当たった点（ワールド）
    Vec3 normal;                     // 当たった面の外向きの単位法線（始点の側を向く。ワールド）
    std::size_t body = kInvalidBody; // 当たったボディの番号
};

// ジョイントの種類（値は固定。Charon の JointType と同じ並び）。意味は Charon の
// physics/PhysicsTypes.h の JointType と JointSpec が正で、要点だけここに書く。
enum class JointKind : int {
    Fixed = 0,        // 溶接
    Revolute = 1,     // 軸まわりの回転だけ
    Spherical = 2,    // 位置だけ拘束
    Prismatic = 3,    // 軸方向のスライドだけ
    Distance = 4,     // 2 点の距離を保つ（distance 0 = 張ったときの距離。端点は下の約束）
    Universal = 5,    // 自在継手（axis = シャフト）
    Cylindrical = 6,  // 軸まわりの回転 + 軸方向のスライド
    Planar = 7,       // axis = 面の法線
    PointLine = 8,    // axis = 線
    PointPlane = 9,   // axis = 面の法線
    Gear = 10,        // ratio・anchor2 / axis2・epicyclic
    Screw = 11,       // pitch m / 回転
    Spring = 12,      // 2 点間のばね・ダンパ（拘束ではなく力）
    Bushing = 13,     // 並進・回転の剛性と減衰
    SlideUniversal = 14,  // 直動 + 自在継手（v18。下の約束）
    Spline = 15,      // 点列を通る曲線に沿って動く（v27。下の約束）
    Rope = 16,        // 点列を順に通る縄（v33。途中の点は縄が摩擦なしで滑る。下の約束）
};
enum class MotorKind : int { None = 0, Speed = 1, Position = 2, Force = 3 };

// 張るときの約束（Charon の Chrono 版と同じ意味）:
// - anchor / axis はワールド座標（張る瞬間のボディの姿勢で各ボディのローカルへ直す）。
// - 回転の符号: 軸まわりの角度・速度・トルクは「b から見た a の回転」が axis まわりに
//   右ねじで正。直動も「b から見た a の変位」が axis の向きで正。
// - 角度・位置の 0 は張った瞬間の姿勢（range も position モータの目標もそこから）。
// - Spring の端は各ボディの中心、固定のボディなら anchor。distance 0 = 張ったときの距離。
// - Distance の端点（v16）: hasAnchor2 なら anchor（a の上の点）と anchor2（b の上の点）。どちらも
//   ワールド座標で、張る瞬間の姿勢で各ボディのローカルへ直す（b が地面ならワールドの点）。
//   hasAnchor2 でなければ各ボディの中心（v15 までと同じ）。
//   range（limited）は「端点の距離 - 保つ長さ」(m) の幅で、書けば長さを固定せずこの幅に収める。
//   上限 0・下限 <= -長さ = 縄（短くはなれるが長くはなれない）。
//   Revolute の stiffness / damping は軸まわりの回転ばね（0 = 張った角度）、Prismatic は
//   両体の中心間の直線ばね。
// - モータは Revolute / Prismatic と Universal（v15）。target は rad/s・rad・N·m（直動は m/s・m・N）。
//   Universal は speed / position だけで、十字軸の 2 本に別の目標（motorTarget / motorTarget2）。
//   十字軸はジョイントのフレーム（Z を axis へ最短の回転で向けたもの。張ったときの姿勢）の
//   X（1 本目、a に付く）と Y（2 本目、b に付く）。角度・速度の符号は上と同じ「b から見た a」。
//   モータと range は併用しない（Charon が range を落として渡す）。
// - Screw の範囲とモータ（v54）: ねじは回転と並進が pitch で結ばれた 1 自由度なので、range（limited）は
//   軸方向の位置 (m) の幅で書く（Prismatic と同じ「b から見た a の変位」を axis へ写した長さ、
//   0 = 張った姿勢、capture なら戻したときの姿勢）。モータは Speed だけで、motorTarget は axis まわりの
//   回転の速さ（rad/s、符号は上と同じ）、motorMaxForce はその回転のトルクの上限 (N·m)。速さ 0・小さな
//   上限で「決まった大きさの摩擦」の代わりになる（並進の摩擦 F は、ねじで結ばれていれば仕事が同じ
//   F x pitch / 2π のトルクに直して足せる）。範囲とモータは併用できる。持たないエンジンは log で知らせて
//   無視してよい。
// - SlideUniversal（v18）: axis に沿った並進 1 つと、axis に直交する 2 つの回転が自由。axis に
//   直交する並進 2 つと axis まわりの回転（ねじれ）を止める。並進の軸は a と一緒に回した axis で、
//   b の anchor の点が「a の anchor を通る a の軸の線」の上を滑る。並進の位置は「b から見た a の
//   変位」をその軸へ写した長さ（Prismatic と同じ符号、0 = 張った位置）で、range（limited）は
//   その幅 (m)。モータ・ばね・遊びは無い（受けないエンジンは断ってよい）。
// - Spherical のコーン制限とねじれの範囲（v19）: フレーム（Z を axis へ最短の回転で向けたもの。
//   張ったときの姿勢で a と b の両方に付ける）で、a の Z（a と一緒に回した axis）が b の Z を中心の
//   楕円のコーンに収まる。coneAngle1 はフレームの X へ倒れる向き（Y まわりの回転）の半角、
//   coneAngle2 は Y へ倒れる向きの半角 (rad、0 < 角 < pi/2)。負 = コーン無し。片方だけ正なら
//   もう片方も同じ値（円のコーン）。range（limited）は a の Z まわりのねじれの幅 (rad。
//   「b から見た a」が右ねじで正、0 = 張った姿勢、-pi < lo <= hi < pi)。ねじれは a の Z が b の Z と
//   真逆に近いと決まらないので、コーンと一緒に使うのが前提。受けないエンジンは log で知らせて無視してよい。
// - ジョイントの摩擦（v20）: friction > 0 なら、拘束していない自由度（hinge は軸まわりの回転、slide は
//   軸に沿う並進、cylindrical はその両方、ball は回転の 3 自由度それぞれ）に、動きと逆向きの摩擦を
//   掛ける。摩擦の大きさの上限 = friction x |ジョイントが位置を保つ反力 (N)|（クーロンの摩擦。止まって
//   いれば上限まで保つ）。回転の自由度ではトルク (N m) の上限なので、friction は軸の半径を含めた
//   長さ (m) として読む。coneFriction > 0 なら、球ジョイントの a の Z がコーンの縁に当たっている間、
//   縁に沿って滑る動きと a の Z まわりの回転に friction = coneFriction x |縁が押し返す力| の摩擦を
//   掛ける（縁から離れていれば効かない）。どちらも負 = 摩擦なし。持たないエンジンは log で知らせて
//   無視してよい。
// - Spline（v27）: a の anchor の点を、points（ワールド座標の点列、pointCount >= 2 個、順に通る）を
//   通る 3 次の補間曲線の上に保ち、a の axis を曲線の接線に揃える。自由なのは曲線に沿う並進と
//   接線まわりの回転の 2 つ。twistLocked = true なら接線まわりの回転を止める: 張ったときの a の横の
//   向き（axis と世界の +Y の外積）を、いつも世界の +Y と直交に保つ（曲線が上り下りしても横へ転ばない。
//   axis が真上・真下のときは決まらないので、受けないエンジンは log で知らせて無視してよい）。曲線は区間ごとの 3 次の
//   エルミート曲線で、点 i の接線は (1 - tension) x (P[i+1] - P[i-1]) / 2（tension 0 = Catmull-Rom、
//   端の点は外に同じ点があるとみなす = 片側の差の半分。tension は 0..1）。曲線は b に付く（b は地面か固定のボディ。動くボディを
//   受けないエンジンは断ってよい）。a は張る瞬間に曲線の一番近い点へ付く（anchor が曲線から
//   離れていれば、その分だけ張った直後に引き寄せられる）。並進の正の向きは a の axis の向き
//   （曲線の点の順とは関係ない）。モータは Speed だけ（motorTarget = 曲線に沿う速さ m/s、
//   motorMaxForce は N）。range（limited）は曲線の端から外へ出られる長さ (m): limitLo（<= 0）は
//   axis の逆向きの端、limitHi（>= 0）は axis の向きの端の先（端の先は接線の延長の直線）。
//   ばね・遊び・柔らかさは無い（受けないエンジンは log で知らせて無視してよい）。
//   points の配列は addJoint の呼び出しの間だけ有効なので、エンジンが写して持つ。
// - Rope（v33）: points（ワールド座標の点列、pointCount >= 2 個）を順に通る 1 本の縄。点 i は
//   pointOwners[i] のもの（0 = 世界に固定、1 = a、2 = b）で、張る瞬間の姿勢でそのボディのローカルへ
//   直して一緒に動く。縄は区間の長さの和 sum |P[i+1] - P[i]| が保つ長さ（distance、0 = 張ったときの
//   和）を超えないように引くだけ（短くはなれる = たるむ。押さない）。途中の点はアイ / 滑車: 縄は
//   その点を摩擦なしで滑るので、縄の張力 T はどの区間でも同じで、点 i には
//   T x (u[i] - u[i-1])（u[i] は P[i] から P[i+1] への単位ベクトル。端の点は片側だけ）が掛かる。
//   縄の質量・太さ・曲げ・当たりは無い。jointReaction の force は張力 T (N)、torque は 0。
//   linCompliance は縄の伸びの柔らかさ (m/N、負 = エンジンの既定)、complianceDamping はその減衰の
//   時定数。モータ・range・ばね・遊び・摩擦は無い（受けないエンジンは log で知らせて無視してよい）。
//   points と pointOwners の配列は addJoint の呼び出しの間だけ有効なので、エンジンが写して持つ。
// - breakForce > 0 なら、反力の大きさ (N) がそれを超えたステップで外す（張った直後の
//   数ステップは反力が落ち着かないので見なくてよい）。外したものは takeBrokenJoints で返す。
struct JointDesc {
    JointKind kind = JointKind::Revolute;
    std::size_t a = 0, b = 0;  // b は地面（固定のボディ）のこともある
    Vec3 anchor;
    Vec3 axis{0.0, 1.0, 0.0};
    double distance = 0.0;
    // 可動範囲。モータ（motor）と同時に立つことがある: 両方を掛けられるならそうし、
    // 掛けられないなら範囲を無視して log で知らせる。
    bool limited = false;
    double limitLo = 0.0, limitHi = 0.0;
    MotorKind motor = MotorKind::None;
    double motorTarget = 0.0;
    // Universal の 2 本目の十字軸の目標（v15。単位は motorTarget と同じ）。他の種類では使わない。
    double motorTarget2 = 0.0;
    // Speed / Position モータが出せる力の大きさの上限（v4。回転は N·m、直動は N）。
    // 負 = 上限なし。0 = 力を出さない（自由に動く）。持たないエンジンは log で知らせて無視してよい。
    double motorMaxForce = -1.0;
    // Speed / Position モータの柔らかさ（v32）。モータが目標を守るときに、出している力 1 あたり
    // どれだけ目標から外れてよいか。Speed は速さのずれ (m/s または rad/s) / 力 (N または N·m)、
    // Position は位置のずれ (m または rad) / 力。負 = エンジンの既定のまま、0 = エンジンが許す
    // かぎり固く。力の上限ちょうどで重さを支えるブレーキなどで、既定の柔らかさによる這い
    // （速さ = 柔らかさ x 力）を消すのに使う。減衰は complianceDamping と同じ値を使ってよい。
    // 持たないエンジンは log で知らせて無視してよい。
    double motorCompliance = -1.0;
    double stiffness = 0.0, damping = 0.0;
    double breakForce = 0.0;
    // 破断の判定の仕方（v12）。true なら反力から軸方向の成分を除き、軸に垂直な成分の
    // 大きさを breakForce と比べる（軸 = axis を体と一緒に回した今の向き。ヒンジが軸の
    // 向きに重さを支えたまま、横へ引きはがす力で切れる）。false = 反力の大きさ全体。
    bool breakLateral = false;
    double ratio = 1.0;
    double pitch = 0.01;
    bool epicyclic = false;
    bool hasAnchor2 = false, hasAxis2 = false;
    Vec3 anchor2;
    Vec3 axis2{0.0, 0.0, 1.0};
    double rotStiffness = 0.0, rotDamping = 0.0;
    // 拘束の柔らかさ（v3）。ジョイントが止めている向き（並進・回転）を、どれだけ力で
    // 譲るか。linCompliance は並進 (m/N)、rotCompliance は回転 (rad/(N·m))、
    // complianceDamping はその柔らかさの減衰の時定数 (s)。負 = エンジンの既定のまま、
    // 0 = エンジンが許すかぎり固く。持たないエンジンは log で知らせて無視してよい。
    double linCompliance = -1.0, rotCompliance = -1.0;
    // 軸の向きだけの柔らかさ（v13）。axis に沿った並進（linComplianceAxial）と axis まわりの
    // 回転（rotComplianceAxial）に、上の値の代わりに掛ける（軸 = 張ったときの axis を体と一緒に
    // 回した向き）。負 = 上の値と同じ。軸に垂直な 2 向きは上の値のまま。その向きを止めていない
    // ジョイント（ヒンジの軸まわりなど）では意味を持たない。減衰の時定数は、柔らかさを書いた
    // 向き（上の値・軸の値のどちらか）へ掛ける。持たないエンジンは log で知らせて無視してよい。
    double linComplianceAxial = -1.0, rotComplianceAxial = -1.0;
    double complianceDamping = -1.0;
    // 拘束の遊び（v5）。ジョイントが止めている向きを、張った姿勢から ±この量までは自由に
    // 動かし、超えたところで止める。linSlack は並進 (m)、rotSlack は回転 (rad)。各向きに
    // 同じ値（全幅はその 2 倍）。負 = 遊びなし（いつもの拘束）。weld / hinge / slide /
    // cylindrical で意味を持つ。持たないエンジンは log で知らせて無視してよい。
    double linSlack = -1.0, rotSlack = -1.0;
    // 球ジョイントのコーン制限の半角（v19。rad、負 = コーン無し）。意味は上の約束。
    double coneAngle1 = -1.0, coneAngle2 = -1.0;
    // ジョイントの摩擦の係数（v20。負 = 摩擦なし）。意味は上の約束。
    double friction = -1.0, coneFriction = -1.0;
    // ジョイントの行をどの解き方で解くかのエンジンへの希望（v41。FrictionSolve と同じ並び:
    // Default = エンジン任せ・Direct = 直接法・Iterative = 反復法・Split = 両方 = 直接法で解いた上で
    // 反復法の接触・摩擦の解きにも加える）。長い鎖を接触で支える物（木・梁）では、接触の摩擦を
    // 反復法で解くエンジンだと、鎖を直接法だけで解くと摩擦が鎖の重さを支えきれず滑ることがある。
    // 持たないエンジンは無視してよい。
    FrictionSolve solve = FrictionSolve::Default;
    // 戻したときに今の姿勢でつなぎ直す（v44）。setJointEnabled(true) で戻すとき、張ったときの 2 体の
    // 相対の姿勢ではなく、その時の相対の姿勢を保つようにつなぐ（つなぐ点は body1 側の張ったときの点の
    // まま）。enabled="false" で始めて、触れたら戻す吸着のグリッパなどに使う。持たないエンジンは
    // 無視してよい（張ったときの姿勢へ引き戻す）。
    bool captureOnEnable = false;
    // 曲線に沿うジョイントの点列（v27。ワールド座標、呼び出しの間だけ有効）・補間の張り・
    // 接線まわりの回転を止めるか。意味は上の約束。他の種類では使わない。
    const Vec3* points = nullptr;
    std::size_t pointCount = 0;
    double tension = 0.0;
    bool twistLocked = false;
    // 縄（v33）の点の持ち主（pointCount 個、0 = 世界・1 = a・2 = b。呼び出しの間だけ有効）。
    // 縄の点は points を使う。他の種類では使わない。
    const int* pointOwners = nullptr;
};

class World {
public:
    // プラグインの中で delete する。
    virtual void destroy() = 0;

    // 表示名（ログ・/stats の engine）。プラグインが持ち続ける文字列。
    virtual const char* name() const = 0;

    // ---- 系 ----
    virtual void step(double dt) = 0;
    virtual double lastStepMs() const = 0;
    virtual void setGravity(const Vec3& g) = 0;
    virtual void setNumThreads(int threads) = 0;
    // 全ボディ共通の接触材質。rolling は転がり抵抗の係数（m、Chrono の rolling friction と
    // 同じ意味）、spinning は回転抵抗（同）。持たないエンジンは無視してよい。
    virtual void setSurfaceMaterial(float friction, float restitution) = 0;
    virtual void setRollingFriction(float rolling, float spinning) = 0;
    // 速度の減衰: v *= exp(-k dt)（Charon の Chrono 版と同じ式）。
    virtual void setDamping(double linearPerSecond, double angularPerSecond) = 0;

    // ---- ボディの追加（戻り値は番号、作れなければ kInvalidBody）----
    // density は kg/m^3（質量 = 密度 × 形の体積）。extras は追加の当たり形状。
    virtual std::size_t addBox(const Vec3& size, double density, const Pose& pose, bool fixed,
                               const Shape* extras, std::size_t extraCount) = 0;
    virtual std::size_t addSphere(double radius, double density, const Pose& pose, bool fixed,
                                  const Shape* extras, std::size_t extraCount) = 0;
    // 形の無いボディ（extras だけが当たる）。mass は kg。
    virtual std::size_t addFrame(double mass, const Pose& pose, bool fixed, const Shape* extras,
                                 std::size_t extraCount) = 0;
    // 凸包（点はボディのローカル）。ボディの原点 = pose（重心はエンジンが別に持つ）。
    virtual std::size_t addConvexHull(const Vec3* points, std::size_t pointCount, double mass,
                                      const Pose& pose, const Shape* extras,
                                      std::size_t extraCount) = 0;
    // 三角メッシュ（v17。凹形状のまま当てる。文書の <geom type="mesh" collision="trimesh">）。
    // vertices はボディのローカル、indices は 3 個ずつで 1 つの三角形（反時計回りが外向き、
    // triangleCount 個 = 3 x triangleCount 個の添字）。配列は呼び出しの間だけ有効なので
    // エンジンが写して持つ。ボディの原点 = pose（重心・慣性はエンジンが形から決めてよい。
    // Charon の組み込みの物理は重心 = 原点・慣性 = 外接箱の均質な箱）。mass は kg。
    // 作れなければ kInvalidBody を返す（Charon は凸包へ倒す）。
    virtual std::size_t addTriangleMesh(const Vec3* vertices, std::size_t vertexCount,
                                        const int* indices, std::size_t triangleCount,
                                        double mass, const Pose& pose, bool fixed,
                                        const Shape* extras, std::size_t extraCount) = 0;
    // 凸包の部品を複数持つ 1 つの動くボディ（v21。凸分解した形。文書の
    // <geom type="mesh" parts="true">）。points に部品の点を続けて並べ、partSizes[i] が
    // i 番目の部品の点の数（partCount 個、合計 = pointCount）。点はボディのローカル。
    // 配列は呼び出しの間だけ有効。部品ごとに点の凸包を当たり形状にする。mass は全体の kg で、
    // 部品の体積で分ける。重心・慣性は部品の和から決める（重なりは数え直さなくてよい）。
    // ボディの原点 = pose（重心は原点からずれてよい。読み出す姿勢も原点の姿勢）。
    // 作れなければ kInvalidBody を返す（Charon は凸包 1 つへ倒す）。
    virtual std::size_t addConvexParts(const Vec3* points, std::size_t pointCount,
                                       const std::size_t* partSizes, std::size_t partCount,
                                       double mass, const Pose& pose, const Shape* extras,
                                       std::size_t extraCount) = 0;

    // ---- ボディ ----
    virtual std::size_t bodyCount() const = 0;
    virtual bool bodyActive(std::size_t id) const = 0;
    virtual void disableBody(std::size_t id) = 0;
    virtual Pose bodyPose(std::size_t id) const = 0;
    // 置き直す（速度は 0 にする）。
    virtual void placeBody(std::size_t id, const Pose& pose) = 0;
    // 固定する / 外す（固定するときは速度も 0）。
    virtual void setBodyFixed(std::size_t id, bool fixed) = 0;
    virtual bool bodyFixed(std::size_t id) const = 0;
    virtual double bodyMass(std::size_t id) const = 0;
    virtual Vec3 bodyVelocity(std::size_t id) const = 0;
    virtual Vec3 bodyAngularVelocity(std::size_t id) const = 0;
    virtual Vec3 bodyPointVelocity(std::size_t id, const Vec3& worldPoint) const = 0;
    virtual void setBodyVelocity(std::size_t id, const Vec3& linear, const Vec3& angular) = 0;
    // 力を次の 1 ステップのあいだ掛ける（固定の物には掛けない）。
    virtual void applyForce(std::size_t id, const Vec3& force) = 0;
    virtual void applyForceAtPoint(std::size_t id, const Vec3& force, const Vec3& worldPoint) = 0;
    // このボディだけ重力を切る / 戻す（v2。既定はオン）。
    virtual void setBodyGravity(std::size_t id, bool enabled) = 0;

    // ---- 接触（直前の step の）----
    // 全部の数を返し、out に max 個まで書く。
    virtual std::size_t contacts(Contact* out, std::size_t max) const = 0;

    // ---- ジョイント（v2）。番号は 0 から張った順、removeAllJoints で全部外す ----
    // 受けない種類・張れないときは kInvalidJoint（理由はプラグインがログへ）。
    virtual std::size_t addJoint(const JointDesc& desc) = 0;
    virtual void removeAllJoints() = 0;
    virtual std::size_t jointCount() const = 0;
    // モータの目標値を書き換える（モータの無いジョイントは false）。Universal は 1 本目の十字軸だけ。
    virtual bool setJointMotorTarget(std::size_t joint, double target) = 0;
    // 直前の step の反力の大きさ（N と N·m。Spring はばね力）。外れた・無いなら false。
    virtual bool jointReaction(std::size_t joint, double& force, double& torque) const = 0;
    virtual bool jointBroken(std::size_t joint) const = 0;
    // 前回の呼び出しから外れたジョイントの番号。全部の数を返し、out に max 個まで書く
    // （書けなかったぶんは次の呼び出しで返す）。
    virtual std::size_t takeBrokenJoints(std::size_t* out, std::size_t max) = 0;

    // ---- 重力場（v6）----
    // 場を入れ替える（意味は GravityField の宣言）。Uniform に戻すと setGravity の重力に戻る。
    // 持たないエンジンは log で知らせて一様な重力のままでよい。
    // 実行中も呼ばれる（制御器が中心・強さを動かすときは毎ステップ。次の step から効かせる）。
    virtual void setGravityField(const GravityField& field) = 0;

    // ---- ボディごとの接触材質（v7）----
    // このボディの摩擦係数・反発係数・転がり抵抗（m、setRollingFriction と同じ意味。回転抵抗にも
    // 同じ値を使う）。負の欄は「全ボディ共通の値（setSurfaceMaterial / setRollingFriction）に従う」。
    // 実行中に呼んでもよい（次の step から効く）。反発係数は 1 を超えて来ることがある（文書は 4 まで。
    // 跳ねるたびに速くなる接触）。受けないエンジンは 1 に丸めてよい。
    virtual void setBodySurface(std::size_t id, float friction, float restitution, float rolling) = 0;
    // 接触する 2 体の摩擦・反発の合わせ方（SurfaceCombine の値）。転がり抵抗はいつも小さいほう
    // （Charon の Chrono 版と同じ）。
    // 持たないエンジンは log で知らせて自分の決め方のままでよい。
    virtual void setSurfaceCombine(int mode) = 0;

    // ---- 面の速度（v8）----
    // このボディの面が velocity（m/s、ボディの座標 = ボディと一緒に回る）で動いているものとして
    // 接触を解く（コンベア）。接触の接平面に投影した成分だけが効く。摩擦は、2 体それぞれの
    // 「面の点の速度 = 体の速度 + その体の面の速度」の差を 0 にしようとする（摩擦の上限まで）。
    // 例: 止まった板に (1,0,0) → 載った物は +x へ 1 m/s で運ばれる。床に置いた物そのものに
    // (1,0,0) → 物は -x へ 1 m/s で進む（キャタピラと同じ）。2 体とも持てば差で決まる。
    // 零 = 無し（既定）。実行中に呼んでもよい。
    // 持たないエンジンは log で知らせて無視してよい。
    virtual void setBodySurfaceVelocity(std::size_t id, const Vec3& velocity) = 0;

    // ---- 折れ線に沿う面の速度（v28）----
    // 面の速度を接触点ごとに決める（曲がる・折り返すコンベア、長円の履帯）。points（count 個、
    // ボディの座標 = ボディと一緒に動く）を順につないだ折れ線を経路とし、接触点（ボディの座標）に
    // 一番近い線分 i（3 次元の距離、同じ距離なら番号の小さいほう）を選んで、その点の面の速度を
    // normalize(points[i+1] - points[i]) x speed（m/s、ボディの座標）とする。線分の間の向きはぼかさない。
    // つなぎ目: 一番近いのが隣り合う 2 本の線分が共有する点 v（角の外側の扇形）のときは、接触点が v より
    // 経路の先にあれば（(p - v)・(前の線分の向き + 次の線分の向き) > 0）次の線分、そうでなければ前の線分の
    // 向きにする（角を回り損ねた物が前の向きのまま外へ運ばれ続けないため）。閉じた輪（最初の点 = 最後の点）は
    // 最後の線分と最初の線分もつなぎ目とみなす。
    // 両端の先の点も一番近い線分（端の線分）の向きになる。閉じた輪にするときは最初の点を最後にもう一度
    // 置く（自動では閉じない）。speed は負でもよい（逆向き）。速度の効き方（接平面に投影した成分だけ・
    // 摩擦で 2 体の面の点の速度をそろえる）は setBodySurfaceVelocity と同じ。
    // count が 2 以上の間は、このボディの setBodySurfaceVelocity の値の代わりにこちらが効く。
    // count < 2 で経路を外す（setBodySurfaceVelocity の値に戻る）。長さ 0 の線分は向きを持たない
    // （その線分が一番近い点は面の速度 0）。points は呼び出しの間だけ有効（エンジンは写して持つ）。
    // 実行中に呼んでもよい（速さを変えるときは同じ点で呼び直す）。
    // 持たないエンジンは log で知らせて無視してよい。
    virtual void setBodySurfacePath(std::size_t id, const Vec3* points, std::size_t count,
                                    double speed) = 0;

    // ---- 回転の面の速度（v31）----
    // 面が回っているものとして接触点ごとに面の速度を決める（回る円盤・ターンテーブルのコンベア）。
    // omega（rad/s、ボディの座標）の軸が center（ボディの座標 m）を通るとして、接触点 p（ボディの座標）の
    // 面の速度を omega x (p - center)（m/s、ボディの座標）とする。radius > 0 なら、軸からの距離
    // （p - center の omega に垂直な成分の長さ）が radius 以上の点は 0（radius <= 0 = 限りなし）。
    // 速度の効き方（接平面に投影した成分だけ・摩擦で 2 体の面の点の速度をそろえる）は setBodySurfaceVelocity と同じ。
    // omega が零でない間は、このボディの setBodySurfaceVelocity の値の代わりにこちらが効く
    // （setBodySurfacePath の経路があれば経路が先）。omega が零で外す。実行中に呼んでもよい。
    // 持たないエンジンは log で知らせて無視してよい。
    virtual void setBodySurfaceSpin(std::size_t id, const Vec3& omega, const Vec3& center,
                                    double radius) = 0;

    // ---- 質量の分布（v9）----
    // inertia: ボディの軸の主慣性モーメント（kg m^2）。0 以下の成分は形と質量から出した値のまま。
    // comOffset: 重心のずらし（ボディのローカル、m）。ボディの原点（bodyPose が返す位置、
    // placeBody で置く位置、形の置き場所）は動かさず、重さの中心だけを動かす。重力・慣性・
    // 角運動量は重心で効く。applyForce は重心へ掛ける。bodyVelocity は原点の速度ではなく
    // 重心の速度（今までどおり「ボディの速度」= 重心）。質量は変えない。
    // 追加の直後（step の前）に 1 度呼ばれる。持たないエンジンは log で知らせて無視してよい。
    virtual void setBodyMassProperties(std::size_t id, const Vec3& inertia, const Vec3& comOffset) = 0;

    // ---- 衝突レイヤ（v10）----
    // layer: ボディの層（0〜7。呼ばれないボディは 0）。noCollideMask: このボディが当たらない層の
    // ビット（bit L = 層 L）。2 体 A・B は「A の mask が B の層を含む」か「B の mask が A の層を含む」
    // とき当たらない（片側が拒めば当たらない。接触も生まれない）。同じ層の他のボディどうしの当たりは
    // 変えない（mask を持たないボディどうしは今までどおり当たる）。
    // 既定（層 0・mask 0）でないときだけ、追加の直後（step の前）に 1 度呼ばれる。
    // 持たないエンジンは log で知らせて無視してよい。
    virtual void setBodyCollisionLayer(std::size_t id, int layer, unsigned noCollideMask) = 0;

    // ---- 接触の固さ（v11）----
    // youngsModulus: ボディの形の接触の固さ（ヤング率 Pa。文書の <geom young>）。負 = エンジンの既定に戻す。
    // 2 体の値の合わせ方と、ヤング率から接触のばねへの換算（接触の面積・形の扱い）はエンジンに任せる
    // （直列 E1 E2 / (E1 + E2) を勧める）。剛体どうしの接触を固いまま解くエンジンは log で知らせて
    // 無視してよい。0 以上のときだけ追加の直後（step の前）に 1 度呼ばれ、実行中の物性の変更では
    // 毎回呼ばれる（負 = 既定に戻す）。
    virtual void setBodyContactStiffness(std::size_t id, float youngsModulus) = 0;

    // ---- キネマティックのボディ（v14）----
    // kinematic = true: 力・重力・接触・ジョイントの反力では動かず、setBodyVelocity で与えた線速度・
    // 角速度（世界の座標、角速度は rad/s）で毎ステップ位置と姿勢を進める（速度は次に書かれるまで保つ）。
    // 他の動くボディとは、その速度で動く相手として当たる（押す・摩擦で運ぶ）。固定のボディとは当たらなくてよい。
    // false で動くボディ（力で動く）に戻す。固定（setBodyFixed）とは別の状態で、両方が書かれたときは
    // Charon がキネマティックを優先して固定を外して渡す。文書の <body kinematic="true">。
    // true のときだけ追加の直後（step の前）に 1 度呼ばれる。持たないエンジンは log で知らせ、
    // 固定 + 毎ステップの置き直しで近似してよい。
    virtual void setBodyKinematic(std::size_t id, bool kinematic) = 0;

    // ---- ボディを休ませる / 戻す（v22）----
    // enabled = false: ボディをシミュレーションから一時的に外す（動かない・何とも当たらない・
    // ジョイントの相手としても力を出さない）。姿勢はそのまま残り、bodyPose は休ませたときの姿勢を返す。
    // true で元の状態（固定 / 動く / キネマティック、速度は 0）のまま戻し、次の step から当たる。
    // disableBody（片道の削除）とは別で、bodyActive は true のまま。最初から休ませた物は、
    // 戻すまで他の物と重なっていてよい（壊れる物を小さな部品の組へ入れ替える、など）。
    // 文書の <body enabled="false"> と制御器の body:<名前>.enabled。false のときだけ追加の直後
    // （step の前）に 1 度呼ばれ、実行中は値が変わったときに呼ばれる。持たないエンジンは log で知らせて無視してよい。
    virtual void setBodyEnabled(std::size_t id, bool enabled) = 0;

    // ---- 摩擦モデル（v23）----
    // このボディが関わる接触の摩擦の上限の形（意味は FrictionModel の宣言）。2 体のうち片方だけが
    // 既定（kind = Default かつ他の欄も既定）でないならその値、両方なら番号の小さいほうの値を使う。
    // 文書の <geom frictionmodel frictionsolve frictionnormal frictiondir>。既定でないときだけ
    // 追加の直後（step の前）に 1 度呼ばれ、実行中の物性の変更では毎回呼ばれる（既定 = 元に戻す）。
    // 持たないエンジンは log で知らせて自分の摩擦のままでよい。
    virtual void setBodyFrictionModel(std::size_t id, const FrictionModel& model) = 0;

    // ---- 任意の機能の宣言（v29）----
    // この World が feature（Feature の宣言）を効かせるか。false の機能の欄は無視してよい（Charon は
    // 文書がそれを使うとき 1 度警告する）。知らない番号には false を返す。いつ呼ばれてもよい。
    virtual bool supports(Feature feature) const = 0;

    // ---- 接触点の間引き（v24）----
    // このボディが関わる接触点を、このボディの全部の形・全部の相手をまとめて 1 組として間引く
    // （小さな形をたくさん並べたボディで、形ごとに出る接触点の数を抑えて軽くする）。bins は間引きの
    // 細かさ（接触点の位置と法線を区切る 1 軸あたりの数。大きいほど多く残る）、0 = 間引かない（エンジンの
    // 既定のまま）。残す点の選び方・数はエンジンに任せる。文書の <geom contactreduce="区切りの数">。
    // 0 でないときだけ追加の直後（step の前）に 1 度呼ばれ、実行中の物性の変更では毎回呼ばれる
    // （0 = 元に戻す）。持たないエンジンは log で知らせて無視してよい。
    virtual void setBodyContactReduction(std::size_t id, int bins) = 0;

    // ---- 接触の粘り（v56。任意の機能 Feature::Cohesion）----
    // このボディが関わる接触に、離れようとする向きへ引き付ける力 force (N、接触 1 組あたり) を許す
    // （くっつく粉・湿った粒）。distance (m) はその力が効く重なりの距離（重なりがこれより浅いあいだ
    // 引き付けを許す）、0 = エンジンの既定。2 体の値の合わせ方は、片方だけなら その値、両方なら
    // 大きいほう（force・distance それぞれ）を勧める。力から接触の式への入れ方はエンジンに任せる。
    // 文書の <geom cohesion="N" cohesiondist="m">。force > 0 のときだけ追加の直後（step の前）に
    // 1 度呼ばれ、実行中の物性の変更では毎回呼ばれる（0 = 粘り無しに戻す）。持たないエンジンは
    // supports(Feature::Cohesion) に false を返して無視してよい（Charon が 1 度警告する）。
    virtual void setBodyCohesion(std::size_t id, double force, double distance) = 0;

    // ---- ジョイントを外す / 戻す（v25）----
    // enabled = false: ジョイントを一時的に外す（拘束もばね・モータの力も掛けない。2 体は自由に動く）。
    // 反力は 0、破断の判定もしない。jointBroken は false のまま（破断とは別の状態）。
    // true で張ったときのつなぎ方（各ボディに対するアンカー・軸）のまま戻し、次の step から効かせる
    // （離れていれば引き戻す）。破断したジョイントは戻さない。文書の <joint enabled="false"> と
    // 制御器の joint:<名前>.enabled。false のときだけ追加の直後（step の前）に 1 度呼ばれ、
    // 実行中は値が変わったときに呼ばれる。持たないエンジンは log で知らせて無視してよい。
    virtual void setJointEnabled(std::size_t joint, bool enabled) = 0;

    // ---- 線分の当たり（v26）----
    // origin から単位ベクトル direction の向きへ maxDistance (m) までの線分を、休ませていない全部の
    // ボディの形（固定・キネマティック・三角メッシュを含む）に当て、一番近い当たりを out に入れて true。
    // 当たらなければ false（out はそのまま）。始点が形の中にあるときの扱いはエンジンに任せる。
    // 呼ばれるのは step と step の間（直前の step の後の姿勢で当てる。物理には何も影響しない）。
    // 制御器の ray:<名前>.hit など。持たないエンジンは false を返してよい。
    virtual bool rayCast(const Vec3& origin, const Vec3& direction, double maxDistance,
                         RayHit& out) = 0;

    // ---- 2 体の接触を切る / 戻す（v30）----
    // enabled = false: ボディ a と b の間に次の step から接触を作らない（その刻みの衝突判定で見つかった
    // 接触点も捨てる = ソルバにその組の接触が無い。2 体はすり抜ける）。他の相手との接触はそのまま。
    // true で次の step から元どおり当てる（重なっていれば押し返す）。a と b の順番は問わない。
    // 同じ組に同じ値を続けて渡してよい（何もしない）。どちらかが無い番号なら無視する。
    // 制御器の contact:<名前>:<名前>.enabled（名前 world は地面）。呼ばれるのは step と step の間で、
    // 開始・Reset では切った組を全部 true で戻す。持たないエンジンは log で知らせて無視してよい。
    virtual void setPairContactEnabled(std::size_t a, std::size_t b, bool enabled) = 0;

    // ---- 掘れる地面（v34。任意の機能 Feature::DeformableTerrain）----
    // 文書の <terrain deform="true"> の高さ格子を、エンジンが持つ掘れる地面として張る（前のがあれば
    // 置き換える）。物は地面に当たり、掘る道具（setDiggingTool）が地面を削ると高さが変わる。切り離された
    // 土の扱い（粒にする・戻す）はエンジンに任せる。ボディの追加の後、最初の step の前に 1 度呼ばれる。
    // 張れたら true。持たないエンジンは false を返す（Charon は地面を見せるだけにして 1 度警告する）。
    virtual bool setDeformableTerrain(const DeformableTerrainDesc& desc) = 0;
    // 今の高さを out に count 個まで書く（setDeformableTerrain と同じ並び・同じフレーム）。
    // includeLoose = true は地面の上に乗った動く土も高さに含める（見せる用）。書いた数を返す
    // （地面が無ければ 0）。呼ばれるのは step と step の間。
    virtual std::size_t terrainHeights(double* out, std::size_t count, bool includeLoose) = 0;
    // ボディ body を掘る道具にする（setDeformableTerrain の後に呼ばれる）。できたら true。
    virtual bool setDiggingTool(std::size_t body, const DiggingToolDesc& tool) = 0;
    // 道具の状態（直前の step の値）。道具でなければ false。
    virtual bool diggingToolState(std::size_t body, DiggingToolState& out) = 0;
    // 掘れる地面から離れて粒になった土（v55。見せる用）。粒 1 個 = ワールドの位置 x, y, z と半径 r
    // （m）の 4 個で、xyzr に max 個まで書く。粒の全部の数を返す（max より多ければ書いたのは先頭の
    // max 個）。粒を持たない・地面が無いなら 0。呼ばれるのは step と step の間。
    virtual std::size_t looseParticles(double* xyzr, std::size_t max) = 0;

    // ---- 1 次元のシャフト網（v35。任意の機能 Feature::ShaftNetwork）----
    // 文書の <shafts> の網を張る（前のがあれば置き換える。shaftCount・hydraulicNodeCount・pipeCount がどれも 0 なら外すだけ）。ボディと
    // ジョイントの追加の後、最初の step の前に呼ばれ、ジョイントを張り直したときにも呼ばれる。
    // 張れたら true。持たないエンジンは false を返す（Charon は 1 度警告して網を無視する）。
    virtual bool setShaftNetwork(const ShaftNetworkDesc& desc) = 0;
    // 直前の step の後の軸とモータの状態を、setShaftNetwork と同じ並びで書く（shafts / motors は
    // それぞれ shaftCount / motorCount 個）。網が無い・数が違えば false。呼ばれるのは step と step の間。
    virtual bool shaftNetworkState(ShaftState* shafts, std::size_t shaftCount,
                                   ElectricMotorState* motors, std::size_t motorCount) = 0;
    // 油圧の網（v48）の直前の step の後の値を setShaftNetwork と同じ並びで書く（pressures は節点の圧力 Pa）。
    // 網が無い・数が違えば false。油圧を持たないエンジンは false を返す。
    virtual bool hydraulicState(double* pressures, std::size_t nodeCount, HydraulicPipeState* pipes,
                                std::size_t pipeCount, HydraulicPumpState* pumps, std::size_t pumpCount) = 0;
    // シリンダとリリーフ弁（v49）の直前の step の後の値を setShaftNetwork と同じ並びで書く。数が違えば false。
    virtual bool hydraulicDeviceState(HydraulicCylinderState* cylinders, std::size_t cylinderCount,
                                      HydraulicReliefValveState* valves, std::size_t valveCount) = 0;
    // 部品の値を実行中に書く（v52。意味は ShaftInput）。呼ばれるのは step と step の間。網が無い・
    // 添字が範囲の外なら何もしない。
    virtual void setShaftInput(ShaftInput input, std::size_t index, double value) = 0;

    // ---- 触れたら外す（v42）----
    // 組 a（na 個のボディ）と組 b（nb 個）のどれか 1 組の接触がある刻みの衝突判定で初めて見つかったら、
    // その刻みの解く前に joints（nj 個）を全部外す（setJointEnabled(false) と同じ状態。1 回だけで、
    // その後は戻さない）。制御器が接触を読んでから外すと 1 刻み遅れる（触れた刻みには外す前の
    // 拘束で解かれる）ので、それを避ける口。外したらその刻みの時刻を log に出す。文書の
    // <joint release="<名前>:<名前>">。ジョイントを張り直すたびに clearContactReleases の後に
    // 呼ばれる（step の前）。同じ刻みに判定できないエンジンは、step の後に接触を見て外してよい
    // （1 刻み遅れる。log で知らせる）。
    // v43: wake（nw 個のボディ）も同じ刻みの解く前に setBodyKinematic(false) と同じ状態にする
    // （キネマティックから力・接触で動く物へ戻す。速度はその時の値を引き継ぐ）。止まっていた物が
    // 触れられて初めて動き出す形（例: 当てられるまで動かない木）に使う。文書の
    // <body kinematic="true" release="<名前>:<名前>">（同じ文字のジョイントの release と 1 つの決まりに
    // まとめる）。joints と wake の片方は空でよい。
    virtual void addContactRelease(const std::size_t* a, std::size_t na, const std::size_t* b,
                                   std::size_t nb, const std::size_t* joints, std::size_t nj,
                                   const std::size_t* wake, std::size_t nw) = 0;
    virtual void clearContactReleases() = 0;

    // ---- 形を変える（v45） ----
    // addTriangleMesh で作ったボディの当たりのメッシュの頂点を、作ったときの頂点の scale 倍
    // （ボディの原点まわり。scale > 0）に置き換える。三角形のつながりは変えない。法線・外接箱・
    // 当たり判定の木はエンジンが作り直す。scaleMass なら密度を保つ（質量は作ったときの scale^3 倍、
    // 重心のずれは scale 倍、慣性は形から決め直す）。false なら質量・重心・慣性はそのまま。
    // 速度は変えない（大きくなって床にめり込んだぶんは接触が押し返す）。呼ばれるのは step の前で、
    // その刻みから新しい形で当たる。三角メッシュでない・作れないときは false を返す。
    virtual bool scaleTriangleMesh(std::size_t id, double scale, bool scaleMass) = 0;

    // ---- 四面体のソフトボディ（v46） ----
    // 頂点と四面体の連続体（線形の有限要素など、解き方はエンジンが決める）を pose に置いて作る。
    // 番号は他のボディと同じ並びで、bodyPose は頂点の重心の位置と作ったときの向きを返す
    // （当てはめた姿勢。描画は softNodePositions の頂点で行う）。表面は床・他のボディと当たり、
    // 接触の報告ではこの番号のボディとして出す。fixed なら頂点を動かさない。placeBody（置き直し・
    // シーンの巻き戻し）は頂点を作ったときの形のまま pose へ置き、速度を 0 にする。作れないエンジンは
    // kInvalidBody を返す（Charon は警告して剛体へ倒す）。
    virtual std::size_t addSoftTetra(const SoftTetraDesc& desc, const Pose& pose, bool fixed) = 0;
    // 頂点のワールドの位置（作ったときの頂点の順）を out へ max 個まで書き、頂点の数を返す。
    // ソフトボディでなければ 0。読み取りは他の読み取り（bodyPose）と同じく step の後の値。
    virtual std::size_t softNodePositions(std::size_t id, Vec3* out, std::size_t max) const = 0;

protected:
    ~World() = default;  // destroy を通す
};

// プラグインが出す関数。失敗したら nullptr と、error に理由（UTF-8、errorSize まで）。
using CreateFn = World* (*)(int apiVersion, char* error, std::size_t errorSize);
constexpr const char* kCreateSymbol = "wiz_physics_plugin_create";

}  // namespace plugin
}  // namespace physics
}  // namespace wizengine
