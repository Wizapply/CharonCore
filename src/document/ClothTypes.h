#pragma once

// ---- 布（<worldbody> の <cloth>）---------------------------------------------
// カーテン・旗・のれんのような「一辺を留めて垂らす布」。**見た目だけの物**で、
// シーンの剛体とは力をやり取りしない（当たるのは <plane> で書いた面だけ）。
// 動力学は Chrono の FEA（三角形の薄板シェル ChElementShellBST + Kirchhoff 材料）で、
// 布 1 枚ごとに主の物理とは別の系を持ち、付け先（body）の座標系で解く
// （physics/ClothSim、components/ClothComponent）。
//
// 布のローカル座標: 原点 = 上の辺の中央、+X = 幅、-Y = 垂れる向き、+Z = 表。
// pos / euler は付け先（body、world = -1）のローカルでの置き場所。
//
//   <cloth name="curtain1" body="room" pos="1.2 2.1 -4.9" euler="0 0 0" size="1.1 2.0"
//          segments="8 14" pin="top" density="0.3" stretch="1000" bend="0.0001"
//          damping="0.01" drag="1" pleats="6" pleatdepth="0.03" rate="50"
//          rgba="0.8 0.75 0.7 1" roughness="0.9">
//     <plane pos="0 0 -5.0" normal="0 0 1"/>   <!-- 付け先のローカル。布はこの面の表側に留まる -->
//   </cloth>
//
// 値の意味:
//   size       幅 高さ (m)
//   segments   解く格子の分割（横 縦）。細かいほど重い（1 枚 8×14 で 1 ステップ 約 5 ms）
//   pin        留める所: top = 上の辺の全部、corners = 上の 2 つの角、none = 留めない
//   density    面密度 (kg/m²)。厚手のカーテン 0.3、レース 0.08 くらい
//   stretch    伸びの剛性 (N/m = ヤング率 × 厚み)。大きいほど伸びないが、解く刻みが細かくなる
//   bend       曲げの剛性 (N·m)。大きいほどごわごわ
//   damping    剛性に比例する減衰 (s)
//   drag       空気抵抗の倍率（付け先と一緒に動く空気に対する速度の 2 乗）
//   pleats     ひだの数（見た目だけ。解く格子は平らなまま）、pleatdepth = ひだの深さ (m)
//   rate       布を解く周波数 (Hz)
//   margin     <plane> から浮かせる距離 (m)

#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "document/EditorTypes.h"

