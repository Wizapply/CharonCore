#pragma once

// XR ビューアの画面モードのテスト UI（仮想スティック 2 本 = 左下の移動・右下の回転）を、
// Renderer の画面に重ねる円（setScreenDiscs）に直す。エンジン版（EngineApp.cpp）と物理なしの
// 版（XrViewerApp.cpp）が同じ見た目・同じ回転の速さで使うための 1 か所。
//
//   指が載っていない: 決まった場所に薄い台座とつまみ = 「ここを触ると動ける」の目印
//   指が載っている  : 台座（暗い円 + 白い縁）、指の所につまみ。移動のスティックは走る距離の
//                     外側の輪も薄く出し、越えて走っている間はつまみと外の輪が橙になる。
//                     回転のスティックはつまみが水色（移動と見分ける）
#include "render/Renderer.h"
#include "xrviewer/XrViewerApp.h"

#include <cmath>
#include <vector>

namespace wizengine::xrviewer {

// 回転スティックを倒しきったときの速さ（rad/s）。小さく倒すと細かく回れるように 2 乗で効かせる。
constexpr double kStickYawRate = 2.2;    // 約 126°/s
constexpr double kStickPitchRate = 1.4;  // 約 80°/s

// 回転スティックからこのフレームの見回しの量（rad。yaw は左回り +、pitch は上 +）。
inline void stickLook(const ScreenInput& in, double dt, double& dYaw, double& dPitch) {
    dYaw = -in.turnX * std::fabs(in.turnX) * kStickYawRate * dt;
    dPitch = -in.turnY * std::fabs(in.turnY) * kStickPitchRate * dt;
}

// 1 本ぶんの円を out へ足す。kr kg kb = つまみの色。
inline void appendStickDiscs(const ScreenStick& s, float kr, float kg, float kb,
                             std::vector<Renderer::ScreenDisc>& out) {
    if (!s.visible || !(s.radius > 0.0)) return;
    const float r = float(s.radius);
    const float edge = std::max(2.0f, r * 0.035f);  // 縁の太さ（px）
    auto disc = [&](double x, double y, float radius, float inner, float cr, float cg, float cb,
                    float a) {
        Renderer::ScreenDisc d;
        d.x = float(x);
        d.y = float(y);
        d.radius = radius;
        d.inner = inner;
        d.r = cr;
        d.g = cg;
        d.b = cb;
        d.a = a;
        out.push_back(d);
    };
    if (!s.active) {
        disc(s.baseX, s.baseY, r, 0.0f, 0.0f, 0.0f, 0.0f, 0.12f);         // 台座
        disc(s.baseX, s.baseY, r, r - edge, 1.0f, 1.0f, 1.0f, 0.35f);     // 縁
        disc(s.baseX, s.baseY, r * 0.4f, 0.0f, kr, kg, kb, 0.35f);  // つまみ
        return;
    }
    if (s.runRadius > s.radius) {  // 走る距離の輪（橙 = 走っている）
        const float rr = float(s.runRadius);
        if (s.run) disc(s.baseX, s.baseY, rr, rr - edge, 1.0f, 0.45f, 0.08f, 0.85f);
        else disc(s.baseX, s.baseY, rr, rr - edge * 0.6f, 1.0f, 1.0f, 1.0f, 0.22f);
    }
    disc(s.baseX, s.baseY, r, 0.0f, 0.0f, 0.0f, 0.0f, 0.30f);       // 台座
    disc(s.baseX, s.baseY, r, r - edge, 1.0f, 1.0f, 1.0f, 0.75f);   // 縁
    disc(s.baseX, s.baseY, r * 0.08f, 0.0f, 1.0f, 1.0f, 1.0f, 0.5f);  // 中心の点
    if (s.run) disc(s.knobX, s.knobY, r * 0.42f, 0.0f, 1.0f, 0.45f, 0.08f, 0.9f);  // つまみ
    else disc(s.knobX, s.knobY, r * 0.42f, 0.0f, kr, kg, kb, 0.85f);
}

inline std::vector<Renderer::ScreenDisc> screenStickDiscs(const ScreenInput& in) {
    std::vector<Renderer::ScreenDisc> out;
    appendStickDiscs(in.moveStick, 1.0f, 1.0f, 1.0f, out);
    appendStickDiscs(in.turnStick, 0.35f, 0.75f, 1.0f, out);
    return out;
}

}  // namespace wizengine::xrviewer
