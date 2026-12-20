#include "nodebeam/FlexBody.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace wizengine {
namespace nodebeam {

namespace {

double lerp(double a, double b, double t) { return a + (b - a) * t; }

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

// 車輪の点: 列 k → k+1 の割合 t、軸の上の位置 s での、軸の点 C・トレッドの弦の点 P・
// 半径 dist。結び付けと描画で同じ式を使う（node は番号 → 位置）。
template <typename NodeFn>
void wheelPoint(const Wheel& wh, const NodeFn& node, int k, double t, double s, Vec3& C,
                Vec3& P, double& dist) {
    const int R = std::max(1, wh.rows);
    const int N = int(wh.tread.size()) / R;
    const int k1 = (k + 1) % N;
    const Vec3 hi = node(wh.hubIn), ho = node(wh.hubOut);
    int r0 = 0, r1 = 0;
    double frac = 0.0;
    if (R > 1) {
        const double f = s * double(R - 1);
        r0 = std::max(0, std::min(R - 2, int(std::floor(f))));
        r1 = r0 + 1;
        frac = f - double(r0);  // はみ出し（s < 0、> 1）はそのまま外挿
    }
    const Vec3 ta = node(wh.tread[std::size_t(r0 * N + k)]);
    const Vec3 tb = node(wh.tread[std::size_t(r0 * N + k1)]);
    const Vec3 ua = node(wh.tread[std::size_t(r1 * N + k)]);
    const Vec3 ub = node(wh.tread[std::size_t(r1 * N + k1)]);
    const Vec3 p0 = ta + (tb - ta) * t, p1 = ua + (ub - ua) * t;
    P = p0 + (p1 - p0) * frac;
    C = hi + (ho - hi) * s;
    // 列ごとの軸の点（行 j は hubIn → hubOut を R - 1 等分した位置）からの距離を補間して
    // 円に戻す（弦のまま結ぶと多角形に見える）。
    const double s0 = R > 1 ? double(r0) / double(R - 1) : 0.0;
    const double s1 = R > 1 ? double(r1) / double(R - 1) : 0.0;
    const Vec3 c0 = hi + (ho - hi) * s0, c1 = hi + (ho - hi) * s1;
    const double d0 = lerp((ta - c0).length(), (tb - c0).length(), t);
    const double d1 = lerp((ua - c1).length(), (ub - c1).length(), t);
    dist = lerp(d0, d1, frac);
}

// ノードに結ぶ: 候補の中で近い 3 つ（一直線に近い組は避ける）。
FlexBinding bindNodes(const NodeBeamDesc& d, const std::vector<int>& cand, double minSep,
                      const Vec3& p) {
    FlexBinding mb;
    mb.kind = 0;
    auto pos = [&](int id) { return d.nodes[std::size_t(id)].pos; };
    std::vector<std::pair<double, int>> order;
    order.reserve(cand.size());
    for (int id : cand) order.emplace_back((pos(id) - p).length(), id);
    const std::size_t keep = std::min<std::size_t>(order.size(), 48);
    std::partial_sort(order.begin(), order.begin() + std::ptrdiff_t(keep), order.end());
    order.resize(keep);
    const int n0 = order[0].second;
    int n1 = -1, n2 = -1;
    for (const auto& o : order) {
        if (o.second == n0) continue;
        if ((pos(o.second) - pos(n0)).length() < minSep) continue;
        n1 = o.second;
        break;
    }
    if (n1 < 0) n1 = order.size() > 1 ? order[1].second : n0;
    const Vec3 e1 = pos(n1) - pos(n0);
    for (const auto& o : order) {
        if (o.second == n0 || o.second == n1) continue;
        const Vec3 e2 = pos(o.second) - pos(n0);
        const double l2 = e2.length();
        if (l2 < minSep) continue;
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
    if (!solve3(e1, e2, thirdAxis(e1, e2), p - pos(n0), a, b, c)) a = b = c = 0.0;
    mb.a = float(a);
    mb.b = float(b);
    mb.c = float(c);
    return mb;
}

// 車輪に結ぶ（一番近い車輪）。
FlexBinding bindWheel(const NodeBeamDesc& d, const Vec3& v) {
    FlexBinding mb;
    mb.kind = 1;
    auto node = [&](int id) { return d.nodes[std::size_t(id)].pos; };
    int best = 0;
    double bestD = 1e300;
    for (std::size_t w = 0; w < d.wheels.size(); ++w) {
        const Vec3 mid = (node(d.wheels[w].hubIn) + node(d.wheels[w].hubOut)) * 0.5;
        const double dd = (mid - v).length();
        if (dd < bestD) {
            bestD = dd;
            best = int(w);
        }
    }
    const Wheel& wh = d.wheels[std::size_t(best)];
    mb.n0 = best;
    const Vec3 hi = node(wh.hubIn), ho = node(wh.hubOut);
    const Vec3 ax = ho - hi;
    const double L2 = std::max(ax.dot(ax), 1e-12);
    const double s = (v - hi).dot(ax) / L2;
    const Vec3 axn = ax / std::sqrt(L2);
    const Vec3 C = hi + ax * s;
    Vec3 dir = v - C;
    dir -= axn * dir.dot(axn);
    const double radial = dir.length();
    mb.b = float(s);
    const int R = std::max(1, wh.rows);
    const int N = int(wh.tread.size()) / R;
    if (radial < 1e-9 || N < 3) {
        mb.n1 = 0;
        mb.a = 0.0f;
        mb.c = 0.0f;
        return mb;
    }
    int r0 = 0;
    if (R > 1) r0 = std::max(0, std::min(R - 2, int(std::floor(s * double(R - 1)))));
    for (int k = 0; k < N; ++k) {
        const int k1 = (k + 1) % N;
        Vec3 A = node(wh.tread[std::size_t(r0 * N + k)]) - C;
        Vec3 B = node(wh.tread[std::size_t(r0 * N + k1)]) - C;
        A -= axn * A.dot(axn);
        B -= axn * B.dot(axn);
        // 弦 A → B の上で、C から dir の向きの半直線と交わる割合 t。
        const double den = axn.dot(dir.cross(B - A));
        if (std::fabs(den) < 1e-14) continue;
        const double t = -axn.dot(dir.cross(A)) / den;
        if (t < -1e-6 || t > 1.0 + 1e-6) continue;
        if ((A + (B - A) * t).dot(dir) <= 0.0) continue;
        Vec3 cc, pp;
        double dist = 0.0;
        wheelPoint(wh, node, k, t, s, cc, pp, dist);
        mb.n1 = k;
        mb.a = float(std::max(0.0, std::min(1.0, t)));
        mb.c = float(dist > 1e-9 ? radial / dist : 0.0);
        return mb;
    }
    mb.n1 = 0;
    mb.a = 0.0f;
    mb.c = 0.0f;
    return mb;
}

}  // namespace

std::vector<FlexPart> bindFlexbody(const NodeBeamDesc& d, const Flexbody& f,
                                   const FlexMeshData& mesh) {
    std::vector<FlexPart> out;
    // 候補のノード（ノードに結ぶとき）と、組の最小の間隔（近すぎる 2 点で斜交座標を
    // 張ると不安定 = 候補どうしの最近接距離の中央値の 3 割）。
    std::vector<int> cand;
    double minSep = 0.0;
    if (!f.wheels) {
        for (std::size_t i = 0; i < d.nodes.size(); ++i) {
            const Node& n = d.nodes[i];
            if (f.groups.empty() ? n.wheel < 0 : groupListed(f.groups, n.group)) {
                cand.push_back(int(i));
            }
        }
        if (cand.size() < 3) return out;
        std::vector<double> nn;
        nn.reserve(cand.size());
        for (int a : cand) {
            double best = 1e300;
            for (int b : cand) {
                if (a == b) continue;
                const double dd = (d.nodes[std::size_t(a)].pos - d.nodes[std::size_t(b)].pos)
                                      .length();
                if (dd > 1e-9) best = std::min(best, dd);
            }
            if (best < 1e299) nn.push_back(best);
        }
        if (!nn.empty()) {
            std::nth_element(nn.begin(), nn.begin() + std::ptrdiff_t(nn.size() / 2), nn.end());
            minSep = nn[nn.size() / 2] * 0.3;
        }
    } else if (d.wheels.empty()) {
        return out;
    }
    for (const FlexPrimitive& prim : mesh.primitives) {
        if (prim.positions.empty() || prim.indices.size() < 3) continue;
        FlexPart part;
        part.material = prim.material;
        part.tint = !f.tint.empty() && groupListed(f.tint, prim.material.name);
        part.verts.reserve(prim.positions.size());
        for (const Vec3& p : prim.positions) {
            part.verts.push_back(f.wheels ? bindWheel(d, p) : bindNodes(d, cand, minSep, p));
        }
        part.indices = prim.indices;
        out.push_back(std::move(part));
    }
    return out;
}

void evaluateFlexPart(const FlexPart& part, const NodeBeamDesc& d, const float* nodes,
                      std::vector<float>& positions, std::vector<float>& normals) {
    auto node = [&](int id) {
        const float* p = nodes + std::size_t(id) * 3;
        return Vec3{double(p[0]), double(p[1]), double(p[2])};
    };
    const std::size_t n = part.verts.size();
    positions.resize(n * 3);
    normals.assign(n * 3, 0.0f);
    for (std::size_t i = 0; i < n; ++i) {
        const FlexBinding& b = part.verts[i];
        Vec3 v;
        if (b.kind == 0) {
            const Vec3 p0 = node(b.n0);
            const Vec3 e1 = node(b.n1) - p0, e2 = node(b.n2) - p0;
            v = p0 + e1 * double(b.a) + e2 * double(b.b) + thirdAxis(e1, e2) * double(b.c);
        } else if (std::size_t(b.n0) < d.wheels.size()) {
            Vec3 C, P;
            double dist = 0.0;
            wheelPoint(d.wheels[std::size_t(b.n0)], node, b.n1, double(b.a), double(b.b), C, P,
                       dist);
            Vec3 dir = P - C;
            const double l = dir.length();
            dir = l > 1e-9 ? dir / l : Vec3{0.0, 1.0, 0.0};
            v = C + dir * (dist * double(b.c));
        }
        positions[i * 3 + 0] = float(v.x);
        positions[i * 3 + 1] = float(v.y);
        positions[i * 3 + 2] = float(v.z);
    }
    // 滑らかな法線（隣の三角形の面積の重み付き = 外積をそのまま足す）。
    for (std::size_t t = 0; t + 2 < part.indices.size(); t += 3) {
        const std::uint32_t ia = part.indices[t], ib = part.indices[t + 1], ic = part.indices[t + 2];
        if (ia >= n || ib >= n || ic >= n) continue;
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

}  // namespace nodebeam
}  // namespace wizengine
