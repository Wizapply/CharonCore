// UI の板（camera / world の Canvas）を、カメラから見た板と、カーソルのレイが当たる所に
// 直す（Scene のメンバの実装だけ）。板の置き方の式は ui/UiPlane.h、オイラー角 → 向きと
// カメラの基底・レイ・画面への投影は scene/SceneMath.h（どちらも唯一の定義）。描画
// （UiRenderComponent）と当たり（UiPointerInput・UiInputComponent）が同じ板を使うための 1 か所。
#include "scene/Scene.h"

#include <algorithm>
#include <cmath>

#include "core/Clock.h"
#include "core/Log.h"
#include "render/Renderer.h"  // 画角（投影）
#include "scene/UiOps.h"      // setCanvasPlacement（ギズモの置き直し）
#include "ui/UiMeshClip.h"

namespace ui = wizengine::ui;

namespace {

wizengine::Vec3d toVec(const scenemath::Vec3& v) { return {v.x(), v.y(), v.z()}; }
scenemath::Vec3 fromVec(const wizengine::Vec3d& v) { return {v.x, v.y, v.z}; }

// 板の大きさと基準の高さが正か（0 の板は置けない）。
bool plateSized(const ui::CanvasDesc& desc) {
    return desc.sizeX > 0.0 && desc.sizeY > 0.0 && desc.height > 0.0;
}

// 板（world は pos / euler と付け先の姿勢から、ビルボードと camera は見る人の基底 basis から）。
// basis は板が見る人で変わるとき（ui::canvasFollowsCamera）だけ使う。
bool planeFrom(const Scene& scene, const ui::CanvasDesc& desc, const scenemath::Basis& basis,
               ui::CanvasPlane& out) {
    if (!plateSized(desc)) return false;
    if (desc.mode == ui::CanvasMode::World) {
        scenemath::Vec3 center;
        scenemath::Quat q;
        if (!scene.worldCanvasFrame(desc, center, q)) return false;  // 付け先の物が無い
        wizengine::Vec3d right = toVec(q * scenemath::Vec3::UnitX());
        wizengine::Vec3d up = toVec(q * scenemath::Vec3::UnitY());
        if (desc.billboard != ui::CanvasBillboard::None) {
            if (!basis.valid) return false;
            ui::billboardAxes(desc.billboard, toVec(center), toVec(basis.eye),
                              toVec(basis.forward), toVec(basis.right), toVec(basis.up), right,
                              up);
        }
        out = ui::canvasPlaneAt(desc, toVec(center), right, up);
        return true;
    }
    if (desc.mode != ui::CanvasMode::Camera || !basis.valid) return false;
    out = ui::cameraCanvasPlane(desc, toVec(basis.eye), toVec(basis.forward), toVec(basis.right),
                                toVec(basis.up));
    return true;
}

// レイ（始点 origin・向き dir）と板 plane の交点の設計の座標と距離。後ろ・平行は false。
bool hitPlaneFrom(const scenemath::Vec3& origin, const scenemath::Vec3& dir,
                  const ui::CanvasPlane& plane, double designHeight, double& px, double& py,
                  double& distance) {
    const double t = scenemath::rayHitsPlane(origin, dir, fromVec(plane.center),
                                             fromVec(ui::planeNormal(plane)));
    if (t < 0.0) return false;
    ui::designPointOnPlane(plane, designHeight, toVec(origin + dir * t), px, py);
    distance = t;
    return true;
}

// 付け先の姿勢 (ap, ar) の上の板の置き場所（唯一の定義。attach = ローカル → ワールド、
// detach = その逆）。付き方 follow = Position は位置だけ足す（向きはワールドのまま）。
void attach(const scenemath::Vec3& ap, const scenemath::Quat& ar, ui::CanvasFollow follow,
            scenemath::Vec3& pos, scenemath::Quat& rot) {
    if (follow == ui::CanvasFollow::Position) {
        pos = ap + pos;
        return;
    }
    pos = ap + ar * pos;
    rot = (ar * rot).normalized();
}
void detach(const scenemath::Vec3& ap, const scenemath::Quat& ar, ui::CanvasFollow follow,
            scenemath::Vec3& pos, scenemath::Quat& rot) {
    if (follow == ui::CanvasFollow::Position) {
        pos = pos - ap;
        return;
    }
    pos = ar.conjugate() * (pos - ap);
    rot = (ar.conjugate() * rot).normalized();
}

// 頭の姿勢が古いとみなす秒（HMD を外した・セッションが止まった）。
constexpr double kHmdHeadStale = 0.5;

// 視点 basis.eye から向き dir のレイと板 plane の交点の設計の座標と距離。後ろ・平行は false。
bool hitPlane(const scenemath::Basis& basis, const scenemath::Vec3& dir,
              const ui::CanvasPlane& plane, double designHeight, double& px, double& py,
              double& distance) {
    return hitPlaneFrom(basis.eye, dir, plane, designHeight, px, py, distance);
}

// 板の選択枠のつまみの大きさを測る、設計の画素での小さな刻み（Canvas の基準の高さに対する
// 割合。投影した 2 点の間の画面の長さから「映像の 1 画素 = 設計の何画素」を出す）。
constexpr double kScaleProbeFraction = 0.01;
// 選択枠を映像へ写すときに残すカメラの前の奥行き（m）。これより手前（とカメラの後ろ）の
// 部分は切る（投影が発散しない範囲。ビューの near クリップとは別 = 枠は overlay に描く）。
constexpr double kFrameMinDepth = 0.01;

}  // namespace

