// ジョイント: 拘束・モータ・ばねの生成、反力の計測、破断。

#include "physics/Joints.h"
#include "core/Log.h"
#include "physics/BodyRegistry.h"
#include "physics/ChronoCompat.h"
#include "physics/ChronoMath.h"
#include "physics/PhysicsSystem.h"

#include <chrono/physics/ChBody.h>
#include <chrono/physics/ChLinkBase.h>
#include <chrono/physics/ChLinkDistance.h>
#include <chrono/physics/ChLinkLock.h>
#include <chrono/physics/ChSystem.h>
// 基本 5 種より後に足したジョイント: モータ・自在継手・歯車・ねじ・ばね。
#include <chrono/physics/ChLinkMotorRotationSpeed.h>
#include <chrono/physics/ChLinkMotorRotationAngle.h>
#include <chrono/physics/ChLinkMotorRotationTorque.h>
#include <chrono/physics/ChLinkMotorLinearSpeed.h>
#include <chrono/physics/ChLinkMotorLinearPosition.h>
#include <chrono/physics/ChLinkMotorLinearForce.h>
#include <chrono/physics/ChLinkUniversal.h>
#include <chrono/physics/ChLinkTSDA.h>
#include <chrono/physics/ChLinkRSDA.h>
#ifdef WIZ_HAVE_GEAR
#include <chrono/physics/ChLinkLockGear.h>
#endif
#ifdef WIZ_HAVE_SCREW
#include <chrono/physics/ChLinkLockScrew.h>
#endif
#ifdef WIZ_HAVE_LOADS
#include <chrono/physics/ChLoadContainer.h>
#include <chrono/physics/ChLoadsBody.h>
#endif
#if __has_include(<chrono/ChVersion.h>)
#include <chrono/ChVersion.h>  // CH_VERSION（直動モータの軸の向きが版で違う）
#endif
#include <chrono/functions/ChFunctionConst.h>  // Chrono 9 の置き場（旧版の motion_functions/ は読まない）
#include <chrono/functions/ChFunctionRamp.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <utility>
#include <vector>

using namespace chrono;
using namespace wizengine::physics::compat;

namespace {
// 可動範囲だけを持つ自由なリンク（遊びが並進・回転の両方にある Fixed / Revolute / Prismatic /
// Cylindrical）。ChLinkLock::LoadConstraintJacobians は止めている向きが 0 個だと先頭で戻り、
// 可動範囲の片側拘束の行列も作らない（変数の無い拘束がソルバに入り、接触も含めて全部が解けなくなる。
// 実際に箱が床を抜けて落ちた）。数えるだけの 1 を一時的に入れて範囲の行列を作らせる（止めている
// 向きの繰り返しは有効な行が無いので何も読まない）。
class WizLinkLockFreeLimited : public ChLinkLockFree {
  protected:
    void LoadConstraintJacobians() override {
        if (m_num_constr != 0) {
            ChLinkLockFree::LoadConstraintJacobians();
            return;
        }
        m_num_constr = 1;
        ChLinkLockFree::LoadConstraintJacobians();
        m_num_constr = 0;
    }
};

// 6 つの向き（並進 X Y Z・回転 X Y Z、リンク座標系）のうち、止める向きを個別に選べる ChLinkLock。
// 柔らかい Fixed の、軸の向きだけ別の柔らかさ（柔らかい向きは外してリンクのばねで引き戻す）に使う。
class WizLinkLockMasked : public ChLinkLock {
  public:
    WizLinkLockMasked(bool x, bool y, bool z, bool rx, bool ry, bool rz) {
        BuildLink(x, y, z, false, rx, ry, rz);
    }
};
}  // namespace

