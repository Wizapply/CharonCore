#pragma once

#include <chrono/physics/ChContactMaterial.h>
#include <chrono/physics/ChSystem.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "physics/PhysicsTypes.h"
#include "physics/ShaftTypes.h"

namespace wizengine {
namespace terrain {
class HeightField;
}
namespace physics {
class PluginWorld;
}
}

PhysicsFeatures physicsFeatures();

// 物理エンジンの窓口: Scene から呼ぶ口だけを持ち、各部品へ中継する。Chrono の系
// （重力・衝突・接触材質）と担当の部品を持つのは Parts（部品の入れ物、PhysicsParts.h）。
// 自分ではシーンを持たない - ボディは Scene が add*（addBox ほか）で足す。
//
// ---- 部品の足し方（風など、新しい担当を足すとき）----------------------------
//   1. 担当ごとに新しいファイル（physics/<名前>.{h,cpp}）を作る。
//   2. PhysicsParts.h に include を 1 行、Parts にメンバを 1 行足す。
//   3. 名簿や系の作り直しの出来事を受けるなら PhysicsPart を継承し、Parts の
//      コンストラクタで bodies.events().add(&...) を 1 行。
//   4. 毎ステップ動くなら step() に 1 行（呼ぶ順番は step() の並びが正）。
//   5. Scene から呼ぶ口が要るなら、この PhysicsWorld.h に公開メソッドを 1 つ、
//      PhysicsWorld*.cpp に部品への中継を 1 つ。
//   6. cmake/CharonSources.cmake の物理のソース一覧に 1 行。
//   番号ごとの配列は onBodiesCleared で捨て、系に結び付く物は onSystemRecreated で
//   作り直す。recreate は触らない。
//   依存は窓口 → 部品の一方向。部品から窓口（PhysicsWorld）を呼ばない。
class PhysicsWorld {
public:
    // ---- 定数 ------------------------------------------------------------
    // physId・ケーブル番号が無いことを表す値（PhysicsTypes.h の kInvalidId）。
    static constexpr std::size_t kInvalidId = wizengine::physics::kInvalidId;
    // addJoint が作れなかったときに返す番号。
    static constexpr std::size_t kInvalidJoint = wizengine::physics::kInvalidJoint;

    explicit PhysicsWorld(PhysicsBackend backend = PhysicsBackend::Core,
                          ContactMethod contact = ContactMethod::NSC);
    ~PhysicsWorld();

    // "core" または "multicore" - 実際に作られた方。
    const char* backendName() const;
    PhysicsBackend backend() const;
    // "nsc" または "smc"。
    const char* contactName() const;
    ContactMethod contactMethod() const;

    // 系をまるごと作り直す（バックエンドの自動切替）。ボディ・ジョイント・ケーブルは
    // 全部消える（番号も無効になる）ので、呼び出し側（Scene）が作り直す。
    // 設定（重力・反復回数・許容差・スレッド数・スリープ・減衰・材質の
    // 既定）は覚えていて、新しい系にそのまま当て直す。Multicore を頼まれて
    // ビルドに無ければ Core になる（コンストラクタと同じ）。頼まれた系が作れなければ
    // Core + 同じ接触法へ倒して続ける（LOGE）。それも失敗したら投げる。倒した後も、
    // 次の作り直しでは頼まれた系をもう一度試す。
    void recreate(PhysicsBackend backend, ContactMethod contact);
    // SMC の材質の既定（<option young poisson>）。専用材質を持たないボディに
    // 使う。NSC では覚えるだけ。
    void setSmcDefaults(double young, double poisson);

    void step(double dt);

    // ボディを押す: 速度の変化 dv = force * (dt / 質量) を足し、眠っている箱も
    // 応じるようにボディを起こす（ソフトボディは合計質量で出した dv を全粒子に
    // 等しく足す。固定の物には掛けない）。力は N、dt は秒。Chrono の力アキュムレータ
    // ではなく力積を使うので、入っている版のアキュムレータの API に左右されない。
    void applyForce(std::size_t id, const chrono::ChVector3d& force, double dt);
    double bodyMass(std::size_t id) const;
    // 直線速度。サーボ式の力（マウスの掴み）用。
    chrono::ChVector3d bodyVelocity(std::size_t id) const;

    // ---- 車両用（点に掛かる力）------------------------------------------
    // ワールド座標の点 point に力 force を dt のあいだ掛ける = 力積 force*dt を
    // 重心の速度と角速度に分けて足す（applyForce と同じく速度で与えるので、
    // Chrono の力アキュムレータの版差に触らない）。角速度の変化は慣性
    // テンソルをワールドへ回して求める。車輪ごとのサス力・タイヤ力が
    // これを毎ステップ呼ぶ（VehicleComponent）。
    void applyForceAtPoint(std::size_t id, const chrono::ChVector3d& force,
                           const chrono::ChVector3d& point, double dt);
    // 角速度（ワールド座標、rad/s）。
    chrono::ChVector3d bodyAngularVelocity(std::size_t id) const;
    // ボディ上のワールド座標の点の速度（v + ω × r）。
    chrono::ChVector3d bodyPointVelocity(std::size_t id,
                                        const chrono::ChVector3d& point) const;

