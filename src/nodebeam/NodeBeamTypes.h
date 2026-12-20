#pragma once

#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

#include "vehicle/VehicleMath.h"
#include "vehicle/VehicleTypes.h"

// ノード＆ビーム構造（汎用のソフトボディ。BeamNG の jbeam に相当する資産）の設計値。
//
// 質点（ノード）を、ばね + ダンパ + 塑性 + 破断を持つビームで結んだ網を、そのまま
// 文書（<nodebeam>。書式は nodebeam/NodeBeamXml.h）で持つ。形を作る計算はエンジンに
// 無い = 網の形は資産が決める（車・橋・建物・ロボットの外装など、何を作ってもよい）。
// ソフトボディ車はこの資産の 1 つ（assets/nodebeams/softcar.xml。生成する道具は
// samples/softcar/）。
//
//   ノード   … 位置（資産のローカル）・質量・摩擦・当たりの半径・当たるか・群の名前。
//   ビーム   … 2 ノードのばね。Bounded は [lo, hi] の外だけ効く（バンプストップ）。
//              steer の 2 つの長さを持つビームは舵（-1..+1）で自然長が変わる（hydro）。
//   車輪     … 回転部品: ハブ 2 点とトレッドのノード（行ごとに並べる）。駆動・制動の
//              トルクをトレッドへ掛け、角速度をトレッドの速度から測る。
//   駆動系   … 任意の <powertrain>（vehicle::Powertrain = エンジン・自動クラッチ・
//              自動変速・デフ）を driven の車輪へつなぐ。入力は drive コマンド。
//   見た目   … <flexbody>: glTF のモデルの頂点を近くのノード（または車輪）に結び付けて
//              一緒に変形させる。
//
// ---- 座標の約束 -------------------------------------------------------------
//   資産のローカル = 置いた物（<body>）の座標。前 = -Z、右 = +X、上 = +Y（車の
//   速度・車輪の転がる向きはこの前で測る。vehicle/ と同じ）。SI 単位。
//
// 値だけの型（Chrono も Filament も JSON も出てこない）。どのスレッドからでもコピーできる。
namespace wizengine {
namespace nodebeam {

using Vec3 = wizengine::vehicle::Vec3;
using Quat = wizengine::vehicle::Quat;

// 上限（文書と /input は誰でも書けるので、これを超える網は読まない）。
constexpr std::size_t kMaxNodes = 20000;
constexpr std::size_t kMaxBeams = 100000;
constexpr std::size_t kMaxWheels = 32;
constexpr std::size_t kMaxFlexbodies = 16;

// ビームの種類。Normal = 伸び縮みの両方にばね（塑性・破断あり）、Bounded = 長さが
// [lo, hi] の外にあるときだけばね（バンプストップ）。
enum class BeamKind : std::uint8_t { Normal, Bounded };

// ビームの役割（損傷の数え方・車輪の付け根の判定・編集の一括変更の単位）。
//   body   … 構造（損傷に数える）
//   tire   … 車輪の中（スポーク・トレッド）
//   arm    … 車輪を構造へつなぐ付け根（車輪のノードとつながる arm が全部切れたら、その
//            車輪の spring / bump も切る = 車輪が外れる。駆動の反トルクもこれが残る間だけ）
//   spring / bump … ばねとバンプストップ
//   axle   … 固い部品（ナックルなど）
enum class BeamRole : std::uint8_t { Body, Tire, Arm, Spring, Bump, Axle, Count };

inline const char* beamRoleName(BeamRole r) {
    switch (r) {
        case BeamRole::Tire: return "tire";
        case BeamRole::Arm: return "arm";
        case BeamRole::Spring: return "spring";
        case BeamRole::Bump: return "bump";
        case BeamRole::Axle: return "axle";
        default: return "body";
    }
}
inline bool beamRoleFromName(const std::string& s, BeamRole& out) {
    for (int i = 0; i < int(BeamRole::Count); ++i) {
        if (s == beamRoleName(BeamRole(i))) {
            out = BeamRole(i);
            return true;
        }
    }
    return false;
}

struct Node {
    Vec3 pos;              // 静止位置（資産のローカル）
    double mass = 1.0;     // kg
    double friction = 0.5;
    double radius = 0.0;   // 当たりの半径（0 = 点）
    bool collides = true;  // false = 当たり判定なし（内側に隠れる点）
    std::string group;     // 群の名前（flexbody の結び付け・姿勢の当てはめの対象を選ぶ）
    int wheel = -1;        // この車輪の部品（ハブ・トレッド・ナックル）。-1 = 構造
};

struct Beam {
    int a = 0, b = 0;
    double k = 1.0e5;       // N/m
    double c = 0.0;         // N·s/m
    double rest = 0.0;      // 自然長（0 = 静止位置の距離 = 予圧なし）
    double deform = 0.0;    // 塑性の始まるひずみ（0 = 塑性なし）
    double strength = 0.0;  // 破断の伸びひずみ（設計の自然長に対して。0 = 切れない）
    BeamKind kind = BeamKind::Normal;
    BeamRole role = BeamRole::Body;
    double lo = 0.0, hi = 0.0;  // Bounded の範囲（m）
    // 舵で長さが変わる（hydro）なら true と、舵 -1 / +1 のときの自然長（0 のときは rest）。
    bool steer = false;
    double steerLen[2] = {0.0, 0.0};
};

struct Wheel {
    int hubIn = 0, hubOut = 0;  // 車軸の 2 点（内側 = 構造の側 / 外側）
    std::vector<int> tread;     // トレッドのノード（行ごとに同じ数、行の中は円周の順）
    int rows = 1;               // トレッドの行の数（hubIn の側 → hubOut の側）
    int axle = 0;               // 駆動系の軸の番号（同じ軸の左右はデフでつながる）
    bool driven = false;        // 駆動系のトルクを受ける
    double brake = 1800.0;      // 制動トルクの上限 (N·m)
    double handbrake = 0.0;     // ハンドブレーキの制動トルクの上限 (N·m)
};

// 駆動系（任意。enabled = false なら車輪は転がるだけ = 制動だけ効く）。中身は車輪付きの
// <body> と同じ vehicle::PowertrainDesc（書式も同じ <powertrain>）。デフの group は車輪の
// axle の番号の文字列（"0" "1" …）。tcs / pedalrate / ticks / drag は使わない（網の空気抵抗は
// <nodebeam drag>）。
vehicle::PowertrainDesc defaultNodeBeamPowertrain();  // 最大トルク 280・最高 6800 rpm・前 0.4
struct Powertrain {
    bool enabled = false;
    vehicle::PowertrainDesc desc = defaultNodeBeamPowertrain();
};

// 舵の入力のなまし（drive の steer を -1..1 の舵へ）。
struct Steering {
    double speed = 18.0;  // m/s（この速度で舵の上限が半分。0 = 速度で絞らない）
    double rate = 3.5;    // 1/s（舵の動く速さ）
};

// 見た目（glTF の頂点を網に結び付ける）。
struct Flexbody {
    std::string mesh;    // assets/ 相対の .glb / .gltf（座標 = 資産のローカル）
    std::string groups;  // 結び付けるノードの群（空白区切り。空 = 車輪以外の全ノード）
    bool wheels = false; // true = 車輪に結び付ける（トレッドの輪を角度で補間 = 丸いまま回る）
    std::string tint;    // この名前の材質は置いた物の色・材質で塗る（空白区切り）
};

struct NodeBeamDesc {
    std::string name;
    // グローバル（ライブラリ）の資産なら assets/ 相対のファイル名（"nodebeams/<名前>.xml"）。
    // シーンの XML は <nodebeam name file/> の参照だけ。空 = このシーン専用。
    std::string file;

