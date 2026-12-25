#include "physics/ClothSim.h"

#include <algorithm>
#include <cmath>
#include <exception>

#if __has_include(<chrono/fea/ChElementShellBST.h>) && \
    __has_include(<chrono/fea/ChMaterialShellKirchhoff.h>) && \
    __has_include(<chrono/solver/ChDirectSolverLS.h>)
#define WIZ_CLOTH_FEA 1
#include <chrono/fea/ChElementShellBST.h>
#include <chrono/fea/ChMaterialShellKirchhoff.h>
#include <chrono/fea/ChMesh.h>
#include <chrono/fea/ChNodeFEAxyz.h>
#include <chrono/physics/ChSystemSMC.h>
#include <chrono/solver/ChDirectSolverLS.h>
#include <chrono/timestepper/ChTimestepper.h>
#endif

namespace wizengine {
namespace physics {

namespace {

// 布を伝わる波（速さ √(伸びの剛性 / 面密度)）が 1 刻みに進んでよい格子の数。単体の
// ベンチマークでは 18 まで安定・22 で暴れたので、その半分ほどに抑える。
constexpr double kMaxCourant = 10.0;
// 圧縮で不安定にならない刻みの係数: 刻み ≤ 係数 × 格子の間隔 ÷ √(揺れの加速度 × 布の広がり)。
// 布は圧縮されると幾何剛性が負になり、線形化した陰解法の行列（M + h² K）が正定値でなく
// なる。負の剛性は圧縮の力（面密度 × 加速度 × 広がり）に、慣性の項は 面密度 × 間隔² ÷ h² に
// 比例するので、面密度と伸びの剛性によらずこの形になる。地震波形（最大 8.5 m/s²）で
// 係数 0.22 は安定・0.44 は節点が 100 m/s で暴れたので、0.2 にしてある。
constexpr double kCompression = 0.2;
// 静かなときの刻みを決める、揺れの加速度の下限 (m/s²)。
constexpr double kMinDisturbance = 1.0;
// 1 回の step を分ける上限（これ以上は重くなるだけなので、足りないぶんは壊れたら戻す）。
constexpr int kMaxSubsteps = 8;
// 節点の速さの上限 (m/s)。これを超えるのは不安定の始まりなので、育つ前に頭打ちにする。
constexpr double kMaxNodeSpeed = 12.0;
// ポアソン比（布の織り目は等方ではないが、見た目の用途なので 1 つの値）。
constexpr double kPoisson = 0.3;
// 空気抵抗の係数（面積あたり）: 面に垂直な速度の 2 乗（½ ρ Cd、ρ 1.2・Cd 1.2）、面に沿った
// 速度の 2 乗（表面の摩擦ぶん）、遅い動きを止める線形の項。
constexpr double kDragNormal = 0.72;
constexpr double kDragTangent = 0.07;
constexpr double kDragLinear = 0.05;

}  // namespace

#if WIZ_CLOTH_FEA

using chrono::ChVector3d;

struct ClothSim::Impl {
    ClothSpec spec;
    std::string error;
    bool ok = false;
    std::unique_ptr<chrono::ChSystemSMC> sys;
    std::vector<std::shared_ptr<chrono::fea::ChNodeFEAxyz>> nodes;
    std::vector<char> pinned;
    std::vector<Vec3d> out;
    std::vector<ChVector3d> normals;  // 空気抵抗に使う節点の法線（作業用）
    double nodeArea = 0.0;            // 節点 1 つが受け持つ面積
    double reach = 1.0;               // これより遠くへ行った節点があれば壊れたと見なす

    int id(int ix, int iy) const { return iy * (spec.nx + 1) + ix; }