    // ワーカースレッドの数。Chrono 本体（FEA の内力とヤコビアン）・衝突判定・
    // Eigen（直接法ソルバ）の 3 つに同じ値で渡る。ステップを始める前に
    // 呼ぶこと（Chrono はこの値でスレッドプールの大きさを決める）。0 以下なら
    // 自動の選択のまま。
    void setNumThreads(int threads);

    // ソルバの反復回数: 品質とコストを決めるいちばんのつまみ。少ない = 速いが、
    // 静止した積み重ねの揺れが増える。
    void setSolverIterations(int iterations);

    // 接触のエンベロープ / マージン。エンベロープがあると、Chrono は面が実際に
    // 触れる前に接触を作る。既定（0.03 m）は 0.5 m の箱に比べて大きく、接触の
    // 数を何倍にもする。ボディを作る前に設定すること。
    void setCollisionTolerances(double envelope, double margin);

    // 既にある重なりをどれだけ強く押し出すか（m/s）と、ソルバをどれだけきつく
    // 収束させるか。押し戻しの速さを上げると目に見えるめり込みが早く消えるが、
    // 静止した積み重ねが弾けることがある。許容差をきつくすると反復が要る。
    void setContactSettings(double recoverySpeed, double tolerance);
    // 押し戻しの速さだけ（ブラウザからの実行中の調整に使う）。
    void setContactRecoverySpeed(double recoverySpeed);

    // 直前の step() のタイマー。
    StepTimers timers() const;

    // Chrono 自身のボディごとのスリープ: 直線 / 角速度が `seconds` のあいだ
    // しきい値を下回ったボディは、接触のアイランドが起こすまでソルバから外れる。
    // シーンの一部だけが動く山積みには安い。
    // 注意: 眠ったボディは接触でしか起きないので、支えが触れずに離れていくと
    // 宙に浮いたまま止まる。しきい値をきつく（Chrono の既定 0.1 m/s よりずっと
    // 下に）して、それを稀にする。
    void setSleepingEnabled(bool enabled, float seconds = 1.0f,
                            float minLinVel = 0.02f, float minAngVel = 0.02f);
    void wakeAll();
    std::size_t sleepingCount() const;

    using ExtraShape = wizengine::physics::ExtraShape;

    // 球のボディ - 箱と違って転がる。半径は m。
    std::size_t addSphere(double radius, double density,
                          const chrono::ChVector3d& pos,
                          const chrono::ChQuaternion<>& rot, bool fixed,
                          const std::vector<ExtraShape>& extras = {},
                          const BodyOptions& options = BodyOptions{});

    // シーン設定の転がり / スピン摩擦（共有の接触材質と、専用材質のボディの
    // 「シーン任せ」の欄が追従する。SMC の材質には無い）。どちらも無いと、
    // 平らな床で球が永遠に転がる。
    void setRollingFriction(float rolling, float spinning);

    // シーン設定の滑り摩擦と反発（共有の接触材質と、専用材質のボディの
    // 「シーン任せ」の欄が追従する）。
    // 滑りを転がりに変えるのは摩擦: 低い値では球が滑り、高い値では着地した
    // 途端に回り始める。
    void setSurfaceMaterial(float friction, float restitution);

    // 速度の減衰。毎ステップ v *= exp(-k dt) で掛ける: 空気抵抗の代わりで、
    // 球が永遠に転がるのも止める。0 で無効。ChBody 自身の減衰ではなくここで
    // 掛けるので、両バックエンドと Chrono の版をまたいで同じに振る舞う。
    void setDamping(double linearPerSecond, double angularPerSecond);

    // 箱のボディを足す。density は kg/m^3、fixed=true で動かない物にする。戻り値は id。
    std::size_t addBox(double sx, double sy, double sz, double density,
                       const chrono::ChVector3d& pos,
                       const chrono::ChQuaternion<>& rot, bool fixed,
                       const std::vector<ExtraShape>& extras = {},
                       const BodyOptions& options = BodyOptions{});

    // 自分の形を持たないボディ（geom の無い <body> = プレハブの部品だけ）。
    // 当たり判定は extras（collide 部品）だけ、質量は指定、慣性は extras の
    // 外接箱から見積もる。extras が空なら当たらないフレーム。
    // terrainContact = false はテレインの接触の形の記録（proxy）を作らない。固定の
    // まま使う物用（固定を解くと安全網の AABB で当たる）。
    std::size_t addFrame(double mass, const chrono::ChVector3d& pos,
                         const chrono::ChQuaternion<>& rot, bool fixed,
                         const std::vector<ExtraShape>& extras,
                         const BodyOptions& options = BodyOptions{},
                         bool terrainContact = true);

