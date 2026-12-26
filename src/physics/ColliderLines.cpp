// 当たり判定の形の輪郭: Chrono の形 → ボディのローカルの線分。

#include "physics/ColliderLines.h"
#include "core/Log.h"
#include "physics/BodyRegistry.h"
#include "physics/ChronoCompat.h"

#include <chrono/collision/ChCollisionModel.h>
#include <chrono/collision/ChCollisionShapes.h>
#include <chrono/geometry/ChTriangleMeshConnected.h>
#include <chrono/physics/ChBody.h>
#if __has_include(<chrono/collision/bullet/ChCollisionUtilsBullet.h>)
#include <chrono/collision/bullet/ChCollisionUtilsBullet.h>
#define WIZ_HAVE_HULL_LIBRARY 1
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <map>
#include <utility>

using namespace chrono;
using namespace wizengine::physics::compat;

namespace {

constexpr std::size_t kMaxLines = 60000;      // 全部のボディの合計（描画と転送の歯止め）
constexpr std::size_t kMaxMeshLines = 20000;  // 三角メッシュ 1 個
constexpr int kCircle = 24;                   // 円の分割（球は粒子で数が多いので 16）
constexpr double kFlat = 0.9998;              // 隣の面と約 1 度以内なら辺を省く（平面の対角線）

class Builder {
public:
    Builder(const ChFrame<>& frame, std::vector<float>& out) : frame_(frame), out_(out) {}

    void line(const ChVector3d& a, const ChVector3d& b) {
        push(a);
        push(b);
    }
    // 中心 c、直交する u・v（長さ = 半径）の円。
    void circle(const ChVector3d& c, const ChVector3d& u, const ChVector3d& v, int n) {
        ChVector3d prev = c + u;
        for (int i = 1; i <= n; ++i) {
            const double t = 2.0 * CH_PI * i / n;
            const ChVector3d p = c + u * std::cos(t) + v * std::sin(t);
            line(prev, p);
            prev = p;
        }
    }
    void box(const ChVector3d& h) {
        for (int axis = 0; axis < 3; ++axis) {
            const int u = (axis + 1) % 3, v = (axis + 2) % 3;
            for (int k = 0; k < 4; ++k) {
                ChVector3d a;
                a[u] = (k & 1) ? h[u] : -h[u];
                a[v] = (k & 2) ? h[v] : -h[v];
                a[axis] = -h[axis];
                ChVector3d b = a;
                b[axis] = h[axis];
                line(a, b);
            }
        }
    }
    void sphere(double r) {
        const ChVector3d x(r, 0, 0), y(0, r, 0), z(0, 0, r), o(0, 0, 0);
        circle(o, x, y, 16);
        circle(o, y, z, 16);
        circle(o, z, x, 16);
    }
    // Chrono の円柱は形状座標系の Z 軸まわり。
    void cylinder(double r, double height) {
        const ChVector3d x(r, 0, 0), y(0, r, 0), h(0, 0, height * 0.5);
        circle(h, x, y, kCircle);
        circle(-h, x, y, kCircle);
        for (const ChVector3d& p : {x, y, -x, -y}) line(p - h, p + h);
    }
    // 三角形の辺。同じ位置の頂点はまとめ、同じ辺は 1 本、平らにつながる辺は省く。
    // 多すぎれば等間隔に抜く。
    void mesh(const ChTriangleMesh& m) {
        std::map<std::array<std::int64_t, 3>, int> index;
        std::vector<ChVector3d> points;
        const auto weld = [&](const ChVector3d& p) {
            const std::array<std::int64_t, 3> key = {std::llround(p.x() * 1e5),
                                                     std::llround(p.y() * 1e5),
                                                     std::llround(p.z() * 1e5)};
            const auto it = index.emplace(key, int(points.size()));
            if (it.second) points.push_back(p);
            return it.first->second;
        };
        struct Edge {
            int a, b;
            ChVector3d normal;
        };
        std::vector<Edge> edges;
        const unsigned int count = m.GetNumTriangles();
        edges.reserve(std::size_t(count) * 3);
        for (unsigned int i = 0; i < count; ++i) {
            const ChTriangle t = m.GetTriangle(i);
            const int v[3] = {weld(t.p1), weld(t.p2), weld(t.p3)};
            ChVector3d n = (t.p2 - t.p1).Cross(t.p3 - t.p1);
            if (!(n.Length() > 1e-16)) continue;  // つぶれた三角形
            n.Normalize();
            for (int k = 0; k < 3; ++k) {
                const int a = v[k], b = v[(k + 1) % 3];
                if (a != b) edges.push_back({std::min(a, b), std::max(a, b), n});
            }
        }
        std::sort(edges.begin(), edges.end(), [](const Edge& x, const Edge& y) {
            return x.a != y.a ? x.a < y.a : x.b < y.b;
        });
        std::vector<std::pair<int, int>> kept;
        for (std::size_t i = 0; i < edges.size();) {
            std::size_t j = i + 1;
            while (j < edges.size() && edges[j].a == edges[i].a && edges[j].b == edges[i].b) ++j;
            const bool flat = j - i == 2 && edges[i].normal.Dot(edges[i + 1].normal) > kFlat;
            if (!flat) kept.push_back({edges[i].a, edges[i].b});
            i = j;
        }
        const std::size_t step = kept.size() / kMaxMeshLines + 1;
        for (std::size_t i = 0; i < kept.size(); i += step) {
            line(points[std::size_t(kept[i].first)], points[std::size_t(kept[i].second)]);
        }
    }

private:
    void push(const ChVector3d& p) {
        const ChVector3d w = frame_.GetPos() + frame_.GetRot().Rotate(p);
        out_.push_back(float(w.x()));
        out_.push_back(float(w.y()));
        out_.push_back(float(w.z()));
    }
    const ChFrame<>& frame_;
    std::vector<float>& out_;
};

void addShape(ChCollisionShape& shape, const ChFrame<>& frame, std::vector<float>& out) {
    Builder b(frame, out);
    switch (shape.GetType()) {
        case ChCollisionShape::Type::BOX:
            b.box(static_cast<ChCollisionShapeBox&>(shape).GetHalflengths());
            break;
        case ChCollisionShape::Type::SPHERE:
            b.sphere(static_cast<ChCollisionShapeSphere&>(shape).GetRadius());
            break;
        case ChCollisionShape::Type::CYLINDER: {
            auto& c = static_cast<ChCollisionShapeCylinder&>(shape);
            b.cylinder(c.GetRadius(), c.GetHeight());
            break;
        }
        case ChCollisionShape::Type::CONVEXHULL: {
#ifdef WIZ_HAVE_HULL_LIBRARY
            auto& h = static_cast<ChCollisionShapeConvexHull&>(shape);
            if (h.GetPoints().size() < 4) break;
            ChTriangleMeshConnected hull;
            bt_utils::ChConvexHullLibraryWrapper().ComputeHull(h.GetPoints(), hull);
            b.mesh(hull);
#endif
            break;
        }
        case ChCollisionShape::Type::TRIANGLEMESH: {
            const auto m = static_cast<ChCollisionShapeTriangleMesh&>(shape).GetMesh();
            if (m) b.mesh(*m);
            break;
        }
        default:
            break;  // この本体が作らない形
    }
}

}  // namespace

