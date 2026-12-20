#pragma once

#include <cstdint>
#include <vector>

#include "softcar/SoftCarTypes.h"
#include "vehicle/VehicleMath.h"

// ノード＆ビームの網（BeamNG の jbeam に相当する「組み上がった車」）。
//
// SoftCarBuilder が SoftCarDesc（寸法と硬さ）から作り、SoftCarSolver が
// そのまま積分する。位置はすべて**車体ローカルの静止位置**（原点 = 床の中心の
// 真下の地面、前 = -Z、右 = +X、上 = +Y）。ソルバはこれを置いた姿勢でワールドへ
// 写してから回し始める。
//
// Chrono も Filament も知らない純粋な値（vehicle/ と同じ方針。tests で単体に回せる）。
namespace wizengine {
namespace softcar {

using Vec3 = wizengine::vehicle::Vec3;
using Quat = wizengine::vehicle::Quat;

// ノードの種類。当たり判定の半径と摩擦、描画の割り当てが決まる。
enum class NodeGroup : std::uint8_t { Body, Tread, Hub };

struct Node {
    Vec3 pos;            // 静止位置（車体ローカル）
    double mass = 1.0;   // kg
    double friction = 0.5;
    double radius = 0.0; // 当たり判定の半径（0 = 点）
    bool collides = true; // false = 当たり判定なし（車体の内側の点 = サスタワー・ラック・ナックル）
    NodeGroup group = NodeGroup::Body;
    int wheel = -1;      // 車輪のノードならその番号
};

// ビームの種類。
//   Normal  … 伸び縮みの両方にばね（塑性・破断あり）。
//   Bounded … 長さが [lo, hi] の外にあるときだけばね（バンプストップ。BeamNG の
//             bounded beam）。
enum class BeamKind : std::uint8_t { Normal, Bounded };

// ビームの役割（描画の色分け・損傷の数え方・アーム / サスの区別）。
enum class BeamRole : std::uint8_t { Body, Tire, Arm, Spring, Bump, Axle };

struct Beam {
    int a = 0, b = 0;
    double k = 1.0e5;      // N/m
    double c = 0.0;        // N·s/m
    double rest = 0.0;     // 自然長（0 = 静止位置の距離。ビルダーが埋める）
    double deform = 0.0;   // 塑性の始まるひずみ（0 = 塑性なし）
    double strength = 0.0; // 破断の伸びひずみ（元の自然長に対して。0 = 切れない）
    BeamKind kind = BeamKind::Normal;
    BeamRole role = BeamRole::Body;
    double lo = 0.0, hi = 0.0;  // Bounded の範囲（m）
};

// 舵で自然長が変わるビーム（BeamNG の hydro）。steer = -1 / 0 / +1 のときの
// 自然長を持ち、間は直線でつなぐ。
struct Hydro {
    int beam = 0;
    double len[3] = {0.0, 0.0, 0.0};  // steer -1, 0, +1
};

struct Wheel {
    int hubIn = 0, hubOut = 0;   // 車軸の 2 点（内側 / 外側）
    int knuckle = 0;             // ナックルの上の点（キングピンの上端。上のアームの付け根）
    std::vector<int> tread;      // トレッドのノード（内側の列 → 外側の列、各 treadNodes 個）
    int rows = 2;
    int perRow = 16;
    int axle = 0;                // 0 = 前、1 = 後
    int side = -1;               // -1 = 左、+1 = 右
    bool driven = false;
    bool steered = false;
    double radius = 0.3;
    // 駆動・制動の反トルクを車体へ返す 2 点（サスのアームの付け根 = 前と後）。
    int reactA = 0, reactB = 0;
};

// 描画の三角形。group で色を分ける（車体の塗装・ガラス・タイヤ）。
enum class TriGroup : std::uint8_t { Paint, Glass, Tire };

struct Tri {
    int a = 0, b = 0, c = 0;  // 外から見て反時計回り
    TriGroup group = TriGroup::Paint;
};

struct Structure {
    std::vector<Node> nodes;
    std::vector<Beam> beams;
    std::vector<Hydro> hydros;
    std::vector<Wheel> wheels;
    std::vector<Tri> tris;
    // 姿勢の当てはめに使う車体のノード（車体の全ノード = 外板の輪 + サスタワー）。
    std::vector<int> bodyNodes;
    // 外板の輪のノード（見た目のメッシュを結び付ける相手。車体の内側の支柱は含まない）。
    std::vector<int> shellNodes;
    // ビルダーの見積もり（ログ・テスト用）。
    double totalMass = 0.0;
    double cornerLoad[2] = {0.0, 0.0};  // 前 / 後 1 輪あたりの静的な荷重 (N)
    double motionRatio[2] = {1.0, 1.0}; // ばねの縮み ÷ 車輪の上下（前 / 後）
};

}  // namespace softcar
}  // namespace wizengine
