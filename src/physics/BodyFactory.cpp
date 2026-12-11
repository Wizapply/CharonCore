// ボディの組み立て: 形ごとの追加・追加の当たり形状・形の記録の作成。

#include "physics/BodyFactory.h"
#include "physics/BodyRegistry.h"
#include "physics/ChronoCompat.h"
#include "physics/ChronoMath.h"
#include "physics/ContactMaterials.h"
#include "physics/MeshCollision.h"
#include "physics/PhysicsSystem.h"
#include "physics/Sleeping.h"
#include "physics/TerrainConvert.h"
#include "core/Log.h"
#include "terrain/TerrainContact.h"

#include <chrono/collision/ChCollisionModel.h>
#ifdef WIZ_HAVE_COLLISION_SHAPES
#include <chrono/collision/ChCollisionShapeBox.h>
#include <chrono/collision/ChCollisionShapeConvexHull.h>
#include <chrono/collision/ChCollisionShapeSphere.h>
#endif
#ifdef WIZ_HAVE_CYLINDER_SHAPE
#include <chrono/collision/ChCollisionShapeCylinder.h>
#endif
#ifdef WIZ_HAVE_TRIMESH_SHAPE
#include <chrono/collision/ChCollisionShapeTriangleMesh.h>
#endif
#include <chrono/collision/bullet/ChCollisionUtilsBullet.h>  // 凸包の体積重心
#include <chrono/core/ChMatrix33.h>
#include <chrono/geometry/ChTriangleMeshConnected.h>
#include <chrono/physics/ChBody.h>
#include <chrono/physics/ChBodyEasy.h>
#include <chrono/physics/ChContactMaterial.h>
#include <chrono/physics/ChSystem.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <vector>

using namespace chrono;
using namespace wizengine::physics::compat;

namespace wterrain = wizengine::terrain;

