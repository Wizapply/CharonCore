#include "softcar/SoftCarBuilder.h"

#include <algorithm>
#include <cmath>

namespace wizengine {
namespace softcar {

namespace {

constexpr int kRing = 8;  // 断面 1 つのノード数（ヘッダの図）
constexpr double kPi = 3.14159265358979323846;

// n 元の連立一次方程式（部分ピボットのガウスの消去法）。A は n×n を行ごとに並べたもの。
// 特異なら false。
bool solveLinear(std::vector<double> A, std::vector<double> b, int n, std::vector<double>& x) {
    for (int c = 0; c < n; ++c) {
        int piv = c;
        for (int r = c + 1; r < n; ++r) {
            if (std::fabs(A[std::size_t(r * n + c)]) > std::fabs(A[std::size_t(piv * n + c)])) piv = r;
        }
        if (std::fabs(A[std::size_t(piv * n + c)]) < 1e-12) return false;
        if (piv != c) {
            for (int k = 0; k < n; ++k) std::swap(A[std::size_t(c * n + k)], A[std::size_t(piv * n + k)]);
            std::swap(b[std::size_t(c)], b[std::size_t(piv)]);
        }
        for (int r = 0; r < n; ++r) {
            if (r == c) continue;
            const double f = A[std::size_t(r * n + c)] / A[std::size_t(c * n + c)];
            if (f == 0.0) continue;
            for (int k = c; k < n; ++k) A[std::size_t(r * n + k)] -= f * A[std::size_t(c * n + k)];
            b[std::size_t(r)] -= f * b[std::size_t(c)];
        }
    }
    x.assign(std::size_t(n), 0.0);
    for (int r = 0; r < n; ++r) x[std::size_t(r)] = b[std::size_t(r)] / A[std::size_t(r * n + r)];
    return true;
}

struct Builder {
    const SoftCarDesc& d;
    Structure st;
    explicit Builder(const SoftCarDesc& desc) : d(desc) {}

