// 「下に置く」（edit.drop。PHYSICS スレッド）: 選んだ物を真下の面（ほかの物・地面・テレイン）に
// ぴったり載せる。形は設計値から集める = 物理エンジンの種類にも、エディタ中に作り直しを待って
// いるボディ（physDirty）にもよらない。隙間の計算は DropPlacement。
#include "scene/SceneInternal.h"

#include "nodebeam/NodeBeamTypes.h"
#include "scene/DropPlacement.h"
#include "vehicle/VehicleModel.h"

namespace drop = wizengine::drop;

namespace {

drop::Vec3 toVec(const ed::Vec3d& v) { return {v.x, v.y, v.z}; }
drop::Vec3 toVec(const chrono::ChVector3d& v) { return {v.x(), v.y(), v.z()}; }

// 凸包の点に三角形を付ける（重なる物だけで呼ぶ）。作れなければ外接箱で代える。
void triangulate(drop::Shape& s) {
    if (!s.t.empty()) return;
    std::vector<chrono::ChVector3d> points;
    points.reserve(s.v.size());
    for (const auto& p : s.v) points.emplace_back(p.x(), p.y(), p.z());
    const wizengine::CollisionTriangles hull = wizengine::convexHullTriangles(points);
    if (hull.triangles.empty()) {
        drop::Bounds b;
        b.add(s);
        s = drop::box(0.5 * (b.lo + b.hi), drop::Quat::Identity(), 0.5 * (b.hi - b.lo));
        return;
    }
    s.v.clear();
    for (const auto& p : hull.vertices) s.v.push_back(toVec(p));
    s.t = hull.triangles;
}

}  // namespace

// 物 index の形（ワールド）。mover = 動かす側: 車輪も含め、当たり判定の無い物は見た目の形を使う。
std::vector<drop::Shape> Scene::dropShapes(std::size_t index, bool mover) {
    std::vector<drop::Shape> out;
    // 凸包のずれ（hullCenter）はボディと一緒に決まる。作り直しを待っていれば先に作る。
    if (boxes_[index].physDirty && boxes_[index].desc.collision == ed::ShapeKind::Model) {
        rebuildBody(index);
    }
    const GameObject& obj = boxes_[index];
    const ed::BodyDesc& d = obj.desc;
    const drop::Vec3 pos = toVec(d.position);
    const drop::Quat rot =
        scenemath::quatFromEulerDegrees(d.rotation.x, d.rotation.y, d.rotation.z);
    const auto place = [&](const drop::Vec3& local) -> drop::Vec3 {
        return pos + rot * (local - toVec(obj.hullCenter));
    };
    const auto addHull = [&](const std::vector<chrono::ChVector3d>* points) {
        if (!points || points->size() < 4) return false;
        drop::Shape s;
        s.v.reserve(points->size());
        for (const auto& p : *points) s.v.push_back(place(toVec(p)));
        out.push_back(std::move(s));
        return true;
    };
    const auto addLocalBox = [&](const drop::Vec3& lo, const drop::Vec3& hi) {
        out.push_back(drop::box(pos + rot * (0.5 * (lo + hi)), rot, 0.5 * (hi - lo)));
    };
    const auto addBody = [&](ed::ShapeKind kind) {
        if (kind == ed::ShapeKind::None) return;
        if (kind == ed::ShapeKind::Box) {
            out.push_back(drop::box(pos, rot, 0.5 * toVec(d.size)));
            return;
        }
        if (kind == ed::ShapeKind::Trimesh) {
            if (const auto* tm = meshTrimesh(obj.meshIndex)) {
                drop::Shape s;
                s.convex = false;
                s.v.reserve(tm->vertices.size());
                for (const auto& p : tm->vertices) s.v.push_back(place(toVec(p)));
                s.t = tm->triangles;
                out.push_back(std::move(s));
                return;
            }
        }
        if (kind == ed::ShapeKind::Model && d.hullParts) {
            if (const auto* parts = meshParts(obj.meshIndex)) {
                bool any = false;
                for (const auto& p : *parts) any = addHull(&p) || any;
                if (any) return;
            }
        }
        if (kind != ed::ShapeKind::Sphere && addHull(meshHull(obj.meshIndex))) return;
        out.push_back(drop::sphere(pos, 0.5 * d.size.x));
    };

    // ソフトボディは箱か球の外形、ノード＆ビーム構造は静止形状の外接箱。
    addBody(d.hasSoft ? d.shape : d.collision);
    for (const PhysicsWorld::ExtraShape& e : collisionShapes(d)) {
        const drop::Vec3 p = pos + rot * toVec(e.pos);
        const drop::Quat q = rot * drop::Quat(e.rot.e0(), e.rot.e1(), e.rot.e2(), e.rot.e3());
        if (e.sphere) out.push_back(drop::sphere(p, 0.5 * e.size.x()));
        else if (e.cylinder) out.push_back(drop::cylinder(p, q, e.size.x(), 0.5 * e.size.y()));
        else out.push_back(drop::box(p, q, 0.5 * toVec(e.size)));
    }
    if (!d.nodebeam.empty()) {
        wizengine::nodebeam::NodeBeamDesc nb;
        wizengine::nodebeam::Vec3 lo, hi;
        if (editor_.nodeBeamAsset(d.nodebeam, nb) && wizengine::nodebeam::restBounds(nb, lo, hi)) {
            addLocalBox({lo.x, lo.y, lo.z}, {hi.x, hi.y, hi.z});
        }
    }
    if (!mover) return out;

    if (d.hasVehicle) {
        for (const auto& w : wizengine::vehicle::VehicleModel::designWheelPoses(d.vehicle, d.mass)) {
            const drop::Vec3 c(w.attach.x, w.attach.y - w.drop, w.attach.z);
            out.push_back(drop::cylinder(pos + rot * c, rot, w.width, w.radius - w.deflection));
        }
    }
    if (out.empty()) addBody(d.shape);
    if (out.empty() && !d.prefab.empty()) {
        // 見た目だけの部品（メッシュは凸包）。車輪に付く部品は上の車輪の形が代わる。
        ed::PrefabDesc prefab;
        editor_.prefabAsset(d.prefab, prefab);
        for (const ed::PartDesc& part : prefab.parts) {
            if (!part.socket.empty() || !part.visible) continue;
            const drop::Vec3 p = pos + rot * toVec(part.position);
            const drop::Quat q = rot * scenemath::quatFromEulerDegrees(
                                           part.rotation.x, part.rotation.y, part.rotation.z);
            if (part.kind == ed::PartKind::Mesh) {
                const auto* hull = meshHull(meshIndexFor(part.mesh));
                if (!hull || hull->size() < 4) continue;
                drop::Shape s;
                for (const auto& v : *hull) s.v.push_back(p + q * (part.size.x * toVec(v)));
                out.push_back(std::move(s));
            } else if (part.kind == ed::PartKind::Sphere) {
                out.push_back(drop::sphere(p, 0.5 * part.size.x));
            } else if (part.kind == ed::PartKind::Cylinder) {
                out.push_back(drop::cylinder(p, q, part.size.x, 0.5 * part.size.y));
            } else {
                out.push_back(drop::box(p, q, 0.5 * toVec(part.size)));
            }
        }
    }
    return out;
}

