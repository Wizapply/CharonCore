#pragma once

#include <array>
#include <cmath>

#include "core/Vec3d.h"
#include "ui/UiLayout.h"  // Rect
#include "ui/UiTypes.h"

// 板の Canvas（camera / world）の置き方（唯一の定義）。Chrono も Filament も知らない。
//
// 板は幅 sizeX × 高さ sizeY（m）の長方形で、Canvas の中身は「高さ = 基準の高さ（設計の画素）、
// 幅 = 基準の高さ × 板の縦横比」として組む（plateCanvasWidth。ビューの縦横比に依らないので
// 全ビューで同じ中身）。設計の座標は overlay と同じく左上が原点・x 右・y 下で、板の上では
// 「右 = 板の右、下 = 板の上の逆」に写す。板の表（読める側）は right × up の向き。
//   world:  中心 = <canvas pos>、向き = <canvas euler>（オイラー角から right / up を出すのは
//           呼び手 = Scene::canvasPlane。変換の向きは scene/SceneMath.h が唯一の定義）。
//           <canvas body> があれば pos / euler はその物のローカル（合成は呼び手。ここへは
//           ワールドの中心と right / up が来る = canvasPlaneAt）。<canvas billboard> があれば
//           向きは見るカメラから決める（billboardAxes。中心はそのまま）。
//   camera: カメラの正面 distance の所に、カメラと同じ向き（right / up = カメラの基底）で。
// 使い手: 描画（UiRenderComponent が plateUnitToWorld を Renderer::setUiCanvasTransform へ）と、
// 当たり（レイと板の交点を designPointOnPlane で設計の座標に直す）。
namespace wizengine {
namespace ui {

struct CanvasPlane {
    Vec3d center;              // 板の中心（ワールド、m）
    Vec3d right{1.0, 0.0, 0.0};  // 板の右（単位ベクトル）
    Vec3d up{0.0, 1.0, 0.0};     // 板の上（単位ベクトル、right と直交）
    double width = kCanvasDefaultSizeX;   // 板の幅（m）
    double height = kCanvasDefaultSizeY;  // 板の高さ（m）
};

namespace planedetail {
inline Vec3d add(const Vec3d& a, const Vec3d& b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline Vec3d sub(const Vec3d& a, const Vec3d& b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline Vec3d scale(const Vec3d& a, double s) { return {a.x * s, a.y * s, a.z * s}; }
inline double dot(const Vec3d& a, const Vec3d& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec3d cross(const Vec3d& a, const Vec3d& b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
}  // namespace planedetail

// 板の Canvas を組む幅（設計の画素）= 基準の高さ × 板の縦横比。
inline double plateCanvasWidth(const CanvasDesc& c) { return c.height * c.sizeX / c.sizeY; }
// 板の Canvas 全体の矩形（設計の画素。overlay の canvasRect に当たる物）。
inline Rect plateCanvasRect(const CanvasDesc& c) { return {0.0, 0.0, plateCanvasWidth(c), c.height}; }

// world の板: ワールドの中心 center と right / up（呼び手が pos / euler と付け先の姿勢から出す）。
inline CanvasPlane canvasPlaneAt(const CanvasDesc& c, const Vec3d& center, const Vec3d& right,
                                 const Vec3d& up) {
    CanvasPlane p;
    p.center = center;
    p.right = right;
    p.up = up;
    p.width = c.sizeX;
    p.height = c.sizeY;
    return p;
}

// ビルボードの板の right / up（唯一の定義）。center = 板の中心、eye / forward / right / up =
// 見るカメラの視点と基底（単位ベクトル）。
//   Full: カメラの right / up そのまま（画面に平行）。
//   Yaw:  up = ワールドの +Y、表（right × up）は中心 → 視点の水平の向き。視点が真上 / 真下
//         （水平の向きが決まらない）ならカメラの向きの逆の水平の成分、それも無ければ
//         カメラの right をそのまま使う。
// None は false（呼び手が euler から出す）。
inline bool billboardAxes(CanvasBillboard mode, const Vec3d& center, const Vec3d& eye,
                          const Vec3d& forward, const Vec3d& right, const Vec3d& up,
                          Vec3d& outRight, Vec3d& outUp) {
    using namespace planedetail;
    if (mode == CanvasBillboard::None) return false;
    if (mode == CanvasBillboard::Full) {
        outRight = right;
        outUp = up;
        return true;
    }
    const Vec3d worldUp{0.0, 1.0, 0.0};
    auto level = [](Vec3d v) {
        v.y = 0.0;
        return v;
    };
    Vec3d n = level(sub(eye, center));
    if (dot(n, n) < 1e-12) n = level(scale(forward, -1.0));
    outUp = worldUp;
    if (dot(n, n) < 1e-12) {
        outRight = level(right);
        const double len = std::sqrt(dot(outRight, outRight));
        outRight = len > 1e-9 ? scale(outRight, 1.0 / len) : Vec3d{1.0, 0.0, 0.0};
        return true;
    }
    n = scale(n, 1.0 / std::sqrt(dot(n, n)));
    outRight = cross(worldUp, n);  // right × up = n
    return true;
}

// camera の板: カメラの視点 eye と基底（forward / right / up は単位ベクトル）から。
inline CanvasPlane cameraCanvasPlane(const CanvasDesc& c, const Vec3d& eye, const Vec3d& forward,
                                     const Vec3d& right, const Vec3d& up) {
    CanvasPlane p;
    p.center = planedetail::add(eye, planedetail::scale(forward, c.distance));
    p.right = right;
    p.up = up;
    p.width = c.sizeX;
    p.height = c.sizeY;
    return p;
}

// 板の表の向き（right × up の単位ベクトル。当たりの平面の法線）。
inline Vec3d planeNormal(const CanvasPlane& p) { return planedetail::cross(p.right, p.up); }

// 板の左上の角（ワールド）。
inline Vec3d planeTopLeft(const CanvasPlane& p) {
    using namespace planedetail;
    return add(sub(p.center, scale(p.right, p.width * 0.5)), scale(p.up, p.height * 0.5));
}

// 「Canvas の高さ = 1 の単位（左上が原点・x 右・y 下）」→ ワールドの 4×4 行列（列優先の
// 16 個 = filament::math::mat4f の並び）。単位の 1 は板の高さ（m）、z は板の表の向き。
inline std::array<float, 16> plateUnitToWorld(const CanvasPlane& p) {
    using namespace planedetail;
    const Vec3d x = scale(p.right, p.height);
    const Vec3d y = scale(p.up, -p.height);
    const Vec3d z = planeNormal(p);
    const Vec3d o = planeTopLeft(p);
    return {float(x.x), float(x.y), float(x.z), 0.0f,  //
            float(y.x), float(y.y), float(y.z), 0.0f,  //
            float(z.x), float(z.y), float(z.z), 0.0f,  //
            float(o.x), float(o.y), float(o.z), 1.0f};
}

// 板の面の上のワールドの点 → Canvas の設計の座標（画素。左上が原点・y 下）。板の外の点は
// 範囲外の座標になる（当たりは呼び手の矩形の判定に任せる）。
inline void designPointOnPlane(const CanvasPlane& p, double designHeight, const Vec3d& world,
                               double& x, double& y) {
    using namespace planedetail;
    const Vec3d rel = sub(world, planeTopLeft(p));
    const double perMetre = p.height > 0.0 ? designHeight / p.height : 0.0;
    x = dot(rel, p.right) * perMetre;
    y = -dot(rel, p.up) * perMetre;
}

// designPointOnPlane の逆: Canvas の設計の座標 (x, y) → 板の面の上のワールドの点。
inline Vec3d worldPointOnPlane(const CanvasPlane& p, double designHeight, double x, double y) {
    using namespace planedetail;
    const double metresPer = designHeight > 0.0 ? p.height / designHeight : 0.0;
    return add(planeTopLeft(p),
               sub(scale(p.right, x * metresPer), scale(p.up, y * metresPer)));
}

// Canvas 全体の矩形（設計の画素。唯一の使い分け）: 板（camera / world）は板の縦横比
// （plateCanvasRect）、overlay はビューの縦横比（canvasRect）。
inline Rect designCanvasRect(const CanvasDesc& c, int viewWidth, int viewHeight) {
    if (isPlateCanvas(c)) return plateCanvasRect(c);
    return canvasRect(c.height, viewWidth, viewHeight);
}

}  // namespace ui
}  // namespace wizengine