    int addNode(const Vec3& p, double mass, NodeGroup g, double friction, double radius,
                int wheel = -1) {
        Node n;
        n.pos = p;
        n.mass = mass;
        n.group = g;
        n.friction = friction;
        n.radius = radius;
        n.wheel = wheel;
        st.nodes.push_back(n);
        return int(st.nodes.size()) - 1;
    }
    int addBeam(int a, int b, double k, double c, BeamRole role, double deform = 0.0,
                double strength = 0.0) {
        Beam bm;
        bm.a = a;
        bm.b = b;
        bm.k = k;
        bm.c = c;
        bm.role = role;
        bm.deform = deform;
        bm.strength = strength;
        bm.rest = (st.nodes[std::size_t(b)].pos - st.nodes[std::size_t(a)].pos).length();
        st.beams.push_back(bm);
        return int(st.beams.size()) - 1;
    }
    // 外から見て反時計回りに揃えて足す（ref は「内側」の点）。
    void addTri(int a, int b, int c, TriGroup g, const Vec3& ref) {
        const Vec3& pa = st.nodes[std::size_t(a)].pos;
        const Vec3& pb = st.nodes[std::size_t(b)].pos;
        const Vec3& pc = st.nodes[std::size_t(c)].pos;
        const Vec3 n = (pb - pa).cross(pc - pa);
        const Vec3 mid = (pa + pb + pc) / 3.0;
        Tri t;
        t.group = g;
        if (n.dot(mid - ref) >= 0.0) {
            t.a = a; t.b = b; t.c = c;
        } else {
            t.a = a; t.b = c; t.c = b;
        }
        st.tris.push_back(t);
    }
};

}  // namespace

Structure buildCar(const SoftCarDesc& descIn, double gravity) {
    const SoftCarDesc d = clampSoftCar(descIn);
    Builder bld(d);
    Structure& st = bld.st;
    const int S = d.sections;
    const double hw = d.width * 0.5;
    const double xi = 0.3 * hw;  // フレーム（床の内側）
    const double yFloor = d.floor;
    const double ySill = d.floor + std::min(0.08, (d.beltline - d.floor) * 0.3);
    const double yBelt = d.beltline;
    const double roofGap = d.height - d.beltline;

    // ---- 車体のノード ----------------------------------------------------------
    auto sectionF = [&](int s) { return double(s) / double(S - 1); };
    auto isCabin = [&](int s) {
        const double f = sectionF(s);
        return f >= d.cabinFront - 1e-9 && f <= d.cabinRear + 1e-9;
    };
    // 前 30% はエンジンの重さで 1.6 倍。断面の中は床ほど重く屋根ほど軽く（重心を
    // 実車並みの 0.55 m 前後に下げる。一様に配ると重心が高すぎて、旋回で簡単に転がる）。
    static const double kRingWeight[kRing] = {2.0, 2.0, 1.5, 1.0, 0.5, 0.5, 1.0, 1.5};
    double ringSum = 0.0;
    for (double w : kRingWeight) ringSum += w;
    std::vector<double> weight(std::size_t(S), 1.0);
    double wsum = 0.0;
    for (int s = 0; s < S; ++s) {
        weight[std::size_t(s)] = sectionF(s) < 0.3 ? 1.6 : 1.0;
        wsum += weight[std::size_t(s)] * ringSum;
    }
    const double nodeMassUnit = d.bodyMass / wsum;
    for (int s = 0; s < S; ++s) {
        const double f = sectionF(s);
        const double z = -d.length * 0.5 + d.length * f;  // 前 = -Z
        double yTop, xt;
        if (isCabin(s)) {
            yTop = d.height;
            xt = 0.78 * hw;
        } else if (f < d.cabinFront) {
            // ボンネット（鼻先は少し下げる）
            yTop = yBelt + std::min(0.06, roofGap * 0.2);
            if (s == 0) yTop = yBelt - std::min(0.06, (yBelt - ySill) * 0.3);
            xt = 0.92 * hw;
        } else {
            // トランク
            yTop = yBelt + std::min(0.1, roofGap * 0.25);
            if (s == S - 1) yTop = yBelt + std::min(0.03, roofGap * 0.1);
            xt = 0.92 * hw;
        }
        const double m = nodeMassUnit * weight[std::size_t(s)];
        const Vec3 ring[kRing] = {
            {-xi, yFloor, z}, {xi, yFloor, z}, {hw, ySill, z},  {hw, yBelt, z},
            {xt, yTop, z},    {-xt, yTop, z},  {-hw, yBelt, z}, {-hw, ySill, z},
        };
        for (int r = 0; r < kRing; ++r) {
            const int id = bld.addNode(ring[r], m * kRingWeight[r], NodeGroup::Body,
                                       d.bodyFriction, 0.03);
            st.bodyNodes.push_back(id);
            st.shellNodes.push_back(id);
        }
    }
    auto nid = [&](int s, int r) { return s * kRing + ((r % kRing) + kRing) % kRing; };

    // ---- 車体のビーム ----------------------------------------------------------
    // 長さに反比例（0.5 m の棒が stiffness。短すぎ / 長すぎは 2 倍 / 0.25 倍で止める）。
    auto bodyK = [&](int a, int b, double scale) {
        const double L =
            (st.nodes[std::size_t(b)].pos - st.nodes[std::size_t(a)].pos).length();
        return d.stiffness * scale * std::clamp(0.5 / std::max(L, 1e-3), 0.25, 2.0);
    };
    auto body = [&](int a, int b, double scale) {
        bld.addBeam(a, b, bodyK(a, b, scale), d.damping * scale, BeamRole::Body, d.deform,
                    d.strength);
    };
    for (int s = 0; s < S; ++s) {
        for (int r = 0; r < kRing; ++r) {
            for (int q = r + 1; q < kRing; ++q) body(nid(s, r), nid(s, q), 1.0);
        }
        if (s + 1 < S) {
            for (int r = 0; r < kRing; ++r) {
                body(nid(s, r), nid(s + 1, r), 1.0);
                body(nid(s, r), nid(s + 1, r + 1), 0.7);
                body(nid(s, r), nid(s + 1, r - 1), 0.7);
            }
        }
        if (s + 2 < S) {
            for (int r = 0; r < kRing; ++r) body(nid(s, r), nid(s + 2, r), 0.5);
        }
    }

    // ---- 車体の三角形 ----------------------------------------------------------
    for (int s = 0; s + 1 < S; ++s) {
        const double z0 = st.nodes[std::size_t(nid(s, 0))].pos.z;
        const double z1 = st.nodes[std::size_t(nid(s + 1, 0))].pos.z;
        const Vec3 ref{0.0, (yFloor + yBelt) * 0.5, (z0 + z1) * 0.5};
        const bool c0 = isCabin(s), c1 = isCabin(s + 1);
        for (int r = 0; r < kRing; ++r) {
            TriGroup g = TriGroup::Paint;
            if ((r == 3 || r == 5) && c0 && c1) g = TriGroup::Glass;  // 横の窓
            if (r == 4 && c0 != c1) g = TriGroup::Glass;              // 前後の窓
            const int a = nid(s, r), b = nid(s, r + 1), c = nid(s + 1, r + 1),
                      e = nid(s + 1, r);
            bld.addTri(a, b, c, g, ref);
            bld.addTri(a, c, e, g, ref);
        }
    }
    {
        const Vec3 center{0.0, (yFloor + yBelt) * 0.5, 0.0};
        for (int s : {0, S - 1}) {
            for (int r = 1; r + 1 < kRing; ++r) {
                bld.addTri(nid(s, 0), nid(s, r), nid(s, r + 1), TriGroup::Paint, center);
            }
        }
    }

    // ---- 静的な荷重の見積もり（予圧とタイヤの沈みに使う）-------------------
    double zcg = 0.0;
    for (int id : st.bodyNodes) zcg += st.nodes[std::size_t(id)].mass * st.nodes[std::size_t(id)].pos.z;
    zcg /= d.bodyMass;
    const double zFront = -d.wheelbase * 0.5, zRear = d.wheelbase * 0.5;
    const double frontShare = std::clamp((zRear - zcg) / d.wheelbase, 0.15, 0.85);
    st.cornerLoad[0] = d.bodyMass * gravity * frontShare * 0.5;
    st.cornerLoad[1] = d.bodyMass * gravity * (1.0 - frontShare) * 0.5;

    // ---- 車輪 ------------------------------------------------------------------
    const int N = d.treadNodes;
    const double R = d.wheelRadius;
    // 車輪の質量の配り方: 車軸の 2 点に 20% ずつ、ナックルの残りの 3 点に 15%、トレッドに 45%。
    // トレッドを重くしすぎると、回る遠心力が斜めのスポーク越しに車軸を引き寄せてナックルを
    // 歪ませる（トーがずれる）。
    const double hubMass = d.wheelMass * 0.2;      // 車軸の 2 点
    const double kingpinMass = d.wheelMass * 0.15; // ナックルの上・ナックルアーム・前の点
    const double treadMass = d.wheelMass * 0.45 / double(2 * N);
    const double kSpoke = d.tireStiffness / 6.0;
    const double cSpoke = d.tireDamping / double(N);
    const double kTread = d.tireStiffness * 1.0;
    // 周方向（ベルト）は硬く: 回るトレッドの遠心力を輪の張力で受け、スポーク（= 車軸）へ
    // 流さない（本物のタイヤのスチールベルトと同じ役目）。
    const double kHoop = d.tireStiffness * 4.0;
    const double cTread = std::min(d.tireDamping / double(N), 40.0);
    // アームは硬く: 柔らかいと駆動の力でナックルの向きがずれ、走るとトーが 4° 近くずれた。
    const double kArm = std::max(2.4e6, d.stiffness * 3.6);
    const double cArm = 250.0;
    const double thetaInner = d.steerDeg * kPi / 180.0;
    const double thetaOuter =
        thetaInner > 1e-6
            ? std::atan(d.wheelbase / (d.wheelbase / std::tan(thetaInner) + d.track))
            : 0.0;

    // サスの付け根の断面（車軸の前後に 0.2 m 以上離れた断面）。
    auto pickSections = [&](double zAxle, int& sa, int& sb) {
        sa = -1;
        sb = -1;
        for (int s = 0; s < S; ++s) {
            const double z = st.nodes[std::size_t(nid(s, 0))].pos.z;
            if (z <= zAxle - 0.2) sa = s;
            if (sb < 0 && z >= zAxle + 0.2) sb = s;
        }
        if (sa < 0) sa = 0;
        if (sb < 0) sb = S - 1;
        if (sa == sb) sb = std::min(S - 1, sa + 1);
        if (sa == sb) sa = std::max(0, sb - 1);
    };
    auto nearestSection = [&](double zAxle) {
        int best = 0;
        for (int s = 1; s < S; ++s) {
            if (std::fabs(st.nodes[std::size_t(nid(s, 0))].pos.z - zAxle) <
                std::fabs(st.nodes[std::size_t(nid(best, 0))].pos.z - zAxle)) {
                best = s;
            }
        }
        return best;
    };

    for (int axle = 0; axle < 2; ++axle) {
        const double zAxle = axle == 0 ? zFront : zRear;
        const bool driven = d.drive == DriveKind::All ||
                            (axle == 0 ? d.drive == DriveKind::Front : d.drive == DriveKind::Rear);
        const bool steered = axle == 0 && d.steerDeg > 0.0;
        int sa = 0, sb = 0;
        pickSections(zAxle, sa, sb);
        const int sn = nearestSection(zAxle);
        for (int side : {-1, 1}) {
            const int wheelIdx = int(st.wheels.size());
            const double load = st.cornerLoad[axle] + d.wheelMass * gravity;
            const double sag = std::min(load / d.tireStiffness, R * 0.15);
            const Vec3 c{side * d.track * 0.5, R - sag, zAxle};
            const Vec3 hubInP{side * (d.track * 0.5 - d.wheelWidth * 0.5), c.y, zAxle};
            const Vec3 hubOutP{side * (d.track * 0.5 + d.wheelWidth * 0.5), c.y, zAxle};
            Wheel w;
            w.axle = axle;
            w.side = side;
            w.driven = driven;
            w.steered = steered;
            w.radius = R;
            w.perRow = N;
            w.rows = 2;
            w.hubIn = bld.addNode(hubInP, hubMass, NodeGroup::Hub, 0.3, 0.04, wheelIdx);
            w.hubOut = bld.addNode(hubOutP, hubMass, NodeGroup::Hub, 0.3, 0.04, wheelIdx);
            for (int row = 0; row < 2; ++row) {
                const double x = row == 0 ? hubInP.x : hubOutP.x;
                for (int k = 0; k < N; ++k) {
                    const double th = 2.0 * kPi * double(k) / double(N);
                    const Vec3 p{x, c.y + R * std::cos(th), c.z + R * std::sin(th)};
                    w.tread.push_back(bld.addNode(p, treadMass, NodeGroup::Tread,
                                                  d.tireFriction, 0.0, wheelIdx));
                }
            }
            auto tr = [&](int row, int k) {
                return w.tread[std::size_t(row * N + ((k % N) + N) % N)];
            };
            // タイヤ: スポーク（径方向 = 空気圧の代わり）・周方向・列の間・対角。
            for (int row = 0; row < 2; ++row) {
                for (int k = 0; k < N; ++k) {
                    bld.addBeam(tr(row, k), w.hubIn, kSpoke, cSpoke, BeamRole::Tire);
                    bld.addBeam(tr(row, k), w.hubOut, kSpoke, cSpoke, BeamRole::Tire);
                    bld.addBeam(tr(row, k), tr(row, k + 1), kHoop, cTread, BeamRole::Tire);
                }
            }
            for (int k = 0; k < N; ++k) {
                bld.addBeam(tr(0, k), tr(1, k), kTread, cTread, BeamRole::Tire);
                bld.addBeam(tr(0, k), tr(1, k + 1), kTread * 0.5, cTread, BeamRole::Tire);
                bld.addBeam(tr(1, k), tr(0, k + 1), kTread * 0.5, cTread, BeamRole::Tire);
            }
            // ---- ナックル（ハブ 2 点 + 上の点 + ナックルアーム + 前の点 = 固い 5 点）------
            // 上の点はハブの内側の少し内・上（キングピンの上端）、ナックルアームは内側の
            // ハブから後ろへ伸びた点（タイロッドの付け根）。5 点を固いビームで結ぶので、車輪を
            // 支える 1 個の剛体（アップライト）として振る舞う。
            const double kingpinUp = std::min(0.24, R * 0.75);
            const Vec3 topP{side * (d.track * 0.5 - d.wheelWidth * 0.5 - 0.04), c.y + kingpinUp,
                            zAxle};
            const double steerArm = std::min(0.15, R * 0.5);
            const Vec3 armP{side * (d.track * 0.5 - d.wheelWidth * 0.5 - 0.02), c.y - 0.02,
                            zAxle + steerArm};
            // 前の点（ナックルアームと前後に対称）: ナックルを前後方向にも厚くする。これが
            // 無いと外側のハブの前後の動き（トー）を斜めのビーム 1 本だけで止めることになり、
            // 回るトレッドの遠心力がスポーク越しにハブを引き寄せる力で、後輪のトーが 5〜6° ずれた。
            const Vec3 noseP{armP.x, armP.y, zAxle - steerArm};
            w.knuckle = bld.addNode(topP, kingpinMass * 0.5, NodeGroup::Hub, 0.3, 0.03, wheelIdx);
            const int arm = bld.addNode(armP, kingpinMass * 0.25, NodeGroup::Hub, 0.3, 0.03, wheelIdx);
            const int nose = bld.addNode(noseP, kingpinMass * 0.25, NodeGroup::Hub, 0.3, 0.03, wheelIdx);
            // ナックルの内側の点は当てない（車輪の中に隠れる部品。軽くて硬いビームにつながった
            // 点が当たると、細かく振動しながら相手を何度も押して、軽い物を車速の 2 倍以上で
            // 弾き飛ばした）。
            for (int id : {w.knuckle, arm, nose}) st.nodes[std::size_t(id)].collides = false;
            const double kKnuckle = kArm * 2.5;
            const int knuckleNodes[5] = {w.hubIn, w.hubOut, w.knuckle, arm, nose};
            for (int i = 0; i < 5; ++i) {
                for (int j = i + 1; j < 5; ++j) {
                    bld.addBeam(knuckleNodes[i], knuckleNodes[j], kKnuckle, cArm, BeamRole::Axle,
                                0.08, 0.5);
                }
            }

            // ---- ダブルウィッシュボーン ----------------------------------------------
            // 下のアーム: 内側のハブ → 床のフレームの前後 2 点。
            // 上のアーム: ナックルの上 → 車体の支柱（サスタワー）の前後 2 点（下より短い
            //            = バンプでネガティブキャンバー）。
            // タイロッド: ナックルアーム → 内側のラックの点（横向き = 舵で長さが舵角にほぼ
            //            比例して変わる）。
            // 2 本のアームの高さが違うので車軸の傾き（キャンバー）が 1 次で止まる。以前の
            // 「ハブ 2 点 → フレーム 2 点」は全部がほぼ同じ高さの面に並び、車軸の傾きが
            // 2 次でしか止まらず、走ると 20〜30° 傾いた。タイロッドを車軸の線上の外側の
            // ハブにつないだ版は、外輪を切った所で長さが極大になって舵が効かず、無負荷では
            // 車輪が裏返った。
            const int frameR = side > 0 ? 1 : 0;
            const int A = nid(sa, frameR), B = nid(sb, frameR);
            w.reactA = A;
            w.reactB = B;
            const double towerX = side * std::max(0.25, 0.38 * hw);
            const double towerY = topP.y + 0.03;
            const double towerDz = 0.16;
            const int C = bld.addNode(Vec3{towerX, towerY, zAxle - towerDz}, 1.0, NodeGroup::Body,
                                      d.bodyFriction, 0.03);
            const int D = bld.addNode(Vec3{towerX, towerY, zAxle + towerDz}, 1.0, NodeGroup::Body,
                                      d.bodyFriction, 0.03);
            const int E = bld.addNode(Vec3{side * std::max(0.22, 0.3 * hw), armP.y, armP.z}, 1.0,
                                      NodeGroup::Body, d.bodyFriction, 0.03);  // ラック
            for (int t : {C, D, E}) {
                st.bodyNodes.push_back(t);
                st.nodes[std::size_t(t)].collides = false;  // 車体の内側（上と同じ理由）
            }
            // 支柱とラックを車体へ固定する（周りの断面の床・シル・ベルト）。
            for (int t : {C, D, E}) {
                for (int sec : {sa, sb, sn}) {
                    for (int r : {0, 1, side > 0 ? 2 : 7, side > 0 ? 3 : 6}) body(t, nid(sec, r), 1.0);
                }
            }
            body(C, D, 1.0);
            body(C, E, 1.0);
            body(D, E, 1.0);
            const int armBeams[5] = {
                bld.addBeam(w.hubIn, A, kArm, cArm, BeamRole::Arm, 0.05, 0.3),
                bld.addBeam(w.hubIn, B, kArm, cArm, BeamRole::Arm, 0.05, 0.3),
                bld.addBeam(w.knuckle, C, kArm, cArm, BeamRole::Arm, 0.05, 0.3),
                bld.addBeam(w.knuckle, D, kArm, cArm, BeamRole::Arm, 0.05, 0.3),
                bld.addBeam(arm, E, kArm, cArm, BeamRole::Arm, 0.05, 0.3),  // タイロッド
            };
            if (steered) {
                // 舵: タイロッドの長さを変える（hydro）。ナックルをキングピン（内側のハブ →
                // 上の点）のまわりに回したときのナックルアームとラックの距離（舵 -1 / 0 / +1）。
                // 左に切る（+1）とき内輪は左輪（アッカーマン）。
                const double thMinus = side < 0 ? -thetaOuter : -thetaInner;
                const double thPlus = side < 0 ? thetaInner : thetaOuter;
                const double th[3] = {thMinus, 0.0, thPlus};
                const Vec3 k = (topP - hubInP).normalized();
                const Vec3 pe = st.nodes[std::size_t(E)].pos;
                Hydro h;
                h.beam = armBeams[4];
                for (int si = 0; si < 3; ++si) {
                    const Vec3 v = armP - hubInP;
                    const double cs = std::cos(th[si]), sn_ = std::sin(th[si]);
                    const Vec3 rotated = v * cs + k.cross(v) * sn_ + k * (k.dot(v) * (1.0 - cs));
                    h.len[si] = (hubInP + rotated - pe).length();
                }
                st.hydros.push_back(h);
            }

            // ---- コイルばね + バンプストップ: 内側のハブ ⇄ ベルトライン -------------------
            // 予圧は「設計の姿勢で 1G の釣り合い」。機構（ナックルの 5 点、拘束 14 本）を
            // 1 次で解いて、車輪を上へ動かしたときのばねの縮みの割合（モーション比）を出し、
            // 仮想仕事 F × 縮み = W × 上下 から予圧を決める。
            const int top = nid(sn, side > 0 ? 3 : 6);
            const Vec3 pTop = st.nodes[std::size_t(top)].pos;
            double ratio = 1.0;
            {
                // 未知数: ナックルの 5 点の速度（15 個）。内側のハブの上下を 1 に固定し、
                // 残り 14 個を 14 本の拘束（剛体 9 + アーム 4 + タイロッド 1）から解く。
                const Vec3 pos[5] = {hubInP, hubOutP, topP, armP, noseP};
                struct Link { int a, b; Vec3 fixedPos; };  // b < 0 = 車体側（動かない）
                std::vector<Link> links;
                // ナックルの剛体の拘束（5 点の 10 本のうち、独立な 9 本 = 5 × 3 − 6）。
                // 10 本全部を入れると行が 1 本余って正方行列にならない。
                const int pairs[9][2] = {{0, 1}, {0, 2}, {1, 2}, {0, 3}, {1, 3}, {2, 3},
                                         {0, 4}, {1, 4}, {2, 4}};
                for (const auto& pr : pairs) links.push_back({pr[0], pr[1], Vec3{}});
                links.push_back({0, -1, st.nodes[std::size_t(A)].pos});
                links.push_back({0, -1, st.nodes[std::size_t(B)].pos});
                links.push_back({2, -1, st.nodes[std::size_t(C)].pos});
                links.push_back({2, -1, st.nodes[std::size_t(D)].pos});
                links.push_back({3, -1, st.nodes[std::size_t(E)].pos});
                const int n = int(links.size());  // 14
                std::vector<double> M(std::size_t(n * n), 0.0), rhs(std::size_t(n), 0.0), x;
                auto col = [](int var) { return var < 1 ? var : var - 1; };  // hi.y（変数 1）を飛ばす
                for (int r = 0; r < n; ++r) {
                    const Link& l = links[std::size_t(r)];
                    const Vec3 pa = pos[l.a];
                    const Vec3 pbv = l.b >= 0 ? pos[l.b] : l.fixedPos;
                    const Vec3 u = (pa - pbv).normalized();
                    const double comp[3] = {u.x, u.y, u.z};
                    for (int ax = 0; ax < 3; ++ax) {
                        const int va = l.a * 3 + ax;
                        if (va == 1) rhs[std::size_t(r)] -= comp[ax];
                        else M[std::size_t(r * n + col(va))] += comp[ax];
                        if (l.b >= 0) {
                            const int vb = l.b * 3 + ax;
                            if (vb == 1) rhs[std::size_t(r)] += comp[ax];
                            else M[std::size_t(r * n + col(vb))] -= comp[ax];
                        }
                    }
                }
                if (solveLinear(M, rhs, n, x)) {
                    const Vec3 dHi{x[0], 1.0, x[1]};
                    const Vec3 dHo{x[2], x[3], x[4]};
                    const double wheelUp = 0.5 * (dHi.y + dHo.y);
                    const double springRate = (hubInP - pTop).normalized().dot(dHi);  // < 0 = 縮む
                    if (std::fabs(wheelUp) > 1e-6) ratio = std::fabs(springRate / wheelUp);
                }
                ratio = std::clamp(ratio, 0.2, 3.0);
            }
            st.motionRatio[axle] = ratio;
            const double W = st.cornerLoad[axle];
            const double F = W / ratio;  // 仮想仕事
            const double kS = d.suspStiffness / (ratio * ratio);
            const double cS = d.suspDamping / (ratio * ratio);
            const int sp = bld.addBeam(w.hubIn, top, kS, cS, BeamRole::Spring);
            const double Ld = st.beams[std::size_t(sp)].rest;
            st.beams[std::size_t(sp)].rest = Ld + F / kS;
            const int bump = bld.addBeam(w.hubIn, top, kS * 15.0, cS, BeamRole::Bump);
            Beam& bb = st.beams[std::size_t(bump)];
            bb.kind = BeamKind::Bounded;
            bb.lo = Ld - ratio * d.suspTravel;
            bb.hi = Ld + ratio * d.suspTravel * 1.2;

            // 描画: トレッドの帯と両側の側面（ハブを中心にした扇）。
            for (int k = 0; k < N; ++k) {
                bld.addTri(tr(0, k), tr(0, k + 1), tr(1, k + 1), TriGroup::Tire, c);
                bld.addTri(tr(0, k), tr(1, k + 1), tr(1, k), TriGroup::Tire, c);
                const Vec3 inRef = c + Vec3{double(side) * d.wheelWidth, 0.0, 0.0};
                const Vec3 outRef = c - Vec3{double(side) * d.wheelWidth, 0.0, 0.0};
                bld.addTri(w.hubIn, tr(0, k), tr(0, k + 1), TriGroup::Tire, inRef);
                bld.addTri(w.hubOut, tr(1, k), tr(1, k + 1), TriGroup::Tire, outRef);
            }
            st.wheels.push_back(std::move(w));
        }
    }

    // サスタワーの点（各 1 kg で置いた）のぶん、車体のノードの質量を縮めて合計を
    // bodyMass に戻す。
    {
        double sum = 0.0;
        for (int id : st.bodyNodes) sum += st.nodes[std::size_t(id)].mass;
        if (sum > 0.0) {
            for (int id : st.bodyNodes) st.nodes[std::size_t(id)].mass *= d.bodyMass / sum;
        }
    }
    st.totalMass = 0.0;
    for (const Node& n : st.nodes) st.totalMass += n.mass;
    return st;
}

}  // namespace softcar
}  // namespace wizengine