namespace wizengine {
namespace physics {

namespace {

// 球 1 個の形（ボディローカルの原点）。
wterrain::ShapeProxy sphereShape(double radius) {
    wterrain::ShapeProxy sp;
    sp.kind = wterrain::ShapeProxy::Kind::Sphere;
    sp.radius = radius;
    return sp;
}

// 箱 1 個の形（各辺の長さ sx, sy, sz。ボディローカルの原点）。
wterrain::ShapeProxy boxShape(double sx, double sy, double sz) {
    wterrain::ShapeProxy sp;
    sp.kind = wterrain::ShapeProxy::Kind::Box;
    sp.halfExtents = wterrain::Vec3(sx * 0.5, sy * 0.5, sz * 0.5);
    return sp;
}

// 箱の慣性（各辺の長さ L の均質な箱、質量 m）。
ChVector3d boxInertia(double m, const double L[3]) {
    return ChVector3d(m / 12.0 * (L[1] * L[1] + L[2] * L[2]),
                      m / 12.0 * (L[0] * L[0] + L[2] * L[2]),
                      m / 12.0 * (L[0] * L[0] + L[1] * L[1]));
}

// 追加の当たり形状（attachExtraShapes が実際に足す形と同じもの）を proxy へ。
// 箱は各辺の長さ、球は x = 直径、円柱は x = 長さ（軸 X）・y = 直径。
void appendExtraProxies(const std::vector<ExtraShape>& extras,
                        wterrain::BodyProxy& proxy) {
#ifdef WIZ_HAVE_COLLISION_SHAPES
    for (const ExtraShape& s : extras) {
        wterrain::ShapeProxy sp;
        if (s.cylinder) {
#ifdef WIZ_HAVE_CYLINDER_SHAPE
            // ShapeProxy の円柱も形のローカル X が軸（部品の円柱と同じ）なので、
            // Chrono の形に重ねる「Z を X へ」の回転は要らない。
            sp.kind = wterrain::ShapeProxy::Kind::Cylinder;
            sp.radius = s.size.y() * 0.5;
            sp.halfLength = s.size.x() * 0.5;
#else
            continue;  // 当たり形状にならない（attachExtraShapes と同じ）
#endif
        } else if (s.sphere) {
            sp = sphereShape(s.size.x() * 0.5);
        } else {
            sp = boxShape(s.size.x(), s.size.y(), s.size.z());
        }
        sp.position = toTerrainVec(s.pos);
        sp.rotation = toTerrainMat(ChMatrix33<>(s.rot));
        proxy.shapes.push_back(sp);
    }
#else
    (void)extras;
    (void)proxy;
#endif
}

// テレインの接触に使う点の上限（凸包・三角メッシュの頂点）。凸包の入力
// （MeshCollision::loadCollisionPoints の既定 512）と同じ桁。1 ボディの判定は
// 点数 × 約 100 ns なので、512 点でも 0.05 ms。接触として残るのは深い順 16 点。
constexpr std::size_t kTerrainMaxProxyPoints = 512;

// 点の集合（ボディローカル）1 個の形。
wterrain::ShapeProxy pointsShapeProxy(const std::vector<ChVector3d>& pts) {
    wterrain::ShapeProxy sp;
    sp.kind = wterrain::ShapeProxy::Kind::Points;
    sp.points.reserve(pts.size());
    for (const auto& p : pts) sp.points.push_back(toTerrainVec(p));
    return sp;
}

// AddBody の**前**に呼ぶ: 衝突レイヤ（ファミリ）と重力オフ。
void prepareBody(ChBody& body, const BodyOptions& options) {
    // 衝突レイヤ（ファミリ 0〜7）。レイヤ 0 で除外無しなら既定のまま触らない。
    // 衝突系へ登録する前（AddBody の前）に呼ぶこと - 登録後の変更は Bullet が
    // モデルを Remove / Add し直し、Multicore の衝突系は Remove が未実装で
    // 例外を投げる。
    if (options.layer != 0 || options.nocollide != 0) {
        static bool warned = false;
        bool ok = true;
        if (auto model = body.GetCollisionModel()) {
            const int layer = std::max(0, std::min(kCollisionLayerCount - 1, options.layer));
            // レイヤ 0 は Chrono の既定ファミリなので触らない（ソフトボディの
            // 粒子は先に 8〜15 を付けてここへ来る - 上書きしない）。
            if (layer != 0) ok = setFamilyOf(&*model, layer, 0) && ok;
            for (int L = 0; L < kCollisionLayerCount; ++L) {
                if (options.nocollide & (1u << L)) ok = disallowFamily(&*model, L, 0) && ok;
            }
        }
        if (!ok && !warned) {
            warned = true;
            LOGW("physics", "this Chrono has no collision family API - collision "
                            "layers are ignored");
        }
    }
    // 重力オフ: Chrono に per-body の口があれば使う（9.0 には無い）。無くても
    // GravityOverride::cancel が重力ぶんを毎ステップ打ち消すので、どちらでも効く。
    if (!options.gravity) setUseGravity(&body, false, 0);
    // 慣性の指定（0 以下の成分は形と質量から出した値のまま）。
    const ChVector3d& in = options.inertia;
    if (in.x() > 0.0 || in.y() > 0.0 || in.z() > 0.0) {
        const ChVector3d cur = body.GetInertiaXX();
        body.SetInertiaXX(ChVector3d(in.x() > 0.0 ? in.x() : cur.x(),
                                     in.y() > 0.0 ? in.y() : cur.y(),
                                     in.z() > 0.0 ? in.z() : cur.z()));
    }
    // 重心のずらしは組み込みの物理（ChBody の原点 = 重心）には無い。1 度だけ知らせて無視する。
    if (options.comOffset.Length2() > 0.0) {
        static bool warned = false;
        if (!warned) {
            warned = true;
            LOGW("physics", "center of mass offset (com) needs a physics plugin - ignored by the "
                            "built-in physics");
        }
    }
}

// 追加の当たり形状を本体に足す（AddBody の前に呼ぶ）。
void attachExtraShapes(ChBody& body, const std::vector<ExtraShape>& extras,
                       const std::shared_ptr<ChContactMaterial>& mat) {
    if (extras.empty()) return;
    static bool warned = false;
    static bool warnedCylinder = false;
    bool ok = true;
#ifdef WIZ_HAVE_COLLISION_SHAPES
    for (const ExtraShape& s : extras) {
        std::shared_ptr<ChCollisionShape> shape;
        ChQuaternion<> rot = s.rot;
        if (s.cylinder) {
            // Chrono の円柱は形状座標系の Z 軸が軸。部品の円柱は X 軸なので
            // 「Z を X へ」の回転を部品の回転に重ねる。
#ifdef WIZ_HAVE_CYLINDER_SHAPE
            shape = chrono_types::make_shared<ChCollisionShapeCylinder>(
                mat, s.size.y() * 0.5, s.size.x());
            rot = s.rot * quatFromAxis(Axis::Z, ChVector3d(1, 0, 0));
#else
            if (!warnedCylinder) {
                warnedCylinder = true;
                LOGW("physics", "this Chrono build has no cylinder collision shape - "
                                "cylinder parts with collide=\"true\" are visual only");
            }
            continue;
#endif
        } else if (s.sphere) {
            shape = chrono_types::make_shared<ChCollisionShapeSphere>(mat, s.size.x() * 0.5);
        } else {
            shape = chrono_types::make_shared<ChCollisionShapeBox>(mat, s.size.x(),
                                                                   s.size.y(), s.size.z());
        }
        ok = addShapeImpl(body, shape, ChFrame<>(s.pos, rot), 0) && ok;
    }
#else
    ok = false;
#endif
    if (!ok && !warned) {
        warned = true;
        LOGW("physics", "this Chrono build has no compound collision shapes - "
                        "prefab parts with collide=\"true\" are visual only");
    }
}

}  // namespace

std::size_t BodyFactory::finish(const std::shared_ptr<ChBody>& body, const BodyAddInfo& info) {
    sleeping_.configure(*body, info.allowSleeping);
    prepareBody(*body, info.options);
    system_.sys()->AddBody(body);
    return bodies_.add(body, info);
}

wterrain::BodyProxy BodyFactory::sphereProxy(double radius) {
    wterrain::BodyProxy proxy;
    proxy.shapes.push_back(sphereShape(radius));
    return proxy;
}

std::size_t BodyFactory::addSphere(double radius, double density,
                                   const ChVector3d& pos,
                                   const ChQuaternion<>& rot, bool fixed,
                                   const std::vector<ExtraShape>& extras,
                                   const BodyOptions& options) {
    const auto mat = materials_.materialFor(options);
    auto b = chrono_types::make_shared<ChBodyEasySphere>(
        radius, density, /*visualize*/ true, /*collide*/ true, mat);
    attachExtraShapes(*b, extras, mat);
    b->SetPos(pos);
    b->SetRot(rot);
    b->SetFixed(fixed);
    b->EnableCollision(true);
    // テレインの接触用の形の記録（本体の球 + 追加の当たり形状）。
    wterrain::BodyProxy proxy = sphereProxy(radius);
    appendExtraProxies(extras, proxy);
    return finish(b, {options, mat, /*allowSleeping*/ true, &proxy});
}

std::size_t BodyFactory::addBox(double sx, double sy, double sz, double density,
                                const ChVector3d& pos,
                                const ChQuaternion<>& rot, bool fixed,
                                const std::vector<ExtraShape>& extras,
                                const BodyOptions& options) {
    const auto mat = materials_.materialFor(options);
    auto b = chrono_types::make_shared<ChBodyEasyBox>(
        sx, sy, sz, density, /*visualize*/ true, /*collide*/ true, mat);
    attachExtraShapes(*b, extras, mat);
    b->SetPos(pos);
    b->SetRot(rot);
    b->SetFixed(fixed);
    b->EnableCollision(true);
    // テレインの接触用の形の記録（本体の箱 + 追加の当たり形状）。
    wterrain::BodyProxy proxy;
    proxy.shapes.push_back(boxShape(sx, sy, sz));
    appendExtraProxies(extras, proxy);
    return finish(b, {options, mat, /*allowSleeping*/ true, &proxy});
}

std::size_t BodyFactory::addTriangleMesh(const std::vector<ChVector3d>& vertices,
                                         const std::vector<std::array<int, 3>>& triangles,
                                         double mass, const ChVector3d& pos,
                                         const ChQuaternion<>& rot, bool fixed,
                                         const std::vector<ExtraShape>& extras,
                                         const BodyOptions& options) {
#if defined(WIZ_HAVE_COLLISION_SHAPES) && defined(WIZ_HAVE_TRIMESH_SHAPE)
    if (vertices.empty() || triangles.empty()) return kInvalidId;
    auto mesh = chrono_types::make_shared<ChTriangleMeshConnected>();
    mesh->GetCoordsVertices() = vertices;
    auto& tris = mesh->GetIndicesVertexes();
    tris.reserve(triangles.size());
    double lo[3] = {1e9, 1e9, 1e9}, hi[3] = {-1e9, -1e9, -1e9};
    for (const auto& v : vertices) {
        const double c[3] = {v.x(), v.y(), v.z()};
        for (int a = 0; a < 3; ++a) {
            lo[a] = std::min(lo[a], c[a]);
            hi[a] = std::max(hi[a], c[a]);
        }
    }
    for (const auto& t : triangles) {
        if (t[0] < 0 || t[1] < 0 || t[2] < 0 || std::size_t(t[0]) >= vertices.size() ||
            std::size_t(t[1]) >= vertices.size() || std::size_t(t[2]) >= vertices.size()) {
            continue;
        }
        tris.push_back(ChVector3i(t[0], t[1], t[2]));
    }
    if (tris.empty()) return kInvalidId;

    const auto mat = materials_.materialFor(options);
    auto b = chrono_types::make_shared<ChBody>();
    const double m = std::max(mass, 1e-3);
    b->SetMass(m);
    // 慣性は外接箱の均質な箱として（凹メッシュの体積は当てにならない）。
    double L[3];
    for (int a = 0; a < 3; ++a) L[a] = std::max(hi[a] - lo[a], 0.01);
    b->SetInertiaXX(boxInertia(m, L));
    // 三角メッシュ形状: is_static = 固定なら true（Bullet が静的メッシュとして
    // 最適化する）、is_convex = false（凹形状のため）。sphere_swept は 0。
    auto shape = chrono_types::make_shared<ChCollisionShapeTriangleMesh>(
        mat, mesh, fixed, /*is_convex*/ false, /*sphere_swept*/ 0.0);
    if (!addShapeImpl(*b, shape, ChFrame<>(), 0)) return kInvalidId;
    attachExtraShapes(*b, extras, mat);
    b->SetPos(pos);
    b->SetRot(rot);
    b->SetFixed(fixed);
    b->EnableCollision(true);
    wterrain::BodyProxy proxy;
    if (!fixed) {
        LOGW("physics", "triangle-mesh body is not fixed - concave mesh vs mesh "
                        "collision is slow (GImpact); prefer fixed=\"true\"");
        // テレインの接触: 頂点（ボディローカル。ChBody の原点 = 頂点の原点）を
        // 間引いて点の集合に + 追加の当たり形状。固定の物はテレインと接触を
        // 作らないので記録しない（大きな固定の器・トンネルの頂点列を持たない）。
        // 走行中に固定を外された物は安全網（AABB）になる。
        proxy.shapes.push_back(pointsShapeProxy(decimatePoints(vertices, kTerrainMaxProxyPoints)));
        appendExtraProxies(extras, proxy);
    }
    return finish(b, {options, mat, /*allowSleeping*/ true, fixed ? nullptr : &proxy});
#else
    (void)vertices; (void)triangles; (void)mass; (void)pos; (void)rot; (void)fixed;
    (void)extras; (void)options;
    static bool warned = false;
    if (!warned) {
        warned = true;
        LOGW("physics", "this Chrono build has no triangle-mesh collision shape - "
                        "collision=\"trimesh\" falls back to the convex hull");
    }
    return kInvalidId;
#endif
}

std::size_t BodyFactory::addFrame(double mass, const ChVector3d& pos,
                                  const ChQuaternion<>& rot, bool fixed,
                                  const std::vector<ExtraShape>& extras,
                                  const BodyOptions& options, bool terrainContact) {
    const auto mat = materials_.materialFor(options);
    auto b = chrono_types::make_shared<ChBody>();
    const double m = std::max(mass, 1e-3);
    b->SetMass(m);
    // 慣性: 追加形状の外接箱（回転は無視、ローカルの軸に沿った箱）を
    // 均質な箱として。無ければ 0.5 m の箱（フレームだけなら動かないので
    // 値はほぼ効かない）。
    double lo[3] = {1e9, 1e9, 1e9}, hi[3] = {-1e9, -1e9, -1e9};
    for (const ExtraShape& e : extras) {
        const double hx = e.size.x() * 0.5;  // 球は直径、箱は辺 = どちらも半分
        const double hy = e.sphere ? e.size.x() * 0.5 : e.size.y() * 0.5;
        const double hz = e.sphere ? e.size.x() * 0.5 : e.size.z() * 0.5;
        const double c[3] = {e.pos.x(), e.pos.y(), e.pos.z()};
        const double h[3] = {hx, hy, hz};
        for (int a = 0; a < 3; ++a) {
            lo[a] = std::min(lo[a], c[a] - h[a]);
            hi[a] = std::max(hi[a], c[a] + h[a]);
        }
    }
    double L[3] = {0.5, 0.5, 0.5};
    if (!extras.empty()) {
        for (int a = 0; a < 3; ++a) L[a] = std::max(hi[a] - lo[a], 0.01);
    }
    b->SetInertiaXX(boxInertia(m, L));
    attachExtraShapes(*b, extras, mat);
    b->SetPos(pos);
    b->SetRot(rot);
    b->SetFixed(fixed);
    if (!extras.empty()) b->EnableCollision(true);
    wterrain::BodyProxy proxy;
    if (terrainContact && !extras.empty()) {
        // テレインの接触: 追加の当たり形状（箱・球・円柱）だけ。extras が空の
        // フレームは当たり判定が無いので、テレインにも当たらない。
        appendExtraProxies(extras, proxy);
    }
    return finish(b, {options, mat, /*allowSleeping*/ true, proxy.shapes.empty() ? nullptr : &proxy});
}

std::size_t BodyFactory::addConvexHull(
    const std::vector<ChVector3d>& points, double mass,
    const ChVector3d& pos, const ChQuaternion<>& rot,
    const std::vector<ExtraShape>& extras, ChVector3d* hullCenter,
    const BodyOptions& options) {
    const auto mat = materials_.materialFor(options);
    // 凸包の体積重心を先に求める。ChBodyEasyConvexHull は内部で同じ計算を
    // して頂点をここへ寄せる（ボディの原点 = 重心）ので、呼び出し側が
    // 見た目を同じだけずらせるように返す。Chrono と同じ道具（Bullet の
    // 凸包 + 三角メッシュの質量特性）で出すから、寄せ量と一致する。
    ChVector3d center(0.0, 0.0, 0.0);
    if (points.size() >= 4) {
        chrono::ChTriangleMeshConnected hull;
        chrono::bt_utils::ChConvexHullLibraryWrapper wrapper;
        wrapper.ComputeHull(points, hull);
        double volume = 0.0;
        chrono::ChMatrix33<> inertia;
        hull.ComputeMassProperties(true, volume, center, inertia);
    }
    if (hullCenter) *hullCenter = center;

    // visualize=false: glTF のモデルは自前のレンダラが描くので、Chrono の
    // 見た目のアセットはここでは使わない。
    //
    // Chrono のコンストラクタは点を const でない参照で受け、その場で平行移動する
    // （重心を質量中心へ寄せる）- だから手元に写す: 呼び出し側の点群は
    // すべてのボディで共有していて、書き換えてはいけない。
    //
    // 密度 1 で作って、あとから文書の質量へ合わせる。凸包の体積はモデルの
    // 大きさ次第（文書の size とは無関係）なので、密度から出すと質量が
    // 桁違いになる - 以前は 1 m のモデルに size 0.05 を書くと 100 kg 超の
    // 「りんご」ができて、触れた物を弾き飛ばしていた。
    std::vector<ChVector3d> local = points;
    auto b = chrono_types::make_shared<ChBodyEasyConvexHull>(
        local, /*density*/ 1.0, /*visualize*/ false, /*collide*/ true, mat);
    const double unitMass = b->GetMass();  // 密度 1 なので = 凸包の体積
    if (unitMass > 1e-12 && std::isfinite(unitMass)) {
        // 慣性は Chrono が凸包から出した形（密度 1）のまま、質量の比で伸縮。
        b->SetInertia(b->GetInertia() * (mass / unitMass));
    } else {
        // 退化した凸包（平ら・点が 4 個未満）: 外接半径の球として扱う。
        double r2 = 1e-6;
        for (const auto& p : points) {
            const ChVector3d d = p - center;
            r2 = std::max(r2, d.x() * d.x() + d.y() * d.y() + d.z() * d.z());
        }
        const double i = 0.4 * mass * r2;
        b->SetInertiaXX(ChVector3d(i, i, i));
        LOGW("physics",
             "convex hull is degenerate (%zu points) - using a sphere inertia",
             points.size());
    }
    b->SetMass(mass);
    // 部品の位置は「寄せる前の原点」基準のまま = 原点が重心から離れた
    // モデルではそのぶんずれる（見た目は hullCenter で合わせるが、複合形状
    // の部品までは動かさない）。
    attachExtraShapes(*b, extras, mat);
    b->SetPos(pos);
    b->SetRot(rot);
    b->SetFixed(false);
    b->EnableCollision(true);
    // テレインの接触: Chrono が当たり形状にした凸包の頂点そのもの
    // （GetMesh = 体積重心へ寄せた後 = ボディローカル。ChBodyEasyConvexHull が
    // 衝突形状に渡す points_reduced と同じ列）。寄せる前の点を使うなら
    // 「p − center」になるが、こちらは Chrono の形と完全に一致する。
    // 凸包が作れなかった（点が 4 個未満・退化 = 頂点が空）ときは Chrono 側にも
    // 凸包の当たり形状が無いので、記録しない（テレインにも当てない）。
    // 追加の当たり形状は attachExtraShapes と同じ置き場（ボディ原点 = 重心
    // 基準。寄せる前の原点基準ではない）なので、そのまま足す。
    std::vector<ChVector3d> hullPts;
    if (const auto mesh = b->GetMesh()) hullPts = mesh->GetCoordsVertices();
    wterrain::BodyProxy proxy;
    if (!hullPts.empty())
        proxy.shapes.push_back(pointsShapeProxy(decimatePoints(hullPts, kTerrainMaxProxyPoints)));
    appendExtraProxies(extras, proxy);
    return finish(b, {options, mat, /*allowSleeping*/ true, proxy.shapes.empty() ? nullptr : &proxy});
}

std::size_t BodyFactory::addConvexParts(
    const std::vector<std::vector<ChVector3d>>& parts, double mass, const ChVector3d& pos,
    const ChQuaternion<>& rot, const std::vector<ExtraShape>& extras, ChVector3d* hullCenter,
    const BodyOptions& options) {
#ifdef WIZ_HAVE_COLLISION_SHAPES
    // 部品ごとに凸包を組み、体積・一次モーメント・原点まわりの慣性（密度 1）を足す。
    // 重なりは数え直さない（凸分解の部品はほぼ重ならない）。
    struct Hull {
        std::vector<ChVector3d> pts;  // 凸包の頂点（ボディのローカル、寄せる前）
    };
    std::vector<Hull> hulls;
    double volume = 0.0;
    ChVector3d moment(0.0, 0.0, 0.0);
    chrono::ChMatrix33<> inertiaO;  // 原点まわり
    inertiaO.setZero();
    for (const auto& p : parts) {
        if (p.size() < 4) continue;
        chrono::ChTriangleMeshConnected hull;
        chrono::bt_utils::ChConvexHullLibraryWrapper wrapper;
        wrapper.ComputeHull(p, hull);
        double v = 0.0;
        ChVector3d c;
        chrono::ChMatrix33<> io;
        hull.ComputeMassProperties(/*bodyCoords*/ false, v, c, io);
        if (!(v > 1e-12) || !std::isfinite(v)) continue;  // 退化した部品は当たりにも使わない
        volume += v;
        moment += c * v;
        inertiaO += io;
        hulls.push_back({hull.GetCoordsVertices()});
    }
    if (hulls.empty() || !(volume > 1e-12)) return kInvalidId;
    const ChVector3d center = moment / volume;
    // 原点まわりの慣性を重心まわりへ（平行軸の定理を逆に使う）。
    chrono::ChMatrix33<> ic = inertiaO;
    const double cx = center.x(), cy = center.y(), cz = center.z();
    ic(0, 0) -= volume * (cy * cy + cz * cz);
    ic(1, 1) -= volume * (cz * cz + cx * cx);
    ic(2, 2) -= volume * (cx * cx + cy * cy);
    ic(0, 1) += volume * cx * cy;
    ic(1, 0) = ic(0, 1);
    ic(0, 2) += volume * cz * cx;
    ic(2, 0) = ic(0, 2);
    ic(1, 2) += volume * cy * cz;
    ic(2, 1) = ic(1, 2);
    if (hullCenter) *hullCenter = center;

    const auto mat = materials_.materialFor(options);
    auto b = chrono_types::make_shared<ChBody>();
    const double m = std::max(mass, 1e-3);
    b->SetMass(m);
    b->SetInertia(ic * (m / volume));
    // ボディの原点 = 重心（addConvexHull と同じ寄せ方。見た目は hullCenter で合わせる）。
    std::vector<ChVector3d> proxyPts;
    for (Hull& h : hulls) {
        for (auto& q : h.pts) q -= center;
        auto shape = chrono_types::make_shared<chrono::ChCollisionShapeConvexHull>(mat, h.pts);
        if (!addShapeImpl(*b, shape, ChFrame<>(), 0)) return kInvalidId;
        proxyPts.insert(proxyPts.end(), h.pts.begin(), h.pts.end());
    }
    attachExtraShapes(*b, extras, mat);
    b->SetPos(pos);
    b->SetRot(rot);
    b->SetFixed(false);
    b->EnableCollision(true);
    // テレインの接触: 部品の頂点を合わせて間引いた点の集合（外形の近似）+ 追加の当たり形状。
    wterrain::BodyProxy proxy;
    proxy.shapes.push_back(pointsShapeProxy(decimatePoints(proxyPts, kTerrainMaxProxyPoints)));
    appendExtraProxies(extras, proxy);
    LOGI("physics", "convex parts body: %zu parts, volume %.6f m^3, center (%.4f, %.4f, %.4f)",
         hulls.size(), volume, cx, cy, cz);
    return finish(b, {options, mat, /*allowSleeping*/ true, &proxy});
#else
    (void)parts; (void)mass; (void)pos; (void)rot; (void)extras; (void)hullCenter; (void)options;
    return kInvalidId;
#endif
}

}  // namespace physics
}  // namespace wizengine