    void build() {
        namespace fea = chrono::fea;
        const int nx = spec.nx, ny = spec.ny;
        sys = std::make_unique<chrono::ChSystemSMC>();
        // 要素のループは 1 スレッド（布ごとにワーカースレッドで並行に回すので、中でさらに
        // OpenMP の組を作らない）。Eigen のスレッド数はプロセス全体の設定なので、主の物理が
        // 入れた値をそのまま渡す（ここで 1 にすると主の系の値まで変わる）。
        sys->SetNumThreads(1, 1, std::max(1, Eigen::nbThreads()));
        sys->SetGravitationalAcceleration(ChVector3d(0, -9.81, 0));

        auto mesh = chrono_types::make_shared<fea::ChMesh>();
        sys->Add(mesh);

        nodes.reserve(std::size_t(nx + 1) * std::size_t(ny + 1));
        for (int iy = 0; iy <= ny; ++iy) {
            for (int ix = 0; ix <= nx; ++ix) {
                const double x = (double(ix) / nx - 0.5) * spec.width;
                const double y = -double(iy) / ny * spec.height;
                auto n = chrono_types::make_shared<fea::ChNodeFEAxyz>(ChVector3d(x, y, 0.0));
                mesh->AddNode(n);
                nodes.push_back(n);
            }
        }

        // 伸びの剛性 S = E t と曲げの剛性 D = E t³ / 12 から、等価な厚み t とヤング率 E。
        const double thickness = std::sqrt(12.0 * spec.bend / spec.stretch);
        const double young = spec.stretch / thickness;
        auto elasticity =
            chrono_types::make_shared<fea::ChElasticityKirchhoffIsothropic>(young, kPoisson);
        auto damping = chrono_types::make_shared<fea::ChDampingKirchhoffRayleigh>(
            elasticity, spec.damping);
        auto material = chrono_types::make_shared<fea::ChMaterialShellKirchhoff>(
            elasticity, nullptr, damping);
        material->SetDensity(spec.density / thickness);

        // 四角 1 つを三角形 2 枚に。BST 要素は自分の 3 節点と、辺の向こうの三角形の
        // 3 節点（縁では nullptr）で曲がりを測る。並びは Chrono の demo_FEA_shellsBST と同じ。
        const auto at = [&](int ix, int iy) -> std::shared_ptr<fea::ChNodeFEAxyz> {
            if (ix < 0 || iy < 0 || ix > nx || iy > ny) return nullptr;
            return nodes[std::size_t(id(ix, iy))];
        };
        for (int iy = 0; iy < ny; ++iy) {
            for (int ix = 0; ix < nx; ++ix) {
                auto a = chrono_types::make_shared<fea::ChElementShellBST>();
                a->SetNodes(at(ix, iy), at(ix + 1, iy), at(ix, iy + 1), at(ix + 1, iy + 1),
                            at(ix - 1, iy + 1), at(ix + 1, iy - 1));
                a->AddLayer(thickness, 0.0, material);
                mesh->AddElement(a);
                auto b = chrono_types::make_shared<fea::ChElementShellBST>();
                b->SetNodes(at(ix + 1, iy + 1), at(ix, iy + 1), at(ix + 1, iy), at(ix, iy),
                            at(ix + 2, iy), at(ix, iy + 2));
                b->AddLayer(thickness, 0.0, material);
                mesh->AddElement(b);
            }
        }

        pinned.assign(nodes.size(), 0);
        if (spec.pin == 0) {
            for (int ix = 0; ix <= nx; ++ix) pinned[std::size_t(id(ix, 0))] = 1;
        } else if (spec.pin == 1) {
            pinned[std::size_t(id(0, 0))] = 1;
            pinned[std::size_t(id(nx, 0))] = 1;
        }
        for (std::size_t i = 0; i < nodes.size(); ++i) {
            if (pinned[i]) nodes[i]->SetFixed(true);
        }

        auto solver = chrono_types::make_shared<chrono::ChSolverSparseLU>();
        solver->LockSparsityPattern(true);
        sys->SetSolver(solver);
        sys->SetTimestepperType(chrono::ChTimestepper::Type::EULER_IMPLICIT_LINEARIZED);

        nodeArea = spec.width * spec.height / double(nodes.size());
        reach = 4.0 * (spec.width + spec.height) + 2.0;
        out.resize(nodes.size());
        normals.resize(nodes.size());
        publish();
    }

    void publish() {
        for (std::size_t i = 0; i < nodes.size(); ++i) {
            const ChVector3d& p = nodes[i]->GetPos();
            out[i] = Vec3d{p.x(), p.y(), p.z()};
        }
    }

    void resetNodes() {
        for (auto& n : nodes) {
            n->SetPos(n->GetX0());
            n->SetPosDt(ChVector3d(0, 0, 0));
            n->SetPosDt2(ChVector3d(0, 0, 0));
            n->SetForce(ChVector3d(0, 0, 0));
        }
        publish();
    }

