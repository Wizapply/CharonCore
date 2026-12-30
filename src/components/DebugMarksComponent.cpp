#include "components/DebugMarksComponent.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include "document/EditorTypes.h"
#include "physics/PhysicsWorld.h"
#include "render/Renderer.h"
#include "scene/Scene.h"
#include "scene/SceneMath.h"

using filament::math::float3;
namespace ed = wizengine::editor;
using scenemath::Quat;
using scenemath::Vec3;

namespace {

constexpr std::size_t kMaxCenters = 1000;
constexpr std::size_t kMaxContacts = 1500;
// 印の大きさは画面でほぼ一定（カメラからの距離に掛ける）。
constexpr double kCrossSize = 0.012;
constexpr double kContactSize = 0.006;
constexpr double kLineWidth = 0.0022;
constexpr double kForceLength = 0.018;  // 力が 10 倍になるごとに伸びる長さ

bool samePose(const BodyTransform& a, const BodyTransform& b) {
    return a.px == b.px && a.py == b.py && a.pz == b.pz && a.qw == b.qw && a.qx == b.qx &&
           a.qy == b.qy && a.qz == b.qz;
}

bool sameBodies(const std::vector<ColliderBody>& a, const std::vector<ColliderBody>& b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (a[i].id != b[i].id || a[i].lines != b[i].lines || a[i].fixed != b[i].fixed ||
            !samePose(a[i].pose, b[i].pose)) {
            return false;
        }
    }
    return true;
}

void appendLines(const ColliderBody& body, const Vec3& pos, const Quat& rot,
                 std::vector<float3>& out) {
    const std::vector<float>& l = *body.lines;
    const Eigen::Matrix3d m = rot.toRotationMatrix();
    for (std::size_t i = 0; i + 2 < l.size(); i += 3) {
        const Vec3 p = pos + m * Vec3(l[i], l[i + 1], l[i + 2]);
        out.push_back(float3(float(p.x()), float(p.y()), float(p.z())));
    }
}

float3 toFloat3(const Vec3& v) { return float3(float(v.x()), float(v.y()), float(v.z())); }

void segment(std::vector<wizengine::BatchShape>& out, const Vec3& a, const Vec3& b, double width) {
    wizengine::BatchShape s;
    s.a = toFloat3(a);
    s.b = toFloat3(b);
    s.width = float(width);
    out.push_back(s);
}

void cross(std::vector<wizengine::BatchShape>& out, const Vec3& c, double half, double width) {
    for (int k = 0; k < 3; ++k) {
        Vec3 d(0, 0, 0);
        d[k] = half;
        segment(out, c - d, c + d, width);
    }
}

}  // namespace

void DebugMarksComponent::publish(Scene& scene, bool moving) {
    const ed::ViewMarks marks = scene.editor().gizmo().marks;
    if (!marks.centers && !marks.contacts && !marks.colliders) {
        std::lock_guard<std::mutex> lk(mutex_);
        prev_.reset();
        cur_.reset();
        return;
    }
    auto frame = std::make_shared<Frame>();
    PhysicsWorld& physics = scene.physics();
    if (marks.centers) {
        // 組み込みの Chrono はボディの原点 = 重心。重心のずらし（com）が効くのは
        // 物理プラグインだけ。
        const bool offset = physics.backend() == PhysicsBackend::Plugin;
        for (std::size_t i = 0; i < scene.objectCount(); ++i) {
            if (!scene.objectAlive(i)) continue;
            const GameObject& obj = scene.object(i);
            if (obj.desc.fixed || obj.physId == GameObject::kInvalidId ||
                !physics.bodyEnabled(obj.physId)) {
                continue;
            }
            const BodyTransform t = physics.bodyTransform(obj.physId);
            Vec3 p(t.px, t.py, t.pz);
            if (offset) {
                p += Quat(t.qw, t.qx, t.qy, t.qz) *
                     Vec3(obj.desc.com.x, obj.desc.com.y, obj.desc.com.z);
            }
            frame->centers.push_back({i, p.x(), p.y(), p.z()});
            if (frame->centers.size() >= kMaxCenters) break;
        }
    }
    // エディタでは物理を進めないので接触は無い。
    if (marks.contacts && !scene.editor().isEditor()) {
        for (const ContactInfo& c : scene.stepContacts()) {
            if (!c.hasPoint) continue;  // 物理プラグインは点を返さない
            // 力は b が受ける向き。b が固定なら a が受ける側を描く。
            const float s = physics.bodyFixed(c.b) ? -1.0f : 1.0f;
            frame->contacts.push_back({float(c.px), float(c.py), float(c.pz), s * float(c.fx),
                                       s * float(c.fy), s * float(c.fz)});
            if (frame->contacts.size() >= kMaxContacts) break;
        }
    }
    if (marks.colliders) physics.colliderBodies(frame->colliders);

    std::lock_guard<std::mutex> lk(mutex_);
    prev_ = moving ? cur_ : nullptr;
    cur_ = std::move(frame);
}