namespace wizengine {
namespace editor {

// 1 シーンの布の上限（1 枚が Chrono の系 1 つ + ワーカーの仕事 1 つ）。
constexpr std::size_t kMaxCloths = 32;
// 1 枚の布の面の上限。
constexpr std::size_t kMaxClothPlanes = 8;

enum class ClothPin { Top, Corners, None };

inline const char* clothPinName(ClothPin p) {
    switch (p) {
        case ClothPin::Corners: return "corners";
        case ClothPin::None: return "none";
        case ClothPin::Top: break;
    }
    return "top";
}
// 名前 → 種類。知らない名前は false（呼び手が警告する）。
inline bool clothPinFromName(const std::string& s, ClothPin& out) {
    if (s == "top") { out = ClothPin::Top; return true; }
    if (s == "corners") { out = ClothPin::Corners; return true; }
    if (s == "none") { out = ClothPin::None; return true; }
    return false;
}

// 布が越えない面（付け先のローカル）。布は normal の向く側に留まる。
struct ClothPlaneDesc {
    Vec3d position{0.0, 0.0, 0.0};
    Vec3d normal{0.0, 0.0, 1.0};
};

struct ClothDesc {
    std::string name;
    int body = -1;                    // 付け先のオブジェクト番号（-1 = ワールド）
    Vec3d position{0.0, 0.0, 0.0};    // 上の辺の中央（付け先のローカル）
    Vec3d rotation{0.0, 0.0, 0.0};    // オイラー角（度）
    double width = 1.0;               // m
    double height = 2.0;              // m
    int segmentsX = 8;                // 解く格子の分割（横）
    int segmentsY = 14;               // 同（縦）
    ClothPin pin = ClothPin::Top;
    double density = 0.3;             // kg/m²
    double stretch = 1000.0;          // N/m
    double bend = 1.0e-4;             // N·m
    double damping = 0.01;            // s
    double drag = 1.0;                // 空気抵抗の倍率
    int pleats = 0;                   // ひだの数（見た目だけ）
    double pleatDepth = 0.03;         // m
    double rate = 50.0;               // Hz
    double margin = 0.01;             // m
    Color3 color{0.80f, 0.76f, 0.70f};
    MaterialDesc material;
    std::vector<ClothPlaneDesc> planes;
};

// 有限でない値（NaN と ±∞）は既定値。
inline ClothDesc clampCloth(ClothDesc c) {
    const ClothDesc d;
    const auto cl = clampOrFallback;
    c.width = cl(c.width, 0.05, 20.0, d.width);
    c.height = cl(c.height, 0.05, 20.0, d.height);
    if (c.segmentsX < 2) c.segmentsX = 2;
    if (c.segmentsX > 24) c.segmentsX = 24;
    if (c.segmentsY < 2) c.segmentsY = 2;
    if (c.segmentsY > 32) c.segmentsY = 32;
    c.density = cl(c.density, 0.01, 10.0, d.density);
    c.stretch = cl(c.stretch, 10.0, 1.0e5, d.stretch);
    c.bend = cl(c.bend, 1.0e-6, 1.0, d.bend);
    c.damping = cl(c.damping, 0.0, 1.0, d.damping);
    c.drag = cl(c.drag, 0.0, 20.0, d.drag);
    if (c.pleats < 0) c.pleats = 0;
    if (c.pleats > 40) c.pleats = 40;
    c.pleatDepth = cl(c.pleatDepth, 0.0, 0.5, d.pleatDepth);
    c.rate = cl(c.rate, 10.0, 240.0, d.rate);
    c.margin = cl(c.margin, 0.0, 0.5, d.margin);
    c.material = clampMaterial(c.material);
    if (c.body < -1) c.body = -1;
    if (c.planes.size() > kMaxClothPlanes) c.planes.resize(kMaxClothPlanes);
    for (auto& p : c.planes) {
        const auto fin = [](double v, double fallback) {
            return (v == v && v > -1.0e6 && v < 1.0e6) ? v : fallback;
        };
        p.position = {fin(p.position.x, 0.0), fin(p.position.y, 0.0), fin(p.position.z, 0.0)};
        p.normal = {fin(p.normal.x, 0.0), fin(p.normal.y, 0.0), fin(p.normal.z, 0.0)};
        const double n2 = p.normal.x * p.normal.x + p.normal.y * p.normal.y + p.normal.z * p.normal.z;
        if (n2 < 1.0e-12) p.normal = {0.0, 0.0, 1.0};
    }
    return c;
}

// 解く側（Chrono の系）を作り直す必要のある違いか。色・材質・ひだ・置き場所は見た目だけ。
inline bool sameClothPhysics(const ClothDesc& a, const ClothDesc& b) {
    if (a.width != b.width || a.height != b.height || a.segmentsX != b.segmentsX ||
        a.segmentsY != b.segmentsY || a.pin != b.pin || a.density != b.density ||
        a.stretch != b.stretch || a.bend != b.bend || a.damping != b.damping ||
        a.drag != b.drag || a.margin != b.margin || a.body != b.body ||
        a.planes.size() != b.planes.size()) {
        return false;
    }
    const auto same = [](const Vec3d& p, const Vec3d& q) {
        return p.x == q.x && p.y == q.y && p.z == q.z;
    };
    if (!same(a.position, b.position) || !same(a.rotation, b.rotation)) return false;
    for (std::size_t i = 0; i < a.planes.size(); ++i) {
        if (!same(a.planes[i].position, b.planes[i].position) ||
            !same(a.planes[i].normal, b.planes[i].normal)) {
            return false;
        }
    }
    return true;
}

inline nlohmann::json toJson(const ClothDesc& c) {
    nlohmann::json j;
    j["name"] = c.name;
    j["body"] = c.body;
    j["pos"] = toJson(c.position);
    j["rot"] = toJson(c.rotation);
    j["width"] = c.width;
    j["height"] = c.height;
    j["segmentsX"] = c.segmentsX;
    j["segmentsY"] = c.segmentsY;
    j["pin"] = clothPinName(c.pin);
    j["density"] = c.density;
    j["stretch"] = c.stretch;
    j["bend"] = c.bend;
    j["damping"] = c.damping;
    j["drag"] = c.drag;
    j["pleats"] = c.pleats;
    j["pleatDepth"] = c.pleatDepth;
    j["rate"] = c.rate;
    j["margin"] = c.margin;
    j["color"] = colorToHex(c.color);
    j["planes"] = nlohmann::json::array();
    for (const auto& p : c.planes) {
        j["planes"].push_back({{"pos", toJson(p.position)}, {"normal", toJson(p.normal)}});
    }
    return j;
}

}  // namespace editor
}  // namespace wizengine
