#include "nodebeam/NodeBeamSolver.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "core/Clamp.h"

namespace wizengine {
namespace nodebeam {

namespace {

constexpr double kMaxRate = 6000.0;
constexpr double kMaxSpeed = 300.0;  // m/s（これを超えたノードの速度は丸める = 発散の安全弁）

double approach(double cur, double target, double rate, double dt) {
    const double d = target - cur;
    const double m = rate * dt;
    return cur + (d > m ? m : (d < -m ? -m : d));
}
bool finite(const Vec3& v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

// 3x3 行列（列ベクトル 3 本）。姿勢の当てはめだけに使う。
struct Mat3 {
    Vec3 c[3];
};
Mat3 quatToMat(const Quat& q) {
    Mat3 m;
    m.c[0] = q.rotate(Vec3{1.0, 0.0, 0.0});
    m.c[1] = q.rotate(Vec3{0.0, 1.0, 0.0});
    m.c[2] = q.rotate(Vec3{0.0, 0.0, 1.0});
    return m;
}

// 舵の値（-1..1）で hydro の自然長を引く（rest = 舵 0、len = 舵 -1 / +1。0 なら rest）。
double hydroLength(const Beam& b, double rest, double s) {
    const double neg = b.steerLen[0] > 0.0 ? b.steerLen[0] : rest;
    const double pos = b.steerLen[1] > 0.0 ? b.steerLen[1] : rest;
    if (s >= 0.0) return rest + (pos - rest) * s;
    return rest + (rest - neg) * s;
}

}  // namespace

void Solver::init(const NodeBeamDesc& descIn, const Vec3& position, const Quat& rotation) {
    desc_ = descIn;
    clampNodeBeam(desc_);
    failed_ = false;
    diag_.clear();
    nodes_.clear();
    beams_.clear();
    nodes_.reserve(desc_.nodes.size());
    for (const Node& n : desc_.nodes) {
        NodeState s;
        s.x = position + rotation.rotate(n.pos);
        s.mass = n.mass;
        s.invMass = 1.0 / std::max(n.mass, 1e-6);
        s.friction = n.friction;
        s.radius = n.radius;
        s.collides = n.collides;
        nodes_.push_back(s);
    }
    beams_.reserve(desc_.beams.size());
    restLen_.clear();
    steerBeams_.clear();
    for (std::size_t i = 0; i < desc_.beams.size(); ++i) {
        const Beam& b = desc_.beams[i];
        const double dist = (desc_.nodes[std::size_t(b.b)].pos - desc_.nodes[std::size_t(b.a)].pos)
                                .length();
        const double rest = b.rest > 0.0 ? b.rest : std::max(dist, 1e-6);
        restLen_.push_back(rest);
        if (b.steer) steerBeams_.push_back(int(i));
        BeamState s;
        s.a = b.a;
        s.b = b.b;
        s.k = b.k;
        s.c = b.c;
        s.nominal = rest;
        s.deform = b.deform;
        s.strength = b.strength;
        s.kind = b.kind;
        s.role = b.role;
        s.lo = b.lo;
        s.hi = b.hi;
        beams_.push_back(s);
    }
    if (nodes_.empty()) {
        failed_ = true;
        diag_.emplace_back("the structure has no nodes");
        return;
    }

    // 安定な刻みの見積もり: 網の剛性と減衰の最大固有値（M⁻¹K と M⁻¹C の最大固有値 λk, λc）を
    // べき乗法で 3 次元のまま求め、半陰的オイラーの減衰振動子が安定な dt² λk + 2 dt λc ≤ 4 に
    // 余裕を持たせて 3 で刻みを決める。以前はノードごとの Gershgorin の上界（Σk の和）で
    // 見積もっていたが、実際の固有値の 1.5〜2 倍になり、刻みを必要以上に細かくしていた。
    auto maxEigen = [&](bool damping) {
        const std::size_t n = nodes_.size();
        std::vector<Vec3> x(n), y(n);
        // 初期値: ノードごとに違う向き（決まった擬似乱数）。
        for (std::size_t i = 0; i < n; ++i) {
            const double t = double(i) * 0.618033988749895;
            x[i] = Vec3{std::sin(t * 12.9898), std::cos(t * 78.233), std::sin(t * 37.719)};
        }
        double lambda = 0.0;
        for (int it = 0; it < 80; ++it) {
            for (Vec3& v : y) v = Vec3{};
            for (const BeamState& b : beams_) {
                if (b.kind == BeamKind::Bounded) continue;  // 普段は効かない
                const double kk = damping ? b.c : b.k;
                if (kk <= 0.0) continue;
                const NodeState& na = nodes_[std::size_t(b.a)];
                const NodeState& nb = nodes_[std::size_t(b.b)];
                const Vec3 u = (nb.x - na.x).normalized();
                const double f = kk * u.dot(x[std::size_t(b.b)] - x[std::size_t(b.a)]);
                y[std::size_t(b.a)] += u * f;
                y[std::size_t(b.b)] -= u * f;
            }
            // y = −M⁻¹ K x（符号は固有値の大きさに関係ない）
            double num = 0.0, den = 0.0;
            for (std::size_t i = 0; i < n; ++i) {
                y[i] = y[i] * (-nodes_[i].invMass);
                num += y[i].dot(y[i]) * nodes_[i].mass;
                den += x[i].dot(x[i]) * nodes_[i].mass;
            }
            if (den <= 0.0 || num <= 0.0) break;
            lambda = std::sqrt(num / den);
            const double norm = std::sqrt(num);
            for (std::size_t i = 0; i < n; ++i) x[i] = y[i] / norm;
        }
        return lambda;
    };
    const double lk = maxEigen(false), lc = maxEigen(true);
    double dtMin = 1.0;
    if (lk > 1e-12) {
        dtMin = (-2.0 * lc + std::sqrt(4.0 * lc * lc + 12.0 * lk)) / (2.0 * lk);
    } else if (lc > 1e-12) {
        dtMin = 1.5 / lc;
    }
    stableRate_ = 1.0 / dtMin;
    rate_ = desc_.rate;
    if (stableRate_ > rate_) {
        rate_ = int(std::min(kMaxRate, std::ceil(stableRate_ / 100.0) * 100.0));
        char buf[160];
        std::snprintf(buf, sizeof buf,
                      "integration rate raised to %d Hz (the stiffest mode needs %.0f Hz)",
                      rate_, stableRate_);
        diag_.emplace_back(buf);
        if (stableRate_ > kMaxRate) {
            diag_.emplace_back("the beams are too stiff for 6000 Hz - lower stiffness or raise "
                               "node masses, or the structure may explode");
        }
    }

    // 姿勢の当てはめ: 構造のノード（車輪以外）の静止位置（重心からの差）。
    bodyNodes_ = frameNodes(desc_);
    restCentroid_ = Vec3{};
    bodyMass_ = 0.0;
    for (int id : bodyNodes_) {
        const Node& n = desc_.nodes[std::size_t(id)];
        restCentroid_ += n.pos * n.mass;
        bodyMass_ += n.mass;
    }
    restCentroid_ = restCentroid_ / std::max(bodyMass_, 1e-9);
    restBody_.clear();
    for (int id : bodyNodes_) {
        restBody_.push_back(desc_.nodes[std::size_t(id)].pos - restCentroid_);
    }
    frameRot_ = rotation;
    framePos_ = position;
    bodyVel_ = Vec3{};

    // 車輪ごとの付け根（arm。外れたかの判定）と、ばね・バンプストップ（付け根が全部切れたら
    // 一緒に切る = 車輪が外れる。残すと車輪がばねで構造につながれたまま引きずられる）。
    // どの車輪のものかは、両端のどちらかが車輪の部品（Node::wheel）であることで決まる。
    const std::size_t W = desc_.wheels.size();
    armBeamsOfWheel_.assign(W, {});
    springBeamsOfWheel_.assign(W, {});
    wheelDetached_.assign(W, false);
    for (std::size_t i = 0; i < beams_.size(); ++i) {
        const BeamRole role = beams_[i].role;
        if (role != BeamRole::Arm && role != BeamRole::Spring && role != BeamRole::Bump) continue;
        int wheel = desc_.nodes[std::size_t(beams_[i].a)].wheel;
        if (wheel < 0) wheel = desc_.nodes[std::size_t(beams_[i].b)].wheel;
        if (wheel < 0) continue;
        (role == BeamRole::Arm ? armBeamsOfWheel_ : springBeamsOfWheel_)[std::size_t(wheel)]
            .push_back(int(i));
    }

    // 車輪の向き（ハブの外側が左か右か）と慣性の初期値。
    wheelSide_.assign(W, -1);
    wheelInertia_.assign(W, 1.0);
    int axleCount = 1;
    for (std::size_t w = 0; w < W; ++w) {
        const Wheel& wh = desc_.wheels[w];
        const Vec3 hi = desc_.nodes[std::size_t(wh.hubIn)].pos;
        const Vec3 ho = desc_.nodes[std::size_t(wh.hubOut)].pos;
        wheelSide_[w] = ho.x > hi.x ? 1 : -1;
        const Vec3 axis = (ho - hi).normalized();
        double I = 0.0;
        for (int id : wh.tread) {
            Vec3 r = desc_.nodes[std::size_t(id)].pos - hi;
            r -= axis * r.dot(axis);
            I += desc_.nodes[std::size_t(id)].mass * r.dot(r);
        }
        wheelInertia_[w] = std::max(I, 0.05);
        axleCount = std::max(axleCount, wh.axle + 1);
    }

    // 駆動系: vehicle::Powertrain の設計図を組む（軸の前後の位置 = その軸の車輪のハブの
    // 平均。前 = -Z なので z の符号を返す）。
    hasPowertrain_ = desc_.powertrain.enabled && W > 0;
    if (hasPowertrain_) {
        const Powertrain& pt = desc_.powertrain;
        vehicle::VehicleDesc vd = vehicle::defaultVehicleDesc();
        vd.axles.resize(std::size_t(axleCount));
        for (int a = 0; a < axleCount; ++a) {
            double z = 0.0;
            int count = 0;
            bool driven = false;
            for (const Wheel& wh : desc_.wheels) {
                if (wh.axle != a) continue;
                z += desc_.nodes[std::size_t(wh.hubIn)].pos.z;
                ++count;
                driven = driven || wh.driven;
            }
            vd.axles[std::size_t(a)].z = count > 0 ? -z / count : 0.0;
            vd.axles[std::size_t(a)].driven = driven;
            const std::string diff =
                std::size_t(a) < pt.diffs.size() ? pt.diffs[std::size_t(a)] : "open";
            vd.axles[std::size_t(a)].diff.kind =
                vehicle::diffKindFromName(diff, vehicle::DiffKind::Open);
        }
        vd.center.bias = pt.centerBias;
        vd.engine.maxTorque = pt.torque;
        vd.engine.maxRpm = pt.maxRpm;
        vd.gearbox.finalDrive = pt.finalDrive;
        vd.gearbox.shiftUpRpm = std::min(vd.gearbox.shiftUpRpm, pt.maxRpm - 400.0);
        std::vector<vehicle::WheelSpec> specs;
        for (std::size_t w = 0; w < W; ++w) {
            const Wheel& wh = desc_.wheels[w];
            vehicle::WheelSpec s;
            s.axle = wh.axle;
            s.side = wheelSide_[w];
            s.inertia = wheelInertia_[w];
            s.driven = wh.driven;
            specs.push_back(s);
        }
        powertrain_.configure(vd, specs);
    }
    wheelOmega_.assign(W, 0.0);
    wheelAngle_.assign(W, 0.0);
    wheelLockAngle_.assign(W, 0.0);
    wheelLocked_.assign(W, false);
    driveTorque_.assign(W, 0.0);
    throttle_ = brake_ = steer_ = handbrake_ = 0.0;
    reactions_.clear();
    telemetry_ = Telemetry{};
    fitFrame();
    updateTelemetry();
}

void Solver::addReaction(int tag, const Vec3& point, const Vec3& impulse) {
    for (Reaction& r : reactions_) {
        if (r.tag != tag) continue;
        r.impulse += impulse;
        r.moment += point.cross(impulse);
        return;
    }
    Reaction r;
    r.tag = tag;
    r.impulse = impulse;
    r.moment = point.cross(impulse);
    reactions_.push_back(r);
}

void Solver::step(double dt, const Vec3& gravity, const std::vector<Collider>& colliders,
                  const TerrainQuery& terrain, double airDensity, const Vec3& wind) {
    if (!ready() || failed_ || !(dt > 0.0)) return;
    reactions_.clear();

    // 入力のなまし（ペダル 6/s、舵 3.5/s）と速度感応の舵（18 m/s で半分）。
    throttle_ = approach(throttle_, clamp01(input_.throttle), 6.0, dt);
    brake_ = approach(brake_, clamp01(input_.brake), 6.0, dt);
    handbrake_ = approach(handbrake_, clamp01(input_.handbrake), 8.0, dt);
    const double v = std::fabs(telemetry_.speed);
    const double vs = desc_.steering.speed;
    const double steerLimit = vs > 0.0 ? 1.0 / (1.0 + (v / vs) * (v / vs)) : 1.0;
    const double steerIn = std::max(-1.0, std::min(1.0, input_.steer)) * steerLimit;
    steer_ = approach(steer_, steerIn, desc_.steering.rate, dt);

    // 変速の判断（物理 1 ステップに 1 回）。
    double driveOmega = 0.0;
    int drivenCount = 0;
    for (std::size_t w = 0; w < desc_.wheels.size(); ++w) {
        if (!desc_.wheels[w].driven) continue;
        driveOmega += wheelOmega_[w];
        ++drivenCount;
    }
    if (drivenCount > 0) driveOmega /= drivenCount;
    if (hasPowertrain_) {
        powertrain_.updateShifting(dt, telemetry_.speed, throttle_, brake_, driveOmega);
    }

    // 舵: hydro の自然長。
    for (int bi : steerBeams_) {
        beams_[std::size_t(bi)].nominal =
            hydroLength(desc_.beams[std::size_t(bi)], restLen_[std::size_t(bi)], steer_);
    }

    int n = int(std::ceil(dt * double(rate_) - 1e-9));
    if (n < 1) n = 1;
    const double h = dt / double(n);
    live_ = colliders;
    for (int i = 0; i < n && !failed_; ++i) {
        substep(h, gravity, live_, terrain, airDensity, wind);
        // 動く形を、受けた力積を足した速度で進める（並進だけ。回転は Chrono に任せる）。
        for (Collider& c : live_) {
            if (c.mass > 0.0) c.center += c.velocity * h;
        }
    }
    fitFrame();
    updateTelemetry();
}

void Solver::substep(double h, const Vec3& gravity, std::vector<Collider>& colliders,
                     const TerrainQuery& terrain, double airDensity, const Vec3& wind) {
    // ---- 1. 力 ------------------------------------------------------------------
    for (NodeState& n : nodes_) n.f = gravity * n.mass;

    for (BeamState& b : beams_) {
        if (b.broken) continue;
        NodeState& na = nodes_[std::size_t(b.a)];
        NodeState& nb = nodes_[std::size_t(b.b)];
        const Vec3 d = nb.x - na.x;
        const double L = d.length();
        if (L < 1e-9) continue;
        const Vec3 u = d / L;
        const double vrel = (nb.v - na.v).dot(u);
        const double rest = b.nominal * b.scale;
        double f = 0.0;
        if (b.kind == BeamKind::Bounded) {
            if (L < b.lo) {
                f = b.k * (L - b.lo) + b.c * std::min(vrel, 0.0);
            } else if (L > b.hi) {
                f = b.k * (L - b.hi) + b.c * std::max(vrel, 0.0);
            }
        } else {
            f = b.k * (L - rest) + b.c * vrel;
            // 塑性: ひずみが deform を超えた分だけ自然長を動かす（へこみが残る）。
            if (b.deform > 0.0) {
                const double e = (L - rest) / rest;
                double newRest = rest;
                if (e > b.deform) newRest = L / (1.0 + b.deform);
                else if (e < -b.deform) newRest = L / (1.0 - b.deform);
                if (newRest != rest) {
                    b.scale = std::max(0.25, std::min(3.0, newRest / b.nominal));
                }
            }
            // 破断: 設計の自然長から strength を超えて伸びたら切れる。
            if (b.strength > 0.0 && L > b.nominal * (1.0 + b.strength)) {
                b.broken = true;
                continue;
            }
        }
        const Vec3 F = u * f;
        na.f += F;
        nb.f -= F;
    }

    // 空気抵抗（車体のノードへ等しい加速度で）。
    if (airDensity > 0.0 && desc_.dragArea > 0.0) {
        const Vec3 rel = bodyVel_ - wind;
        const double s = rel.length();
        if (s > 0.1) {
            const Vec3 accel = rel * (-0.5 * airDensity * desc_.dragArea * s / bodyMass_);
            for (int id : bodyNodes_) {
                NodeState& nd = nodes_[std::size_t(id)];
                nd.f += accel * nd.mass;
            }
        }
    }

    // 最後のアームが切れた車輪は、ばねとバンプストップも切って外す。
    for (std::size_t w = 0; w < armBeamsOfWheel_.size(); ++w) {
        if (wheelDetached_[w] || armBeamsOfWheel_[w].empty()) continue;
        bool attached = false;
        for (int bi : armBeamsOfWheel_[w]) attached = attached || !beams_[std::size_t(bi)].broken;
        if (attached) continue;
        for (int bi : springBeamsOfWheel_[w]) beams_[std::size_t(bi)].broken = true;
        wheelDetached_[w] = true;
    }

    applyWheelTorques(h);

    // ---- 2. 積分と接触 ------------------------------------------------------------
    // 速度 → 接触（速度の段階、collide の注記）→ 位置の順。
    for (NodeState& nd : nodes_) {
        nd.v += nd.f * (h * nd.invMass);
        const double s2 = nd.v.dot(nd.v);
        if (s2 > kMaxSpeed * kMaxSpeed) nd.v = nd.v * (kMaxSpeed / std::sqrt(s2));
        if (nd.collides) collide(nd, colliders, terrain, h);
        nd.x += nd.v * h;
    }

    // 壊れた積分は止める（component が作り直す）。
    const NodeState& probe = nodes_[std::size_t(bodyNodes_.empty() ? 0 : bodyNodes_[0])];
    if (!finite(probe.x) || !finite(probe.v)) {
        failed_ = true;
        diag_.emplace_back("integration failed (NaN) - the structure will be rebuilt");
    }
}

void Solver::applyWheelTorques(double h) {
    const std::size_t W = desc_.wheels.size();
    // 角速度（前へ転がる向きが +）: トレッドの速度のハブ軸まわりの成分。
    for (std::size_t w = 0; w < W; ++w) {
        const Wheel& wh = desc_.wheels[w];
        const NodeState& hi = nodes_[std::size_t(wh.hubIn)];
        const NodeState& ho = nodes_[std::size_t(wh.hubOut)];
        const Vec3 axis = ((hi.x - ho.x) * double(wheelSide_[w])).normalized();  // 車の左向き
        const Vec3 c = (hi.x + ho.x) * 0.5;
        const Vec3 vc = (hi.v + ho.v) * 0.5;
        double num = 0.0, I = 0.0;
        for (int id : wh.tread) {
            const NodeState& t = nodes_[std::size_t(id)];
            Vec3 r = t.x - c;
            r -= axis * r.dot(axis);
            num += t.mass * r.cross(t.v - vc).dot(axis);
            I += t.mass * r.dot(r);
        }
        wheelOmega_[w] = I > 1e-9 ? num / I : 0.0;
        wheelInertia_[w] = std::max(I, 1e-3);
    }

    double brakeIn = brake_;
    if (hasPowertrain_) {
        powertrain_.tick(h, wheelOmega_, driveTorque_);
        brakeIn = powertrain_.brake();  // リバース中はペダルの役割が入れ替わる
    }

    Vec3 reactionTorque;  // 車体へ返す反トルクの合計
    for (std::size_t w = 0; w < W; ++w) {
        const Wheel& wh = desc_.wheels[w];
        NodeState& hi = nodes_[std::size_t(wh.hubIn)];
        NodeState& ho = nodes_[std::size_t(wh.hubOut)];
        const Vec3 axis = ((hi.x - ho.x) * double(wheelSide_[w])).normalized();
        const Vec3 c = (hi.x + ho.x) * 0.5;
        const double I = wheelInertia_[w];
        const double drive = hasPowertrain_ && wh.driven ? driveTorque_[w] : 0.0;
        // 制動: 止められるなら止める（クーロン的。符号を反転させない）。
        // 「この刻みで ω を 0 にするトルク」だけだと粘性のブレーキ（係数 I / h）に
        // なって、坂で止めた車が ω = T h / I の速さで転がり続ける。そこで止まりかけたら
        // 車輪の回転角（ハブに対する ω の積分）を覚えて、そこへ戻すばね（静止摩擦の
        // 代わり）を足す。容量を超えたら滑っている = 覚えた角度を捨てる。
        const double brakeMax = brakeIn * wh.brake + handbrake_ * wh.handbrake;
        const double bearing = -wheelOmega_[w] * 0.4;  // 軸受の粘性
        wheelAngle_[w] += wheelOmega_[w] * h;
        double brakeT = 0.0;
        if (brakeMax > 0.0) {
            if (!wheelLocked_[w] && std::fabs(wheelOmega_[w]) < 1.0) {
                wheelLocked_[w] = true;
                wheelLockAngle_[w] = wheelAngle_[w];
            }
            double want = -(wheelOmega_[w] * I / h * 0.5 + drive + bearing);
            if (wheelLocked_[w]) {
                const double kLock = I * 3.0e4;  // 固有角振動数 ≈ 170 rad/s
                want -= kLock * (wheelAngle_[w] - wheelLockAngle_[w]);
            }
            if (std::fabs(want) > brakeMax) wheelLocked_[w] = false;  // 滑っている
            brakeT = std::max(-brakeMax, std::min(brakeMax, want));
        } else {
            wheelLocked_[w] = false;
        }
        const double T = drive + brakeT + bearing;
        if (std::fabs(T) < 1e-9) continue;
        for (int id : wh.tread) {
            NodeState& t = nodes_[std::size_t(id)];
            Vec3 r = t.x - c;
            r -= axis * r.dot(axis);
            t.f += axis.cross(r) * (T * t.mass / I);
        }
        // 反トルク −T axis は構造全体へ（下でまとめて配る）。付け根が切れて車輪が外れて
        // いれば返さない（付け根の無い車輪 = 構造と一体なら返す）。
        bool attached = armBeamsOfWheel_[w].empty();
        for (int bi : armBeamsOfWheel_[w]) attached = attached || !beams_[std::size_t(bi)].broken;
        if (attached) reactionTorque += axis * (-T);
    }

    // 反トルクを車体のノードへ「剛体として回す力」で配る（f_i = m_i (τ × r_i) / I の形、
    // r_i は重心から、I は τ の軸まわりの慣性）。以前はサスの付け根 2 点に力の対で掛けて
    // いたが、1 輪あたり 5 kN 近い上下の力で付け根の床がたわみ、下のアームの向きがずれて
    // 駆動中に後輪のトーが 4° 近くずれた。
    const double tl = reactionTorque.length();
    if (tl < 1e-9) return;
    const Vec3 ax = reactionTorque / tl;
    Vec3 cg;
    double m = 0.0;
    for (int id : bodyNodes_) {
        const NodeState& nd = nodes_[std::size_t(id)];
        cg += nd.x * nd.mass;
        m += nd.mass;
    }
    if (m <= 0.0) return;
    cg = cg / m;
    double I = 0.0;
    for (int id : bodyNodes_) {
        const NodeState& nd = nodes_[std::size_t(id)];
        Vec3 r = nd.x - cg;
        r -= ax * r.dot(ax);
        I += nd.mass * r.dot(r);
    }
    if (I < 1e-9) return;
    for (int id : bodyNodes_) {
        NodeState& nd = nodes_[std::size_t(id)];
        Vec3 r = nd.x - cg;
        r -= ax * r.dot(ax);
        nd.f += ax.cross(r) * (tl * nd.mass / I);
    }
}

namespace {
// 形への点 p（半径 radius の球）のめり込み。めり込んでいれば true と深さ・外向きの法線・
// その点の表面の速度。t はステップの頭からの時間（動く形を速度で平行移動させて見る）。
bool penetration(const Collider& c, const Vec3& p, double radius, double t, double& depth,
                 Vec3& normal, Vec3& surfVel) {
    switch (c.type) {
        case Collider::Type::Plane: {
            depth = radius - (p - c.center).dot(c.normal);
            if (depth <= 0.0) return false;
            if (c.extent > 0.0) {
                const Vec3 local = c.rot.rotateBack(p - c.center);
                if (std::fabs(local.x) > c.extent || std::fabs(local.z) > c.extent) return false;
            }
            normal = c.normal;
            surfVel = c.velocity;
            return true;
        }
        case Collider::Type::Sphere: {
            const Vec3 center = c.center + c.velocity * t;
            const Vec3 d = p - center;
            const double L = d.length();
            depth = c.radius + radius - L;
            if (depth <= 0.0 || L < 1e-9) return false;
            normal = d / L;
            surfVel = c.velocity + c.angularVelocity.cross(p - center);
            return true;
        }
        case Collider::Type::Box: {
            const Vec3 center = c.center + c.velocity * t;
            const Vec3 lp = c.rot.rotateBack(p - center);
            const double hx = c.half.x + radius, hy = c.half.y + radius, hz = c.half.z + radius;
            if (std::fabs(lp.x) >= hx || std::fabs(lp.y) >= hy || std::fabs(lp.z) >= hz) {
                return false;
            }
            // 一番近い面から外へ。
            const double dx = hx - std::fabs(lp.x), dy = hy - std::fabs(lp.y),
                         dz = hz - std::fabs(lp.z);
            Vec3 ln;
            if (dx <= dy && dx <= dz) {
                ln = Vec3{lp.x < 0.0 ? -1.0 : 1.0, 0.0, 0.0};
                depth = dx;
            } else if (dy <= dz) {
                ln = Vec3{0.0, lp.y < 0.0 ? -1.0 : 1.0, 0.0};
                depth = dy;
            } else {
                ln = Vec3{0.0, 0.0, lp.z < 0.0 ? -1.0 : 1.0};
                depth = dz;
            }
            normal = c.rot.rotate(ln);
            surfVel = c.velocity + c.angularVelocity.cross(p - center);
            return true;
        }
    }
    return false;
}
}  // namespace

// 接触は速度の段階で解く（積分の後・位置を進める前）:
//   1. いまの位置でめり込んでいたら（前のサブステップの残り）、外へ戻る速度を足す。
//      戻す速さは 1 サブステップにめり込みの 20%、上限 2 m/s（Baumgarte 法）。位置を
//      その場で面の外へ押し出すと、押し出したぶんビームが縮んで跳ね返り、エネルギーが
//      増える（軽い箱を車速の 2.4 倍で弾き飛ばした）。
//   2. めり込んでいなければ、この速度で進んだ先（x + v h）がめり込む分だけ法線の速度を
//      止める（ちょうど面に触れるところで止まる）。
//   どちらも接線の速度を μ × 法線の速度の変化まで止める（速度レベルのクーロン摩擦）。
// 位置を先に進めてから速度を消すと、接線の変位（F_t h² / m）が毎サブステップ残って、
// 止まっているはずの車が坂をじわじわ滑る（creep）。速度を先に直せば残らない。
void Solver::collide(NodeState& n, std::vector<Collider>& colliders,
                     const TerrainQuery& terrain, double h) {
    // 形の位置はサブステップごとに進めてある（step の注記）ので、ここの時刻のずれは 0。
    const double tColl = 0.0;
    constexpr double kRecoverShare = 0.2;  // 1 サブステップで戻すめり込みの割合
    constexpr double kRecoverMax = 2.0;    // m/s
    auto handle = [&](const std::function<bool(const Vec3&, double&, Vec3&, Vec3&)>& pen,
                      double friction, int tag, Collider* body) {
        double depth = 0.0;
        Vec3 normal, surfVel;
        double targetVn = 0.0;  // 面に対する法線の速さの下限（+ = 離れる）
        if (pen(n.x, depth, normal, surfVel)) {
            targetVn = std::min(depth * kRecoverShare / h, kRecoverMax);
        } else {
            // 形も動いているので、相対速度で進めた先を見る（形の位置は止めたまま）。
            // 形の速度を見ないと、前のノードに押されて逃げていく箱にも「この先で
            // めり込む」と判断して、同じ力積をもう一度渡してしまう。
            const Vec3 shapeVel = body ? body->velocity : Vec3{};
            const Vec3 xp = n.x + (n.v - shapeVel) * h;
            if (!pen(xp, depth, normal, surfVel)) return;
            // 進んだ先のめり込み depth を消す = 今の法線の速さ + depth / h まで。
            targetVn = (n.v - surfVel).dot(normal) + depth / h;
        }
        const Vec3 rel = n.v - surfVel;
        const double vn = rel.dot(normal);
        if (vn >= targetVn) return;  // もう十分離れていく
        const double dvn = targetVn - vn;
        Vec3 vt = rel - normal * vn;
        const double vtLen = vt.length();
        const double mu = std::sqrt(std::max(0.0, n.friction * friction));
        const double maxDvt = mu * dvn;
        if (vtLen <= maxDvt) {
            vt = Vec3{};
        } else if (vtLen > 1e-12) {
            vt = vt * ((vtLen - maxDvt) / vtLen);
        }
        // 形を固定とみなしたときのノードの速度。動く形（質量あり）なら 2 体の換算
        // 質量で分け合う: ノードの変化を M / (m + M) 倍にし、残りは形が動いて受け持つ
        // （相対速度の変化は固定のときと同じ = 目標の法線速度と摩擦がそのまま効く）。
        // 分けないと、重いノード 1 個が軽い箱に自分の速さ以上の速度を与える。
        const Vec3 vFixed = surfVel + normal * targetVn + vt;
        double share = 1.0;
        if (body && body->mass > 0.0) share = body->mass / (body->mass + n.mass);
        const Vec3 dv = (vFixed - n.v) * share;
        const Vec3 impulse = dv * (-n.mass);  // 形が受ける力積
        if (tag >= 0) addReaction(tag, n.x, impulse);
        if (body && body->mass > 0.0) body->velocity += impulse / body->mass;
        n.v += dv;
    };
    for (Collider& c : colliders) {
        // 遠い形は飛ばす（箱と球だけ。面は常に見る）。
        if (c.type != Collider::Type::Plane) {
            const Vec3 center = c.center + c.velocity * tColl;
            const double reach = (c.type == Collider::Type::Box
                                      ? c.half.length()
                                      : c.radius) + n.radius + n.v.length() * h + 0.05;
            const Vec3 d = n.x - center;
            if (d.dot(d) > reach * reach) continue;
        }
        handle([&](const Vec3& p, double& depth, Vec3& normal, Vec3& sv) {
            return penetration(c, p, n.radius, tColl, depth, normal, sv);
        }, c.friction, c.tag, &c);
    }
    if (terrain) {
        handle([&](const Vec3& p, double& depth, Vec3& normal, Vec3& sv) {
            sv = Vec3{};
            const bool hit = terrain(p, depth, normal);
            if (!hit) return false;
            depth += n.radius;
            return depth > 0.0;
        }, 1.0, -1, nullptr);
    }
}

void Solver::fitFrame() {
    // 重心と速度。
    Vec3 c, vel;
    double m = 0.0;
    for (int id : bodyNodes_) {
        const NodeState& n = nodes_[std::size_t(id)];
        c += n.x * n.mass;
        vel += n.v * n.mass;
        m += n.mass;
    }
    if (m <= 0.0) return;
    c = c / m;
    vel = vel / m;
    // A = Σ m (x − c)(r)ᵀ の回転部分（Müller ほか「Detailed Rigid Body Simulation with
    // Extended Position Based Dynamics」の反復。前の回転から温めるので数回で収束）。
    Mat3 A;
    for (std::size_t i = 0; i < restBody_.size(); ++i) {
        const NodeState& n = nodes_[std::size_t(bodyNodes_[i])];
        const Vec3 p = (n.x - c) * n.mass;
        const Vec3& r = restBody_[i];
        A.c[0] += p * r.x;
        A.c[1] += p * r.y;
        A.c[2] += p * r.z;
    }
    Quat q = frameRot_;
    for (int it = 0; it < 20; ++it) {
        const Mat3 R = quatToMat(q);
        Vec3 omega = R.c[0].cross(A.c[0]) + R.c[1].cross(A.c[1]) + R.c[2].cross(A.c[2]);
        const double denom =
            std::fabs(R.c[0].dot(A.c[0]) + R.c[1].dot(A.c[1]) + R.c[2].dot(A.c[2])) + 1e-9;
        omega = omega / denom;
        const double w = omega.length();
        if (w < 1e-10) break;
        q = (Quat::fromAxisAngle(omega / w, w) * q).normalized();
    }
    if (std::isfinite(q.w) && std::isfinite(q.x) && std::isfinite(q.y) && std::isfinite(q.z)) {
        frameRot_ = q;
    }
    framePos_ = c - frameRot_.rotate(restCentroid_);
    bodyVel_ = vel;
}

void Solver::updateTelemetry() {
    Telemetry& t = telemetry_;
    const Vec3 fwd = frameRot_.rotate(Vec3{0.0, 0.0, -1.0});
    t.speed = bodyVel_.dot(fwd);
    if (hasPowertrain_) {
        t.rpm = powertrain_.engineRpm();
        t.gear = powertrain_.gear();
        t.clutch = powertrain_.clutchEngagement();
    }
    t.steer = steer_;
    t.wheelOmega = wheelOmega_;
    int broken = 0, deformed = 0, bodyBeams = 0, bodyDamaged = 0;
    for (const BeamState& b : beams_) {
        const bool plastic = std::fabs(b.scale - 1.0) > 0.02;
        if (b.broken) ++broken;
        else if (plastic) ++deformed;
        if (b.role == BeamRole::Body) {
            ++bodyBeams;
            if (b.broken || plastic) ++bodyDamaged;
        }
    }
    t.brokenBeams = broken;
    t.deformedBeams = deformed;
    t.damage = bodyBeams > 0 ? double(bodyDamaged) / double(bodyBeams) : 0.0;
    int attached = 0;
    for (const auto& arms : armBeamsOfWheel_) {
        bool any = arms.empty();
        for (int bi : arms) any = any || !beams_[std::size_t(bi)].broken;
        if (any) ++attached;
    }
    t.wheelsAttached = attached;
    t.wheels = int(desc_.wheels.size());
}

void Solver::positions(std::vector<float>& out) const {
    out.resize(nodes_.size() * 3);
    for (std::size_t i = 0; i < nodes_.size(); ++i) {
        out[i * 3 + 0] = float(nodes_[i].x.x);
        out[i * 3 + 1] = float(nodes_[i].x.y);
        out[i * 3 + 2] = float(nodes_[i].x.z);
    }
}

}  // namespace nodebeam
}  // namespace wizengine