    // 三角メッシュそのものを当たり形状にするボディ（glTF の凹形状: 器・
    // トンネル・地形）。Bullet の三角メッシュ形状で、**固定の物に向く**
    // （動く凹形状は GImpact で重く、Multicore は三角形ごとに払う）。
    // 質量と慣性は外接箱の均質な箱として見積もる（凹メッシュの体積は
    // 当てにならない）。この Chrono に三角メッシュ形状の口が無ければ
    // kInvalidId を返し、呼び出し側が凸包へ倒す。
    std::size_t addTriangleMesh(const std::vector<chrono::ChVector3d>& vertices,
                                const std::vector<std::array<int, 3>>& triangles,
                                double mass, const chrono::ChVector3d& pos,
                                const chrono::ChQuaternion<>& rot, bool fixed,
                                const std::vector<ExtraShape>& extras = {},
                                const BodyOptions& options = BodyOptions{});
    // id のボディを owner の「子」にする: 接触ペア（activeContactPairs）では
    // owner の番号で報告される。固定の持ち主の collide 部品を別ボディにする
    // ときに使う（Scene::createBody。複合形状ではなく普通の箱 / 球）。
    void setAlias(std::size_t id, std::size_t owner);

    // `points` の凸包で当たる動くボディ（m、拡縮済み。
    // MeshCollision::loadCollisionPoints を参照）。
    //
    // 質量は `mass` そのもの（箱・球のような密度ではない）。凸包の体積は
    // モデルの大きさ次第で、文書の size とは無関係に決まるので、密度から
    // 出すと桁違いの質量になる（大きな凸包 = 何でも弾き飛ばす重さ、小さな
    // 凸包 = 触れただけで飛んでいく軽さ）。慣性は Chrono が凸包から出した
    // 形のまま、質量の比で伸縮する。
    //
    // Chrono は凸包を**体積重心へ寄せる**（ボディの原点 = 重心）。モデルの
    // 原点が重心から離れていると、そのままでは見た目と当たり判定がずれる
    // ので、寄せた量（ボディ座標の重心、m）を hullCenter で返す - 呼び出し
    // 側（Scene）が見た目を同じだけ逆にずらして重ねる。
    std::size_t addConvexHull(const std::vector<chrono::ChVector3d>& points,
                              double mass, const chrono::ChVector3d& pos,
                              const chrono::ChQuaternion<>& rot,
                              const std::vector<ExtraShape>& extras = {},
                              chrono::ChVector3d* hullCenter = nullptr,
                              const BodyOptions& options = BodyOptions{});
    // 凸包の部品を複数持つ 1 つの動くボディ（凸分解した形。文書の
    // <geom type="mesh" parts="true">、物理プラグインの約束 v21）。parts は部品ごとの
    // 点（ボディのローカル、m）。質量 mass を部品の体積で分け、重心・慣性は部品の和
    // （重なりは数え直さない）から決める。組み込みの物理は addConvexHull と同じく
    // ボディの原点を重心へ寄せ、寄せた量を hullCenter で返す。作れなければ kInvalidId
    // （呼び出し側が凸包 1 つへ倒す）。
    std::size_t addConvexParts(const std::vector<std::vector<chrono::ChVector3d>>& parts,
                               double mass, const chrono::ChVector3d& pos,
                               const chrono::ChQuaternion<>& rot,
                               const std::vector<ExtraShape>& extras = {},
                               chrono::ChVector3d* hullCenter = nullptr,
                               const BodyOptions& options = BodyOptions{});

    // ---- ソフトボディ（質点ばね）------------------------------------------
    // 小さな球の剛体（粒子）の集合を、ばねで結んで 1 つの柔らかい物にする。
    // 戻り値は**代表番号**（最初の粒子の physId）で、この番号への既存の
    // 操作はそのまま粒子全体に広がる: bodyTransform は粒子群に当てはめた
    // 剛体姿勢（重心 + 最小二乗の回転）、placeBody は静止
    // 形状のまま置き直し、setBodyFixed / disableBody は全粒子、applyForce は
    // 全体の質量で速度変化を等しく配る、bodyMass は合計、bodyVelocity は
    // 平均、activeContactPairs は粒子の接触を代表番号で報告する。Scene 側は
    // 剛体と同じ physId 1 個で扱えばよい。
    //
    // ばねは step() の中で DoStepDynamics の前に解く（vehicle と同じく速度に
    // 直接足す）。1 本ずつ implicit Euler で解いた速度変化をガウス・ザイデル
    // で回すので、どんなに硬くしても発散しない（硬さが dt に対して大きい
    // ときは「自然長へ射影する拘束」に近づく）。同じソフトボディの粒子
    // どうしは衝突しない（衝突ファミリで除外。粒子は眠らない）。
    using SoftBodySpec = wizengine::physics::SoftBodySpec;
    std::size_t addSoftBody(const SoftBodySpec& spec, const chrono::ChVector3d& pos,
                            const chrono::ChQuaternion<>& rot);
    // id がソフトボディの代表番号か。
    bool isSoftBody(std::size_t id) const;
    // 粒子のワールド位置を 3 個ずつ out へ詰める（代表番号で。無ければ空）。
    // 描画スレッドへ渡すスナップショットのために float で返す。
    void softParticlePositions(std::size_t id, std::vector<float>& out) const;
    std::size_t softParticleCount(std::size_t id) const;

