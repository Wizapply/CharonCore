#pragma once

// XR カメラ（一人称のリグ）の設計値。ヘッダだけ（文書層 = document/ が読むので、
// tests/document に .cpp を足さなくて済むように）。Chrono も Filament も知らない。
//
// XR カメラ = **リグ**（足元の位置と向き。文書の <camera type="xr" pos yaw>）に
// **頭の姿勢**を足したもの。頭は OpenXR なら HMD の実測、ブラウザ / Window の窓では
// マウスで見回す擬似的な頭（高さは eyeHeight）。移動（歩く・飛ぶ・回る）はエンジンの
// 組み込み = どの出力モードでも同じ計算（xr/XrRig.h）を通る。
//
// 文書（<camera type="xr" ...> の属性。SceneDocument.cpp）:
//   height      疑似の目の高さ m（HMD が無いとき）            既定 1.6
//   locomotion  walk（地面に立つ・重力・段差）| fly（自由に飛ぶ）  既定 walk
//   move        head（頭の向きへ進む）| body（リグの向きへ進む）   既定 head
//   speed       歩く速さ m/s                                  既定 1.5
//   run         走る（Shift）の倍率                            既定 2
//   turn        snap（刻んで回る）| smooth（なめらかに回る）     既定 snap
//   snap        刻みの角度 度                                  既定 30
//   turnspeed   なめらかに回る速さ 度/s                         既定 90
//   step        乗り越えられる段差 m                            既定 0.35
//   radius      体の半径 m（壁との間合い）                       既定 0.25
#include <algorithm>
#include <cmath>
#include <string>

#include <nlohmann/json.hpp>

namespace wizengine {
namespace xr {

enum class Locomotion { Walk, Fly };
enum class TurnMode { Snap, Smooth };
// 移動の向き: 頭（見ている方へ進む）か、リグ（体の向き = 回転の入力だけで決まる）。
enum class MoveFrame { Head, Body };

struct RigDesc {
    double eyeHeight = 1.6;
    Locomotion locomotion = Locomotion::Walk;
    MoveFrame moveFrame = MoveFrame::Head;
    double speed = 1.5;
    double runFactor = 2.0;
    TurnMode turn = TurnMode::Snap;
    double snapDeg = 30.0;
    double turnSpeedDeg = 90.0;
    double stepHeight = 0.35;
    double radius = 0.25;
};

inline bool operator==(const RigDesc& a, const RigDesc& b) {
    return a.eyeHeight == b.eyeHeight && a.locomotion == b.locomotion &&
           a.moveFrame == b.moveFrame && a.speed == b.speed && a.runFactor == b.runFactor &&
           a.turn == b.turn && a.snapDeg == b.snapDeg && a.turnSpeedDeg == b.turnSpeedDeg &&
           a.stepHeight == b.stepHeight && a.radius == b.radius;
}
inline bool operator!=(const RigDesc& a, const RigDesc& b) { return !(a == b); }

inline const char* locomotionName(Locomotion l) {
    return l == Locomotion::Fly ? "fly" : "walk";
}
inline const char* turnModeName(TurnMode t) { return t == TurnMode::Smooth ? "smooth" : "snap"; }
inline const char* moveFrameName(MoveFrame m) { return m == MoveFrame::Body ? "body" : "head"; }

// 名前 → 値。知らない名前は false（呼び手が警告して既定値のまま）。
inline bool parseLocomotion(const std::string& s, Locomotion& out) {
    if (s == "walk") { out = Locomotion::Walk; return true; }
    if (s == "fly") { out = Locomotion::Fly; return true; }
    return false;
}
inline bool parseTurnMode(const std::string& s, TurnMode& out) {
    if (s == "snap") { out = TurnMode::Snap; return true; }
    if (s == "smooth") { out = TurnMode::Smooth; return true; }
    return false;
}
inline bool parseMoveFrame(const std::string& s, MoveFrame& out) {
    if (s == "head") { out = MoveFrame::Head; return true; }
    if (s == "body") { out = MoveFrame::Body; return true; }
    return false;
}

// 値の範囲（NaN は既定値へ）。
inline RigDesc clampRig(RigDesc d) {
    const RigDesc def;
    auto clampv = [](double v, double lo, double hi, double fallback) {
        if (!std::isfinite(v)) return fallback;
        return std::min(hi, std::max(lo, v));
    };
    d.eyeHeight = clampv(d.eyeHeight, 0.2, 3.0, def.eyeHeight);
    d.speed = clampv(d.speed, 0.0, 30.0, def.speed);
    d.runFactor = clampv(d.runFactor, 1.0, 5.0, def.runFactor);
    d.snapDeg = clampv(d.snapDeg, 5.0, 90.0, def.snapDeg);
    d.turnSpeedDeg = clampv(d.turnSpeedDeg, 10.0, 360.0, def.turnSpeedDeg);
    d.stepHeight = clampv(d.stepHeight, 0.0, 1.0, def.stepHeight);
    d.radius = clampv(d.radius, 0.05, 1.0, def.radius);
    return d;
}

// ブラウザ API（/scene の cameras[].xr・edit.camera.set の xr）。キーは文書の属性名と
// 同じ意味で、JSON は camelCase。
inline nlohmann::json toJson(const RigDesc& d) {
    nlohmann::json j;
    j["height"] = d.eyeHeight;
    j["locomotion"] = locomotionName(d.locomotion);
    j["move"] = moveFrameName(d.moveFrame);
    j["speed"] = d.speed;
    j["run"] = d.runFactor;
    j["turn"] = turnModeName(d.turn);
    j["snap"] = d.snapDeg;
    j["turnSpeed"] = d.turnSpeedDeg;
    j["step"] = d.stepHeight;
    j["radius"] = d.radius;
    return j;
}

// 部分更新: 送られたキーだけ変える。型違いは無視（/input は誰でも叩けるので）。
inline RigDesc rigFromJson(const nlohmann::json& j, RigDesc d) {
    if (!j.is_object()) return d;
    auto num = [&j](const char* key, double& v) {
        const auto it = j.find(key);
        if (it != j.end() && it->is_number()) v = it->get<double>();
    };
    auto str = [&j](const char* key, std::string& v) {
        const auto it = j.find(key);
        if (it != j.end() && it->is_string()) {
            v = it->get<std::string>();
            return true;
        }
        return false;
    };
    num("height", d.eyeHeight);
    num("speed", d.speed);
    num("run", d.runFactor);
    num("snap", d.snapDeg);
    num("turnSpeed", d.turnSpeedDeg);
    num("step", d.stepHeight);
    num("radius", d.radius);
    std::string s;
    if (str("locomotion", s)) parseLocomotion(s, d.locomotion);
    if (str("move", s)) parseMoveFrame(s, d.moveFrame);
    if (str("turn", s)) parseTurnMode(s, d.turn);
    return clampRig(d);
}

}  // namespace xr
}  // namespace wizengine
