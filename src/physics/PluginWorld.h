#pragma once

// 外部物理プラグイン（physics/PhysicsPlugin.h）の読み込みと、PhysicsWorld との橋渡し。
// PhysicsWorld が backend == Plugin のときにボディの操作をここへ中継し、ここが
// Chrono の値型とプラグインの POD 型を詰め替えて呼ぶ。
//
// DLL は最初に使うときに 1 回だけ読み、外さない（プラグインがスレッドを持っていても
// プロセスの終わりまで安全に残る）。

#include <array>
#include <cstddef>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "physics/PhysicsTypes.h"
#include "physics/ShaftTypes.h"

namespace wizengine {
namespace physics {

namespace plugin {
class World;
}

// プラグインの場所（config.json の physics.plugin）。main が起動時に 1 回だけ設定する。
// 相対パスは実行ファイルのあるフォルダから。
void setPhysicsPluginPath(const std::string& path);

// プラグインを読めて、世界を作れそうか（初回に DLL を読む）。
bool physicsPluginAvailable();

class PluginWorld {
public:
    // プラグインを読み、世界を 1 つ作る。失敗したら nullptr と理由（英語）。
    static std::unique_ptr<PluginWorld> create(std::string& why);
    ~PluginWorld();

    const char* name() const;

    void step(double dt);
    StepTimers timers() const;

    void setGravity(double gx, double gy, double gz);
    // 重力場（v6。意味は PhysicsWorld::setGravityField）。
    void setGravityField(int kind, double cx, double cy, double cz, double strength);
    void setNumThreads(int threads);
    void setSurfaceMaterial(float friction, float restitution);
    void setRollingFriction(float rolling, float spinning);
    // ボディごとの接触材質（v7。負の欄はシーンの値）と 2 体の値の合わせ方（CombineMode の順）。
    // 面の速度（v8、options.surfaceVelocity）も一緒に渡す。
    void setBodySurface(std::size_t id, const BodyOptions& options);
    void setSurfaceCombine(int mode);
    void setDamping(double linearPerSecond, double angularPerSecond);

    // 引数の意味は PhysicsWorld の同名メソッドと同じ。
    std::size_t addBox(double sx, double sy, double sz, double density,
                       const chrono::ChVector3d& pos, const chrono::ChQuaternion<>& rot,
                       bool fixed, const std::vector<ExtraShape>& extras);
    std::size_t addSphere(double radius, double density, const chrono::ChVector3d& pos,
                          const chrono::ChQuaternion<>& rot, bool fixed,
                          const std::vector<ExtraShape>& extras);
    std::size_t addFrame(double mass, const chrono::ChVector3d& pos,
                         const chrono::ChQuaternion<>& rot, bool fixed,
                         const std::vector<ExtraShape>& extras);
    // プラグインはボディの原点と重心を別に持つ前提 = 見た目をずらさない（hullCenter は 0）。
    std::size_t addConvexHull(const std::vector<chrono::ChVector3d>& points, double mass,
                              const chrono::ChVector3d& pos, const chrono::ChQuaternion<>& rot,
                              const std::vector<ExtraShape>& extras,
                              chrono::ChVector3d* hullCenter);
    // 三角メッシュ（約束 v17）。プラグインが断れば kInvalidId（呼び手が凸包へ倒す）。
    std::size_t addTriangleMesh(const std::vector<chrono::ChVector3d>& vertices,
                                const std::vector<std::array<int, 3>>& triangles, double mass,
                                const chrono::ChVector3d& pos, const chrono::ChQuaternion<>& rot,
                                bool fixed, const std::vector<ExtraShape>& extras);
    // 凸包の部品を複数持つボディ（約束 v21）。ボディの原点 = pos なので hullCenter は 0。
    // プラグインが断れば kInvalidId（呼び手が凸包 1 つへ倒す）。
    std::size_t addConvexParts(const std::vector<std::vector<chrono::ChVector3d>>& parts,
                               double mass, const chrono::ChVector3d& pos,
                               const chrono::ChQuaternion<>& rot,
                               const std::vector<ExtraShape>& extras,
                               chrono::ChVector3d* hullCenter);

    // 追加した直後に BodyOptions のうちプラグインが受けるもの（重力のオン / オフと、
    // 摩擦・反発・転がり抵抗）を
    // 当てて、番号をそのまま返す。
    std::size_t withOptions(std::size_t id, const BodyOptions& options);
    void setBodyGravity(std::size_t id, bool enabled);

