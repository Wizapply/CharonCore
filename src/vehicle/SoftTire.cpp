#include "vehicle/SoftTire.h"

#include <algorithm>
#include <cmath>


namespace wizengine {
namespace vehicle {
namespace {

constexpr double kRimRadiusRatio = 0.6;   // リムのフランジ（タイヤと接する輪）の半径（タイヤ半径比）。
                                          // 物理の潰れ上限 25% でもトレッドの粒子（半径 ≤ 13.5%）が
                                          // フランジより外に残る値（0.75 - 0.135 > 0.6）
constexpr double kRimWidthRatio = 0.8;    // フランジの x = ±(w/2) × これ
constexpr double kHubRadiusRatio = 0.35;  // ハブのリング（皿の底）の半径（タイヤ半径比）
constexpr double kHubWidthRatio = 0.55;   // ハブのリングとキャップの x = ±(w/2) × これ（皿状にへこむ）
constexpr double kMeshMass = 8.0;         // メッシュ全体の質量 (kg)。見た目の応答の速さを決める
constexpr double kMaxDeviation = 0.4;     // 静止位置からのずれの上限（半径比。安全弁）
constexpr double kAirDamping = 2.0;       // トレッドの速度減衰 (1/s)。ばね減衰とは別の弱い空気抵抗

// タイヤらしい形の定数。
constexpr double kProfileMass = 10.0;        // メッシュ全体の質量 (kg) = 乗用車のタイヤ程度
constexpr double kBulgeHeight = 0.45;        // サイドウォールがいちばん張り出す高さ（断面高さ比）
constexpr double kShoulderExponent = 5.0;    // 肩の丸み（超楕円の指数。大きいほど角張る）
constexpr double kDefaultBeadRatio = 0.9;    // rimWidth = 0 のときのビードの間の幅（タイヤ幅比）
constexpr double kSectionSpring = 6.0;       // 断面方向のばね（kBase 比）。カーカスのコードは伸びにくい
constexpr double kSectionBend = 0.05;        // 断面方向の曲げ（kBase 比）。小さいほどサイドウォールが曲がって膨らむ
constexpr double kSidewallPressure = 0.05;   // サイドウォール（静止の法線が横向き）の空気圧ばねの倍率。
                                             // 空気圧ばねは「静止形状へ戻す」近似なので、そのままだと
                                             // 潰したサイドウォールが外へ膨らめない
constexpr double kCrossSpring = 4.0;
constexpr double kShiftTau = 0.0;            // 接地した粒子を「静止位置 + ずれ」へ引く時定数 (s)。0 = その刻みで合わせる
                                             // ほぼ横なので、トレッドを横へずらす力（横の剛性）を足す
                                             // = 実物のサイドウォールの張力が持つ横の硬さの代わり

double particleRadiusFor(const TireDesc& t) {
    if (t.rimRadius > 0.0) return 0.0;  // タイヤらしい形は表面 = 粒子
    const int rows = std::max(t.rows, 1);
    return std::min(0.5 * t.width / rows, 0.15 * t.radius) * 0.9;
}

// タイヤらしい形の断面（x = 車軸方向、rho = 車軸からの距離）を、左ビード → 左サイド
// ウォール → トレッド → 右サイドウォール → 右ビードの順に弧長で等間隔に count 点。
// 下側のサイドウォールはビードから外へ張り出して最大幅（±width/2）まで、上は超楕円の肩と
// 平らなトレッド。
void profileSection(const TireDesc& t, int count, std::vector<double>& xs,
                    std::vector<double>& rhos) {
    const double R = t.radius, Rr = std::min(t.rimRadius, 0.95 * t.radius);
    const double H = R - Rr;
    const double a = 0.5 * t.width;
    const double bw = std::min(0.5 * (t.rimWidth > 0.0 ? t.rimWidth : kDefaultBeadRatio * t.width),
                               0.98 * a);
    const double rho0 = Rr + kBulgeHeight * H;
    const double b = R - rho0;
    // 左半分を細かく取る（ビード → 最大幅 → 肩 → 中央の頂上）。
    std::vector<double> hx, hr;
    constexpr int kFine = 240;
    for (int k = 0; k <= kFine; ++k) {
        const double ph = 0.5 * kPi * double(k) / kFine;
        hx.push_back(-(bw + (a - bw) * std::sin(ph)));
        hr.push_back(Rr + (rho0 - Rr) * (1.0 - std::cos(ph)));
    }
    for (int k = 1; k <= kFine; ++k) {
        const double th = kPi - 0.5 * kPi * double(k) / kFine;   // π → π/2
        const double c = std::fabs(std::cos(th)), sn = std::fabs(std::sin(th));
        hx.push_back(-a * std::pow(c, 2.0 / kShoulderExponent));
        hr.push_back(rho0 + b * std::pow(sn, 2.0 / kShoulderExponent));
    }
    // 右半分は鏡像（中央の点は 1 回）。
    std::vector<double> fx = hx, fr = hr;
    for (int k = int(hx.size()) - 2; k >= 0; --k) {
        fx.push_back(-hx[std::size_t(k)]);
        fr.push_back(hr[std::size_t(k)]);
    }
    std::vector<double> len(fx.size(), 0.0);
    for (std::size_t k = 1; k < fx.size(); ++k) {
        len[k] = len[k - 1] + std::hypot(fx[k] - fx[k - 1], fr[k] - fr[k - 1]);
    }
    xs.assign(std::size_t(count), 0.0);
    rhos.assign(std::size_t(count), 0.0);
    std::size_t seg = 1;
    for (int i = 0; i < count; ++i) {
        const double s = len.back() * double(i) / double(count - 1);
        while (seg + 1 < len.size() && len[seg] < s) ++seg;
        const double l0 = len[seg - 1], l1 = len[seg];
        const double u = l1 > l0 ? clampd((s - l0) / (l1 - l0), 0.0, 1.0) : 0.0;
        xs[std::size_t(i)] = fx[seg - 1] + (fx[seg] - fx[seg - 1]) * u;
        rhos[std::size_t(i)] = fr[seg - 1] + (fr[seg] - fr[seg - 1]) * u;
    }
}

// タイヤらしい形の行の数（ビード 2 + 断面の M）。
int profileRowCount(const TireDesc& t) {
    return 2 * std::max(t.sidewallRows, 1) + std::max(t.rows, 2) + 2;
}

void buildProfileRest(const TireDesc& t, std::vector<Vec3>& rest, std::vector<char>& kinematic) {
    const int n = std::max(t.segments, 3);
    const int rowsTotal = profileRowCount(t);
    std::vector<double> xs, rhos;
    profileSection(t, rowsTotal, xs, rhos);
    rest.clear();
    kinematic.clear();
    for (int r = 0; r < rowsTotal; ++r) {
        const bool kin = r == 0 || r == rowsTotal - 1;
        for (int i = 0; i < n; ++i) {
            const double th = 2.0 * kPi * double(i) / double(n);
            rest.push_back(Vec3{xs[std::size_t(r)], rhos[std::size_t(r)] * std::cos(th),
                                rhos[std::size_t(r)] * std::sin(th)});
            kinematic.push_back(kin ? 1 : 0);
        }
    }
}

// 静止形状（車輪ローカル、X = 車軸）。行 0 = 左ハブ、1 = 左リム（フランジ）、
// 2..rows+1 = トレッド、rows+2 = 右リム、rows+3 = 右ハブ。最後に中心の
// キャップ 2 個（左・右）。ハブ・リム・キャップは運動学的（車輪の姿勢そのもの）
// で、車輪を閉じた面にする - 穴が開いていると向こう側の内面が背面カリングで
// 消えて透けて見える。
void buildRest(const TireDesc& t, std::vector<Vec3>& rest, std::vector<char>& kinematic,
               double& rp) {
    if (t.rimRadius > 0.0) {
        rp = 0.0;
        buildProfileRest(t, rest, kinematic);
        return;
    }
    const int n = std::max(t.segments, 3);
    const int rows = std::max(t.rows, 1);
    rp = particleRadiusFor(t);
    const double rTread = t.radius - rp;
    const double rRim = t.radius * kRimRadiusRatio;
    const double rHub = t.radius * kHubRadiusRatio;
    const double xRim = t.width * 0.5 * kRimWidthRatio;
    const double xHub = t.width * 0.5 * kHubWidthRatio;
    const double xEdge = t.width * 0.5 - rp;
    rest.clear();
    kinematic.clear();
    for (int r = 0; r < rows + 4; ++r) {
        double x, radius;
        bool kin = true;
        if (r == 0) {
            x = -xHub;
            radius = rHub;
        } else if (r == 1) {
            x = -xRim;
            radius = rRim;
        } else if (r == rows + 2) {
            x = xRim;
            radius = rRim;
        } else if (r == rows + 3) {
            x = xHub;
            radius = rHub;
        } else {
            const int j = r - 2;
            x = rows == 1 ? 0.0 : -xEdge + 2.0 * xEdge * double(j) / double(rows - 1);
            radius = rTread;
            kin = false;
        }
        for (int i = 0; i < n; ++i) {
            const double th = 2.0 * kPi * double(i) / double(n);
            rest.push_back(Vec3{x, radius * std::cos(th), radius * std::sin(th)});
            kinematic.push_back(kin ? 1 : 0);
        }
    }
    // 中心のキャップ（左・右）。
    rest.push_back(Vec3{-xHub, 0.0, 0.0});
    kinematic.push_back(1);
    rest.push_back(Vec3{xHub, 0.0, 0.0});
    kinematic.push_back(1);
}

}  // namespace

double SoftTire::particleRadius(const TireDesc& tire) {
    return particleRadiusFor(tire);
}

SoftTireTopology SoftTire::topology(const TireDesc& tire) {
    SoftTireTopology t;
    t.segments = std::max(tire.segments, 3);
    t.rows = std::max(tire.rows, 1);
    const int n = t.segments;
    if (tire.rimRadius > 0.0) {
        // タイヤらしい形: 断面の行を四角で結び、最後の行（右ビード）から最初の行（左
        // ビード）へリムの胴で戻して閉じる（トーラス）。断面は外側を左 → 右へ回るので、
        // 旧来の形と同じ巻き (p00, p01, p11) が外向き。
        const int rowsTotal = profileRowCount(tire);
        t.vertexCount = std::size_t(rowsTotal) * std::size_t(n);
        for (int r = 0; r < rowsTotal; ++r) {
            const int r1 = (r + 1) % rowsTotal;
            for (int i = 0; i < n; ++i) {
                const int i1 = (i + 1) % n;
                const std::uint32_t p00 = std::uint32_t(r * n + i);
                const std::uint32_t p01 = std::uint32_t(r * n + i1);
                const std::uint32_t p10 = std::uint32_t(r1 * n + i);
                const std::uint32_t p11 = std::uint32_t(r1 * n + i1);
                t.indices.insert(t.indices.end(), {p00, p01, p11, p00, p11, p10});
            }
        }
        return t;
    }
    const int stripRows = t.rows + 4;  // ハブ・リム・トレッド…・リム・ハブ
    t.vertexCount = std::size_t(stripRows) * std::size_t(n) + 2;
    // 隣り合う行を四角で結ぶ（閉じた帯）。(r, i) → r * n + i。行は +X 向き、
    // i は車軸まわりの角度向きなので、(p00, p01, p11) の巻きが外向きになる。
    for (int r = 0; r + 1 < stripRows; ++r) {
        for (int i = 0; i < n; ++i) {
            const int i1 = (i + 1) % n;
            const std::uint32_t p00 = std::uint32_t(r * n + i);
            const std::uint32_t p01 = std::uint32_t(r * n + i1);
            const std::uint32_t p10 = std::uint32_t((r + 1) * n + i);
            const std::uint32_t p11 = std::uint32_t((r + 1) * n + i1);
            t.indices.insert(t.indices.end(), {p00, p01, p11, p00, p11, p10});
        }
    }
    // 中心のキャップ: ハブのリングと中心の扇。左は -X 向き、右は +X 向き。
    const std::uint32_t centerL = std::uint32_t(stripRows * n);
    const std::uint32_t centerR = centerL + 1;
    for (int i = 0; i < n; ++i) {
        const int i1 = (i + 1) % n;
        const std::uint32_t l0 = std::uint32_t(i), l1 = std::uint32_t(i1);
        const std::uint32_t r0 = std::uint32_t((stripRows - 1) * n + i);
        const std::uint32_t r1 = std::uint32_t((stripRows - 1) * n + i1);
        t.indices.insert(t.indices.end(), {centerL, l1, l0, centerR, r0, r1});
    }
    return t;
}

void SoftTire::restParticles(const TireDesc& tire, const Vec3& center, const Quat& rot,
                             std::vector<float>& out) {
    std::vector<Vec3> rest;
    std::vector<char> kin;
    double rp = 0.0;
    buildRest(tire, rest, kin, rp);
    out.clear();
    out.reserve(rest.size() * 3);
    for (const Vec3& r : rest) {
        const Vec3 p = center + rot.rotate(r);
        out.push_back(float(p.x));
        out.push_back(float(p.y));
        out.push_back(float(p.z));
    }
}

SoftTire::SoftTire(const TireDesc& tire) : tire_(tire) {
    profile_ = tire.rimRadius > 0.0;
    n_ = std::max(tire.segments, 3);
    rows_ = std::max(tire.rows, 1);
    buildRest(tire_, rest_, kinematic_, rp_);
    std::size_t freeCount = 0;
    for (char k : kinematic_) freeCount += k ? 0 : 1;
    mass_ = profile_ ? kProfileMass / double(std::max<std::size_t>(freeCount, 1))
                     : kMeshMass / double(rest_.size());
    pos_ = rest_;
    vel_.assign(rest_.size(), Vec3{});
    world_ = rest_;
    // 空気圧のための閉じた面と静止体積。
    indices_ = topology(tire_).indices;
    restVolume_ = volumeOf(rest_);
    areaVectorsOf(rest_, areaVec_);
    totalArea_ = 0.0;
    for (std::size_t k = 0; k < rest_.size(); ++k) {
        if (!kinematic_[k]) totalArea_ += areaVec_[k].length();
    }

    // 空気圧ばねの粒子ごとの倍率（タイヤらしい形のサイドウォールだけ弱める）。
    pressureWeight_.assign(rest_.size(), 1.0);
    if (profile_) {
        for (std::size_t k = 0; k < rest_.size(); ++k) {
            const double a = areaVec_[k].length();
            if (a > 1e-12 && std::fabs(areaVec_[k].x) / a > 0.5) pressureWeight_[k] = kSidewallPressure;
        }
    }

    // ---- ばね ---------------------------------------------------------------
    // 硬さの基準 kBase = stiffness / segments（接地面の粒子が数個まとまって
    // 荷重を受けたとき、輪全体の径方向剛性が stiffness の桁になる）。
    const double kBase = std::max(tire_.stiffness, 1.0) / double(n_);
    auto id = [this](int r, int i) { return r * n_ + ((i % n_) + n_) % n_; };
    auto add = [&](int a, int b, double k) {
        if (a == b || k <= 0.0) return;
        Spring s;
        s.a = a;
        s.b = b;
        s.rest = (rest_[std::size_t(a)] - rest_[std::size_t(b)]).length();
        s.k = k;
        const double invA = kinematic_[std::size_t(a)] ? 0.0 : 1.0 / mass_;
        const double invB = kinematic_[std::size_t(b)] ? 0.0 : 1.0 / mass_;
        const double meff = (invA + invB) > 0.0 ? 1.0 / (invA + invB) : mass_;
        s.c = 2.0 * clampd(tire_.damping, 0.0, 5.0) * std::sqrt(k * meff);
        springs_.push_back(s);
    };
    if (profile_) {
        // タイヤらしい形: 断面の行どうし（行 0 と最後がビード = 運動学的）を、周方向・
        // 周方向の曲げ・断面方向・断面方向の曲げ・対角線（せん断 = 転がりを伝える）で
        // 結ぶ。径方向の支えは空気圧（法線の向きのばね、computePressure）とサイドウォールの
        // 鎖。ビードどうし（リムの胴）は両端とも運動学的なのでばねは要らない。
        const int rowsTotal = profileRowCount(tire_);
        for (int r = 0; r < rowsTotal; ++r) {
            const bool freeRow = r > 0 && r < rowsTotal - 1;
            for (int i = 0; i < n_; ++i) {
                if (freeRow) {
                    add(id(r, i), id(r, i + 1), 2.0 * kBase);       // 周方向
                    add(id(r, i), id(r, i + 2), 0.5 * kBase);       // 周方向の曲げ
                }
                if (r + 1 < rowsTotal) {
                    add(id(r, i), id(r + 1, i), kSectionSpring * kBase);   // 断面方向
                    add(id(r, i), id(r + 1, i + 1), kBase);                // 対角線
                    add(id(r, i + 1), id(r + 1, i), kBase);
                }
                if (r + 2 < rowsTotal) add(id(r, i), id(r + 2, i), kSectionBend * kBase);  // 断面の曲げ
            }
        }
        // 交差するばね: 左ビード → 右の肩、右ビード → 左の肩（肩 = サイドウォールの列の
        // すぐ外 = トレッドの端の列）。
        const int sw = std::max(tire_.sidewallRows, 1);
        const int shoulderL = sw + 1, shoulderR = rowsTotal - 2 - sw;
        for (int i = 0; i < n_; ++i) {
            add(id(0, i), id(shoulderR, i), kCrossSpring * kBase);
            add(id(rowsTotal - 1, i), id(shoulderL, i), kCrossSpring * kBase);
        }
        return;
    }
    // 行 0 / rows+3 はハブ、1 / rows+2 はリム（フランジ）、2..rows+1 がトレッド。
    // ばねが要るのはトレッドと、トレッドから中へ向かう空気圧だけ（ハブと
    // キャップは運動学的な蓋）。
    //
    // 空気圧のばねは**ハブ（半径 35%）へ**張る。リムのフランジ（60%）へ張ると、
    // トレッドがフランジより内側へ押し込まれたとき、鏡像の位置でもばねの
    // 長さが同じになって、へこんだまま安定してしまう（双安定）。ハブなら
    // 鏡像の位置がタイヤの中に無いので、離せば必ず元の半径へ戻る。
    // フランジへは転がりを伝える斜めのばねだけを張る。
    const int hubL = 0, rimL = 1, rimR = rows_ + 2, hubR = rows_ + 3;
    for (int j = 0; j < rows_; ++j) {
        const int r = j + 2;
        for (int i = 0; i < n_; ++i) {
            add(id(r, i), id(r, i + 1), 2.0 * kBase);        // 周方向
            add(id(r, i), id(r, i + 2), 0.5 * kBase);        // 曲げ
            if (r + 1 <= rows_ + 1) {                        // 幅方向 + 対角線
                add(id(r, i), id(r + 1, i), 2.0 * kBase);
                add(id(r, i), id(r + 1, i + 1), kBase);
                add(id(r, i + 1), id(r + 1, i), kBase);
            }
            // 空気圧: 両側のハブへ（同じ角度）。
            add(id(r, i), id(hubL, i), kBase);
            add(id(r, i), id(hubR, i), kBase);
            // 転がり（周方向のずれ）を伝える斜めのばね: フランジへ。
            add(id(r, i), id(rimL, i + 1), 0.5 * kBase);
            add(id(r, i), id(rimL, i - 1), 0.5 * kBase);
            add(id(r, i), id(rimR, i + 1), 0.5 * kBase);
            add(id(r, i), id(rimR, i - 1), 0.5 * kBase);
        }
    }
}

void SoftTire::reset() {
    placed_ = false;
    havePrev_ = false;
}

namespace {
// 空気圧の増分（等温変化）: p = p0 (V0/V − 1)、下限 −p0。
double isothermalPressure(double ratio, double p0) {
    if (ratio <= 1e-6) ratio = 1e-6;
    const double p = p0 * (1.0 / ratio - 1.0);
    return p < -p0 ? -p0 : p;
}
}  // namespace

// 閉じた面が囲む体積（発散定理: 三角形ごとの a·(b×c)/6 の和。巻きが
// 外向きなので正）。
double SoftTire::volumeOf(const std::vector<Vec3>& p) const {
    double v = 0.0;
    for (std::size_t t = 0; t + 2 < indices_.size(); t += 3) {
        const Vec3& a = p[indices_[t]];
        const Vec3& b = p[indices_[t + 1]];
        const Vec3& c = p[indices_[t + 2]];
        v += a.dot(b.cross(c));
    }
    return v / 6.0;
}

// 頂点の面積ベクトル = 隣接三角形の（面積 × 外向き法線）/ 3 の和。圧力 p を
// 掛けた p × A がその頂点の受ける力になる。
void SoftTire::areaVectorsOf(const std::vector<Vec3>& p, std::vector<Vec3>& out) const {
    out.assign(p.size(), Vec3{});
    for (std::size_t t = 0; t + 2 < indices_.size(); t += 3) {
        const std::uint32_t i0 = indices_[t], i1 = indices_[t + 1], i2 = indices_[t + 2];
        const Vec3 n = (p[i1] - p[i0]).cross(p[i2] - p[i0]) * (1.0 / 6.0);  // 面積 / 2 / 3
        out[i0] += n;
        out[i1] += n;
        out[i2] += n;
    }
}

// 空気圧: 体積比から圧力の増分 p を出す（等温変化）。
//
// 力そのもの（p × 面積ベクトル）を陽解法で足すと、圧力の「全体が同時に
// 膨らむ / 縮む」モードの結合剛性 K = p_abs A_i A_tot / V が大きく（高圧・
// 粗い刻みで dt² K / m が 10 を超える）、ばねの陰解法と分けて解くと発散するか、
// 安定化のために割った分だけ釣り合いの位置がずれる。そこで圧力は**径方向の
// 陰解法ばね**として表す: 剛性 K_i = p_abs |A_i| A_tot / V（一様モードの
// 線形化と同じ値）、自然長は静止半径 + p |A_i| / K_i = 静止半径 + p V /
// (p_abs A_tot)。釣り合いは「圧力の力 = ばねの力」の真の解と一致し、ばねの
// 反復（solve の中）で 1 本ずつ implicit Euler なので無条件に安定。局所的な
// へこみにも K_i が効く（本物の空気圧は一様にしか押さないので、その分だけ
// へこみに硬い近似）。
void SoftTire::computePressure() {

    const double p0 = tire_.pressure;
    pressureK_ = 0.0;
    pressureOffset_ = 0.0;
    if (p0 <= 0.0) {
        ratio_ = 1.0;
        pressure_ = 0.0;
        return;
    }
    if (restVolume_ <= 1e-12 || totalArea_ <= 1e-12) return;
    const double volume = volumeOf(pos_);
    ratio_ = clampd(volume / restVolume_, 1e-3, 100.0);
    double p = isothermalPressure(ratio_, p0);
    // 安全のため上限を掛ける（極端な潰れでも輪が壊れない）。
    const double pRef = std::max(p0, 1.0e4);
    p = clampd(p, -10.0 * pRef, 10.0 * pRef);
    pressure_ = p;

    const double pAbs = std::max(pRef + p, 0.1 * pRef);
    areaVectorsOf(pos_, areaVec_);
    // K_i の |A_i| は粒子ごとだが、係数 κ = p_abs A_tot / V は共通。
    pressureK_ = pAbs * totalArea_ / std::max(volume, 1e-9);
    pressureOffset_ = p * std::max(volume, 1e-9) / (pAbs * totalArea_);
}

// 粒子は**車輪ローカル**（X = 車軸、リムと一緒に回る座標系）で解く。ワールドで
// 解くと、車輪が 1 ステップに何度も回る速さ（40 rad/s × 1/120 s = 19°）では
// トレッドが直線で進むぶんだけ外へ膨らむ（遠心力もどきの離散化誤差）。
// ローカルならリムは動かず、地面の平面だけがタイヤの周りを回るので、
// 接地面の潰れがそのまま「転がりながら戻る変形」になる。
void SoftTire::step(const Vec3& center, const Quat& rotIn, bool grounded,
                    const Vec3& groundPoint, const Vec3& groundNormalIn, double dt) {
    const Quat rot = rotIn.normalized();
    const std::size_t count = rest_.size();
    if (!placed_ || dt <= 0.0) {
        for (std::size_t k = 0; k < count; ++k) {
            pos_[k] = rest_[k];
            vel_[k] = Vec3{};
        }
        ratio_ = 1.0;
        pressure_ = 0.0;
        placed_ = true;
    }
    if (dt > 0.0) {
        // ---- 空気圧（体積 → 圧力。ばねの反復の中で径方向のばねとして掛ける）
        computePressure();

        // ---- ばね（陰解法・ガウス・ザイデル。PhysicsWorld::solveSoftSprings と同じ式）
        const double invM = 1.0 / mass_;
        const int iterations = std::max(tire_.iterations, 1);
        for (int it = 0; it < iterations; ++it) {
            for (const Spring& s : springs_) {
                const std::size_t a = std::size_t(s.a), b = std::size_t(s.b);
                const double ia = kinematic_[a] ? 0.0 : invM;
                const double ib = kinematic_[b] ? 0.0 : invM;
                const double w = ia + ib;
                if (w <= 0.0) continue;
                const Vec3 d = pos_[b] - pos_[a];
                const double len = d.length();
                if (len < 1e-9) continue;
                const Vec3 dir = d / len;
                const double meff = 1.0 / w;
                const double vrel = (vel_[b] - vel_[a]).dot(dir);
                const double x = len - s.rest;
                const double denom = 1.0 + dt * (s.c + dt * s.k) / meff;
                const double vNew = (vrel - dt * s.k * x / meff) / denom;
                const double impulse = meff * (vNew - vrel);
                vel_[a] -= dir * (impulse * ia);
                vel_[b] += dir * (impulse * ib);
            }
            if (pressureK_ > 0.0) {
                // 空気圧 = 径方向の陰解法ばね（computePressure 参照）。方向は
                // 車輪ローカルの径方向 (0, y, z)、相手は車軸（動かない）。
                const double zeta = clampd(tire_.damping, 0.0, 5.0);
                for (std::size_t k = 0; k < count && profile_; ++k) {
                    // タイヤらしい形: 面の法線の向き（サイドウォールは横へ膨らむ）。
                    if (kinematic_[k]) continue;
                    const double area = areaVec_[k].length();
                    if (area < 1e-12) continue;
                    const Vec3 nrm = areaVec_[k] / area;
                    const double kp = pressureK_ * area * pressureWeight_[k];
                    const double x = (pos_[k] - rest_[k]).dot(nrm) - pressureOffset_;
                    const double vr = vel_[k].dot(nrm);
                    const double c = 2.0 * zeta * std::sqrt(kp * mass_);
                    const double denom = 1.0 + dt * (c + dt * kp) / mass_;
                    const double vNew = (vr - dt * kp * x / mass_) / denom;
                    vel_[k] += nrm * (vNew - vr);
                }
                for (std::size_t k = 0; k < count && !profile_; ++k) {
                    if (kinematic_[k]) continue;
                    const double rho = std::sqrt(pos_[k].y * pos_[k].y + pos_[k].z * pos_[k].z);
                    if (rho < 1e-9) continue;
                    const double ny = pos_[k].y / rho, nz = pos_[k].z / rho;
                    const double area = areaVec_[k].length();
                    const double kp = pressureK_ * area;
                    if (kp <= 0.0) continue;
                    const double restRho = std::sqrt(rest_[k].y * rest_[k].y + rest_[k].z * rest_[k].z);
                    const double x = rho - (restRho + pressureOffset_);
                    const double vr = vel_[k].y * ny + vel_[k].z * nz;
                    const double c = 2.0 * zeta * std::sqrt(kp * mass_);
                    const double denom = 1.0 + dt * (c + dt * kp) / mass_;
                    const double vNew = (vr - dt * kp * x / mass_) / denom;
                    const double dv = vNew - vr;
                    vel_[k].y += ny * dv;
                    vel_[k].z += nz * dv;
                }
            }
        }

        // ---- 積分・地面・安全弁（すべて車輪ローカル）------------------------
        const Vec3 nL = rot.rotateBack(groundNormalIn.normalized());
        const Vec3 gpL = rot.rotateBack(groundPoint - center);
        const double damp = std::exp(-kAirDamping * dt);
        const double maxDev = kMaxDeviation * tire_.radius;
        // リムは硬い境界: ゴムは金属のリムを通り抜けない。トレッドの粒子の
        // 中心はフランジの半径より内側へ入らない（入ると空気圧ばねが逆向きに
        // 釣り合って戻らなくなる）。地面の押し戻しはこの後に掛ける = 両方が
        // 食い違うときは接地面が勝つ（物理の潰れ上限 25% なら食い違わない）。
        const double rFloor = profile_ ? tire_.rimRadius : tire_.radius * kRimRadiusRatio;
        // 新しい接地（タイヤらしい形か grip > 0）: 速度の段階で、この刻みで面より下へ
        // 進む分を止め（垂直の力）、食いつきの力を足す。旧来は位置を押し戻すだけ（滑る）。
        const bool velocityContact = profile_ || tire_.grip > 0.0;
        const double grip = std::max(tire_.grip, 0.0);
        Vec3 normalSumL, frictionSumL;
        int contacts = 0;
        // 1 回目: 垂直の速度変化（接地していなければ 0）。
        contactDvn_.assign(count, 0.0);
        for (std::size_t k = 0; k < count; ++k) {
            if (kinematic_[k]) continue;
            vel_[k] *= damp;
            if (velocityContact && grounded) {
                const double h = (pos_[k] + vel_[k] * dt - gpL).dot(nL) - rp_;
                if (h < 0.0) {
                    contactDvn_[k] = -h / dt;
                }
            }
        }
        // 与えた接地面のずれ（車輪のローカル、法線の向きを除く）。
        Vec3 shiftL;
        const bool useShift = shiftSet_;
        if (useShift) {
            shiftL = rot.rotateBack(shift_);
            shiftL -= nL * shiftL.dot(nL);
        }
        for (std::size_t k = 0; k < count; ++k) {
            if (kinematic_[k]) continue;
            if (velocityContact && grounded) {
                if (contactDvn_[k] > 0.0) {
                    const double dvn = contactDvn_[k];
                    vel_[k] += nL * dvn;
                    normalSumL += nL * (dvn * mass_ / dt);
                    ++contacts;
                    if (useShift) {
                        // 「リムに付いた静止位置 + ずれ」へ引く（接線だけ、時定数 kShiftTau）。
                        Vec3 dvt = (rest_[k] + shiftL - pos_[k]) * (1.0 / std::max(kShiftTau, dt)) - vel_[k];
                        dvt -= nL * dvt.dot(nL);
                        vel_[k] += dvt;
                        frictionSumL += dvt * (mass_ / dt);
                    } else if (grip > 0.0 && havePrev_) {
                        // 食いつき: 前の姿勢でこの粒子がいたワールドの点（路面に固定）に、
                        // 今の姿勢でも留まるための接線の速度。上限 = grip × 垂直の速度変化。
                        const Vec3 anchor = prevCenter_ + prevRot_.rotate(pos_[k]);
                        const Vec3 q = rot.rotateBack(anchor - center);
                        Vec3 dvt = (q - pos_[k]) / dt - vel_[k];
                        dvt -= nL * dvt.dot(nL);
                        const double lim = grip * dvn;
                        const double mag = dvt.length();
                        if (mag > lim && mag > 1e-12) dvt *= lim / mag;
                        vel_[k] += dvt;
                        frictionSumL += dvt * (mass_ / dt);
                    }
                }
            }
            pos_[k] += vel_[k] * dt;
            // リムの境界（車輪ローカルの径方向 = y, z）。
            {
                const double rho = std::sqrt(pos_[k].y * pos_[k].y + pos_[k].z * pos_[k].z);
                if (rho < rFloor && rho > 1e-9) {
                    const double scale = rFloor / rho;
                    pos_[k].y *= scale;
                    pos_[k].z *= scale;
                    const double vr = (vel_[k].y * pos_[k].y + vel_[k].z * pos_[k].z) / rFloor;
                    if (vr < 0.0) {
                        vel_[k].y -= vr * pos_[k].y / rFloor;
                        vel_[k].z -= vr * pos_[k].z / rFloor;
                    }
                }
            }
            if (grounded && !velocityContact) {
                // 接地面の平面より粒子の球がめり込まないように押し戻す。接線
                // 方向はそのまま（摩擦なし = トレッドは地面の上を滑る。見た目
                // には潰れだけが要る）。
                const double h = (pos_[k] - gpL).dot(nL) - rp_;
                if (h < 0.0) {
                    pos_[k] -= nL * h;
                    const double vn = vel_[k].dot(nL);
                    if (vn < 0.0) vel_[k] -= nL * vn;
                }
            }
            // 静止位置から離れすぎたら引き戻す（どんな入力でも輪が壊れない）。
            const Vec3 dev = pos_[k] - rest_[k];
            const double dl = dev.length();
            if (dl > maxDev) {
                pos_[k] = rest_[k] + dev * (maxDev / dl);
                vel_[k] = Vec3{};
            }
        }
        contactForce_ = rot.rotate(normalSumL);
        contactFriction_ = rot.rotate(frictionSumL);
        contactCount_ = contacts;
    }
    // ---- 前の姿勢（次の step の食いつきの基準）----------------------------------
    prevCenter_ = center;
    prevRot_ = rot;
    havePrev_ = true;
    // ---- ワールドへ（描画スナップショット用）----------------------------------
    world_.resize(count);
    for (std::size_t k = 0; k < count; ++k) world_[k] = center + rot.rotate(pos_[k]);
}

void SoftTire::particlesAsFloats(std::vector<float>& out) const {
    out.clear();
    out.reserve(world_.size() * 3);
    for (const Vec3& p : world_) {
        out.push_back(float(p.x));
        out.push_back(float(p.y));
        out.push_back(float(p.z));
    }
}

}  // namespace vehicle
}  // namespace wizengine