    int substeps(double dt, double disturbance) const {
        const double h = std::min(spec.width / spec.nx, spec.height / spec.ny);
        const double wave = std::sqrt(spec.stretch / spec.density);
        const double dtWave = kMaxCourant * h / std::max(wave, 1.0e-6);
        const double a = std::max(disturbance, kMinDisturbance);
        const double span = std::max(spec.width, 0.5 * spec.height);
        const double dtCompression = kCompression * h / std::sqrt(a * span);
        const double want = std::ceil(dt / std::min(dtWave, dtCompression) - 1.0e-9);
        // 有限でない・大きすぎる値を int にしない（未定義動作）。上限で頭打ちは同じ。
        if (!(want < double(kMaxSubsteps))) return std::isnan(want) ? 1 : kMaxSubsteps;
        return std::clamp(int(want), 1, kMaxSubsteps);
    }

    // 速すぎる節点を頭打ちにする（不安定の芽を摘む。普通の揺れでは数 m/s まで）。
    void limitSpeed() {
        for (std::size_t i = 0; i < nodes.size(); ++i) {
            if (pinned[i]) continue;
            const ChVector3d v = nodes[i]->GetPosDt();
            const double speed = v.Length();
            if (speed > kMaxNodeSpeed) nodes[i]->SetPosDt(v * (kMaxNodeSpeed / speed));
        }
    }

    // 節点の法線（隣の節点への差の外積。縁は片側の差）。
    void computeNormals() {
        const int nx = spec.nx, ny = spec.ny;
        for (int iy = 0; iy <= ny; ++iy) {
            for (int ix = 0; ix <= nx; ++ix) {
                const ChVector3d& l = nodes[std::size_t(id(std::max(ix - 1, 0), iy))]->GetPos();
                const ChVector3d& r = nodes[std::size_t(id(std::min(ix + 1, nx), iy))]->GetPos();
                const ChVector3d& u = nodes[std::size_t(id(ix, std::max(iy - 1, 0)))]->GetPos();
                const ChVector3d& d = nodes[std::size_t(id(ix, std::min(iy + 1, ny)))]->GetPos();
                ChVector3d n = chrono::Vcross(r - l, u - d);
                const double len = n.Length();
                normals[std::size_t(id(ix, iy))] = len > 1.0e-12 ? n / len : ChVector3d(0, 0, 1);
            }
        }
    }

    // 空気抵抗。空気は付け先と一緒に動く（室内の空気）と見るので、ローカルの速度そのものが
    // 空気に対する速度。陽に掛けるので、その刻みで速度を反転させない大きさで頭打ち。
    void applyDrag(double h) {
        if (spec.drag <= 0.0) {
            for (auto& n : nodes) n->SetForce(ChVector3d(0, 0, 0));
            return;
        }
        computeNormals();
        const double mass = spec.density * nodeArea;
        const double cap = 0.4 * mass / h;
        for (std::size_t i = 0; i < nodes.size(); ++i) {
            if (pinned[i]) continue;
            const ChVector3d v = nodes[i]->GetPosDt();
            const ChVector3d& n = normals[i];
            const ChVector3d vn = n * chrono::Vdot(v, n);
            const ChVector3d vt = v - vn;
            const double a = nodeArea * spec.drag;
            const double cn = std::min(a * (kDragNormal * vn.Length() + kDragLinear), cap);
            const double ct = std::min(a * (kDragTangent * vt.Length() + kDragLinear), cap);
            nodes[i]->SetForce(vn * (-cn) + vt * (-ct));
        }
    }