namespace wizengine {
namespace physics {

namespace {

// モータの目標値の関数（定数とランプ）。Chrono 9 の ChFunctionConst / ChFunctionRamp。
using WizConstFunction = chrono::ChFunctionConst;
using WizRampFunction = chrono::ChFunctionRamp;

// ワールド座標の座標系をボディのローカルへ（歯車のシャフト座標系用）。
// Chrono の TransformParentToLocal は版で引数が違うので四元数で手計算。
chrono::ChFrame<> worldToBodyLocal(const chrono::ChBody& body, const chrono::ChVector3d& pos,
                                   const chrono::ChQuaternion<>& rot) {
    const chrono::ChQuaternion<> q = body.GetRot();
    const chrono::ChVector3d lp = q.RotateBack(pos - body.GetPos());
    const chrono::ChQuaternion<> lr = q.GetConjugate() * rot;
    return chrono::ChFrame<>(lp, lr);
}

// 零ベクトルでない軸か。
bool axisUsable(const chrono::ChVector3d& a) {
    return a.x() * a.x() + a.y() * a.y() + a.z() * a.z() > 1e-12;
}

}  // namespace

std::size_t Joints::add(const JointSpec& spec) {
    const std::size_t bodyA = spec.bodyA;
    const std::size_t bodyB = spec.bodyB;
    if (spec.capture) {
        // 約束 v44 の「戻したら今の姿勢でつなぐ」は組み込みの物理には無い（張ったときの姿勢で戻す）
        static bool warned = false;
        if (!warned) {
            warned = true;
            LOGW("physics", "joint: capture=\"true\" is not supported by the built-in physics - "
                 "re-enabled joints keep their authored pose");
        }
    }
    if (bodyA >= bodies_.count() || bodyB >= bodies_.count()) {
        LOGW("physics", "joint: body id out of range (%zu, %zu)", bodyA, bodyB);
        return kInvalidJoint;
    }
    if (bodyA == bodyB) {
        LOGW("physics", "joint: both ends are the same body (%zu)", bodyA);
        return kInvalidJoint;
    }
    if (!bodies_.active(bodyA) || !bodies_.active(bodyB)) {
        LOGW("physics", "joint: body has been removed (%zu, %zu)", bodyA, bodyB);
        return kInvalidJoint;
    }

    auto a = bodies_.body(bodyA);
    auto b = bodies_.body(bodyB);
    // 眠ったままだと拘束が効かないので、両端とも起こしておく。
    wakeUp(a.get(), 0);
    wakeUp(b.get(), 0);

    const ChVector3d anchor = spec.anchor;
    const ChVector3d axis = axisUsable(spec.axis) ? spec.axis : ChVector3d(0, 1, 0);
    // リンク座標系。Revolute は Z 軸まわりに回り、Prismatic は Z 軸方向へ
    // スライドするので、指定されたワールド軸を Z に合わせる。
    const ChQuaternion<> frameRot = quatFromAxis(Axis::Z, axis);

    // 2 点間のばね（Spring 種類、または Prismatic に添えるばね）。地面側は
    // アンカー、それ以外はボディの中心を取り付け点にする。
    auto makeSpring = [&](double restLength) -> std::shared_ptr<chrono::ChLinkBase> {
        const ChVector3d p1 = a->IsFixed() ? anchor : a->GetPos();
        const ChVector3d p2 = b->IsFixed() ? anchor : b->GetPos();
        if (a->IsFixed() && b->IsFixed()) return nullptr;
        auto s = chrono_types::make_shared<ChLinkTSDA>();
        s->Initialize(a, b, /*local*/ false, p1, p2);
        double len = restLength;
        if (len <= 0.0) len = (p2 - p1).Length();
        s->SetRestLength(len);
        s->SetSpringCoefficient(spec.stiffness);
        s->SetDampingCoefficient(spec.damping);
        return s;
    };

    JointRec rec;
    rec.type = spec.type;
    rec.breakForce = spec.breakForce;
    rec.breakLateral = spec.breakLateral;
    rec.axisBody = b;
    rec.axisLocal = b->GetRot().RotateBack(axis);
    std::shared_ptr<chrono::ChLinkBase> link;
    bool wantLimit = spec.limited;
    bool limitDone = false;
    // Multicore は ChLinkTSDA / ChLinkRSDA / トルク（力）モータの力を積分に
    // 取り込まず、速度モータは専用の一覧（RemoveLink で外れない）を持つ。
    // そちらでは手計算の力積（applyManual）と「角度モータ + ランプ
    // 関数」で同じ意味を作る。Core は Chrono のリンクをそのまま使う。
    const bool manualMode = system_.backend() == PhysicsBackend::Multicore;
    // Multicore は片側拘束（ChLinkLimit）を解けない - 範囲に当たった瞬間に
    // 系全体が NaN になった（実機で確認）。そちらでは可動範囲も手計算の
    // 力積にする（applyManual）。
    auto manualLimit = [&](bool linear) {
        rec.manual.limited = true;
        rec.manual.limitLinear = linear;
        rec.manual.limitLo = spec.limitLo;
        rec.manual.limitHi = spec.limitHi;
        rec.manual.a = bodyA;
        rec.manual.b = bodyB;
        rec.manual.axisLocalA = a->GetRot().RotateBack(axis);
        rec.manual.relRot0 = a->GetRot().GetConjugate() * b->GetRot();
        const ChVector3d axisN = axis * (1.0 / std::max(axis.Length(), 1e-9));
        rec.manual.limitRef = (b->GetPos() - a->GetPos()).Dot(axisN);
    };
    // ローカル座標への変換（手計算のモータ・ばね用）。
    auto localAxis = [&](const std::shared_ptr<ChBody>& body, const ChVector3d& w) {
        return body->GetRot().RotateBack(w);
    };
    auto localPoint = [&](const std::shared_ptr<ChBody>& body, const ChVector3d& p) {
        return body->GetRot().RotateBack(p - body->GetPos());
    };
    // Multicore の速度モータ: 角度 / 位置モータに「今の値 + 速度 × 経過時間」の
    // ランプ関数を渡す。
    auto rampFor = [&](double now, double value0, double speed) {
        return chrono_types::make_shared<WizRampFunction>(value0 - speed * now, speed);
    };

    // 拘束の遊び（正の値）: 遊びのある向きを拘束から外し、その向きに片側拘束の可動範囲
    // （ChLinkLock の LimitX.. / LimitRx..、[-遊び, +遊び]）を付ける。遊びの中は自由、
    // 端で止まる（ばねではなく拘束）。並進の遊びは body1 に付いたリンク座標系（張ったときの向き、
    // body1 と一緒に回る）で測り、回転の遊びは相対の四元数の成分で測る（sin(遊び/2) と比べる = 小さい角で角そのもの）。
    // 向きは Fixed = 並進 3・回転 3、Revolute（軸 Z）= 並進 3・回転 X Y、
    // Prismatic（軸 Z）= 並進 X Y・回転 3、Cylindrical（軸 Z）= 並進 X Y・回転 X Y。
    // モータ・可動範囲・柔らかさと一緒のとき、Multicore、他の種類は遊びなし（下で警告）。
    bool slackDone = false;
    {
        const bool sLin = spec.linSlack > 0.0, sRot = spec.rotSlack > 0.0;
        const bool soft = spec.linCompliance > 0.0 || spec.rotCompliance > 0.0 ||
                          spec.linComplianceAxial > 0.0 || spec.rotComplianceAxial > 0.0;
        const bool kindOk = spec.type == JointType::Fixed || spec.type == JointType::Revolute ||
                            spec.type == JointType::Prismatic ||
                            spec.type == JointType::Cylindrical;
        if ((sLin || sRot) && kindOk && !manualMode && spec.motor == MotorType::None &&
            !spec.limited && !soft && spec.stiffness <= 0.0) {
            const bool slideAxis =
                spec.type == JointType::Prismatic || spec.type == JointType::Cylindrical;
            const bool spinAxis =
                spec.type == JointType::Revolute || spec.type == JointType::Cylindrical;
            // 遊びの無い側は止めたまま。止める向きの組に合う ChLinkLock を選ぶ。
            //   遊びの向き\種類   Fixed       Revolute    Prismatic          Cylindrical
            //   並進だけ          Align       Parallel    Align              Parallel
            //   回転だけ          Spherical   Spherical   点と線（X = 軸）   点と線（X = 軸）
            //   両方              Free        Free        Free               Free
            // 点と線は X 軸に沿って動くので、その 2 つだけリンク座標系の X を軸に向ける。
            std::shared_ptr<ChLinkLock> l;
            ChQuaternion<> rot = frameRot;
            bool axisIsX = false;
            if (sLin && sRot) {
                l = chrono_types::make_shared<WizLinkLockFreeLimited>();
            } else if (sLin) {
                if (spinAxis)
                    l = chrono_types::make_shared<ChLinkLockParallel>();
                else
                    l = chrono_types::make_shared<ChLinkLockAlign>();
            } else if (slideAxis) {
                l = chrono_types::make_shared<ChLinkLockPointLine>();
                rot = quatFromAxis(Axis::X, axis);
                axisIsX = true;
            } else {
                l = chrono_types::make_shared<ChLinkLockSpherical>();
            }
            // ChLinkLock は 1 体目のマーカーの動きを 2 体目のマーカーの座標系で測る。遊びの向きは
            // 外部の物理プラグイン（1 体目 = body1 の座標系で測る）に合わせ、ここだけ渡す順を
            // 入れ替えて body1 の側を Chrono の 2 体目にする。こうすると傾いた body1 と一緒に
            // 並進の遊びの向きも傾き、点と線（直動・円筒）の自由な軸も body1 に付く（範囲は ± 対称
            // なので入れ替えても大きさは同じ。反力も大きさだけを返す）。
            initLink(l.get(), b, a, anchor, rot, 0);
            auto lim = [](ChLinkLimit& m, double s) {
                m.SetActive(true);
                m.SetMin(-s);
                m.SetMax(s);
            };
            if (sLin) {
                const double s = spec.linSlack;
                lim(l->LimitX(), s);
                lim(l->LimitY(), s);
                if (!slideAxis) lim(l->LimitZ(), s);  // 直動・円筒の軸の向きは元から自由
            }
            if (sRot) {
                const double s = spec.rotSlack;
                // 回る軸（Revolute・Cylindrical の軸）は元から自由。点と線では軸が X。
                if (!(spinAxis && axisIsX)) lim(l->LimitRx(), s);
                lim(l->LimitRy(), s);
                if (!(spinAxis && !axisIsX)) lim(l->LimitRz(), s);
            }
            link = l;
            slackDone = true;
        }
    }

    if (!slackDone) switch (spec.type) {
        case JointType::Fixed: {
            // 拘束の柔らかさ（正の値）があれば、柔らかい向きを拘束から外し、リンク自身の
            // ばね・ダンパ（ChLinkLock の ForceX.. / ForceRx..、自由な向きに掛かる力）で引き戻す。
            // ばね定数 = 1 / 柔らかさ、減衰係数 = ばね定数 x 減衰の時定数（線形のダンパ）。
            // 力は陽に入る（剛性の行列を持たない = 既定の BB ソルバでも使える）ので、
            // 固すぎる柔らかさ（周期が刻みの数倍より短い）では振動が育つ。
            // Multicore はリンクの力を積分に取り込まないので固いまま（下で警告）。
            // 軸の向き（リンク座標系の Z = axis）だけ別の柔らかさ（axiscompliance=）を持てる。
            // 柔らかい向き（正の値）を外し、残りは止めたまま（WizLinkLockMasked）。
            const double linZ =
                spec.linComplianceAxial >= 0.0 ? spec.linComplianceAxial : spec.linCompliance;
            const double rotZ =
                spec.rotComplianceAxial >= 0.0 ? spec.rotComplianceAxial : spec.rotCompliance;
            const double cs[6] = {spec.linCompliance, spec.linCompliance, linZ,
                                  spec.rotCompliance, spec.rotCompliance, rotZ};
            bool anySoft = false;
            for (double c : cs) anySoft = anySoft || c > 0.0;
            if (anySoft && !manualMode) {
                const double tau = std::max(spec.complianceDamping, 0.0);
                auto l = chrono_types::make_shared<WizLinkLockMasked>(
                    !(cs[0] > 0.0), !(cs[1] > 0.0), !(cs[2] > 0.0), !(cs[3] > 0.0),
                    !(cs[4] > 0.0), !(cs[5] > 0.0));
                initLink(l.get(), a, b, anchor, frameRot, 0);
                auto spring = [tau](ChLinkForce& f, double compliance) {
                    if (compliance <= 0.0) return;
                    const double k = 1.0 / compliance;
                    f.SetActive(true);
                    f.SetSpringCoefficient(k);
                    f.SetDampingCoefficient(k * tau);
                };
                spring(l->ForceX(), cs[0]);
                spring(l->ForceY(), cs[1]);
                spring(l->ForceZ(), cs[2]);
                spring(l->ForceRx(), cs[3]);
                spring(l->ForceRy(), cs[4]);
                spring(l->ForceRz(), cs[5]);
                link = l;
                rec.softWeld = true;
                break;
            }
            auto l = chrono_types::make_shared<ChLinkLockLock>();
            initLink(l.get(), a, b, anchor, frameRot, 0);
            link = l;
            break;
        }
        case JointType::Revolute: {
            const bool manualTorque = manualMode && spec.motor == MotorType::Force;
            if (spec.motor != MotorType::None && !manualTorque) {
                // モータは拘束ごと置き換わる（Z 軸まわり = Revolute と同じ）。
                std::shared_ptr<chrono::ChLinkMotorRotation> m;
                std::shared_ptr<chrono::ChFunction> fn;
                if (spec.motor == MotorType::Speed && manualMode) {
                    // Multicore: 角度モータ + ランプ関数（角速度 = 傾き）。
                    auto am = chrono_types::make_shared<ChLinkMotorRotationAngle>();
                    fn = rampFor(system_.sys()->GetChTime(), 0.0, spec.motorTarget);
                    rec.rampMotor = am;
                    m = am;
                } else {
                    fn = chrono_types::make_shared<WizConstFunction>(spec.motorTarget);
                    rec.motorFn = fn;
                    switch (spec.motor) {
                        case MotorType::Speed:
                            m = chrono_types::make_shared<ChLinkMotorRotationSpeed>();
                            break;
                        case MotorType::Position:
                            m = chrono_types::make_shared<ChLinkMotorRotationAngle>();
                            break;
                        default:
                            m = chrono_types::make_shared<ChLinkMotorRotationTorque>();
                            break;
                    }
                }
                m->Initialize(a, b, ChFrame<>(anchor, frameRot));
                m->SetMotorFunction(fn);
                link = m;
                // モータは拘束ごと置き換わるので可動範囲は付かない。wantLimit は残し、
                // 下で「範囲を捨てた」と警告する（文書はモータと range の併用を許す）。
            } else {
                auto l = chrono_types::make_shared<ChLinkLockRevolute>();
                initLink(l.get(), a, b, anchor, frameRot, 0);
                if (spec.limited) {
                    if (manualMode) { manualLimit(false); limitDone = true; }
                    else limitDone = setLimitRz(l.get(), spec.limitLo, spec.limitHi, 0);
                }
                link = l;
                if (manualTorque) {
                    // Multicore のトルクモータ: 普通のちょうつがい + 毎ステップの角力積。
                    rec.manual.kind = JointRec::Manual::Kind::Torque;
                    rec.manual.a = bodyA;
                    rec.manual.b = bodyB;
                    rec.manual.axisLocalA = localAxis(a, axis);
                    rec.manual.target = spec.motorTarget;
                    wantLimit = false;
                }
            }
            // 回転ばね（自然角 = 開始姿勢）。
            if (spec.stiffness > 0.0 || spec.damping > 0.0) {
                if (manualMode) {
                    // トルクモータと同居できないので、その場合はばねを優先しない。
                    if (rec.manual.kind == JointRec::Manual::Kind::None) {
                        rec.manual.kind = JointRec::Manual::Kind::Rsda;
                        rec.manual.a = bodyA;
                        rec.manual.b = bodyB;
                        rec.manual.axisLocalA = localAxis(a, axis);
                        rec.manual.relRot0 = a->GetRot().GetConjugate() * b->GetRot();
                        rec.manual.k = spec.stiffness;
                        rec.manual.c = spec.damping;
                    } else {
                        LOGW("physics", "hinge: a torque motor and a spring on the same "
                                        "joint are not supported on the multicore backend "
                                        "- spring ignored");
                    }
                } else {
                    auto s = chrono_types::make_shared<ChLinkRSDA>();
                    s->Initialize(a, b, ChFrame<>(anchor, frameRot));
                    s->SetRestAngle(0.0);
                    s->SetSpringCoefficient(spec.stiffness);
                    s->SetDampingCoefficient(spec.damping);
                    rec.extra = s;
                }
            }
            break;
        }
        case JointType::Spherical: {
            auto l = chrono_types::make_shared<ChLinkLockSpherical>();
            initLink(l.get(), a, b, anchor, frameRot, 0);
            // コーン制限とねじれの範囲（約束 v19 と同じ意味）。ChLinkLock は 1 体目（a）のマーカーの
            // 回転を 2 体目（b）のマーカーの座標系で測り、回転の範囲は相対の四元数の成分を
            // sin(角/2) と比べる（1 つの軸だけ回したときは角そのもの）。フレームの X へ倒れる
            // 向き（Y まわり）= coneAngle1 を LimitRy、Y へ倒れる向き（X まわり）= coneAngle2 を
            // LimitRx に掛ける = 楕円ではなく箱の形の近似（斜めへはコーンより少し多く倒れる）。
            // ねじれは LimitRz（大きく倒れたまま捩じると四元数の成分は角とずれる）。
            // Multicore は片側拘束で NaN になるので掛けない（下で警告）。
            const bool cone = spec.coneAngle1 > 0.0 || spec.coneAngle2 > 0.0;
            if ((cone || spec.limited) && !manualMode) {
                auto lim = [](ChLinkLimit& m, double lo, double hi) {
                    m.SetActive(true);
                    m.SetMin(lo);
                    m.SetMax(hi);
                };
                if (cone) {
                    const double c1 = spec.coneAngle1 > 0.0 ? spec.coneAngle1 : spec.coneAngle2;
                    const double c2 = spec.coneAngle2 > 0.0 ? spec.coneAngle2 : spec.coneAngle1;
                    lim(l->LimitRy(), -c1, c1);
                    lim(l->LimitRx(), -c2, c2);
                }
                if (spec.limited) lim(l->LimitRz(), spec.limitLo, spec.limitHi);
                limitDone = spec.limited;
            } else if (cone || spec.limited) {
                LOGW("physics", "ball joint: cone / twist limits are not supported on Multicore - "
                     "ignored");
                limitDone = spec.limited;
            }
            link = l;
            break;
        }
        case JointType::Prismatic: {
            const bool manualForce = manualMode && spec.motor == MotorType::Force;
            if (spec.motor != MotorType::None && !manualForce) {
                // 直動モータが動く向きは Chrono の版で違う: 8 までは X 軸、9.0 からは
                // Z 軸（ChLinkMotorLinear.h: "directed along Z direction of the master
                // frame"）。X のまま渡すと 9 では軸方向がガイドで固まり、モータは
                // 横へ押す（位置モータが動かない、で実機の検証中に見つかった）。
#if defined(CH_VERSION) && CH_VERSION >= 0x00090000
                const ChQuaternion<> xRot = quatFromAxis(Axis::Z, axis);
#else
                const ChQuaternion<> xRot = quatFromAxis(Axis::X, axis);
#endif
                std::shared_ptr<chrono::ChLinkMotorLinear> m;
                std::shared_ptr<chrono::ChFunction> fn;
                if (spec.motor == MotorType::Speed && manualMode) {
                    auto pm = chrono_types::make_shared<ChLinkMotorLinearPosition>();
                    fn = rampFor(system_.sys()->GetChTime(), 0.0, spec.motorTarget);
                    rec.rampMotor = pm;
                    rec.rampLinear = true;
                    m = pm;
                } else {
                    fn = chrono_types::make_shared<WizConstFunction>(spec.motorTarget);
                    rec.motorFn = fn;
                    switch (spec.motor) {
                        case MotorType::Speed:
                            m = chrono_types::make_shared<ChLinkMotorLinearSpeed>();
                            break;
                        case MotorType::Position:
                            m = chrono_types::make_shared<ChLinkMotorLinearPosition>();
                            break;
                        default:
                            m = chrono_types::make_shared<ChLinkMotorLinearForce>();
                            break;
                    }
                }
                m->Initialize(a, b, ChFrame<>(anchor, xRot));
                m->SetMotorFunction(fn);
                link = m;
                // ちょうつがいのモータと同じく範囲は付かない（下で警告する）。
            } else {
                auto l = chrono_types::make_shared<ChLinkLockPrismatic>();
                initLink(l.get(), a, b, anchor, frameRot, 0);
                if (spec.limited) {
                    if (manualMode) { manualLimit(true); limitDone = true; }
                    else limitDone = setLimitZ(l.get(), spec.limitLo, spec.limitHi, 0);
                }
                link = l;
                if (manualForce) {
                    rec.manual.kind = JointRec::Manual::Kind::Force;
                    rec.manual.a = bodyA;
                    rec.manual.b = bodyB;
                    rec.manual.axisLocalA = localAxis(a, axis);
                    rec.manual.target = spec.motorTarget;
                    wantLimit = false;
                }
            }
            if (spec.stiffness > 0.0 || spec.damping > 0.0) {
                if (manualMode) {
                    if (rec.manual.kind == JointRec::Manual::Kind::None) {
                        rec.manual.kind = JointRec::Manual::Kind::Spring;
                        rec.manual.a = bodyA;
                        rec.manual.b = bodyB;
                        rec.manual.p1Local = localPoint(a, a->IsFixed() ? anchor : a->GetPos());
                        rec.manual.p2Local = localPoint(b, b->IsFixed() ? anchor : b->GetPos());
                        rec.manual.k = spec.stiffness;
                        rec.manual.c = spec.damping;
                        rec.manual.rest = ((b->IsFixed() ? anchor : b->GetPos()) -
                                           (a->IsFixed() ? anchor : a->GetPos())).Length();
                    } else {
                        LOGW("physics", "slide: a force motor and a spring on the same joint "
                                        "are not supported on the multicore backend - "
                                        "spring ignored");
                    }
                } else {
                    rec.extra = makeSpring(0.0);
                }
            }
            break;
        }
        case JointType::Distance: {
            // 端点: anchor2 があれば anchor（a の上の点）と anchor2（b の上の点、ワールド座標）、
            // 無ければ各ボディの現在位置（中心）。distance が 0 なら今の間隔を保つ。
            const ChVector3d p1 = spec.hasAnchor2 ? anchor : a->GetPos();
            const ChVector3d p2 = spec.hasAnchor2 ? spec.anchor2 : b->GetPos();
            double len = spec.distance;
            if (len <= 0.0) {
                const ChVector3d d = p2 - p1;
                len = std::sqrt(d.x() * d.x() + d.y() * d.y() + d.z() * d.z());
            }
            auto l = chrono_types::make_shared<ChLinkDistance>();
            if (!initDistance(l.get(), a, b, p1, p2, len, 0)) {
                LOGW("physics",
                     "distance joint: this Chrono version has a different "
                     "ChLinkDistance::Initialize - skipped");
                return kInvalidJoint;
            }
            // 範囲（距離 - 保つ長さ、m）。Chrono の距離は片側だけを持てる: 上限 0 で下限が
            // 長さ以下なら縄（長くはなれない）、下限 0 で上限が大きい（1e4 以上）なら突っ張り
            // （短くはなれない）。他の幅は持てないので固いまま（警告）。
            if (spec.limited) {
                if (spec.limitHi == 0.0 && spec.limitLo <= -len) {
                    l->SetMode(ChLinkDistance::Mode::UNILATERAL_MAXDISTANCE);
                    limitDone = true;
                } else if (spec.limitLo == 0.0 && spec.limitHi >= 1.0e4) {
                    l->SetMode(ChLinkDistance::Mode::UNILATERAL_MINDISTANCE);
                    limitDone = true;
                } else {
                    LOGW("physics", "distance joint: only a one-sided range (lo <= -length "
                                    "hi 0 = rope, or lo 0 hi >= 1e4) is supported with the "
                                    "core backend - the distance stays fixed");
                    limitDone = true;
                }
            }
            link = l;
            break;
        }
        case JointType::Universal: {
            // 十字軸はリンク座標系の X と Y = 指定した軸（Z）に直交する 2 軸。
            auto l = chrono_types::make_shared<ChLinkUniversal>();
            l->Initialize(a, b, ChFrame<>(anchor, frameRot));
            link = l;
            if (spec.limited) {
                LOGW("physics", "universal joint: limits are not supported - ignored");
                wantLimit = false;
            }
            if (spec.motor != MotorType::None) {
                // 十字軸 2 本のモータは外部の物理プラグイン向け。ChLinkUniversal にはモータが無いので
                // 自由な自在継手のまま（1 度だけ知らせる）。
                static bool warnedMotor = false;
                if (!warnedMotor) {
                    warnedMotor = true;
                    LOGW("physics", "universal joint: motors are not supported by this backend - "
                                    "the joint stays free");
                }
            }
            break;
        }
        case JointType::Cylindrical: {
            auto l = chrono_types::make_shared<ChLinkLockCylindrical>();
            initLink(l.get(), a, b, anchor, frameRot, 0);
            if (spec.limited) {
                if (manualMode) { manualLimit(false); limitDone = true; }
                else limitDone = setLimitRz(l.get(), spec.limitLo, spec.limitHi, 0);
            }
            link = l;
            break;
        }
        case JointType::Planar: {
            // 面 = リンク座標系の XY、法線 = Z = 指定した軸。
            auto l = chrono_types::make_shared<ChLinkLockPlanar>();
            initLink(l.get(), a, b, anchor, frameRot, 0);
            link = l;
            break;
        }
        case JointType::PointLine: {
            // 線はリンク座標系の X 軸なので、指定した軸を X に合わせる。
            auto l = chrono_types::make_shared<ChLinkLockPointLine>();
            initLink(l.get(), a, b, anchor, quatFromAxis(Axis::X, axis), 0);
            link = l;
            break;
        }
        case JointType::PointPlane: {
            // 面の法線 = Z = 指定した軸。
            auto l = chrono_types::make_shared<ChLinkLockPointPlane>();
            initLink(l.get(), a, b, anchor, frameRot, 0);
            link = l;
            break;
        }
        case JointType::SlideUniversal: {
            // 直動 + 自在継手: リンク座標系の並進 X・Y と回転 Z（= axis まわりのねじれ）を止め、
            // 並進 Z（axis）と回転 X・Y を自由にする。ChLinkLock は 1 体目のマーカーの動きを 2 体目の
            // 座標系で測るので、約束どおり滑る線を a に付けるため渡す順を入れ替える（遊びと同じ）。
            // そのとき測る並進は「a から見た b」になるので、範囲は符号を返して [-hi, -lo] で掛ける。
            // ねじれは相対の四元数の成分で止める（十字軸の自在継手とは大きく傾いたときの
            // ねじれの測り方が違う = 等速ジョイント寄り）。
            auto l = chrono_types::make_shared<WizLinkLockMasked>(true, true, false, false, false, true);
            initLink(l.get(), b, a, anchor, frameRot, 0);
            if (spec.limited && !manualMode) {
                limitDone = setLimitZ(l.get(), -spec.limitHi, -spec.limitLo, 0);
            }
            link = l;
            break;
        }
        case JointType::Spline: {
            // 曲線に沿うジョイントは外部の物理プラグイン向け。Chrono の版にはそのまま使える
            // リンクが無いので張らない（1 度だけ知らせる）。
            static bool warnedSpline = false;
            if (!warnedSpline) {
                warnedSpline = true;
                LOGW("physics", "joint: type=\"spline\" is not supported by this backend - skipped");
            }
            return kInvalidJoint;
        }
        case JointType::Rope: {
            // 点列を通る縄（アイ / 滑車）も外部の物理プラグイン向け。張らない（1 度だけ知らせる）。
            static bool warnedRope = false;
            if (!warnedRope) {
                warnedRope = true;
                LOGW("physics", "joint: type=\"rope\" is not supported by this backend - skipped");
            }
            return kInvalidJoint;
        }
        case JointType::Gear: {
#ifdef WIZ_HAVE_GEAR
            // シャフト 1 = A 上の (anchor, axis)、シャフト 2 = B 上の
            // (anchor2, axis2)。どちらもボディのローカル座標系で渡す。
            const ChVector3d anchor2 = spec.hasAnchor2 ? spec.anchor2 : b->GetPos();
            const ChVector3d axis2 =
                (spec.hasAxis2 && axisUsable(spec.axis2)) ? spec.axis2 : axis;
            auto l = chrono_types::make_shared<ChLinkLockGear>();
            initLink(l.get(), a, b, anchor, frameRot, 0);
            const ChFrame<> s1 = worldToBodyLocal(*a, anchor, frameRot);
            const ChFrame<> s2 = worldToBodyLocal(*b, anchor2, quatFromAxis(Axis::Z, axis2));
            if (!setGearParams(l.get(), spec.ratio, s1, s2, 0)) {
                LOGW("physics", "gear joint: this Chrono has a different ChLinkLockGear "
                                "API - skipped");
                return kInvalidJoint;
            }
            if (spec.epicyclic && !setGearEpicyclic(l.get(), true, 0)) {
                LOGW("physics", "gear joint: this Chrono has no epicyclic (internal gear) "
                                "setting - skipped");
                return kInvalidJoint;
            }
            link = l;
#else
            LOGW("physics", "gear joint: this Chrono build has no ChLinkLockGear - skipped");
            return kInvalidJoint;
#endif
            break;
        }
        case JointType::Screw: {
#ifdef WIZ_HAVE_SCREW
            auto l = chrono_types::make_shared<ChLinkLockScrew>();
            initLink(l.get(), a, b, anchor, frameRot, 0);
            if (!setScrewThread(l.get(), spec.pitch, 0)) {
                LOGW("physics", "screw joint: this Chrono has a different ChLinkLockScrew "
                                "API - skipped");
                return kInvalidJoint;
            }
            if (spec.motor != MotorType::None) {
                // ねじの速度モータ（約束 v54）は外部の物理プラグイン向け。ChLinkLockScrew には
                // 掛けられないので自由なまま（範囲は下の共通の警告で知らせる）。
                LOGW("physics", "screw joint: motor= is not supported by this backend - ignored");
            }
            link = l;
#else
            LOGW("physics", "screw joint: this Chrono build has no ChLinkLockScrew - skipped");
            return kInvalidJoint;
#endif
            break;
        }
        case JointType::Spring: {
            if (a->IsFixed() && b->IsFixed()) {
                LOGW("physics", "spring: both ends are fixed - skipped");
                return kInvalidJoint;
            }
            if (manualMode) {
                // リンク無し。毎ステップの力積だけ（applyManual）。
                const ChVector3d p1 = a->IsFixed() ? anchor : a->GetPos();
                const ChVector3d p2 = b->IsFixed() ? anchor : b->GetPos();
                rec.manual.kind = JointRec::Manual::Kind::Spring;
                rec.manual.a = bodyA;
                rec.manual.b = bodyB;
                rec.manual.p1Local = localPoint(a, p1);
                rec.manual.p2Local = localPoint(b, p2);
                rec.manual.k = spec.stiffness;
                rec.manual.c = spec.damping;
                rec.manual.rest = spec.distance > 0.0 ? spec.distance : (p2 - p1).Length();
            } else {
                link = makeSpring(spec.distance);
            }
            break;
        }
        case JointType::Bushing: {
            // ゴムブッシュ（ChLoad の荷重）: 拘束ではなく荷重コンテナの力。並進 3 軸は
            // stiffness / damping、回転 3 軸は rotStiffness / rotDamping。
            // 取り付け座標系はアンカー + 指定軸を Z にした向き。
#ifdef WIZ_HAVE_LOADS
            if (!jointLoads_) {
                LOGW("physics", "bushing: needs the core backend (loads are not integrated "
                                "by Chrono::Multicore) - skipped");
                return kInvalidJoint;
            }
            const ChVector3d k(spec.stiffness, spec.stiffness, spec.stiffness);
            const ChVector3d c(spec.damping, spec.damping, spec.damping);
            const ChVector3d kr(spec.rotStiffness, spec.rotStiffness, spec.rotStiffness);
            const ChVector3d cr(spec.rotDamping, spec.rotDamping, spec.rotDamping);
            auto load = makeBushing<ChLoadBodyBodyBushingMate>(
                a, b, ChFrame<>(anchor, frameRot), k, c, kr, cr, 0);
            jointLoads_->Add(load);
            rec.load = load;
            wantLimit = false;
            if (spec.breakForce > 0.0) {
                LOGW("physics", "bushing: breakforce is not supported on a load - ignored");
                rec.breakForce = 0.0;
            }
#else
            LOGW("physics", "bushing: this Chrono build has no ChLoad - skipped");
            return kInvalidJoint;
#endif
            break;
        }
    }

    if (!link && !rec.load && rec.manual.kind == JointRec::Manual::Kind::None) {
        return kInvalidJoint;
    }
    if (wantLimit && !limitDone) {
        LOGW("physics", "joint: limits could not be applied (a motor replaces the "
                        "joint, or this joint type / Chrono version has no limit API) "
                        "- ignored");
    }
    if (spec.motorMaxForce >= 0.0) {
        // モータの力の上限は外部の物理プラグイン向けの値。Chrono のモータは拘束型で上限を
        // 持たないので無制限のまま（1 度だけ知らせる）。
        static bool warnedMax = false;
        if (!warnedMax) {
            warnedMax = true;
            LOGW("physics", "joint: maxforce= is not supported by this backend - the motor "
                            "stays unlimited");
        }
    }
    if (spec.motorCompliance >= 0.0) {
        // モータの柔らかさは外部の物理プラグイン向けの値。Chrono のモータ（拘束型）はそのまま
        // （1 度だけ知らせる）。
        static bool warnedMotorSoft = false;
        if (!warnedMotorSoft) {
            warnedMotorSoft = true;
            LOGW("physics", "joint: motorcompliance= is not supported by this backend - "
                            "ignored");
        }
    }
    if (spec.friction > 0.0 || spec.coneFriction > 0.0) {
        // ジョイントの摩擦は外部の物理プラグイン向けの値。Chrono の拘束リンクには反力に比例する
        // 摩擦が無いので、摩擦なしのまま（1 度だけ知らせる）。
        static bool warnedFriction = false;
        if (!warnedFriction) {
            warnedFriction = true;
            LOGW("physics", "joint: friction= / conefriction= are not supported by this backend - "
                            "the joint stays frictionless");
        }
    }
    // 柔らかい Fixed の破断: reaction() がばねの力も返し、破断はリンクごと無効にする（ばねも外れる）。
    if (!rec.softWeld &&
        (spec.linCompliance > 0.0 || spec.rotCompliance > 0.0 || spec.linComplianceAxial > 0.0 ||
         spec.rotComplianceAxial > 0.0 || spec.complianceDamping >= 0.0)) {
        // Chrono で柔らかくできるのは Fixed だけ（上のリンクのばね。Multicore はリンクの力を積分しない）。
        // 他の種類の柔らかさは外部の物理プラグイン向けの値で、Chrono の拘束は固いまま（1 度だけ知らせる）。
        // 柔らかさ 0 は「固い」なので Chrono でもそのまま。
        static bool warned = false;
        if (!warned) {
            warned = true;
            LOGW("physics", "joint: compliance= / compliancedamping= are supported only on a "
                            "fixed joint with the core backend - this joint stays rigid");
        }
    }
    if (!slackDone && (spec.linSlack > 0.0 || spec.rotSlack > 0.0)) {
        // 上の可動範囲で作れない組み合わせ（他の種類・モータ・可動範囲・柔らかさ・ばねと一緒、
        // Multicore）は遊びなし（1 度だけ知らせる）。遊び 0 は「遊びなし」なのでそのまま。
        static bool warnedSlack = false;
        if (!warnedSlack) {
            warnedSlack = true;
            LOGW("physics", "joint: slack= is supported only on a weld / hinge / slide / "
                            "cylindrical joint without motor, range, compliance or spring with "
                            "the core backend - this joint has no slack");
        }
    }
    if (link) system_.sys()->AddLink(link);
    if (rec.extra) system_.sys()->AddLink(rec.extra);
    rec.link = link;
    LOGI("physics", "joint #%zu: type %d bodies %zu-%zu motor %d limited %d spring %s manual %d",
         joints_.size(), int(spec.type), bodyA, bodyB, int(spec.motor), int(spec.limited),
         rec.extra ? "yes" : "no", int(rec.manual.kind));
    joints_.push_back(std::move(rec));
    return joints_.size() - 1;
}

void Joints::removeAll() {
    // 暖機は先にやり直しにする（途中の RemoveLink が例外を投げても、次の走行は
    // 暖機から始まる）。
    breakSteps_ = 0;
    brokenPending_.clear();
    bool anyLoad = false;
    for (auto& j : joints_) {
        // 破断したリンクも無効化されて系に残っている（走行中の RemoveLink は
        // Multicore を壊す）ので、ここでまとめて外す。
        system_.removeLink(j.link);
        system_.removeLink(j.extra);
        if (j.load) anyLoad = true;
    }
#ifdef WIZ_HAVE_LOADS
    // ブッシュはジョイント用の荷重コンテナにだけ入っているので、まとめて捨てる。
    if (anyLoad && jointLoads_) clearLoads(jointLoads_.get(), 0);
#else
    (void)anyLoad;
#endif
    joints_.clear();
    // 拘束が減ったのでソルバの配置を組み直す（理由は PhysicsSystem::setup）。
    system_.setup();
}

bool Joints::setMotorTarget(std::size_t joint, double target) {
    if (joint >= joints_.size()) return false;
    JointRec& j = joints_[joint];
    if (j.broken) return false;
    if (j.manual.kind == JointRec::Manual::Kind::Torque ||
        j.manual.kind == JointRec::Manual::Kind::Force) {
        j.manual.target = target;
        return true;
    }
    if (j.rampMotor) {
        // 今の角度 / 位置から新しい傾きで引き直す（跳びを作らない）。
        const double now = system_.sys()->GetChTime();
        if (j.rampLinear) {
            auto pm = std::dynamic_pointer_cast<ChLinkMotorLinearPosition>(j.rampMotor);
            if (!pm) return false;
            pm->SetMotorFunction(chrono_types::make_shared<WizRampFunction>(
                pm->GetMotorPos() - target * now, target));
        } else {
            auto am = std::dynamic_pointer_cast<ChLinkMotorRotationAngle>(j.rampMotor);
            if (!am) return false;
            am->SetMotorFunction(chrono_types::make_shared<WizRampFunction>(
                am->GetMotorAngle() - target * now, target));
        }
        return true;
    }
    if (!j.motorFn) return false;
    setConstValue(static_cast<WizConstFunction*>(j.motorFn.get()), target, 0);
    return true;
}

bool Joints::wrench(std::size_t joint, bool first, JointWrench& out) const {
    if (joint >= joints_.size()) return false;
    const auto& j = joints_[joint];
    // 方向を復元できない手計算や付加ばねは部分的な反力を表示しない。
    if (j.broken || j.disabled || !j.link || j.extra || j.softWeld || j.manual.limited ||
        j.manual.kind != JointRec::Manual::Kind::None) return false;
    if (auto spring = std::dynamic_pointer_cast<ChLinkTSDA>(j.link)) {
        const auto a = spring->GetPoint1Abs(), b = spring->GetPoint2Abs();
        if ((b-a).Length() < 1e-10) return false;
        out = {first ? a : b, (b-a).GetNormalized() * (first ? -spring->GetForce() : spring->GetForce()),
               ChVector3d(0,0,0)};
        return true;
    }
    const auto frame = first ? j.link->GetFrame1Abs() : j.link->GetFrame2Abs();
    const auto r = first ? j.link->GetReaction1() : j.link->GetReaction2();
    out = {frame.GetPos(), frame.TransformDirectionLocalToParent(r.force),
           frame.TransformDirectionLocalToParent(r.torque)};
    // 力指定モータは拘束反力に駆動成分が含まれない。
    const double sign = first ? 1 : -1;
    if (auto motor = std::dynamic_pointer_cast<ChLinkMotorRotationTorque>(j.link))
        out.torque += frame.GetRot().GetAxisZ() * (sign * motor->GetMotorTorque());
    if (auto motor = std::dynamic_pointer_cast<ChLinkMotorLinearForce>(j.link))
        out.force += frame.GetRot().GetAxisX() * (sign * motor->GetMotorForce());
    return true;
}

bool Joints::reaction(std::size_t joint, double& force, double& torque) const {
    force = 0.0;
    torque = 0.0;
    if (joint >= joints_.size()) return false;
    const JointRec& j = joints_[joint];
    if (j.broken) return false;
    if (j.disabled) return true;  // 外している間は 0（v25）
    if (j.manual.kind != JointRec::Manual::Kind::None) {
        // 手計算のばね / モータ: 拘束の反力があればそれに手計算のぶんを足す。
        double lf = 0.0, lt = 0.0;
        if (j.link) linkReaction(j.link.get(), lf, lt, 0);
        force = std::max(lf, j.manual.lastForce);
        torque = std::max(lt, j.manual.lastTorque);
        return true;
    }
#ifdef WIZ_HAVE_LOADS
    if (j.load) {
        auto bushing = std::dynamic_pointer_cast<ChLoadBodyBodyBushingMate>(j.load);
        return bushing && loadReaction(bushing.get(), force, torque, 0);
    }
#endif
    if (j.softWeld && j.link) {
        // 柔らかい Fixed: 止めている向きの反力（拘束）と、ばね・ダンパの力の大きい方。
        double lf = 0.0, lt = 0.0;
        linkReaction(j.link.get(), lf, lt, 0);
        auto lm = std::dynamic_pointer_cast<ChLinkMarkers>(j.link);
        force = std::max(lf, lm ? lm->GetAccumulatedForce().Length() : 0.0);
        torque = std::max(lt, lm ? lm->GetAccumulatedTorque().Length() : 0.0);
        return true;
    }
    if (!j.link) return false;
    if (j.type == JointType::Spring) {
        // ばねは拘束ではないので反力の口が無い。ばね力を返す。
        if (auto s = std::dynamic_pointer_cast<ChLinkTSDA>(j.link)) {
            force = std::fabs(s->GetForce());
            return true;
        }
        return false;
    }
    return linkReaction(j.link.get(), force, torque, 0);
}

bool Joints::broken(std::size_t joint) const {
    return joint < joints_.size() && joints_[joint].broken;
}

void Joints::setEnabled(std::size_t joint, bool enabled) {
    if (joint >= joints_.size()) return;
    JointRec& j = joints_[joint];
    if (j.broken || j.disabled == !enabled) return;
    if (j.load) {
        LOGW("physics", "joint #%zu: a bushing cannot be disabled - ignored", joint);
        return;
    }
    // 破断と同じく系から外さずに無効化する（走行中の RemoveLink は Multicore を壊す）。
    bool ok = true;
    for (chrono::ChLinkBase* l : {j.link.get(), j.extra.get(), j.rampMotor.get()}) {
        if (!l) continue;
        ok = (enabled ? enableLink(l, 0) : disableLink(l, 0)) && ok;
    }
    if (!ok) {
        LOGW("physics", "joint #%zu: this Chrono has no SetDisabled - enabled ignored", joint);
        return;
    }
    j.disabled = !enabled;
    j.manual.lastForce = j.manual.lastTorque = 0.0;
}

bool Joints::enabled(std::size_t joint) const {
    return joint < joints_.size() && !joints_[joint].disabled;
}

std::vector<std::size_t> Joints::takeBroken() {
    std::vector<std::size_t> out;
    out.swap(brokenPending_);
    return out;
}

void Joints::logReactions() const {
    for (std::size_t j = 0; j < joints_.size(); ++j) {
        double f = 0.0, t = 0.0;
        const bool ok = reaction(j, f, t);
        LOGE("physics", "  joint #%zu type %d: reaction %s (force %.3g torque %.3g)%s",
             j, int(joints_[j].type),
             ok ? (std::isfinite(f + t) ? "finite" : "NaN") : "n/a", f, t,
             joints_[j].manual.kind != JointRec::Manual::Kind::None ? " [manual]" : "");
    }
}

void Joints::checkBreaks() {
    // 開始直後はソルバが収束途中で反力が跳ねる（Multicore で静止荷重 59 N の
    // 棒が 1 ステップ目に 325 N を返した）ので、最初の数ステップは見ない。
    constexpr int kWarmupSteps = 10;
    // 数えるのは暖機の間だけ（kWarmupSteps で止める = 長く走らせてもあふれない）。
    // N ステップ目の呼び出しで N になり、kWarmupSteps ステップ目から判定する。
    if (breakSteps_ < kWarmupSteps) ++breakSteps_;
    if (breakSteps_ < kWarmupSteps) return;
    for (std::size_t i = 0; i < joints_.size(); ++i) {
        JointRec& j = joints_[i];
        if (j.broken || j.disabled || j.breakForce <= 0.0 || j.load) continue;
        double force = 0.0, torque = 0.0;
        if (!reaction(i, force, torque)) continue;
        if (j.breakLateral) {
            // 軸に垂直な成分だけを見る。分けられるのは Chrono の拘束リンクの反力だけ
            // （手計算・柔らかい Fixed・ばね・荷重は全体の大きさのまま）。
            ChVector3d f;
            const bool plain = j.link && j.manual.kind == JointRec::Manual::Kind::None &&
                               !j.softWeld && j.type != JointType::Spring;
            if (plain && linkReactionWorld(j.link.get(), f, 0)) {
                const ChVector3d n = j.axisBody->GetRot().Rotate(j.axisLocal);
                force = (f - n * f.Dot(n)).Length();
            } else if (!j.lateralWarned) {
                j.lateralWarned = true;
                LOGW("physics", "joint #%zu: breakmode=lateral is not available for this joint "
                                "here - the whole reaction is compared", i);
            }
        }
        if (!std::isfinite(force) || force <= j.breakForce) continue;
        // 外すのではなく無効化する。走行中の RemoveLink + Setup は Multicore の
        // データマネージャを壊し、拘束の付いた物が全部 NaN になった。
        // 系からは次の removeAll（停止時）でまとめて外す。
        bool ok = true;
        if (j.link) ok = disableLink(j.link.get(), 0) && ok;
        if (j.extra) ok = disableLink(j.extra.get(), 0) && ok;
        if (!ok) {
            LOGW("physics", "joint #%zu: this Chrono has no SetDisabled - break ignored", i);
            j.breakForce = 0.0;  // 二度と試さない
            continue;
        }
        j.broken = true;
        brokenPending_.push_back(i);
        LOGI("physics", "joint #%zu broke (reaction %.1f N > %.1f N)", i, force,
             j.breakForce);
    }
}

void Joints::createContainer() {
#ifdef WIZ_HAVE_LOADS
    if (!system_.integratesLoads()) return;
    jointLoads_ = chrono_types::make_shared<ChLoadContainer>();
    system_.sys()->Add(jointLoads_);
#endif
}

void Joints::clear() {
    joints_.clear();
    brokenPending_.clear();
    jointLoads_.reset();
    breakSteps_ = 0;
}

}  // namespace physics
}  // namespace wizengine
