#include "softcar/SoftCarMesh.h"

#include <algorithm>
#include <cmath>

namespace wizengine {
namespace softcar {

namespace {

constexpr double kPi = 3.14159265358979323846;
// 断面の半分（右側）の点の数。ラムダの中で配列の大きさに使うので、関数の中ではなく
// ここ（名前空間）に置く: MSVC は関数の中の constexpr をラムダから定数として読めず
// （暗黙の取り込み扱い）、配列の大きさが決まらずに C2078「初期化子が多すぎる」になる。
constexpr int kHalf = 12;
// 前後の面の格子の横の分割数。
constexpr int kCapCols = 14;

double clamp01(double v) { return v < 0.0 ? 0.0 : (v > 1.0 ? 1.0 : v); }
double smooth01(double v) {
    v = clamp01(v);
    return v * v * (3.0 - 2.0 * v);
}
double lerp(double a, double b, double t) { return a + (b - a) * t; }

// 単調な 3 次エルミート補間（Fritsch–Carlson。行き過ぎない = 屋根が波打たない）。
struct Profile {
    std::vector<double> u, y, m;
    void add(double uu, double yy) {
        if (!u.empty() && uu <= u.back() + 1e-4) return;  // u は増える順だけ
        u.push_back(uu);
        y.push_back(yy);
    }
    void finish() {
        const std::size_t n = u.size();
        m.assign(n, 0.0);
        std::vector<double> d(n > 1 ? n - 1 : 0);
        for (std::size_t i = 0; i + 1 < n; ++i) d[i] = (y[i + 1] - y[i]) / (u[i + 1] - u[i]);
        for (std::size_t i = 0; i < n; ++i) {
            if (i == 0) m[i] = n > 1 ? d[0] : 0.0;
            else if (i + 1 == n) m[i] = d[i - 1];
            else m[i] = (d[i - 1] * d[i] <= 0.0) ? 0.0 : 0.5 * (d[i - 1] + d[i]);
        }
        for (std::size_t i = 0; i + 1 < n; ++i) {
            if (std::fabs(d[i]) < 1e-12) {
                m[i] = m[i + 1] = 0.0;
                continue;
            }
            const double a = m[i] / d[i], b = m[i + 1] / d[i];
            const double s = a * a + b * b;
            if (s > 9.0) {
                const double t = 3.0 / std::sqrt(s);
                m[i] = t * a * d[i];
                m[i + 1] = t * b * d[i];
            }
        }
    }
    double at(double x) const {
        if (u.empty()) return 0.0;
        if (x <= u.front()) return y.front();
        if (x >= u.back()) return y.back();
        std::size_t i = 0;
        while (i + 2 < u.size() && x > u[i + 1]) ++i;
        const double h = u[i + 1] - u[i];
        const double t = (x - u[i]) / h;
        const double t2 = t * t, t3 = t2 * t;
        return (2 * t3 - 3 * t2 + 1) * y[i] + (t3 - 2 * t2 + t) * h * m[i] +
               (-2 * t3 + 3 * t2) * y[i + 1] + (t3 - t2) * h * m[i + 1];
    }
};

// 3x3 の連立（列ベクトル e1 e2 e3）をクラメルの公式で解く。
bool solve3(const Vec3& e1, const Vec3& e2, const Vec3& e3, const Vec3& r, double& a, double& b,
            double& c) {
    const double det = e1.dot(e2.cross(e3));
    if (std::fabs(det) < 1e-12) return false;
    a = r.dot(e2.cross(e3)) / det;
    b = e1.dot(r.cross(e3)) / det;
    c = e1.dot(e2.cross(r)) / det;
    return true;
}

// 斜交座標の第 3 軸（面の法線 × 基準長）。
Vec3 thirdAxis(const Vec3& e1, const Vec3& e2) {
    const Vec3 n = e1.cross(e2);
    const double l = n.length();
    if (l < 1e-12) return Vec3{0.0, 1.0, 0.0};
    return n * (std::sqrt(e1.length() * e2.length()) / l);
}

// 車体の頂点（静止位置 p）を近くの車体ノード 3 つに結び付ける。
MeshBinding bindBody(const Structure& st, const Vec3& p) {
    MeshBinding mb;
    mb.kind = 0;
    const std::vector<int>& body = st.shellNodes.empty() ? st.bodyNodes : st.shellNodes;
    auto pos = [&](int id) { return st.nodes[std::size_t(id)].pos; };
    // 近い順に並べる（車体のノードは百個前後なので全部見てよい）。
    std::vector<std::pair<double, int>> order;
    order.reserve(body.size());
    for (int id : body) order.emplace_back((pos(id) - p).length(), id);
    std::sort(order.begin(), order.end());
    const int n0 = order[0].second;
    int n1 = -1, n2 = -1;
    for (const auto& o : order) {
        if (o.second == n0) continue;
        if ((pos(o.second) - pos(n0)).length() < 0.12) continue;
        n1 = o.second;
        break;
    }
    if (n1 < 0) n1 = order.size() > 1 ? order[1].second : n0;
    const Vec3 e1 = pos(n1) - pos(n0);
    for (const auto& o : order) {
        if (o.second == n0 || o.second == n1) continue;
        const Vec3 e2 = pos(o.second) - pos(n0);
        const double l2 = e2.length();
        if (l2 < 0.12) continue;
        // 3 点が一直線に近いと斜交座標が不安定（sin < 0.35 は捨てる）。
        if (e1.cross(e2).length() < 0.35 * e1.length() * l2) continue;
        n2 = o.second;
        break;
    }
    if (n2 < 0) n2 = order.size() > 2 ? order[2].second : n0;
    mb.n0 = n0;
    mb.n1 = n1;
    mb.n2 = n2;
    const Vec3 e2 = pos(n2) - pos(n0);
    double a = 0.0, b = 0.0, c = 0.0;
    if (!solve3(e1, e2, thirdAxis(e1, e2), p - pos(n0), a, b, c)) {
        a = b = c = 0.0;
    }
    mb.a = float(a);
    mb.b = float(b);
    mb.c = float(c);
    return mb;
}

struct PartBuilder {
    MeshPart part;
    std::vector<Vec3> rest;  // 静止位置（向きを揃えるため）
    std::uint32_t add(const MeshBinding& b, const Vec3& p) {
        part.verts.push_back(b);
        rest.push_back(p);
        return std::uint32_t(part.verts.size() - 1);
    }
    // 外から見て反時計回りに揃えて足す（ref は内側の点）。面積 0 の三角形は捨てる。
    void tri(std::uint32_t a, std::uint32_t b, std::uint32_t c, const Vec3& ref) {
        const Vec3 n = (rest[b] - rest[a]).cross(rest[c] - rest[a]);
        if (n.length() < 1e-10) return;
        const Vec3 mid = (rest[a] + rest[b] + rest[c]) / 3.0;
        if (n.dot(mid - ref) >= 0.0) {
            part.indices.insert(part.indices.end(), {a, b, c});
        } else {
            part.indices.insert(part.indices.end(), {a, c, b});
        }
    }
};

}  // namespace

CarMesh buildCarMesh(const SoftCarDesc& descIn, const Structure& st) {
    const SoftCarDesc d = clampSoftCar(descIn);
    const double L = d.length, hw = d.width * 0.5;
    const double B = d.beltline, H = d.height, F = d.floor;
    const double cf = d.cabinFront, cr = d.cabinRear;
    const double gap = std::max(0.1, H - B);

    // ---- 側面から見た屋根の線（鼻先 → ボンネット → フロントガラス → 屋根 → リアガラス
    //      → トランク → 尻）。高さは網の屋根（キャビンの断面 = height）とベルトに合わせる。
    Profile top;
    top.add(0.0, B - std::min(0.16, (B - F) * 0.35));
    top.add(0.03, B - 0.03);
    top.add(0.09, B + std::min(0.03, gap * 0.08));
    top.add(cf - 0.09, B + std::min(0.07, gap * 0.15));
    top.add(cf + 0.05, H - std::min(0.035, gap * 0.06));
    top.add(cf + 0.12, H);
    top.add(0.5 * (cf + cr) + 0.03, H + 0.004);
    top.add(cr - 0.06, H - 0.01);
    top.add(cr + 0.07, B + std::min(0.14, gap * 0.3));
    top.add(0.95, B + std::min(0.12, gap * 0.25));
    top.add(0.985, B + std::min(0.06, gap * 0.12));
    top.add(1.0, B - std::min(0.05, (B - F) * 0.12));
    top.finish();
    const double uMid = 0.5 * (cf + cr);
    // 窓の割合（0 = ボンネット / トランク、1 = 屋根の高さ）。
    auto glassBlend = [&](double u) { return clamp01((top.at(u) - (B + 0.1)) / std::max(0.05, H - B - 0.1)); };
    // 床（鼻先と尻は少し上げる = バンパーの下の切れ上がり）。
    auto bottomAt = [&](double u) {
        double y = F + 0.02;
        if (u < 0.05) y = lerp(F + 0.11, y, smooth01(u / 0.05));
        if (u > 0.95) y = lerp(y, F + 0.13, smooth01((u - 0.95) / 0.05));
        return y;
    };
    // 平面の角の丸み（鼻先は 10%、尻は 7% 細い）。
    auto widthAt = [&](double u) {
        return hw * (1.0 - 0.10 * (1.0 - smooth01(u / 0.10)) -
                     0.07 * (1.0 - smooth01((1.0 - u) / 0.08)));
    };
    // ホイールアーチ: 車輪の上の裾を円弧で持ち上げる（車輪が横から見える）。
    const double R = d.wheelRadius;
    const double yc = R * 0.97;  // 静止での車輪の中心の高さの目安
    const double Ra = R * 1.13;
    auto archAt = [&](double z) {
        double y = -1e9;
        for (double zw : {-d.wheelbase * 0.5, d.wheelbase * 0.5}) {
            const double dz = z - zw;
            if (std::fabs(dz) < Ra) y = std::max(y, yc + std::sqrt(Ra * Ra - dz * dz));
        }
        return y;
    };

    // ---- 断面の半分（右側 x >= 0、床の中心から屋根の中心まで 12 点）---------------
    auto halfSection = [&](double u, Vec3* out) {
        const double z = -L * 0.5 + L * u;
        const double w = widthAt(u);
        const double bot = bottomAt(u);
        const double tp = top.at(u);
        const double g = glassBlend(u);
        const double wr = 0.78 * hw * (w / hw);  // 屋根の幅（網のキャビンの屋根と同じ割合）
        const double beff = std::min(B, tp - 0.03);
        double x[kHalf] = {0.0,
                           0.6 * w,
                           0.93 * w,
                           0.985 * w,
                           w,
                           0.995 * w,
                           0.96 * w,
                           lerp(0.92 * w, 0.93 * w, g),
                           lerp(0.84 * w, wr, g),
                           lerp(0.66 * w, 0.92 * wr, g),
                           lerp(0.30 * w, 0.45 * wr, g),
                           0.0};
        double y[kHalf] = {bot,
                           bot,
                           bot + 0.015,
                           bot + 0.09,
                           bot + 0.45 * (beff - bot),
                           beff - 0.04,
                           beff + 0.015,
                           lerp(std::min(tp, beff + 0.04), B + 0.06, g),
                           lerp(tp - 0.012, tp - 0.075, g),
                           tp - 0.008,
                           tp + 0.006,
                           tp + 0.009};
        // アーチ（外側の裾だけ。床の中心は下げたまま = 中は車輪の収まる箱）。
        const double arch = archAt(z);
        for (int i = 1; i <= 3; ++i) y[i] = std::max(y[i], arch);
        y[4] = std::max(y[4], arch + 0.04);
        // 下から上へ単調に（鼻先・尻で屋根が低いと点が重なって折れるため）。
        for (int i = 1; i < kHalf; ++i) y[i] = std::max(y[i], y[i - 1] + 0.0015);
        for (int i = 0; i < kHalf; ++i) out[i] = Vec3{x[i], y[i], z};
    };

    CarMesh mesh;
    PartBuilder parts[int(MeshGroup::Count)];
    for (int g = 0; g < int(MeshGroup::Count); ++g) parts[g].part.group = MeshGroup(g);

    // ---- 車体 ----------------------------------------------------------------------
    // 断面ごとに 22 点の輪（右の 12 点 + 左の 10 点）。群ごとに頂点を持つので、同じ点でも
    // 群ごとに作る（群の境目で色を分けるため）。点の番号 → 群ごとの頂点番号の表。
    const int ringN = kHalf + (kHalf - 2);  // 22
    const int slices = std::max(24, int(std::round(L / 0.1)) + 1);
    std::vector<std::vector<Vec3>> ring(static_cast<std::size_t>(slices),
                                        std::vector<Vec3>(static_cast<std::size_t>(ringN)));
    std::vector<double> sliceU(static_cast<std::size_t>(slices));
    for (int i = 0; i < slices; ++i) {
        const double u = double(i) / double(slices - 1);
        sliceU[std::size_t(i)] = u;
        Vec3 h[kHalf];
        halfSection(u, h);
        for (int j = 0; j < kHalf; ++j) ring[std::size_t(i)][std::size_t(j)] = h[j];
        for (int j = kHalf; j < ringN; ++j) {
            const Vec3& m = h[ringN - j];  // 12 → 10, 21 → 1
            ring[std::size_t(i)][std::size_t(j)] = Vec3{-m.x, m.y, m.z};
        }
    }
    auto halfIndex = [&](int j) { return j < kHalf ? j : ringN - j; };
    // 頂点の作り置き（群 × 断面 × 輪の点 → 番号。-1 = 未作成）。
    std::vector<std::int64_t> cache(std::size_t(int(MeshGroup::Count)) * std::size_t(slices) *
                                        std::size_t(ringN),
                                    -1);
    auto vert = [&](MeshGroup g, int i, int j) {
        const std::size_t key =
            (std::size_t(int(g)) * std::size_t(slices) + std::size_t(i)) * std::size_t(ringN) +
            std::size_t(j);
        if (cache[key] >= 0) return std::uint32_t(cache[key]);
        const Vec3& p = ring[std::size_t(i)][std::size_t(j)];
        const std::uint32_t id = parts[int(g)].add(bindBody(st, p), p);
        cache[key] = id;
        return id;
    };
    for (int i = 0; i + 1 < slices; ++i) {
        const double um = 0.5 * (sliceU[std::size_t(i)] + sliceU[std::size_t(i + 1)]);
        const double g0 = glassBlend(sliceU[std::size_t(i)]);
        const double g1 = glassBlend(sliceU[std::size_t(i + 1)]);
        const double gmin = std::min(g0, g1), gmax = std::max(g0, g1);
        const double zMid = -L * 0.5 + L * um;
        const Vec3 ref{0.0, 0.5 * (bottomAt(um) + top.at(um)), zMid};
        for (int j = 0; j < ringN; ++j) {
            const int j1 = (j + 1) % ringN;
            const int seg = std::min(halfIndex(j), halfIndex(j1));
            MeshGroup g = MeshGroup::Paint;
            const bool bumper = um < 0.045 || um > 0.955;
            if (seg <= 1) {
                g = MeshGroup::Trim;  // 床下
            } else if (seg <= 4) {
                if (bumper || (seg == 2 && (um < 0.07 || um > 0.93))) g = MeshGroup::Trim;
            } else if (seg == 7) {
                // 横の窓（B ピラーで切る）。
                if (gmin > 0.85 && std::fabs(um - uMid) > 0.014) g = MeshGroup::Glass;
            } else if (seg >= 8) {
                // フロント / リアガラス（屋根の線が立ち上がっている所）。
                if (gmax > 0.1 && gmin < 0.97) g = MeshGroup::Glass;
            }
            const std::uint32_t a = vert(g, i, j), b = vert(g, i, j1), c = vert(g, i + 1, j1),
                                e = vert(g, i + 1, j);
            parts[int(g)].tri(a, b, c, ref);
            parts[int(g)].tri(a, c, e, ref);
        }
    }
    // 前後の面: 断面の左右の対の点（半分の番号 h の左右）を横に結んだ帯を、さらに横に
    // kCapCols 等分した格子で閉じる（扇だと 1 枚の三角形が上下にまたがって色を分けられない）。
    // 群は面自身の高さに対する割合 fy と、横の位置 ax（幅に対する割合）で決める:
    //   前: 下 = バンパー（樹脂）、中央 = グリル（樹脂）、左右の上 = 前照灯、他は塗装
    //   後: 下 = バンパー（樹脂）、左右の上 = 尾灯、他は塗装
    for (int end = 0; end < 2; ++end) {
        const int i = end == 0 ? 0 : slices - 1;
        const std::vector<Vec3>& outer = ring[std::size_t(i)];
        Vec3 center;
        for (const Vec3& p : outer) center += p;
        center = center / double(ringN);
        const Vec3 inward{0.0, center.y, end == 0 ? center.z + 1.0 : center.z - 1.0};
        const double w = widthAt(sliceU[std::size_t(i)]);
        const double yLo = outer[0].y, yHi = outer[std::size_t(kHalf - 1)].y;
        auto groupAt = [&](const Vec3& m) {
            const double ax = std::fabs(m.x) / std::max(w, 1e-6);
            const double fy = (m.y - yLo) / std::max(1e-6, yHi - yLo);
            if (end == 0) {
                if (fy < 0.32) return MeshGroup::Trim;  // バンパー
                if (fy > 0.52 && fy < 0.9 && ax > 0.5 && ax < 0.93) return MeshGroup::HeadLight;
                if (ax < 0.38 && fy > 0.36 && fy < 0.85) return MeshGroup::Trim;  // グリル
            } else {
                if (fy < 0.3) return MeshGroup::Trim;
                if (fy > 0.5 && fy < 0.88 && ax > 0.45 && ax < 0.93) return MeshGroup::TailLight;
            }
            return MeshGroup::Paint;
        };
        auto rowPoint = [&](int h, double f) {  // 半分の番号 h の左右を f（0 = 左、1 = 右）で
            const Vec3& r = outer[std::size_t(h)];
            const Vec3 l{-r.x, r.y, r.z};
            return l + (r - l) * f;
        };
        for (int h = 0; h + 1 < kHalf; ++h) {
            for (int c = 0; c < kCapCols; ++c) {
                const double f0 = double(c) / kCapCols, f1 = double(c + 1) / kCapCols;
                const Vec3 p00 = rowPoint(h, f0), p01 = rowPoint(h, f1), p11 = rowPoint(h + 1, f1),
                           p10 = rowPoint(h + 1, f0);
                const MeshGroup g = groupAt((p00 + p01 + p10 + p11) / 4.0);
                PartBuilder& pb = parts[int(g)];
                const std::uint32_t a = pb.add(bindBody(st, p00), p00);
                const std::uint32_t b = pb.add(bindBody(st, p01), p01);
                const std::uint32_t cc = pb.add(bindBody(st, p11), p11);
                const std::uint32_t e = pb.add(bindBody(st, p10), p10);
                pb.tri(a, b, cc, inward);
                pb.tri(a, cc, e, inward);
            }
        }
    }

    // ---- 車輪（タイヤの断面プロファイルを角度で回す + ホイールの円盤）--------------
    struct ProfPt {
        double s, r;
    };
    // s = 列（0 内側 … 1 外側、はみ出しはサイドウォールのふくらみ）、r = 半径の倍率。
    static const ProfPt kTire[] = {{0.02, 0.64}, {-0.06, 0.78}, {-0.03, 0.92}, {0.10, 0.995},
                                   {0.5, 1.0},   {0.90, 0.995}, {1.03, 0.92},  {1.06, 0.78},
                                   {0.98, 0.64}};
    static const ProfPt kRim[] = {{0.98, 0.64}, {0.93, 0.60}, {0.90, 0.36}, {0.92, 0.12},
                                  {0.95, 0.0}};
    static const ProfPt kInner[] = {{0.02, 0.64}, {0.06, 0.3}, {0.06, 0.0}};
    for (std::size_t w = 0; w < st.wheels.size(); ++w) {
        const Wheel& wh = st.wheels[w];
        const int N = wh.perRow;
        const int A = N * 4;  // 見た目の角度の分割
        const Vec3 hi = st.nodes[std::size_t(wh.hubIn)].pos, ho = st.nodes[std::size_t(wh.hubOut)].pos;
        auto bindWheel = [&](int ang, const ProfPt& pp, Vec3& restPos) {
            MeshBinding mb;
            mb.kind = 1;
            mb.n0 = int(w);
            const double f = double(ang) * double(N) / double(A);
            const int k = int(std::floor(f)) % N;
            mb.n1 = k;
            mb.a = float(f - std::floor(f));
            mb.b = float(pp.s);
            mb.c = float(pp.r);
            // 静止位置（向きを揃えるため）: 軸の点から角度方向へ半径 × r。
            const double th = 2.0 * kPi * double(ang) / double(A);
            const Vec3 C = hi + (ho - hi) * pp.s;
            restPos = C + Vec3{0.0, std::cos(th), std::sin(th)} * (wh.radius * pp.r);
            return mb;
        };
        auto strip = [&](MeshGroup g, const ProfPt* prof, int count) {
            PartBuilder& pb = parts[int(g)];
            std::vector<std::uint32_t> ids(std::size_t(count * A));
            for (int p = 0; p < count; ++p) {
                for (int a = 0; a < A; ++a) {
                    Vec3 rp;
                    const MeshBinding mb = bindWheel(a, prof[p], rp);
                    ids[std::size_t(p * A + a)] = pb.add(mb, rp);
                }
            }
            for (int p = 0; p + 1 < count; ++p) {
                // 内側の点 = 断面の中心（静止位置の車輪の中心 + 少し内へ）。
                const double sMid = 0.5 * (prof[p].s + prof[p + 1].s);
                const double rMid = 0.5 * (prof[p].r + prof[p + 1].r);
                for (int a = 0; a < A; ++a) {
                    const int a1 = (a + 1) % A;
                    // 向きの基準: 面の外向き。トレッドは軸、側面は車輪の内側（s の中央）。
                    const Vec3 axisPt = hi + (ho - hi) * 0.5;
                    const double th = 2.0 * kPi * (double(a) + 0.5) / double(A);
                    Vec3 ref;
                    if (rMid > 0.97) {
                        ref = hi + (ho - hi) * sMid;  // トレッド: 軸の側が内
                    } else {
                        // 側面: 車輪の幅の中央・同じ半径の点が内。
                        ref = axisPt + Vec3{0.0, std::cos(th), std::sin(th)} * (wh.radius * rMid);
                    }
                    const std::uint32_t v00 = ids[std::size_t(p * A + a)],
                                        v01 = ids[std::size_t(p * A + a1)],
                                        v10 = ids[std::size_t((p + 1) * A + a)],
                                        v11 = ids[std::size_t((p + 1) * A + a1)];
                    pb.tri(v00, v01, v11, ref);
                    pb.tri(v00, v11, v10, ref);
                }
            }
        };
        strip(MeshGroup::Tire, kTire, int(sizeof(kTire) / sizeof(kTire[0])));
        strip(MeshGroup::Rim, kRim, int(sizeof(kRim) / sizeof(kRim[0])));
        strip(MeshGroup::Tire, kInner, int(sizeof(kInner) / sizeof(kInner[0])));
    }

    for (int g = 0; g < int(MeshGroup::Count); ++g) {
        MeshPart& part = parts[g].part;
        if (part.indices.empty()) continue;
        // 三角形から使われない頂点（面積 0 で捨てた三角形の頂点）を詰める。
        std::vector<std::int64_t> remap(part.verts.size(), -1);
        std::vector<MeshBinding> used;
        used.reserve(part.verts.size());
        for (std::uint32_t& idx : part.indices) {
            if (remap[idx] < 0) {
                remap[idx] = std::int64_t(used.size());
                used.push_back(part.verts[idx]);
            }
            idx = std::uint32_t(remap[idx]);
        }
        part.verts = std::move(used);
        mesh.parts.push_back(std::move(part));
    }
    return mesh;
}

void evaluateMeshPart(const MeshPart& part, const Structure& st, const float* nodes,
                      std::vector<float>& positions, std::vector<float>& normals) {
    auto node = [&](int id) {
        const float* p = nodes + std::size_t(id) * 3;
        return Vec3{double(p[0]), double(p[1]), double(p[2])};
    };
    const std::size_t n = part.verts.size();
    positions.resize(n * 3);
    normals.assign(n * 3, 0.0f);
    for (std::size_t i = 0; i < n; ++i) {
        const MeshBinding& b = part.verts[i];
        Vec3 v;
        if (b.kind == 0) {
            const Vec3 p0 = node(b.n0);
            const Vec3 e1 = node(b.n1) - p0, e2 = node(b.n2) - p0;
            v = p0 + e1 * double(b.a) + e2 * double(b.b) + thirdAxis(e1, e2) * double(b.c);
        } else {
            const Wheel& wh = st.wheels[std::size_t(b.n0)];
            const int N = wh.perRow;
            const int k = b.n1, k1 = (b.n1 + 1) % N;
            const double t = double(b.a), s = double(b.b), r = double(b.c);
            const Vec3 hi = node(wh.hubIn), ho = node(wh.hubOut);
            const Vec3 t0a = node(wh.tread[std::size_t(k)]), t0b = node(wh.tread[std::size_t(k1)]);
            const Vec3 t1a = node(wh.tread[std::size_t(N + k)]),
                       t1b = node(wh.tread[std::size_t(N + k1)]);
            const Vec3 p0 = t0a + (t0b - t0a) * t, p1 = t1a + (t1b - t1a) * t;
            const Vec3 P = p0 + (p1 - p0) * s;
            const Vec3 C = hi + (ho - hi) * s;
            // 弦で結ぶと多角形に見えるので、半径は節点の半径を補間して円に戻す。
            const double d0 = lerp((t0a - hi).length(), (t0b - hi).length(), t);
            const double d1 = lerp((t1a - ho).length(), (t1b - ho).length(), t);
            const double dist = lerp(d0, d1, s);
            Vec3 dir = P - C;
            const double l = dir.length();
            dir = l > 1e-9 ? dir / l : Vec3{0.0, 1.0, 0.0};
            v = C + dir * (dist * r);
        }
        positions[i * 3 + 0] = float(v.x);
        positions[i * 3 + 1] = float(v.y);
        positions[i * 3 + 2] = float(v.z);
    }
    // 滑らかな法線（隣の三角形の面積の重み付き = 外積をそのまま足す）。
    for (std::size_t t = 0; t + 2 < part.indices.size(); t += 3) {
        const std::uint32_t ia = part.indices[t], ib = part.indices[t + 1], ic = part.indices[t + 2];
        const float* a = &positions[std::size_t(ia) * 3];
        const float* b = &positions[std::size_t(ib) * 3];
        const float* c = &positions[std::size_t(ic) * 3];
        const float e1[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
        const float e2[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]};
        const float nx = e1[1] * e2[2] - e1[2] * e2[1];
        const float ny = e1[2] * e2[0] - e1[0] * e2[2];
        const float nz = e1[0] * e2[1] - e1[1] * e2[0];
        for (const std::uint32_t id : {ia, ib, ic}) {
            normals[std::size_t(id) * 3 + 0] += nx;
            normals[std::size_t(id) * 3 + 1] += ny;
            normals[std::size_t(id) * 3 + 2] += nz;
        }
    }
    for (std::size_t i = 0; i < n; ++i) {
        float* nn = &normals[i * 3];
        const float l = std::sqrt(nn[0] * nn[0] + nn[1] * nn[1] + nn[2] * nn[2]);
        if (l > 1e-12f) {
            nn[0] /= l;
            nn[1] /= l;
            nn[2] /= l;
        } else {
            nn[1] = 1.0f;
        }
    }
}

}  // namespace softcar
}  // namespace wizengine