bool Scene::canvasPlane(const ui::CanvasDesc& desc, std::size_t cameraIndex,
                        ui::CanvasPlane& out) const {
    if (cameraIndex >= cameras_.size()) return false;
    // 見る人の基底を読むのは、板が見る人で変わるときだけ（素の world はカメラに依らない）。
    const scenemath::Basis basis =
        ui::canvasFollowsCamera(desc) ? viewBasis(cameraIndex) : scenemath::Basis{};
    return planeFrom(*this, desc, basis, out);
}

scenemath::Basis Scene::viewBasis(std::size_t cameraIndex, bool* fromHead) const {
    if (fromHead) *fromHead = false;
    if (cameraIndex >= cameras_.size()) return {};
    HmdHead head;
    {
        std::lock_guard<std::mutex> lk(canvasAnchorMutex_);
        head = hmdHead_;
    }
    const bool fresh = head.valid && head.camera == cameraIndex &&
                       wizengine::steadyNowSeconds() - head.time < kHmdHeadStale;
    const CameraObject& cam = *cameras_[cameraIndex];
    if (!fresh || !cam.isXr()) return scenemath::cameraBasis(cam);
    if (fromHead) *fromHead = true;
    // トラッキング空間の置き場所（リグの足元と向き = 目を描くのと同じ CameraObject::xrStage）に
    // 頭の姿勢を掛ける。
    namespace veh = wizengine::vehicle;
    const CameraObject::XrStage st = cam.xrStage(head.floorLevel);
    const wizengine::xr::Vec3 eye =
        st.pos + st.rot.rotate(wizengine::xr::Vec3{head.pos[0], head.pos[1], head.pos[2]});
    const veh::Quat q =
        (st.rot * veh::Quat{head.rot[3], head.rot[0], head.rot[1], head.rot[2]}).normalized();
    auto axis = [&q](double x, double y, double z) {
        const wizengine::xr::Vec3 v = q.rotate(wizengine::xr::Vec3{x, y, z});
        return scenemath::Vec3(v.x, v.y, v.z);
    };
    scenemath::Basis b;
    b.eye = scenemath::Vec3(eye.x, eye.y, eye.z);
    b.forward = axis(0.0, 0.0, -1.0);
    b.right = axis(1.0, 0.0, 0.0);
    b.up = axis(0.0, 1.0, 0.0);
    b.valid = true;
    return b;
}

bool Scene::viewPose(std::size_t cameraIndex, ViewPose& out) const {
    out = ViewPose{};
    if (cameraIndex >= cameras_.size()) return false;
    const scenemath::Basis b = viewBasis(cameraIndex, &out.hmd);
    for (int k = 0; k < 3; ++k) out.pos[k] = b.eye[k];
    if (!b.valid) return true;
    // 列 = ローカルの +X（右）・+Y（上）・+Z（後ろ）がワールドのどこを向くか。
    Eigen::Matrix3d m;
    m.col(0) = b.right;
    m.col(1) = b.up;
    m.col(2) = -b.forward;
    const scenemath::Quat q = scenemath::Quat(m).normalized();
    out.rot[0] = q.w();
    out.rot[1] = q.x();
    out.rot[2] = q.y();
    out.rot[3] = q.z();
    out.rotValid = true;
    return true;
}

