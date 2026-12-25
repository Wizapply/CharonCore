#include "vehicle/VehicleModel.h"

#include <algorithm>
#include <cmath>
#include <map>

namespace wizengine {
namespace vehicle {

namespace {
}

VehicleModel::VehicleModel(const VehicleDesc& descIn) : desc_(clampVehicle(descIn)) {
    // デフの単位（group）: 名前ごとに 1 つ、空の group は車輪 1 本で 1 つ。並びは車輪の順に
    // 初めて出てきた順。前向きの距離はその group の車輪の平均。
    std::vector<std::string> groupNames;
    std::vector<GroupSpec> groups;
    std::vector<int> groupCount;
    std::vector<WheelSpec> specs;
    for (const WheelDesc& wd : desc_.wheels) {
        int g = -1;
        if (!wd.group.empty()) {
            for (std::size_t k = 0; k < groupNames.size(); ++k) {
                if (groupNames[k] == wd.group) g = int(k);
            }
        }
        if (g < 0) {
            g = int(groups.size());
            groupNames.push_back(wd.group);
            GroupSpec gs;
            if (const DifferentialDesc* diff = desc_.powertrain.groupDiff(wd.group)) {
                if (!wd.group.empty()) gs.diff = *diff;
            }
            groups.push_back(gs);
            groupCount.push_back(0);
        }
        groups[std::size_t(g)].forward += wd.forward();
        ++groupCount[std::size_t(g)];
        Wheel w{WheelController(wd.tire, wd.suspension, Vec3{wd.x, wd.y, wd.z}), WheelSpec{},
                0.0, 0.0, 0.0, nullptr};
        w.spec.group = g;
        w.spec.inertia = wd.tire.inertia;
        w.spec.driven = wd.driven;
        if (wd.tire.soft) w.soft = std::make_unique<SoftTire>(wd.tire);
        specs.push_back(w.spec);
        wheels_.push_back(std::move(w));
    }
    for (std::size_t k = 0; k < groups.size(); ++k) {
        if (groupCount[k] > 0) groups[k].forward /= double(groupCount[k]);
    }
    for (const AntiRollDesc& b : desc_.antiRolls) {
        antiRolls_.emplace_back(desc_.wheelIndex(b.a), desc_.wheelIndex(b.b));
    }
    // ホイールベース = 舵を切る一番前の車輪から、舵を切らない一番後ろの車輪まで
    // （アッカーマン用）。
    bool hasRear = false, hasFront = false;
    double frontMost = 0.0;
    for (const WheelDesc& wd : desc_.wheels) {
        if (wd.steerDeg != 0.0) continue;
        if (!hasRear || wd.forward() < rearMost_) {
            rearMost_ = wd.forward();
            hasRear = true;
        }
    }
    for (const WheelDesc& wd : desc_.wheels) {
        if (wd.steerDeg == 0.0) continue;
        if (!hasFront || wd.forward() > frontMost) {
            frontMost = wd.forward();
            hasFront = true;
        }
    }
    wheelbase_ = (hasRear && hasFront) ? frontMost - rearMost_ : 0.0;
    bool anyDriven = false;
    for (const WheelDesc& wd : desc_.wheels) anyDriven = anyDriven || wd.driven;
    if (desc_.hasPowertrain && !anyDriven) {
        diagnostics_.push_back("there is a <powertrain> but no wheel has driven=\"true\" - "
                               "it cannot move under power");
    }
    if (desc_.hasPowertrain) powertrain_.configure(desc_.powertrain, specs, groups);
    telemetry_.wheels.resize(wheels_.size());
    reset();
}

void VehicleModel::reset() {
    powertrain_.reset();
    for (Wheel& w : wheels_) {
        w.controller.reset();
        w.omega = 0.0;
        w.brakeTorque = 0.0;
        w.driveTorque = 0.0;
        if (w.soft) w.soft->reset();
    }
    target_ = VehicleInput{};
    smoothed_ = VehicleInput{};
    speed_ = 0.0;
    tcsCut_ = 0.0;
    forces_.clear();
    telemetry_ = VehicleTelemetry{};
    telemetry_.wheels.resize(wheels_.size());
}

double VehicleModel::wheelSteer(const WheelDesc& wheel) const {
    if (wheel.steerDeg == 0.0) return 0.0;
    // 速度感応: 速いほど最大舵角を絞る（キーボードのフル舵で前輪が飽和
    // しないように）。
    double limit = 1.0;
    if (desc_.steering.speedRef > 0.0) {
        const double r = std::fabs(speed_) / desc_.steering.speedRef;
        limit = 1.0 / (1.0 + r * r);
    }
    const double center = degToRad(wheel.steerDeg) * smoothed_.steer * limit;
    if (std::fabs(center) < 1e-6 || wheel.ackermann <= 0.0 || wheelbase_ < 0.1) {
        return center;
    }
    // 旋回中心までの距離 R から、この車輪の幾何学的な角度を出し、ackermann で
    // 平行舵とのあいだを混ぜる。旋回中心は舵を切らない一番後ろの車輪の横の線の上
    // （+ = 左旋回なので、左 = -X の車輪が内側 = R から x を引く）。
    const double mag = std::fabs(center);
    const double radius = wheelbase_ / std::tan(mag);
    const double reach = wheel.forward() - rearMost_;
    const double geom = std::atan(reach / std::max(radius + signd(center) * wheel.x, 0.05));
    const double blended = mag + wheel.ackermann * (geom - mag);
    return signd(center) * blended;
}

const std::vector<ForceAtPoint>& VehicleModel::step(const ChassisState& chassis,
                                                    double dt,
                                                    const GroundQuery& ground) {
    forces_.clear();
    if (dt <= 0.0 || wheels_.empty()) return forces_;

    // ---- 1. 入力の追従 -----------------------------------------------------
    auto follow = [dt](double& v, double t, double rate) {
        t = clampd(t, -1.0, 1.0);
        v += clampd(t - v, -rate * dt, rate * dt);
    };
    const PowertrainDesc& pt = desc_.powertrain;
    follow(smoothed_.throttle, clampd(target_.throttle, 0.0, 1.0), pt.pedalRate);
    follow(smoothed_.brake, clampd(target_.brake, 0.0, 1.0), pt.pedalRate);
    follow(smoothed_.handbrake, clampd(target_.handbrake, 0.0, 1.0), pt.pedalRate);
    follow(smoothed_.steer, target_.steer, desc_.steering.rate);

    // ---- 2. 変速と方向 -----------------------------------------------------
    const Vec3 forwardW = chassis.rotation.rotate(Vec3{0.0, 0.0, -1.0});
    const double speed = chassis.velocity.dot(forwardW);
    speed_ = speed;
    double driveOmega = 0.0;
    double driveSlip = 0.0;  // 駆動輪の最大スリップ比（前ステップの値）
    int driven = 0;
    for (const Wheel& w : wheels_) {
        if (!w.spec.driven) continue;
        driveOmega += w.omega;
        driveSlip = std::max(driveSlip, std::fabs(w.controller.telemetry().slipRatio));
        ++driven;
    }
    if (driven > 0) driveOmega /= driven;

    // トラクションコントロール: 駆動輪が空転し始めたらスロットルを絞る。
    // 絞る側は速く、戻す側はゆっくり（ばたつかせない）。
    double throttleIn = smoothed_.throttle;
    if (desc_.hasPowertrain && pt.tractionControl > 0.0) {
        const double over = (driveSlip - pt.tractionControl) / pt.tractionControl;
        const double target = clampd(over, 0.0, 0.9);
        const double rate = target > tcsCut_ ? 20.0 : 4.0;
        tcsCut_ += clampd(target - tcsCut_, -rate * dt, rate * dt);
        throttleIn *= 1.0 - tcsCut_;
    }
    // 駆動系が無ければペダルはそのまま（ブレーキだけが効く）。
    double brakePedal = smoothed_.brake;
    if (desc_.hasPowertrain) {
        powertrain_.updateShifting(dt, speed, throttleIn, smoothed_.brake, driveOmega);
        brakePedal = powertrain_.brake();
    }

    // ---- 3. 接地とサス -----------------------------------------------------
    const double massShare = chassis.mass / double(wheels_.size());
    for (std::size_t i = 0; i < wheels_.size(); ++i) {
        Wheel& w = wheels_[i];
        const WheelDesc& wd = desc_.wheels[i];
        w.controller.updateContact(chassis, wheelSteer(wd), ground, massShare, dt);
        w.brakeTorque = wd.brakeTorque * brakePedal + wd.handbrakeTorque * smoothed_.handbrake;
    }
    // アンチロールバー: 2 本の縮み差に比例した荷重を、縮んだ側に足し、伸びた
    // 側から引く。2 本がそろって接地しているときだけ。
    for (std::size_t k = 0; k < antiRolls_.size(); ++k) {
        Wheel& left = wheels_[std::size_t(antiRolls_[k].first)];
        Wheel& right = wheels_[std::size_t(antiRolls_[k].second)];
        if (!left.controller.grounded() || !right.controller.grounded()) continue;
        const double d = left.controller.compression() - right.controller.compression();
        const double f = desc_.antiRolls[k].stiffness * d;
        left.controller.addLoad(f);
        right.controller.addLoad(-f);
    }

    // ---- 4. パワートレインの反復 ------------------------------------------
    const int ticks = std::max(pt.ticks, 1);
    const double tickDt = dt / ticks;
    scratchOmega_.resize(wheels_.size());
    for (int t = 0; t < ticks; ++t) {
        for (std::size_t i = 0; i < wheels_.size(); ++i) {
            scratchOmega_[i] = wheels_[i].omega;
        }
        if (desc_.hasPowertrain) {
            powertrain_.tick(tickDt, scratchOmega_, scratchTorque_);
        } else {
            scratchTorque_.assign(wheels_.size(), 0.0);
        }
        for (std::size_t i = 0; i < wheels_.size(); ++i) {
            Wheel& w = wheels_[i];
            w.driveTorque = scratchTorque_[i];
            const double net = w.driveTorque - w.controller.reactionTorque();
            w.omega += tickDt * net / w.spec.inertia;
            // ブレーキと転がり抵抗はクーロン的: このティックで止められる
            // なら止める（符号が反転してばたつくのを防ぐ）。
            const double resist = w.brakeTorque + w.controller.rollingTorque();
            const double dw = resist * tickDt / w.spec.inertia;
            if (std::fabs(w.omega) <= dw) {
                w.omega = 0.0;
            } else {
                w.omega -= signd(w.omega) * dw;
            }
            w.controller.tick(w.omega, tickDt);
            w.controller.addSpin(w.omega * tickDt);
        }
    }

    // ---- 5. 車体へ掛ける力 -------------------------------------------------
    for (Wheel& w : wheels_) {
        w.controller.finishStep(ticks);
        // ソフトタイヤの見た目: 車輪の姿勢と接地面で変形メッシュを 1 ステップ
        // 進める（力は返さない）。接地していなければ丸に戻っていく。
        if (w.soft) {
            w.soft->step(w.controller.wheelCenter(),
                         wheelRotation(chassis.rotation, w.controller),
                         w.controller.grounded(), w.controller.contactPoint(),
                         w.controller.contactNormal(), dt);
        }
        if (!w.controller.grounded()) continue;
        forces_.push_back({w.controller.suspensionForce(), w.controller.suspensionPoint()});
        forces_.push_back({w.controller.tireForce(), w.controller.contactPoint()});
    }

    // ---- 6. 空気抵抗 -------------------------------------------------------
    // 風に対する相対速度 u で 0.5 ρ CdA |u| u（ρ と風はシーンの <option>。setAir）。
    const Vec3 u = chassis.velocity - wind_;
    const double v = u.length();
    if (desc_.hasPowertrain && pt.dragArea > 0.0 && airDensity_ > 0.0 && v > 1e-3) {
        const Vec3 drag = u * (-0.5 * airDensity_ * pt.dragArea * v);
        forces_.push_back({drag, chassis.position});
    }

    // ---- 計測値 -------------------------------------------------------------
    if (desc_.hasPowertrain) {
        telemetry_.rpm = powertrain_.engineRpm();
        telemetry_.gear = powertrain_.gear();
        telemetry_.shifting = powertrain_.shifting();
        telemetry_.clutch = powertrain_.clutchEngagement();
        telemetry_.engineTorque = powertrain_.engineTorque();
    }
    telemetry_.speed = speed;
    for (std::size_t i = 0; i < wheels_.size(); ++i) {
        telemetry_.wheels[i] = wheels_[i].controller.telemetry();
    }
    return forces_;
}

std::vector<WheelLocalPose> VehicleModel::wheelLocalPoses() const {
    std::vector<WheelLocalPose> out;
    wheelLocalPoses(out);
    return out;
}

void VehicleModel::wheelLocalPoses(std::vector<WheelLocalPose>& out) const {
    out.clear();
    out.reserve(wheels_.size());
    for (std::size_t i = 0; i < wheels_.size(); ++i) {
        const Wheel& w = wheels_[i];
        const WheelDesc& wd = desc_.wheels[i];
        WheelLocalPose p;
        p.attach = w.controller.localAttach();
        p.drop = wd.suspension.restLength - w.controller.compression();
        p.steerRad = w.controller.steerRad();
        p.spinAngle = w.controller.spinAngle();
        p.radius = wd.tire.radius;
        p.width = wd.tire.width;
        p.deflection = w.controller.deflection();
        if (w.soft) {
            auto mesh = std::make_shared<std::vector<float>>();
            w.soft->particlesAsFloats(*mesh);
            p.softMesh = mesh;
            p.softRadius = w.soft->radius();
        }
        out.push_back(p);
    }
}

Quat VehicleModel::wheelRotation(const Quat& chassis, const WheelController& w) {
    // 舵（車体の上向きまわり）× 回転（車軸まわり。前へ転がる = -X まわりの正）。
    const Quat steer = Quat::fromAxisAngle(Vec3{0.0, 1.0, 0.0}, w.steerRad());
    const Quat spin = Quat::fromAxisAngle(Vec3{-1.0, 0.0, 0.0}, w.spinAngle());
    return (chassis * steer * spin).normalized();
}

std::vector<WheelLocalPose> VehicleModel::designWheelPoses(const VehicleDesc& descIn,
                                                           double chassisMass) {
    const VehicleDesc desc = clampVehicle(descIn);
    std::vector<WheelLocalPose> out;
    const double wheels = double(desc.wheels.size());
    for (const WheelDesc& wd : desc.wheels) {
        const double sag = wheels > 0.0
            ? clampd(chassisMass * 9.81 / (wheels * wd.suspension.stiffness), 0.0,
                     wd.suspension.travel)
            : 0.0;
        WheelLocalPose p;
        p.attach = Vec3{wd.x, wd.y, wd.z};
        p.drop = wd.suspension.restLength - sag;
        p.radius = wd.tire.radius;
        p.width = wd.tire.width;
        // ソフトタイヤの静的な潰れ（見た目の目安。メッシュは null =
        // 描画側が静止形状を組む）。
        if (wd.tire.soft && wheels > 0.0) {
            p.deflection = clampd(chassisMass * 9.81 / (wheels * wd.tire.stiffness), 0.0,
                                  0.25 * wd.tire.radius);
            p.softRadius = SoftTire::particleRadius(wd.tire);
        }
        out.push_back(p);
    }
    return out;
}

std::vector<WheelPose> VehicleModel::wheelPoses(const ChassisState& chassis) const {
    std::vector<WheelPose> out;
    out.reserve(wheels_.size());
    for (std::size_t i = 0; i < wheels_.size(); ++i) {
        const Wheel& w = wheels_[i];
        WheelPose p;
        p.radius = w.controller.radius();
        p.width = desc_.wheels[i].tire.width;
        p.center = w.controller.wheelCenter();
        p.rotation = wheelRotation(chassis.rotation, w.controller);
        out.push_back(p);
    }
    return out;
}

}  // namespace vehicle
}  // namespace wizengine