    // 面との当たり（積分の前に、速度の段階で）。面へ向かう速度を「この刻みで面に届く」分まで
    // に抑え、もう越えている節点は外へ戻る速度にする。**位置は直接動かさない**: 越えた節点の
    // 位置だけを面へ戻すと、隣の節点との間の膜（伸びにくい）にひずみが入り、次の刻みでその
    // 弾性エネルギーが速度になって布が暴れた（地震波形で確認。50 Hz で節点が 80 m/s）。
    void applyPlanes(double h) {
        if (spec.planes.empty()) return;
        // 越えた節点を外へ戻す速さの上限（一度に戻しすぎない）。
        constexpr double kPushOut = 1.0;
        for (std::size_t i = 0; i < nodes.size(); ++i) {
            if (pinned[i]) continue;
            const ChVector3d& p = nodes[i]->GetPos();
            ChVector3d v = nodes[i]->GetPosDt();
            bool changed = false;
            for (const auto& pl : spec.planes) {
                const ChVector3d n(pl.normal.x, pl.normal.y, pl.normal.z);
                const ChVector3d o(pl.point.x, pl.point.y, pl.point.z);
                const double d = chrono::Vdot(p - o, n) - spec.margin;
                const double vn = chrono::Vdot(v, n);
                if (d + vn * h >= 0.0) continue;
                const double want = d > 0.0 ? -d / h : std::min(-d / h, kPushOut);
                v += n * (want - vn);
                // 面に沿った速度は少し落とす（面との摩擦）。
                const ChVector3d vt = v - n * want;
                v = n * want + vt * 0.9;
                changed = true;
            }
            if (changed) nodes[i]->SetPosDt(v);
        }
    }

    bool healthy() const {
        for (const auto& n : nodes) {
            const ChVector3d& p = n->GetPos();
            const double m = std::fabs(p.x()) + std::fabs(p.y()) + std::fabs(p.z());
            if (!(m < reach)) return false;  // NaN もここで落ちる
        }
        return true;
    }
};

bool ClothSim::available() { return true; }

ClothSim::ClothSim(const ClothSpec& spec) : impl_(std::make_unique<Impl>()) {
    impl_->spec = spec;
    impl_->spec.nx = std::max(2, spec.nx);
    impl_->spec.ny = std::max(2, spec.ny);
    try {
        impl_->build();
        impl_->ok = true;
    } catch (const std::exception& e) {
        impl_->error = e.what();
        impl_->ok = false;
    }
}

ClothSim::~ClothSim() = default;

bool ClothSim::valid() const { return impl_->ok; }
const std::string& ClothSim::error() const { return impl_->error; }
std::size_t ClothSim::nodeCount() const { return impl_->out.size(); }
const std::vector<Vec3d>& ClothSim::positions() const { return impl_->out; }
int ClothSim::substepsFor(double dt, double disturbance) const {
    return impl_->ok ? impl_->substeps(dt, disturbance) : 1;
}

void ClothSim::reset() {
    if (impl_->ok) impl_->resetNodes();
}

bool ClothSim::step(double dt, const Vec3d& gravity, double disturbance) {
    if (!impl_->ok || !(dt > 0.0)) return impl_->ok;
    try {
        const int n = impl_->substeps(dt, std::isfinite(disturbance) ? disturbance : 0.0);
        const double h = dt / n;
        impl_->sys->SetGravitationalAcceleration(ChVector3d(gravity.x, gravity.y, gravity.z));
        for (int i = 0; i < n; ++i) {
            impl_->applyDrag(h);
            impl_->applyPlanes(h);
            impl_->sys->DoStepDynamics(h);
            impl_->limitSpeed();
            if (!impl_->healthy()) {
                impl_->resetNodes();
                return false;
            }
        }
    } catch (const std::exception& e) {
        impl_->error = e.what();
        impl_->resetNodes();
        return false;
    }
    impl_->publish();
    return true;
}

#else  // 布の要素の無い Chrono

struct ClothSim::Impl {
    std::string error = "this Chrono build has no FEA shell elements (ChElementShellBST)";
    std::vector<Vec3d> out;
};

bool ClothSim::available() { return false; }
ClothSim::ClothSim(const ClothSpec&) : impl_(std::make_unique<Impl>()) {}
ClothSim::~ClothSim() = default;
bool ClothSim::valid() const { return false; }
const std::string& ClothSim::error() const { return impl_->error; }
std::size_t ClothSim::nodeCount() const { return 0; }
const std::vector<Vec3d>& ClothSim::positions() const { return impl_->out; }
int ClothSim::substepsFor(double, double) const { return 1; }
void ClothSim::reset() {}
bool ClothSim::step(double, const Vec3d&, double) { return false; }

#endif

}  // namespace physics
}  // namespace wizengine