void Scene::dropObject(std::size_t index) {
    if (!editor_.isEditor() || index >= boxes_.size() || !boxes_[index].alive) return;
    std::vector<drop::Shape> own = dropShapes(index, /*mover*/ true);
    for (drop::Shape& s : own) triangulate(s);
    drop::Bounds self;
    for (const drop::Shape& s : own) self.add(s);
    drop::Mover mover(std::move(own));
    if (!mover.valid()) {
        editor_.setStatus("形が分からないので下に置けません: #" + std::to_string(index));
        return;
    }

    for (std::size_t i = 0; i < boxes_.size(); ++i) {
        if (i == index || !boxes_[i].alive) continue;
        std::vector<drop::Shape> shapes = dropShapes(i, /*mover*/ false);
        drop::Bounds b;
        for (const drop::Shape& s : shapes) b.add(s);
        if (!mover.overlaps(b) || b.lo.y() > mover.limit()) continue;
        // 動かす物の外枠の中に収まっている物（棚に載せた物など）は台ではない。
        if (b.lo.y() >= self.lo.y() && b.lo.x() >= self.lo.x() && b.hi.x() <= self.hi.x() &&
            b.lo.z() >= self.lo.z() && b.hi.z() <= self.hi.z()) {
            continue;
        }
        for (drop::Shape& s : shapes) {
            drop::Bounds sb;
            sb.add(s);
            if (!mover.overlaps(sb)) continue;
            triangulate(s);
            mover.land(s);
        }
    }

    // テレイン。丸ごと地中にある物（下向きのレイが当たらない）は地表へ上げる。
    wizengine::terrain::TerrainFrame frame;
    std::shared_ptr<const wizengine::terrain::HeightField> field;
    if (hasTerrain_) field = terrainField(&frame);
    if (field && field->valid()) {
        constexpr double kReach = 1.0e5;
        const std::vector<drop::Vec3> samples = mover.bottomSamples();
        const wizengine::terrain::Vec3 down = frame.dirToLocal({0.0, -1.0, 0.0});
        const auto cast = [&](double fromY) {
            bool any = false;
            for (const drop::Vec3& p : samples) {
                double t = 0.0;
                wizengine::terrain::Vec3 n = wizengine::terrain::Vec3::Zero();
                const wizengine::terrain::Vec3 from = frame.toLocal({p.x(), fromY, p.z()});
                if (!field->raycast(from, down, kReach, t, n)) continue;
                mover.consider(p.y(), fromY - t);
                any = true;
            }
            return any;
        };
        const double limit = mover.limit();
        if (!cast(limit)) {
            mover.setLimit(std::numeric_limits<double>::infinity());
            cast(self.hi.y() + 0.5 * kReach);
            mover.setLimit(limit);
        }
    }
    // 地面（物理の床 = 厚さ 1 m の板）。下に何も無ければ、地面より下の物は上へ上げる。
    if (ground_.enabled) {
        chrono::ChVector3d center;
        chrono::ChQuaternion<> q;
        groundBodyPose(center, q);
        const drop::Shape slab =
            drop::box(toVec(center), drop::Quat(q.e0(), q.e1(), q.e2(), q.e3()),
                      drop::Vec3(ground_.half, 0.5, ground_.half));
        mover.land(slab);
        if (!mover.found()) {
            mover.setLimit(std::numeric_limits<double>::infinity());
            mover.land(slab);
        }
    }

    if (!mover.found()) {
        editor_.setStatus("下に載せられる面がありません: #" + std::to_string(index));
        return;
    }
    const double gap = mover.gap();
    if (std::abs(gap) < 1e-6) {
        editor_.setStatus("すでに下の面に載っています: #" + std::to_string(index));
        return;
    }
    const ed::Vec3d p = boxes_[index].desc.position;
    moveObject(index, p.x, p.y - gap, p.z);
    char text[64];
    std::snprintf(text, sizeof(text), "下の面に置きました: #%zu（%+.3f m）", index, -gap);
    editor_.setStatus(text);
}