void Scene::setHmdHead(std::size_t camera, const double pos[3], const double rot[4],
                       bool floorLevel) {
    std::lock_guard<std::mutex> lk(canvasAnchorMutex_);
    hmdHead_.valid = true;
    hmdHead_.camera = camera;
    for (int k = 0; k < 3; ++k) hmdHead_.pos[k] = pos[k];
    for (int k = 0; k < 4; ++k) hmdHead_.rot[k] = rot[k];
    hmdHead_.floorLevel = floorLevel;
    hmdHead_.time = wizengine::steadyNowSeconds();
}

// ---- 付け先（<canvas body="名前">）----------------------------------------------
bool Scene::canvasAnchor(const std::string& body, scenemath::Vec3& pos,
                         scenemath::Quat& rot) const {
    std::lock_guard<std::mutex> lk(canvasAnchorMutex_);
    for (const CanvasAnchor& a : canvasAnchors_) {
        if (a.body != body) continue;
        if (!a.found) return false;
        pos = scenemath::Vec3(a.pose.px, a.pose.py, a.pose.pz);
        rot = scenemath::Quat(a.pose.qw, a.pose.qx, a.pose.qy, a.pose.qz);
        return true;
    }
    return false;  // まだ引いていない名前（次のフレームから）
}

bool Scene::worldCanvasFrame(const ui::CanvasDesc& desc, scenemath::Vec3& center,
                             scenemath::Quat& rot) const {
    center = fromVec(desc.pos);
    rot = scenemath::quatFromEulerDegrees(desc.rot.x, desc.rot.y, desc.rot.z);
    if (!ui::canvasAttached(desc)) return true;
    scenemath::Vec3 ap;
    scenemath::Quat ar;
    if (!canvasAnchor(desc.body, ap, ar)) return false;
    attach(ap, ar, desc.follow, center, rot);
    return true;
}

void Scene::placeCanvasWorld(int canvas, const scenemath::Vec3* pos,
                             const scenemath::Quat* rot) {
    ui::CanvasDesc desc;  // 属性だけ
    if (!ui_.copyCanvasAttrs(canvas, desc) || desc.mode != ui::CanvasMode::World) return;
    scenemath::Vec3 localPos = pos ? *pos : scenemath::Vec3::Zero();
    scenemath::Quat localRot = rot ? *rot : scenemath::Quat::Identity();
    if (ui::canvasAttached(desc)) {
        // 付け先のローカルへ直す（付け先の物が無い板は出ていない = 置き直さない）。
        scenemath::Vec3 ap;
        scenemath::Quat ar;
        if (!canvasAnchor(desc.body, ap, ar)) return;
        // 位置だけを動かすギズモでも、向きの成分は使わない（detach は別々に直す）。
        detach(ap, ar, desc.follow, localPos, localRot);
    }
    const wizengine::Vec3d p = toVec(localPos);
    const wizengine::Vec3d e = toVec(scenemath::eulerDegreesFromQuat(localRot));
    wizengine::uiops::setCanvasPlacement(ui_, canvas, pos ? &p : nullptr, rot ? &e : nullptr);
}

bool Scene::bodyFrameByName(const std::string& body, scenemath::Vec3& pos,
                            scenemath::Quat& rot) const {
    for (std::size_t i = 0; i < boxes_.size(); ++i) {
        if (!boxes_[i].alive || boxes_[i].desc.name != body) continue;
        BodyTransform t;
        if (!latestPose(i, t)) {
            const wizengine::editor::BodyDesc& d = boxes_[i].desc;
            const scenemath::Quat q =
                scenemath::quatFromEulerDegrees(d.rotation.x, d.rotation.y, d.rotation.z);
            t = {d.position.x, d.position.y, d.position.z, q.w(), q.x(), q.y(), q.z()};
        }
        pos = scenemath::Vec3(t.px, t.py, t.pz);
        rot = scenemath::Quat(t.qw, t.qx, t.qy, t.qz);
        return true;
    }
    return false;
}

