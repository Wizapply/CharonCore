#include "scene/DropPlacement.h"

#include <algorithm>
#include <cmath>

namespace wizengine {
namespace drop {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr int kRound = 64;   // 円の分割（偶数 = 一番下と一番上の両方に頂点が来る）
constexpr int kStacks = 32;  // 球の緯度の分割
constexpr int kSampleGrid = 24;

// 上から見た (b - a) × (p - a) の向き。+ = p は a→b の左（x, z の並びで数える）。
double side(const Vec3& a, const Vec3& b, const Vec3& p) {
    return (b.x() - a.x()) * (p.z() - a.z()) - (b.z() - a.z()) * (p.x() - a.x());
}

}  // namespace

Shape box(const Vec3& center, const Quat& rot, const Vec3& half) {
    Shape s;
    for (int i = 0; i < 8; ++i) {
        s.v.push_back(center + rot * Vec3((i & 1) ? half.x() : -half.x(),
                                          (i & 2) ? half.y() : -half.y(),
                                          (i & 4) ? half.z() : -half.z()));
    }
    s.t = {{0, 2, 3}, {0, 3, 1}, {4, 5, 7}, {4, 7, 6}, {0, 1, 5}, {0, 5, 4},
           {2, 6, 7}, {2, 7, 3}, {0, 4, 6}, {0, 6, 2}, {1, 3, 7}, {1, 7, 5}};
    return s;
}

Shape sphere(const Vec3& center, double radius) {
    Shape s;
    for (int i = 0; i <= kStacks; ++i) {
        const double lat = -0.5 * kPi + kPi * i / kStacks;
        for (int k = 0; k < kRound; ++k) {
            const double lon = 2.0 * kPi * k / kRound;
            s.v.push_back(center + radius * Vec3(std::cos(lat) * std::cos(lon), std::sin(lat),
                                                 std::cos(lat) * std::sin(lon)));
        }
    }
    for (int i = 0; i < kStacks; ++i) {
        for (int k = 0; k < kRound; ++k) {
            const int a = i * kRound + k, b = i * kRound + (k + 1) % kRound;
            s.t.push_back({a, b, b + kRound});
            s.t.push_back({a, b + kRound, a + kRound});
        }
    }
    return s;
}

Shape cylinder(const Vec3& center, const Quat& rot, double length, double radius) {
    Shape s;
    const Vec3 down = rot.conjugate() * Vec3(0.0, -1.0, 0.0);
    const double phase = std::atan2(down.z(), down.y());  // 一番下に頂点を置く
    for (int k = 0; k < kRound; ++k) {
        const double a = phase + 2.0 * kPi * k / kRound;
        for (const double x : {-0.5 * length, 0.5 * length}) {
            s.v.push_back(center + rot * Vec3(x, radius * std::cos(a), radius * std::sin(a)));
        }
    }
    for (int k = 0; k < kRound; ++k) {
        const int a = 2 * k, b = 2 * ((k + 1) % kRound);
        s.t.push_back({a, b, b + 1});
        s.t.push_back({a, b + 1, a + 1});
        if (k > 0 && k + 1 < kRound) {
            s.t.push_back({0, a, b});
            s.t.push_back({1, a + 1, b + 1});
        }
    }
    return s;
}

Mover::Mover(std::vector<Shape> shapes) {
    for (const Shape& s : shapes) bounds_.add(s);
    if (!bounds_.valid()) return;
    const Vec3 c = 0.5 * (bounds_.lo + bounds_.hi);
    const Vec3 h = 0.5 * (bounds_.hi - bounds_.lo);
    limit_ = c.y();
    const auto shrink = [](double half) {
        return half > 1e-9 ? 1.0 - std::min(0.001, 0.01 * half) / half : 1.0;
    };
    const double sx = shrink(h.x()), sz = shrink(h.z());
    bins_.resize(std::size_t(kBins) * kBins);
    for (Shape& s : shapes) {
        for (Vec3& p : s.v) {
            p.x() = c.x() + (p.x() - c.x()) * sx;
            p.z() = c.z() + (p.z() - c.z()) * sz;
            points_.push_back(p);
        }
        for (const auto& t : s.t) {
            const std::array<Vec3, 3> tri = {s.v[std::size_t(t[0])], s.v[std::size_t(t[1])],
                                             s.v[std::size_t(t[2])]};
            const int id = int(tris_.size());
            tris_.push_back(tri);
            const int x0 = binX(std::min({tri[0].x(), tri[1].x(), tri[2].x()}));
            const int x1 = binX(std::max({tri[0].x(), tri[1].x(), tri[2].x()}));
            const int z0 = binZ(std::min({tri[0].z(), tri[1].z(), tri[2].z()}));
            const int z1 = binZ(std::max({tri[0].z(), tri[1].z(), tri[2].z()}));
            for (int z = z0; z <= z1; ++z) {
                for (int x = x0; x <= x1; ++x) bins_[std::size_t(z * kBins + x)].push_back(id);
            }
        }
    }
    bounds_.lo.x() = c.x() - h.x() * sx;
    bounds_.hi.x() = c.x() + h.x() * sx;
    bounds_.lo.z() = c.z() - h.z() * sz;
    bounds_.hi.z() = c.z() + h.z() * sz;
}

int Mover::binX(double x) const {
    const double w = std::max(1e-9, bounds_.hi.x() - bounds_.lo.x());
    return int(std::clamp((x - bounds_.lo.x()) / w * kBins, 0.0, double(kBins - 1)));
}
int Mover::binZ(double z) const {
    const double w = std::max(1e-9, bounds_.hi.z() - bounds_.lo.z());
    return int(std::clamp((z - bounds_.lo.z()) / w * kBins, 0.0, double(kBins - 1)));
}

bool Mover::overlaps(const Bounds& b) const {
    return valid() && b.valid() && b.lo.x() <= bounds_.hi.x() && b.hi.x() >= bounds_.lo.x() &&
           b.lo.z() <= bounds_.hi.z() && b.hi.z() >= bounds_.lo.z();
}

void Mover::land(const Shape& support) {
    if (support.v.empty()) return;
    Vec3 inside = Vec3::Zero();
    for (const Vec3& p : support.v) inside += p;
    inside /= double(support.v.size());

    std::vector<int> seen(tris_.size(), -1);  // 升をまたぐ三角形を 2 度当てない
    std::vector<Vec3> poly, next;
    for (std::size_t n = 0; n < support.t.size(); ++n) {
        Vec3 a = support.v[std::size_t(support.t[n][0])];
        Vec3 b = support.v[std::size_t(support.t[n][1])];
        Vec3 c = support.v[std::size_t(support.t[n][2])];
        Bounds tb;
        for (const Vec3* p : {&a, &b, &c}) {
            tb.lo = tb.lo.cwiseMin(*p);
            tb.hi = tb.hi.cwiseMax(*p);
        }
        if (!overlaps(tb) || tb.lo.y() > limit_) continue;
        Vec3 normal = (b - a).cross(c - a);
        const double size = normal.norm();
        if (!(size > 1e-14) || std::abs(normal.y()) < 1e-6 * size) continue;  // 垂直な面
        if (support.convex) {
            // 巻き方に頼らず、中身の点から外を向く側で決める。下を向いた面には載らない。
            const double out = normal.dot((a + b + c) / 3.0 - inside);
            if ((out < 0.0 ? -normal.y() : normal.y()) <= 0.0) continue;
        }
        if (side(a, b, c) < 0.0) std::swap(b, c);  // 切り取りのために向きを揃える
        const auto surfaceY = [&](const Vec3& p) {
            return a.y() - (normal.x() * (p.x() - a.x()) + normal.z() * (p.z() - a.z())) /
                               normal.y();
        };
        const Vec3* corner[3] = {&a, &b, &c};
        const int x0 = binX(tb.lo.x()), x1 = binX(tb.hi.x());
        const int z0 = binZ(tb.lo.z()), z1 = binZ(tb.hi.z());
        for (int z = z0; z <= z1; ++z) {
            for (int x = x0; x <= x1; ++x) {
                for (const int id : bins_[std::size_t(z * kBins + x)]) {
                    if (seen[std::size_t(id)] == int(n)) continue;
                    seen[std::size_t(id)] = int(n);
                    // 物の三角形（高さ付き）を、上から見た台の三角形で切り取る。隙間は
                    // 切り取った多角形の上で一次式なので、最小は必ず角に出る。
                    const auto& t = tris_[std::size_t(id)];
                    poly.assign(t.begin(), t.end());
                    for (int e = 0; e < 3 && !poly.empty(); ++e) {
                        const Vec3& p = *corner[e];
                        const Vec3& q = *corner[(e + 1) % 3];
                        next.clear();
                        for (std::size_t i = 0; i < poly.size(); ++i) {
                            const Vec3& u = poly[i];
                            const Vec3& w = poly[(i + 1) % poly.size()];
                            const double du = side(p, q, u), dw = side(p, q, w);
                            if (du >= 0.0) next.push_back(u);
                            if ((du > 0.0 && dw < 0.0) || (du < 0.0 && dw > 0.0)) {
                                next.push_back(u + (w - u) * (du / (du - dw)));
                            }
                        }
                        poly.swap(next);
                    }
                    for (const Vec3& p : poly) consider(p.y(), surfaceY(p));
                }
            }
        }
    }
}

std::vector<Vec3> Mover::bottomSamples() const {
    std::vector<Vec3> out = points_;
    if (!valid()) return out;
    const double inf = std::numeric_limits<double>::infinity();
    const double dx = (bounds_.hi.x() - bounds_.lo.x()) / kSampleGrid;
    const double dz = (bounds_.hi.z() - bounds_.lo.z()) / kSampleGrid;
    if (!(dx > 0.0) || !(dz > 0.0)) return out;
    for (int j = 0; j <= kSampleGrid; ++j) {
        for (int i = 0; i <= kSampleGrid; ++i) {
            const Vec3 p(bounds_.lo.x() + dx * i, 0.0, bounds_.lo.z() + dz * j);
            double low = inf;
            for (const int id : bins_[std::size_t(binZ(p.z()) * kBins + binX(p.x()))]) {
                const auto& t = tris_[std::size_t(id)];
                const double area = side(t[0], t[1], t[2]);
                if (std::abs(area) < 1e-14) continue;
                const double w0 = side(t[1], t[2], p) / area;
                const double w1 = side(t[2], t[0], p) / area;
                const double w2 = 1.0 - w0 - w1;
                if (w0 < -1e-9 || w1 < -1e-9 || w2 < -1e-9) continue;
                low = std::min(low, w0 * t[0].y() + w1 * t[1].y() + w2 * t[2].y());
            }
            if (low < inf) out.push_back(Vec3(p.x(), low, p.z()));
        }
    }
    return out;
}

}  // namespace drop
}  // namespace wizengine