namespace wizengine {
namespace physics {

void ColliderLines::collect(std::vector<ColliderBody>& out) {
    out.clear();
    if (cache_.size() < bodies_.count()) cache_.resize(bodies_.count());
    std::size_t total = 0;
    for (std::size_t id = 0; id < bodies_.count(); ++id) {
        Entry& entry = cache_[id];
        const auto& body = bodies_.body(id);
        const auto model = body && bodies_.active(id) ? body->GetCollisionModel() : nullptr;
        if (!model) {
            entry = Entry{};  // 退場したボディの形を握り続けない
            continue;
        }
        if (!body->IsCollisionEnabled()) continue;
        const auto& shapes = model->GetShapeInstances();
        bool same = entry.lines && entry.shapes.size() == shapes.size();
        for (std::size_t i = 0; same && i < shapes.size(); ++i) {
            same = entry.shapes[i] == shapes[i].first;
        }
        if (!same) {
            entry.shapes.clear();
            auto lines = std::make_shared<std::vector<float>>();
            for (const auto& s : shapes) {
                entry.shapes.push_back(s.first);
                addShape(*s.first, s.second, *lines);
            }
            entry.lines = std::move(lines);
        }
        if (entry.lines->empty()) continue;
        total += entry.lines->size() / 6;
        if (total > kMaxLines) {
            if (!warned_) {
                warned_ = true;
                LOGW("physics", "collider outlines exceed %zu lines - the rest is not drawn",
                     kMaxLines);
            }
            break;
        }
        const ChVector3d p = body->GetPos();
        const ChQuaternion<> q = body->GetRot();
        ColliderBody c;
        c.id = id;
        c.pose = {p.x(), p.y(), p.z(), q.e0(), q.e1(), q.e2(), q.e3()};
        c.fixed = body->IsFixed();
        c.lines = entry.lines;
        out.push_back(std::move(c));
    }
}

}  // namespace physics
}  // namespace wizengine