std::string Scene::keepCanvasPlaceOnRebody(int canvas, const ui::CanvasDesc& before) {
    ui::CanvasDesc now;  // 属性だけ
    if (!ui_.copyCanvasAttrs(canvas, now)) return {};
    const bool world = before.mode == ui::CanvasMode::World && now.mode == ui::CanvasMode::World;
    const bool same = before.body == now.body && (now.body.empty() || before.follow == now.follow);
    if (!world || same) return {};
    // 前の置き場所（ワールド）。前の付け先の物が無かった板は出ていなかったので、書いてある
    // pos / euler をそのままワールドの値として扱う。
    scenemath::Vec3 center = fromVec(before.pos);
    scenemath::Quat rot =
        scenemath::quatFromEulerDegrees(before.rot.x, before.rot.y, before.rot.z);
    scenemath::Vec3 ap;
    scenemath::Quat ar;
    if (!before.body.empty() && bodyFrameByName(before.body, ap, ar)) {
        attach(ap, ar, before.follow, center, rot);
    }
    if (!now.body.empty()) {
        if (!bodyFrameByName(now.body, ap, ar)) {
            return "（" + now.body + " という名前の物がありません。その名前の物ができるまで板は出ません）";
        }
        detach(ap, ar, now.follow, center, rot);
    }
    // 同じ操作で pos / euler も書いていたら、それはもう新しい付け先のローカルの値として
    // 入っている = 上書きしない（before と今の pos / euler が同じときだけ直す）。
    const bool samePlace = before.pos.x == now.pos.x && before.pos.y == now.pos.y &&
                           before.pos.z == now.pos.z && before.rot.x == now.rot.x &&
                           before.rot.y == now.rot.y && before.rot.z == now.rot.z;
    if (!samePlace) return {};
    const wizengine::Vec3d p = toVec(center);
    const wizengine::Vec3d e = toVec(scenemath::eulerDegreesFromQuat(rot));
    wizengine::uiops::setCanvasPlacement(ui_, canvas, &p, &e);
    return {};
}

void Scene::refreshCanvasAnchors() {
    // 板が付いている物の名前（UiState の版が変わったときだけ写す）。前に引いた番号と警告の
    // 印は、名前が残っている物について持ち越す。
    std::vector<std::string> names;
    const bool changed = ui_.copyAttachedBodiesIfChanged(canvasAnchorVersion_, names);
    std::lock_guard<std::mutex> lk(canvasAnchorMutex_);
    if (changed) {
        std::vector<CanvasAnchor> next;
        next.reserve(names.size());
        for (std::string& name : names) {
            CanvasAnchor a;
            for (const CanvasAnchor& old : canvasAnchors_) {
                if (old.body == name) a = old;
            }
            a.body = std::move(name);
            next.push_back(std::move(a));
        }
        canvasAnchors_ = std::move(next);
    }
    for (CanvasAnchor& a : canvasAnchors_) {
        // 名前 → 番号（最初に一致した生きている物）。前の番号がまだ同じ名前ならそのまま。
        auto matches = [this, &a](std::size_t i) {
            return i < boxes_.size() && boxes_[i].alive && boxes_[i].desc.name == a.body;
        };
        if (a.index < 0 || !matches(std::size_t(a.index))) {
            a.index = -1;
            for (std::size_t i = 0; i < boxes_.size() && a.index < 0; ++i) {
                if (matches(i)) a.index = int(i);
            }
        }
        if (a.index < 0) {
            if (!a.warned) {
                LOGW("ui", "canvas body '%s' was not found - the canvas is hidden until a body "
                           "with that name exists", a.body.c_str());
                a.warned = true;
            }
            a.found = false;
            continue;
        }
        a.warned = false;
        a.found = true;
        const std::size_t i = std::size_t(a.index);
        if (i < renderPoses_.size()) {
            a.pose = renderPoses_[i];  // 描くフレームの姿勢（物と同じ補間）
            continue;
        }
        // まだ姿勢の無い物（足した直後のフレーム）は設計の置き場所。
        const wizengine::editor::BodyDesc& d = boxes_[i].desc;
        const scenemath::Quat q =
            scenemath::quatFromEulerDegrees(d.rotation.x, d.rotation.y, d.rotation.z);
        a.pose = {d.position.x, d.position.y, d.position.z, q.w(), q.x(), q.y(), q.z()};
    }
}

bool Scene::canvasPointAt(const ui::CanvasDesc& desc, std::size_t cameraIndex, double ndcX,
                          double ndcY, double& px, double& py, double& distance) const {
    // カメラの基底は 1 回だけ読み（cameraRay）、レイと camera の板の両方をそれから作る
    // （別々に読むと、間でカメラが動いたときに板とレイが別の視点になる）。
    scenemath::Basis basis;
    scenemath::Vec3 dir;
    if (!cameraRay(cameraIndex, ndcX, ndcY, basis, dir)) return false;
    ui::CanvasPlane plane;
    if (!planeFrom(*this, desc, basis, plane)) return false;
    return hitPlane(basis, dir, plane, desc.height, px, py, distance);
}