    std::size_t bodyCount() const;
    // 退場した（disableBody・作り直しで捨てた）のに、まだ Chrono の系に残っているボディの数。
    // Multicore はボディを系から外せない（退避だけ）ので、読み込み・やり直しのたびに増え、
    // 衝突系とソルバが毎ステップ見続ける。Core は系から外すので常に 0。
    std::size_t retiredBodiesInSystem() const;
    BodyTransform bodyTransform(std::size_t id) const;

    // ---- エディタ用 ------------------------------------------------------
    // 重力の 3 成分（斜面・無重力・横向きの重力）。
    void setGravity(double gx, double gy, double gz);
    // 重力場（kind: 0 = 一様 = setGravity のまま、1 = center へ向かう大きさ strength の
    // 加速度、2 = 加速度 -strength x (重心 - center)）。場があるあいだ一様な重力は掛けない。
    // 重力を切ったボディ・固定の物には掛からない。意味はプラグインの約束（GravityField）と同じ。
    void setGravityField(int kind, const chrono::ChVector3d& center, double strength);
    // このボディだけ重力を切る / 戻す（ソフトボディなら全粒子）。
    // 印を付けると、そのボディだけ重力ぶんが毎ステップ打ち消される（GravityOverride）。
    void setBodyGravity(std::size_t id, bool enabled);
    // 速度と角速度（ワールド座標、rad/s）を直接書く。初速とイベントの
    // setVelocity 用。眠っていれば起こす。固定ボディには何もしない。
    void setBodyVelocity(std::size_t id, const chrono::ChVector3d& linear,
                         const chrono::ChVector3d& angular);
    // 接触の物性を実行中に書き換える。専用の材質を持っているボディは
    // その場で変わり true。共有材質のボディ（= 追加時に指定が無かった）は
    // 材質を差し替えられない（形状に焼き込まれている）ので false を返し、
    // 呼び出し側が作り直す。
    bool setBodySurface(std::size_t id, const BodyOptions& options);

    // 積分器 / ソルバの切替（名前は editor::integratorNameValid /
    // solverNameValid の語彙）。Multicore は自前のステッパと APGD なので
    // どちらも false を返して何もしない。Core では直接法（sparselu /
    // sparseqr / pardiso / mumps）と陰的な積分器 hht / newmark も選べる。
    // 直接法は片側拘束を解けないので、NSC のまま頼まれたら bb に戻して
    // 警告する（true を返す = 「処理した」）。ビルドに無いモジュール
    // （pardiso / mumps）も同じく bb に戻す。
    bool setIntegrator(const std::string& name);
    bool setSolver(const std::string& name);
    // いま実際に使っているソルバ名（bb に戻したときはそれが分かる）。
    const std::string& solverName() const;
    // 2 材質の合成（min = Chrono の既定 / average / max）。
    void setMaterialCombine(CombineMode mode);

    // エディタで置き直すときの姿勢設定。「起こすための落下速度」は
    // 与えない（置いた場所にそのまま静止させたいので）。
    void placeBody(std::size_t id, const chrono::ChVector3d& pos,
                   const chrono::ChQuaternion<>& rot);

    // 土台にする / 動くようにする。
    void setBodyFixed(std::size_t id, bool fixed);
    // いま固定か（設計値ではなく Chrono の実体。イベントの SetFixed で
    // 走行中に固定された物も true）。固定の物に力を掛けても動かないので、
    // 掴みはこれを見て引っぱり線ごと諦める。
    bool bodyFixed(std::size_t id) const;

    // キネマティックにする / 戻す（物理プラグインの約束 v14）。力・重力・接触では動かず、
    // setBodyVelocity で書いた速度（世界の座標）で進む。プラグインはそのまま中継する。
    // 組み込みの Chrono には無いので「固定 + 毎ステップ速度 x dt だけ置き直す」で近似する
    // （Core は固定の物の速度を接触に入れないので、押す相手はめり込みの戻しで押され、
    // 摩擦で運ばれない）。ソフトボディ・粒子群は対象外（何もしない）。
    void setBodyKinematic(std::size_t id, bool kinematic);
    bool bodyKinematic(std::size_t id) const;