    std::vector<Node> nodes;
    std::vector<Beam> beams;
    std::vector<Wheel> wheels;
    Powertrain powertrain;
    Steering steering;
    std::vector<Flexbody> flexbodies;

    int rate = 2000;          // Hz（積分の刻み。網の硬さに足りなければ自動で上げる = 上限 6000）
    double dragArea = 0.0;    // Cd × A (m²)。構造のノードへ空気抵抗
    // 置いた物の姿勢を当てはめるノードの群（空白区切り。空 = 車輪以外の全ノード）。
    std::string frameGroups;
};

// 空白区切りの名前の並びに name があるか。
inline bool groupListed(const std::string& list, const std::string& name) {
    std::size_t i = 0;
    while (i < list.size()) {
        while (i < list.size() && list[i] == ' ') ++i;
        std::size_t j = i;
        while (j < list.size() && list[j] != ' ') ++j;
        if (j > i && list.compare(i, j - i, name) == 0) return true;
        i = j;
    }
    return false;
}

// 姿勢の当てはめ・空気抵抗に使うノード（車輪以外で、frameGroups があればその群）。
inline std::vector<int> frameNodes(const NodeBeamDesc& d) {
    std::vector<int> out;
    for (std::size_t i = 0; i < d.nodes.size(); ++i) {
        const Node& n = d.nodes[i];
        if (n.wheel >= 0) continue;
        if (!d.frameGroups.empty() && !groupListed(d.frameGroups, n.group)) continue;
        out.push_back(int(i));
    }
    if (out.empty()) {  // 全部が車輪の部品 = 全ノード
        for (std::size_t i = 0; i < d.nodes.size(); ++i) out.push_back(int(i));
    }
    return out;
}

// 静止位置の外接箱（資産のローカル）。ノードが無ければ false。
inline bool restBounds(const NodeBeamDesc& d, Vec3& lo, Vec3& hi) {
    if (d.nodes.empty()) return false;
    lo = hi = d.nodes[0].pos;
    for (const Node& n : d.nodes) {
        const double r = n.radius;
        lo = Vec3{std::fmin(lo.x, n.pos.x - r), std::fmin(lo.y, n.pos.y - r),
                  std::fmin(lo.z, n.pos.z - r)};
        hi = Vec3{std::fmax(hi.x, n.pos.x + r), std::fmax(hi.y, n.pos.y + r),
                  std::fmax(hi.z, n.pos.z + r)};
    }
    return true;
}

// 群の名前の正規化（英数字と _ -、32 文字まで）。
inline std::string sanitizeGroup(const std::string& s) {
    std::string out;
    for (char c : s) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '_' || c == '-';
        if (ok) out.push_back(c);
        if (out.size() >= 32) break;
    }
    return out;
}
// 空白区切りの群の並びの正規化。
inline std::string sanitizeGroupList(const std::string& s) {
    std::string out, cur;
    auto flush = [&]() {
        const std::string g = sanitizeGroup(cur);
        if (!g.empty() && out.size() < 512) out += (out.empty() ? "" : " ") + g;
        cur.clear();
    };
    for (char c : s) {
        if (c == ' ' || c == '\t' || c == ',') flush();
        else cur.push_back(c);
    }
    flush();
    return out;
}

// 常識的な範囲に丸め、番号の整合を取る（壊れた参照のビーム・車輪は落とす）。
// warnings があれば落とした理由を英文で足す。
void clampNodeBeam(NodeBeamDesc& d, std::vector<std::string>* warnings = nullptr);

// 物理の網に効く値が同じか（見た目 = flexbody の tint 以外は物理に効かないが、
// flexbody は描画側が自分で比べるので、ここでは網と駆動系と刻みを比べる）。
bool samePhysics(const NodeBeamDesc& a, const NodeBeamDesc& b);

}  // namespace nodebeam
}  // namespace wizengine