Scene::UiPlatePoint Scene::plateUnderRay(const wizengine::UiState::Snapshot& snap,
                                         std::size_t cameraIndex,
                                         const scenemath::Vec3& origin,
                                         const scenemath::Vec3& dir, double maxDistance,
                                         ui::CanvasPlane* planeOut) const {
    UiPlatePoint nearest;
    for (std::size_t i = 0; i < snap.canvases.size(); ++i) {
        const ui::CanvasDesc* desc = snap.liveCanvas(int(i));
        const bool plate = desc && ui::isPlateCanvas(*desc);
        if (!plate || !ui::canvasShownOnCamera(*desc, int(cameraIndex))) continue;
        ui::CanvasPlane plane;
        if (!canvasPlane(*desc, cameraIndex, plane)) continue;
        double px = 0.0, py = 0.0, distance = 0.0;
        if (!hitPlaneFrom(origin, dir, plane, desc->height, px, py, distance)) continue;
        const bool onPlate = ui::plateCanvasRect(*desc).contains(px, py);
        const bool nearer = nearest.canvas < 0 || distance < nearest.distance;
        if (!onPlate || !nearer || distance > maxDistance) continue;
        nearest = {int(i), px, py, distance};
        if (planeOut) *planeOut = plane;
    }
    return nearest;
}

Scene::UiPlatePoint Scene::plateUnderCursor(const wizengine::UiState::Snapshot& snap,
                                            std::size_t cameraIndex, double ndcX,
                                            double ndcY) const {
    // カーソルの下にある板（枠の中）のうち、カメラにいちばん近い板だけ = 手前の板は
    // そこにボタンや要素が無くても後ろの板をふさぐ。
    UiPlatePoint nearest;
    for (std::size_t i = 0; i < snap.canvases.size(); ++i) {
        const ui::CanvasDesc* desc = snap.liveCanvas(int(i));
        const bool plate = desc && ui::isPlateCanvas(*desc);
        if (!plate || !ui::canvasShownOnCamera(*desc, int(cameraIndex))) continue;
        double px = 0.0, py = 0.0, distance = 0.0;
        if (!canvasPointAt(*desc, cameraIndex, ndcX, ndcY, px, py, distance)) continue;
        const bool onPlate = ui::plateCanvasRect(*desc).contains(px, py);
        const bool nearer = nearest.canvas < 0 || distance < nearest.distance;
        if (!onPlate || !nearer) continue;
        nearest = {int(i), px, py, distance};
    }
    return nearest;
}

bool Scene::plateView(const ui::CanvasDesc& desc, std::size_t cameraIndex,
                      const ui::Rect& overlay, PlateView& out) const {
    if (cameraIndex >= cameras_.size() || !(overlay.h > 0.0)) return false;
    // 板と投影は同じカメラの読みから（canvasPointAt と同じ理由）。
    out.basis = scenemath::cameraBasis(*cameras_[cameraIndex]);
    if (!out.basis.valid || !planeFrom(*this, desc, out.basis, out.plane)) return false;
    out.designHeight = desc.height;
    out.fov = renderer_.verticalFovDegrees();
    // 縦横比はカーソルのレイ（cameraRay）と同じ 1 か所（renderer_.aspect()）から = 描く枠と
    // 掴める所が同じ投影になる。
    out.aspect = renderer_.aspect();
    out.overlay = overlay;
    return true;
}

bool Scene::PlateView::toOverlay(double x, double y, double& ox, double& oy) const {
    const wizengine::Vec3d world = ui::worldPointOnPlane(plane, designHeight, x, y);
    double ndcX = 0.0, ndcY = 0.0;
    if (!scenemath::projectToNdc(basis, fromVec(world), fov, aspect, ndcX, ndcY)) return false;
    ui::ndcToCanvas(overlay, ndcX, ndcY, ox, oy);
    return true;
}

double Scene::PlateView::depth(double x, double y) const {
    const wizengine::Vec3d world = ui::worldPointOnPlane(plane, designHeight, x, y);
    return (fromVec(world) - basis.eye).dot(basis.forward);
}