    // 休ませる / 戻す（物理プラグインの約束 v22）。休ませたボディは動かず何とも当たらない
    // （姿勢は残す）。戻すと元の固定 / 動くの状態に戻り、次の step から当たる。disableBody と違って
    // 戻せる。プラグインはそのまま中継する。組み込みの Chrono は「固定 + 当たり判定を切る」
    // （Multicore は当たり判定のフラグを触れないので固定だけ = 固定でない物とは当たる。警告）。
    // ソフトボディ・粒子群は対象外（何もしない）。
    void setBodyEnabled(std::size_t id, bool enabled);
    bool bodyEnabled(std::size_t id) const;

    // 三角メッシュ（addTriangleMesh）の当たりの形を作ったときの頂点の scale 倍にする（物理
    // プラグインの約束 v45。制御器の body:<名前>.meshscale）。scaleMass なら密度を保つ（質量 scale^3 倍）。
    // プラグインはそのまま中継する。組み込みの Chrono は形を作り直さない（false と 1 度の警告）。
    bool scaleTriangleMesh(std::size_t id, double scale, bool scaleMass);

    // 削除相当。固定して地面のはるか下へ退避させ、Core では当たり判定も切って
    // 系から外す（RemoveBody）。Multicore は退避だけ（当たり判定のフラグも
    // 触らない）。どちらも番号は詰めず、ChBody のオブジェクトは名簿に残す。
    // ソフトボディなら粒子を全部。テレインのゴーストは外さず、テレインの接触を
    // 止めるだけ。理由は BodyRegistry::retire / Parts::detachBody。
    void disableBody(std::size_t id);
    bool bodyActive(std::size_t id) const;

    // ---- 接触の報告（イベントグラフの衝突トリガー用）----------------------
    // 直前の step() が作った接触のボディペア（physId の組、first < second、
    // 重複なし）。Chrono の接触コンテナを走査するので、必ず物理スレッドから
    // 呼ぶこと。NSC では静止して積まれた物も毎ステップ「接触」なので、
    // 「ぶつかった瞬間」が欲しい側（Scene::runEventGraph）が前ステップとの
    // 差分を取る。Multicore の接触コンテナが ReportAllContacts を実装しない
    // 版では空が返る（衝突トリガーが効かないだけで、他は壊れない）。
    std::vector<std::pair<std::size_t, std::size_t>> activeContactPairs() const;
    // 同じ接触を力・法線・めり込み付きで（接触点ごと。同じペアが複数回
    // 出る）。イベントの「強くぶつかったとき」「上から乗ったとき」の判定用。
    std::vector<ContactInfo> activeContacts() const;
    // 当たり判定の形の輪郭（画面の目印）。当たり判定が有効な全部のボディ。物理プラグインの
    // ときは空（形を持っているのはプラグイン側）。テレインの接触は形を持たないので出ない。
    void colliderBodies(std::vector<ColliderBody>& out);

    // ---- 線分の当たり（制御器の ray:<名前>）--------------------------------
    // origin から dir（正規化して使う）の向きへ maxDist (m) までの線分を、全部のボディの
    // 当たり形状に当て、一番近い当たりを out に入れて true。当たらなければ false。
    // 直前の step() の後の姿勢で当てる（物理には影響しない）。物理スレッドから呼ぶこと。
    // Core は Chrono の衝突系の RayHit（Multicore では当たらないことがある）、プラグインは
    // 約束 v26 の World::rayCast。テレイン（<terrain>。自前の接触）は当てない。
    bool rayCast(const chrono::ChVector3d& origin, const chrono::ChVector3d& dir, double maxDist,
                 RayResult& out);

    // ---- 2 体の接触を切る / 戻す（制御器の contact:<a>:<b>.enabled、約束 v30）----------
    // false で a と b の間に次の step から接触を作らない（その刻みに見つかった接触点も捨てる）。
    // true で元どおり当てる。順番は問わない。同じ値の繰り返しは何もしない。物理スレッドから呼ぶこと。
    // Core は Bullet の narrowphase のコールバックで捨てる（Multicore は 1 度警告して無視）、
    // プラグインはそのまま中継する。開始・Reset では enableAllPairContacts で全部戻す。
    void setPairContactEnabled(std::size_t a, std::size_t b, bool enabled);
    void enableAllPairContacts();

