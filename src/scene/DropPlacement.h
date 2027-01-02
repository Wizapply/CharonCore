#pragma once

// 「下に置く」の計算: 動かす物（Mover）を真下へ動かしたとき、台の面に最初に触れるまでの
// 距離を、三角形どうしの鉛直の隙間から求める。Scene も Chrono も知らない純粋な形の計算。
// 物の形を集めて呼ぶのは SceneDrop.cpp。

#include <array>
#include <limits>
#include <vector>

#include <Eigen/Core>
#include <Eigen/Geometry>

namespace wizengine {
namespace drop {

using Vec3 = Eigen::Vector3d;
using Quat = Eigen::Quaterniond;

// ワールド座標の形。t が空なら点だけ（凸包の三角形は重なる物のぶんだけ後から作る）。
struct Shape {
    std::vector<Vec3> v;
    std::vector<std::array<int, 3>> t;
    bool convex = true;  // true = 閉じた凸形状（台としては上を向いた面だけを使う）
};

struct Bounds {
    Vec3 lo = Vec3::Constant(std::numeric_limits<double>::infinity());
    Vec3 hi = Vec3::Constant(-std::numeric_limits<double>::infinity());
    bool valid() const { return lo.x() <= hi.x(); }
    void add(const Shape& s) {
        for (const Vec3& p : s.v) {
            lo = lo.cwiseMin(p);
            hi = hi.cwiseMax(p);
        }
    }
};

Shape box(const Vec3& center, const Quat& rot, const Vec3& half);
// 球と円柱（軸 X）は多面体で近似する。一番下と一番上には必ず頂点が来る =
// 水平な面に載せる高さは正確。
Shape sphere(const Vec3& center, double radius);
Shape cylinder(const Vec3& center, const Quat& rot, double length, double radius);

class Mover {
public:
    // 形は水平にごくわずか（最大 1 mm）縮めて持つ: 隣とぴったり並んだ物の側面を
    // 「下にある」と数えないため。高さは変えない。
    explicit Mover(std::vector<Shape> shapes);

    bool valid() const { return bounds_.valid(); }
    const Bounds& bounds() const { return bounds_; }

    // 面の高さが limit 以下の所だけを「下」とみなす（既定 = 物の高さの中央。半分まで
    // めり込んでいる台の上へは持ち上げ、それより高い面は無視する）。
    void setLimit(double limit) { limit_ = limit; }
    double limit() const { return limit_; }

    // 水平に重なるか（重ならない台は三角形を作らずに飛ばせる）。
    bool overlaps(const Bounds& support) const;
    // 台の形を 1 つ当てる（support.t が要る）。
    void land(const Shape& support);
    // 面を関数で持つ台（テレイン）用: 物の底の点（全部の頂点と、底面の格子）。
    std::vector<Vec3> bottomSamples() const;
    // 底の点 bottomY の真下に面 surfaceY があった。
    void consider(double bottomY, double surfaceY) {
        if (surfaceY <= limit_ && bottomY - surfaceY < gap_) gap_ = bottomY - surfaceY;
    }

    // 下の面までの距離（負 = めり込んでいる）。無ければ found() が false。
    bool found() const { return gap_ < std::numeric_limits<double>::infinity(); }
    double gap() const { return gap_; }

private:
    static constexpr int kBins = 32;
    int binX(double x) const;
    int binZ(double z) const;

    std::vector<std::array<Vec3, 3>> tris_;
    std::vector<std::vector<int>> bins_;  // 上から見た kBins × kBins の升 → 三角形の番号
    std::vector<Vec3> points_;
    Bounds bounds_;
    double limit_ = 0.0;
    double gap_ = std::numeric_limits<double>::infinity();
};

}  // namespace drop
}  // namespace wizengine