    std::size_t bodyCount() const;
    bool bodyActive(std::size_t id) const;
    void disableBody(std::size_t id);
    BodyTransform bodyTransform(std::size_t id) const;
    void placeBody(std::size_t id, const chrono::ChVector3d& pos,
                   const chrono::ChQuaternion<>& rot);
    void setBodyFixed(std::size_t id, bool fixed);
    bool bodyFixed(std::size_t id) const;
    void setBodyKinematic(std::size_t id, bool kinematic);  // v14
    void setBodyEnabled(std::size_t id, bool enabled);      // v22
    bool scaleTriangleMesh(std::size_t id, double scale, bool scaleMass);  // v45
    // 四面体のソフトボディ（v46）。spec.tetrahedra が空なら作らない（格子のソフトボディは断る = 約束 v1）。
    std::size_t addSoftTetra(const SoftBodySpec& spec, const chrono::ChVector3d& pos,
                             const chrono::ChQuaternion<>& rot);
    bool isSoftBody(std::size_t id) const;
    std::size_t softNodeCount(std::size_t id) const;
    void softNodePositions(std::size_t id, std::vector<float>& out) const;  // 3 個で 1 頂点（ワールド）
    double bodyMass(std::size_t id) const;
    chrono::ChVector3d bodyVelocity(std::size_t id) const;
    chrono::ChVector3d bodyAngularVelocity(std::size_t id) const;
    chrono::ChVector3d bodyPointVelocity(std::size_t id, const chrono::ChVector3d& point) const;
    void setBodyVelocity(std::size_t id, const chrono::ChVector3d& linear,
                         const chrono::ChVector3d& angular);
    // dt は使わない（プラグインは「次の 1 ステップのあいだ掛ける力」で受ける）。
    void applyForce(std::size_t id, const chrono::ChVector3d& force, double dt);
    void applyForceAtPoint(std::size_t id, const chrono::ChVector3d& force,
                           const chrono::ChVector3d& point, double dt);

    std::vector<std::pair<std::size_t, std::size_t>> activeContactPairs() const;
    std::vector<ContactInfo> activeContacts() const;

    // 子ボディ → 持ち主（PhysicsWorld::setAlias と同じ意味。接触の報告にだけ効く）。
    // 固定のボディのプレハブ部品は部品ごとに別のボディになるので、その接触を
    // 持ち主の番号に寄せないと、外（Scene）は知らない番号として落としてしまう。
    void setAlias(std::size_t id, std::size_t owner);

    // ジョイント（約束 v2）。意味は PhysicsWorld の同名メソッドと同じ。
    std::size_t addJoint(const JointSpec& spec);
    void removeAllJoints();
    std::size_t jointCount() const;
    bool setJointMotorTarget(std::size_t joint, double target);
    bool jointReaction(std::size_t joint, double& force, double& torque) const;
    bool jointBroken(std::size_t joint) const;
    std::vector<std::size_t> takeBrokenJoints();
    void setJointEnabled(std::size_t joint, bool enabled);  // v25
    void setPairContactEnabled(std::size_t a, std::size_t b, bool enabled);  // v30
    void addContactRelease(const std::vector<std::size_t>& a, const std::vector<std::size_t>& b,
                           const std::vector<std::size_t>& joints,
                           const std::vector<std::size_t>& wake);  // v42・v43
    void clearContactReleases();                                       // v42

    // 線分の当たり（約束 v26）。dir は単位ベクトル。当たったボディは持ち主へ寄せる。
    bool rayCast(const chrono::ChVector3d& origin, const chrono::ChVector3d& dir, double maxDist,
                 RayResult& out);

    // 掘れる地面（約束 v34）。持たないプラグインは false / 0。
    bool supportsDeformableTerrain() const;
    bool setDeformableTerrain(const DeformableTerrainSpec& spec);
    std::size_t terrainHeights(std::vector<double>& out, bool includeLoose);
    bool setDiggingTool(std::size_t body, const DiggingToolSpec& tool);
    bool diggingToolState(std::size_t body, DiggingToolStats& out);
    std::size_t looseParticles(std::vector<double>& out, std::size_t max);  // v55

    // 1 次元のシャフト網（約束 v35）。軸・歯車・ジョイントへの接続・電気モータだけを渡す
    // （遊星・クラッチなど Core の部品が入っていれば張らずに false）。
    bool supportsShaftNetwork() const;
    bool setShaftNetwork(const wizengine::physics::ShaftNetworkSpec& spec);
    bool readShaftNetwork(wizengine::physics::ShaftNetworkState& out) const;
    // 部品の値を実行中に書く（約束 v52。input は plugin::ShaftInput の値、index は張った網の並び）。
    void setShaftInput(int input, std::size_t index, double value);

private:
    // 張ったシャフト網の軸と電気モータの数（readShaftNetwork が読む数。0 = 網が無い）。
    std::size_t netShafts_ = 0, netMotors_ = 0;
    std::size_t netNodes_ = 0, netPipes_ = 0, netPumps_ = 0;  // 油圧（v48）
    std::size_t netCylinders_ = 0, netReliefs_ = 0;           // 油圧（v49）
    // 折れ線に沿う面の速度（v28）をプラグインへ渡す（2 点未満 = 外す）。
    void setSurfacePath(std::size_t id, const BodyOptions& options);
    // 回転の面の速度（v31）をプラグインへ渡す（角速度が零 = 外す）。
    void setSurfaceSpin(std::size_t id, const BodyOptions& options);
    explicit PluginWorld(plugin::World* world);
    std::size_t owner(std::size_t id) const;
    plugin::World* w_;
    std::unordered_map<std::size_t, std::size_t> softNodes_;  // v46: ソフトボディの番号 → 頂点の数
    std::unordered_map<std::size_t, std::size_t> alias_;  // 子 → 持ち主
};

}  // namespace physics
}  // namespace wizengine