    // ---- 触れたら外す（文書の <joint release="<a>:<b>">、約束 v42）---------------------
    // 組 a と組 b（ボディの番号）のどれか 1 組の接触が初めて見つかった刻みに、その刻みの解く前に
    // joints を外す（setJointEnabled(false) と同じ。1 回だけ）。Core は接触を足すときのコールバック
    // （ChContactContainer::AddContactCallback）で外す。Multicore はコールバックが無いので step の後に
    // 接触の組を見て外す（1 刻み遅れる。1 度警告）。プラグインはそのまま中継する。ジョイントを張り直す
    // たびに clearContactReleases の後に足し直す。
    // wake（v43）: 同じ刻みの解く前にキネマティックから動く物へ戻すボディ（setBodyKinematic(false)）。
    void addContactRelease(const std::vector<std::size_t>& a, const std::vector<std::size_t>& b,
                           const std::vector<std::size_t>& joints,
                           const std::vector<std::size_t>& wake = {});
    void clearContactReleases();

    // ---- 掘れる地面（約束 v34。プラグインだけ）----
    // 持つ物理（Feature::DeformableTerrain を宣言したプラグイン）なら true。Core（Chrono）は false
    // = <terrain deform> は今までどおり自前の接触の動かない地面になる。
    bool supportsDeformableTerrain() const;
    // 高さ格子を物理が持つ掘れる地面として張る。張れたら true（以後、地面の当たりは物理が持つ）。
    bool setDeformableTerrain(const DeformableTerrainSpec& spec);
    // 今の高さ（setDeformableTerrain と同じ並び）。out の大きさまで書き、書いた数を返す。
    std::size_t terrainHeights(std::vector<double>& out, bool includeLoose);
    bool setDiggingTool(std::size_t body, const DiggingToolSpec& tool);
    bool diggingToolState(std::size_t body, DiggingToolStats& out);
    // 地面から離れた粒（約束 v55。4 個で 1 粒 = ワールドの x, y, z, 半径）。out を書いた数ぶんに
    // 縮め、粒の全部の数を返す（max 個まで書く）。持たない物理は 0。
    std::size_t looseParticles(std::vector<double>& out, std::size_t max);

    // ---- ジョイント -------------------------------------------------------
    // anchor / axis はワールド座標。axis は Revolute の回転軸、Prismatic の
    // スライド方向で、それ以外では無視される。distance は Distance 専用で、
    // 0 なら現在の 2 点間の距離をそのまま保つ。
    // 戻り値はジョイント番号。作れなかったときは kInvalidJoint。
    std::size_t addJoint(JointType type, std::size_t bodyA, std::size_t bodyB,
                         const chrono::ChVector3d& anchor,
                         const chrono::ChVector3d& axis, double distance);
    // リミット・モータ・ばね・破断・ギア比まで含めた指定（PhysicsTypes.h の JointSpec）。
    std::size_t addJoint(const JointSpec& spec);
    // シミュレート開始のたびに作り直すので、まとめて捨てる口だけ用意する。
    void removeAllJoints();
    std::size_t jointCount() const;
    // モータの目標値を実行中に書き換える（単位は JointSpec::motorTarget と
    // 同じ）。モータ無し・破断済みなら false。
    bool setJointMotorTarget(std::size_t joint, double target);
    // 直前の step() の拘束反力（力 N と トルク N·m の大きさ。ボディ B 側）。
    // モータの出力トルクもここに出る。無い・破断済みなら false。
    bool jointReaction(std::size_t joint, double& force, double& torque) const;
    bool jointWrench(std::size_t joint, bool first, JointWrench& out) const;
    // breakForce を超えて外れたか。
    bool jointBroken(std::size_t joint) const;
    // 直前の step() で外れたジョイント番号（取り出すと空になる）。
    std::vector<std::size_t> takeBrokenJoints();
    // 実行中に外す / 戻す（物理プラグインの約束 v25）。外している間は拘束も力も掛けず反力 0、
    // 破断も見ない。戻すと張ったときのつなぎ方のまま効く。破断とは別の状態（jointBroken は false）。
    // プラグインはそのまま中継する。組み込みは Chrono のリンクの無効化（荷重の Bushing は変えない）。
    void setJointEnabled(std::size_t joint, bool enabled);
    // setJointEnabled で外したままか（線の表示などに使う。removeAllJoints で全部戻る）。
    bool jointEnabled(std::size_t joint) const;

    // ---- ケーブル（FEA）----------------------------------------------------
    // 戻り値はケーブル番号（作れなければ kInvalidId: FEA の無いビルド・
    // Multicore・端のボディが無い）。ジョイントと同じくシミュレート開始で
    // 作り、停止で removeAllCables。節点の位置は cableNodePositions で
    // 3 個ずつ float に詰める（描画スレッドへのスナップショット用）。
    std::size_t addCable(const CableSpec& spec);
    void removeAllCables();
    std::size_t cableCount() const;
    void cableNodePositions(std::size_t cable, std::vector<float>& out) const;
    // ケーブルの張力の目安（端の拘束の反力 N。無ければ 0）。
    double cableTension(std::size_t cable) const;