void DebugMarksComponent::onObjectsCleared(Scene& scene) {
    (void)scene;
    std::lock_guard<std::mutex> lk(mutex_);
    prev_.reset();
    cur_.reset();
}

void DebugMarksComponent::onRender(Scene& scene) {
    FramePtr prev, cur;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        prev = prev_;
        cur = cur_;
    }
    if (!cur && !shown_) return;
    wizengine::Renderer& r = scene.renderer();
    if (!made_) {
        made_ = true;
        const auto layer = wizengine::Renderer::kLayerEditorOnly;
        centerBatch_ = r.addLineBatch(float3(0.05f, 0.75f, 1.0f), kMaxCenters * 3, layer, true);
        contactBatch_ = r.addLineBatch(float3(1.0f, 0.25f, 0.02f), kMaxContacts * 4, layer, true);
        movingSet_ = r.addLineSet(float3(0.0f, 0.55f, 0.03f), true);
        fixedSet_ = r.addLineSet(float3(0.02f, 0.45f, 0.40f), true);
    }
    shown_ = cur != nullptr;
    static const Frame kEmpty;
    const Frame& now = cur ? *cur : kEmpty;
    // 物と同じ割合で補間する（-1 = 補間しないフレーム = 最新をそのまま）。
    const double alpha = scene.renderAlpha();
    const bool lerp = prev && alpha >= 0.0;
    const Vec3 eye = scenemath::cameraBasis(scene.camera(scene.editorCamera())).eye;
    const auto scaleAt = [&](const Vec3& p) { return std::max(0.05, (p - eye).norm()); };

    std::vector<wizengine::BatchShape> shapes;
    for (std::size_t i = 0; i < now.centers.size(); ++i) {
        const Center& c = now.centers[i];
        Vec3 p(c.x, c.y, c.z);
        if (lerp && i < prev->centers.size() && prev->centers[i].object == c.object) {
            const Center& a = prev->centers[i];
            const Vec3 from(a.x, a.y, a.z);
            p = from + (p - from) * alpha;
        }
        const double s = scaleAt(p);
        cross(shapes, p, s * kCrossSize, s * kLineWidth);
    }
    r.setLineBatch(centerBatch_, shapes);

    // 接触はパスごとに別の点なので補間できない。近い方のフレームの点を描く。
    shapes.clear();
    for (const Contact& c : (lerp && alpha < 0.5 ? *prev : now).contacts) {
        const Vec3 p(c.x, c.y, c.z);
        const Vec3 f(c.fx, c.fy, c.fz);
        const double s = scaleAt(p);
        cross(shapes, p, s * kContactSize, s * kLineWidth);
        const double n = f.norm();
        if (n > 0.01) segment(shapes, p, p + f / n * (s * kForceLength * std::log10(1.0 + n)), s * kLineWidth);
    }
    r.setLineBatch(contactBatch_, shapes);

    points_.clear();
    std::vector<ColliderBody> fixed;
    for (std::size_t i = 0; i < now.colliders.size(); ++i) {
        const ColliderBody& b = now.colliders[i];
        if (b.fixed) {
            fixed.push_back(b);
            continue;
        }
        Vec3 p(b.pose.px, b.pose.py, b.pose.pz);
        Quat q(b.pose.qw, b.pose.qx, b.pose.qy, b.pose.qz);
        if (lerp && i < prev->colliders.size() && prev->colliders[i].id == b.id) {
            const BodyTransform& a = prev->colliders[i].pose;
            const Vec3 from(a.px, a.py, a.pz);
            p = from + (p - from) * alpha;
            q = Quat(a.qw, a.qx, a.qy, a.qz).slerp(alpha, q);
        }
        appendLines(b, p, q, points_);
    }
    r.setLineSet(movingSet_, points_);
    if (!sameBodies(fixed, fixedSent_)) {
        points_.clear();
        for (const ColliderBody& b : fixed) {
            appendLines(b, Vec3(b.pose.px, b.pose.py, b.pose.pz),
                        Quat(b.pose.qw, b.pose.qx, b.pose.qy, b.pose.qz), points_);
        }
        r.setLineSet(fixedSet_, points_);
        fixedSent_ = std::move(fixed);
    }
}
