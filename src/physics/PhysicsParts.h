#pragma once

// PhysicsWorld の担当の入れ物（窓口の pimpl）。PhysicsWorld*.cpp だけが使う。
// 宣言の逆順に壊れる: 名簿（ChBody への参照）を手放してから系を壊す。

#include "physics/BodyFactory.h"
#include "physics/BodyLoads.h"
#include "physics/BodyMotion.h"
#include "physics/BodyRegistry.h"
#include "physics/Cables.h"
#include "physics/ColliderLines.h"
#include "physics/ContactMaterials.h"
#include "physics/Diagnostics.h"
#include "physics/FluidParticles.h"
#include "physics/GravityOverride.h"
#include "physics/Joints.h"
#include "physics/PhysicsSystem.h"
#include "physics/PhysicsWorld.h"
#include "physics/ShaftNetworks.h"
#include "physics/Sleeping.h"
#include "physics/SoftBodies.h"
#include "physics/StaticPairs.h"
#include "physics/TerrainContact.h"
#include "physics/VelocityDamping.h"

#include <chrono/physics/ChContactContainer.h>

#include <memory>
#include <set>
#include <unordered_map>
#include <utility>
#include <vector>

// 触れたら外す（約束 v42）の 1 つの決まり: 組 a と組 b の接触が初めて見つかったら joints を外す。
struct ContactReleaseRule {
    std::set<std::size_t> a, b;  // 持ち主の番号
    std::vector<std::size_t> joints;
    std::vector<std::size_t> wake;  // 動く物へ戻すキネマティックのボディ（v43）
    bool fired = false;
};

struct PhysicsWorld::Parts {
    // system だけはコンストラクタ引数（系の種類）が要るので初期化子リストに残す。
    // 他の担当の初期化子は宣言の行に書く（初期化は宣言の順 = 下の並び）。
    Parts(PhysicsBackend backend, ContactMethod contact) : system(backend, contact) {
        // 出来事の受け手はここで登録する。受け手どうしは順番に依存しない
        // （それぞれ自分の状態と Chrono の別々の部分だけを触る）。
        bodies.events().add(&sleeping);
        bodies.events().add(&materials);
        bodies.events().add(&loads);
        bodies.events().add(&gravity);
        bodies.events().add(&staticPairs);
        bodies.events().add(&terrain);
        bodies.events().add(&soft);
        bodies.events().add(&colliderLines);
    }

    // Chrono の系を（作り直しも含めて）組む。PhysicsWorld のコンストラクタと recreate が呼ぶ。
    void createSystem();
    // 本当に系から外す（Core。Multicore は退避だけ）。PhysicsWorld::disableBody から。
    void detachBody(std::size_t id);

    // system より先に宣言する = 系より後に壊れる（Bullet のペアキャッシュがフィルタを
    // 指すので、系の破棄の途中でも生きている必要がある）。参照を覚えるだけで、
    // 中身に触るのは attach から（system より先に初期化されても構わない）。
    wizengine::physics::StaticPairs staticPairs{system, bodies};
    wizengine::physics::PhysicsSystem system;
    wizengine::physics::BodyRegistry bodies{system};
    wizengine::physics::Sleeping sleeping{system, bodies};
    wizengine::physics::BodyMotion motion{bodies, sleeping};
    wizengine::physics::ContactMaterials materials{system, bodies};
    wizengine::physics::BodyFactory factory{system, bodies, sleeping, materials};
    wizengine::physics::SoftBodies soft{bodies, factory, materials};
    wizengine::physics::BodyLoads loads{system, bodies};
    wizengine::physics::GravityOverride gravity{system, bodies};
    wizengine::physics::VelocityDamping damping{bodies};
    wizengine::physics::Diagnostics diag{system, bodies};
    // 当たり判定の形の輪郭（画面の目印）。形への参照を覚えるだけ。
    wizengine::physics::ColliderLines colliderLines{bodies};
    // system より先に壊れる。系が持ち続けるコールバックはデストラクタが切り離す。
    wizengine::physics::TerrainContact terrain{system, bodies, materials};
    // joints と cables は系と名簿への参照（system_ / bodies_）を持つので、それより後に
    // 宣言して先に壊す（今のデストラクタは系に触らないが、触る形にしても安全な順番）。リンクとメッシュは
    // 系も shared_ptr で持っているので、ここで系から外れるわけではない。
    wizengine::physics::Joints joints{system, bodies, motion};
    // joints より後 = 最初に壊れる。ジョイントとの順番には依存しない。
    wizengine::physics::Cables cables{system, bodies, materials};
    // 1D のシャフト網（AT の駆動系など）。剛体との直結が ChBody を持つので名簿より後に壊す。
    wizengine::physics::ShaftNetworks shafts{system, bodies};
    // 流体粒子（Multicore の流体コンテナ）。系への参照だけを持つ。
    wizengine::physics::FluidParticles fluid{system};
    // キネマティックのボディ（番号 → 速度。世界の座標、角速度は rad/s）。Core は固定にした
    // ボディを step の前に速度 x dt だけ置き直す。プラグインのときは印だけ（bodyKinematic 用）。
    struct KinematicMotion {
        chrono::ChVector3d linear{0.0, 0.0, 0.0};
        chrono::ChVector3d angular{0.0, 0.0, 0.0};
    };
    std::unordered_map<std::size_t, KinematicMotion> kinematic;
    // step の前に呼ぶ（Core だけ）。
    void advanceKinematic(double dt);
    // 休ませたボディ（番号 → 休ませる前に固定だったか）。setBodyEnabled（約束 v22）の組み込み版。
    std::unordered_map<std::size_t, bool> suspended;
    // 接触を切った 2 体の組（小さい番号, 大きい番号）。setPairContactEnabled（約束 v30）の組み込み版。
    // 衝突系の narrowphase のコールバックがこの組の接触点を捨てる（Bullet だけ。Multicore は警告して無視）。
    std::shared_ptr<std::set<std::pair<std::size_t, std::size_t>>> noContact =
        std::make_shared<std::set<std::pair<std::size_t, std::size_t>>>();
    std::shared_ptr<chrono::ChCollisionSystem::NarrowphaseCallback> noContactCallback;
    // 触れたら外す（約束 v42 の組み込み版）。組は持ち主の番号（接触の報告と同じ寄せ方）。
    std::shared_ptr<std::vector<ContactReleaseRule>> releases =
        std::make_shared<std::vector<ContactReleaseRule>>();
    std::shared_ptr<chrono::ChContactContainer::AddContactCallback> releaseCallback;
};