bool Scene::plateMeshToOverlay(const ui::CanvasDesc& desc, std::size_t cameraIndex,
                               const ui::Rect& overlay, ui::UiMeshData& mesh) const {
    PlateView view;
    if (!plateView(desc, cameraIndex, overlay, view)) return false;
    // カメラの前（奥行き kFrameMinDepth より先）を、設計の座標の半平面 a x + b y + c >= 0 に
    // 直す（板の上の点の奥行きは設計の座標の 1 次式なので、3 点の奥行きから出せる）。
    const double z0 = view.depth(0.0, 0.0);
    const double a = view.depth(1.0, 0.0) - z0;
    const double b = view.depth(0.0, 1.0) - z0;
    ui::clipMeshToHalfPlane(mesh, a, b, z0 - kFrameMinDepth);
    if (mesh.runs.empty()) return false;
    for (ui::UiVertex& v : mesh.vertices) {
        double ox = 0.0, oy = 0.0;
        if (!view.toOverlay(v.x, v.y, ox, oy)) return false;  // 切った後なので起きない（念のため）
        v.x = float(ox);
        v.y = float(oy);
    }
    return true;
}

bool Scene::plateDesignPerScreenPx(const ui::CanvasDesc& desc, std::size_t cameraIndex,
                                   int viewWidth, int viewHeight, const ui::Rect& rect,
                                   double& scale) const {
    if (viewWidth <= 0 || viewHeight <= 0) return false;
    // 映像の画素の座標（overlay の Canvas の高さ = ビューの高さの画素）へ、点と、そこから
    // 設計の画素で横・縦に少し離れた 2 点を写し、画面の上で長く見える方で割る（板を斜めから
    // 見ても、つまみが画面で小さくなりすぎない）。
    const ui::Rect screen = ui::canvasRect(double(viewHeight), viewWidth, viewHeight);
    PlateView view;
    if (!plateView(desc, cameraIndex, screen, view)) return false;
    const double step = desc.height * kScaleProbeFraction;
    // 測る点: 中心、それがカメラの後ろなら見えている角（要素の一部でも見えていれば測れる）。
    const double samples[5][2] = {{rect.x + rect.w * 0.5, rect.y + rect.h * 0.5},
                                  {rect.x, rect.y},
                                  {rect.x + rect.w, rect.y},
                                  {rect.x, rect.y + rect.h},
                                  {rect.x + rect.w, rect.y + rect.h}};
    for (const auto& s : samples) {
        double x0 = 0.0, y0 = 0.0, x1 = 0.0, y1 = 0.0, x2 = 0.0, y2 = 0.0;
        const bool seen = view.toOverlay(s[0], s[1], x0, y0) &&
                          view.toOverlay(s[0] + step, s[1], x1, y1) &&
                          view.toOverlay(s[0], s[1] + step, x2, y2);
        if (!seen) continue;
        const double longest = std::max(std::hypot(x1 - x0, y1 - y0), std::hypot(x2 - x0, y2 - y0));
        if (!(longest > 0.0)) continue;
        scale = step / longest;
        return true;
    }
    return false;
}

std::array<double, 6> Scene::cameraEyeTarget(std::size_t cameraIndex) const {
    if (cameraIndex >= cameras_.size()) return {};
    const auto eye = cameras_[cameraIndex]->eye();
    const auto target = cameras_[cameraIndex]->target();
    return {eye.x, eye.y, eye.z, target.x, target.y, target.z};
}

bool Scene::newWorldCanvasPlacement(std::size_t cameraIndex, double sizeY, wizengine::Vec3d& pos,
                                    wizengine::Vec3d& euler) const {
    if (cameraIndex >= cameras_.size()) return false;
    const CameraObject& cam = *cameras_[cameraIndex];
    const auto eye = cam.eye();
    const auto target = cam.target();
    // 板の表（+Z）をカメラの方へ向ける（水平の向きだけ = 板は立てたまま）。
    const double toEyeX = eye.x - target.x;
    const double toEyeZ = eye.z - target.z;
    const bool level = toEyeX * toEyeX + toEyeZ * toEyeZ > 0.0;
    const double yaw = level ? std::atan2(toEyeX, toEyeZ) * 180.0 / scenemath::kPi : 0.0;
    pos = {target.x, std::max(target.y, sizeY * 0.5), target.z};
    euler = {0.0, yaw, 0.0};
    return true;
}