    // ---- 流体粒子（Chrono::Multicore の ChFluidContainer）--------------------
    // 回転を持たない粒子の集まりを系に足す（PhysicsTypes.h の FluidSpec）。密度を
    // 拘束として NSC のソルバで解き、剛体とは接触で双方向にやり取りする。
    // Multicore + NSC 専用。作れなければ false と理由（英語）: ビルドに Multicore が
    // 無い・系が Core / SMC・既に足してある・粒子が 0 個。**外す口は無い**
    // （データマネージャは足すことしかできない）ので、作り直すときは系ごと
    // （recreate）。recreate で粒子も消える。
    bool addFluid(const FluidSpec& spec, std::string& why);
    bool hasFluid() const;
    std::size_t fluidParticleCount() const;
    // 粒子のワールド位置を 3 個ずつ out へ詰める（描画スレッドへのスナップショット用）。
    void fluidParticlePositions(std::vector<float>& out) const;
    // 粒子の速さの最大値 (m/s)。
    double fluidMaxSpeed() const;
    // 粒子を足したときの位置・速度へその場で戻す（Reset）。無ければ false。
    bool resetFluid();

    // ---- 1D のシャフト網（Chrono の ChShaft 系。AT の駆動系など）------------
    // 軸・遊星・クラッチ / ブレーキ・ねじりばね・歯車・トルクコンバータ・速度モータ・
    // 3D の剛体との直結（physics/ShaftTypes.h）を、剛体と同じ系に足す。戻り値は網の
    // 番号（作れなければ kInvalidId: Multicore・番号の範囲外・剛体が無い）。Core 専用。
    // 作るのも外すのも使い手（ControlComponent）の役目で、系の作り直し（recreate）では
    // 全部消える = systemSerial() が進んだら作り直す。
    // 毎ステップ step の前に荷重（軸ごとのトルク）・クラッチの容量・モータの速度を与え、
    // 後で readShaftNetwork（直前のステップの角速度と各部のトルク）。
    std::size_t addShaftNetwork(const wizengine::physics::ShaftNetworkSpec& spec);
    void removeAllShaftNetworks();
    void setShaftLoads(std::size_t net, const std::vector<double>& torque);
    void setShaftClutchLimits(std::size_t net, const std::vector<double>& limit);
    void setShaftMotorSpeeds(std::size_t net, const std::vector<double>& w);
    void readShaftNetwork(std::size_t net, wizengine::physics::ShaftNetworkState& out) const;
    // 物理プラグインのシャフト網（約束 v35。Feature::ShaftNetwork を宣言したプラグインだけ）。
    // 上の Core の網とは別で、1 つだけ（set は置き換え、shafts が空 = 外す）。ジョイントへの
    // 接続・電気モータはこちらだけが持つ。Core は false。
    bool supportsPluginShaftNetwork() const;
    bool setPluginShaftNetwork(const wizengine::physics::ShaftNetworkSpec& spec);
    bool readPluginShaftNetwork(wizengine::physics::ShaftNetworkState& out) const;
    // プラグインの網の部品へ実行中に値を書く（約束 v52。input: 0 歯車の比・1 クラッチのトルクの上限・
    // 2 燃焼エンジンのスロットル。index は張った網の並び）。Core では何もしない。
    void setPluginShaftInput(int input, std::size_t index, double value);
    // 系を作り直すたびに 1 進む（作り直しで消えた物を使い手が知るため）。
    std::uint64_t systemSerial() const { return systemSerial_; }

    // ---- モーダル解析（Chrono::Modal。固有振動数）-------------------------
    // いまの系（剛体 + FEA + 拘束）の非減衰固有振動数を count 本求める
    // （Hz、昇順）。接触は入らない。Core 専用で、モジュールの無いビルド・
    // Multicore・失敗は false と理由（英語）。数十 ms〜数秒かかるので
    // シミュレート開始時に 1 回だけ呼ぶ。
    bool modalFrequencies(int count, std::vector<double>& hz, std::string& why);

    // ---- テレイン（高さ格子との自前の接触）--------------------------------
    // 三角メッシュではなく高さ格子（terrain::HeightField）を正として、物との
    // 接触を自前で見つけ（terrain::collectContacts）、Chrono の接触コンテナへ
    // 足す（ChSystem::CustomCollisionCallback。Bullet の接触の後、
    // DoStepDynamics ごとに 1 回）。力・摩擦・スリープ・積分は Chrono のまま。
    // 接触の相手は「ゴースト」の固定ボディ（空の衝突モデル、Bullet には
    // 登録しない）で、その physId が接触の報告（activeContacts）に出る。
    // 対象は動く（非固定の）ボディで、形の記録（proxy）は add* が作り、追加の通知で届ける:
    //   addBox / addSphere … 本体の箱 / 球 + 追加の当たり形状（箱・球・円柱）
    //   addConvexHull      … Chrono が当たり形状にした凸包の頂点（体積重心へ
    //                        寄せた後 = ボディローカル。512 点まで間引く）+ 追加形状
    //                        （凸包が作れなかったときは追加形状だけ）
    //   addFrame           … 追加の当たり形状だけ（空なら当たり判定が無い = 対象外）
    //   addSoftBody        … 粒子ごとに半径 radius の球
    //   addTriangleMesh    … 動く物だけ、頂点（512 点まで間引く）+ 追加形状
    // 記録の無い動く物（上のどれでもない経路・走行中に固定を外した三角
    // メッシュなど）は**安全網**として衝突モデルの AABB の 8 角で当てる（粗い。
    // 初めての 1 体だけ LOGW）。Core 専用（Multicore では何もしない）。
    //
    // field を張る / 差し替える。ゴーストが無ければ作り、あれば使い回す。
    // terrainOptions はテレイン側の物性（負 = シーン設定）。テレインの材質は
    // 2 つ: 丸い形（球）との接触 = terrainOptions のまま、それ以外（箱など
    // 多点で触れる形）= 転がり・スピン摩擦 0（BB ソルバで斜面の箱が沈むため。
    // ベンチ B1 / B2）。**格子の高さを書き換えたら呼び直す**（早期棄却の値を
    // 作り直すため）。戻り値 = ゴーストの physId（Multicore・null の field では
    // kInvalidId）。眠っている物は起こす（地面が変わったので）。
    // recreate で系ごと消えるので、作り直したら呼び直すこと（Scene の役目）。
    std::size_t setTerrain(std::shared_ptr<const wizengine::terrain::HeightField> field,
                           const BodyOptions& terrainOptions);
    // テレインのフレーム（格子のローカル → ワールド: ワールド = origin +
    // rot * ローカル。格子は原点基準 = terrain/TerrainFrame.h）。接触の収集は
    // ボディをこのローカルへ直してから格子に問い合わせ、結果をワールドへ戻す。
    // setTerrain とは別に覚えていて（張り直し・clearTerrain でも残る）、
    // 変わったら眠っている物を起こす。recreate のあとも Scene が当て直す。
    void setTerrainFrame(const chrono::ChVector3d& origin, const chrono::ChQuaternion<>& rot);
    // テレインの接触をやめる（ゴーストは次の setTerrain のために残す。
    // 番号は terrainBodyId から消える）。眠っている物は起こす。
    void clearTerrain();
    bool hasTerrain() const;
    // ゴーストの physId（テレインが無ければ kInvalidId）。
    std::size_t terrainBodyId() const;
    // id が形の記録（安全網でない proxy）を持つか。固定かどうかは見ない。
    bool hasTerrainProxy(std::size_t id) const;
    // id がテレインにどう当たるか（テレインの有無は見ない = 張る前に聞ける）:
    //   None        … 当たらない（退場・固定・当たり判定なし・Chrono 側に形が
    //                   1 つも無い・ゴースト）
    //   Exact       … 形の記録で当たる
    //   BoundingBox … 記録が無いので安全網（衝突モデルの AABB の 8 角）で当たる
    // 固定は**今の**状態（IsFixed）を見る。素通り / 粗い当たりの判定はこれ 1 か所。
    using TerrainContactShape = wizengine::physics::TerrainContactShape;
    TerrainContactShape terrainContactShape(std::size_t id) const;

private:
    void armContactReleases();  // 触れたら外す（v42）のコールバックを付ける（Core の step の前）
    void releaseAfterStep();     // Multicore の代わり（step の後に接触の組を見る）
    // 担当の入れ物（Chrono の系と名簿。中身は PhysicsParts.h）。
    struct Parts;
    std::uint64_t systemSerial_ = 0;
    // backend == Plugin のときの外部プラグインの世界（ボディの操作は全部こちらへ中継する）。
    // Chrono の系（p_）は Core で作ったまま空で残る。
    std::unique_ptr<wizengine::physics::PluginWorld> plugin_;
    // setJointEnabled(false) で外したジョイントの印（番号で引く。removeAllJoints で空にする）。
    std::vector<unsigned char> jointOff_;
    // backend == Plugin ならプラグインの世界を作り直し、Chrono に渡す種類（Core）を返す。
    // プラグインを作れなければ LOGW を出して Core のまま（plugin_ は空）。
    PhysicsBackend attachPlugin(PhysicsBackend backend);
    // 壊れる順番（ジョイント・ケーブル・荷重など）は Parts の中で持つ。
    std::unique_ptr<Parts> p_;
};
