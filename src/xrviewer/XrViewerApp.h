#pragma once
// XR ビューアの本体（物理なし）。OpenXR のセッションを作り、シーン文書を設計の姿勢の
// まま描いて、HMD の目へ出す。Quest / Pico のスタンドアロン（Android の NativeActivity）と、
// 同じコードを PC の OpenXR ランタイム（SteamVR / Quest Link / Air Link）で確かめるための
// Windows / Linux の入口（main_desktop.cpp）が使う。
//
// 操作（コントローラ）: 左スティック = 歩く、右スティック X = 回る、Y = 上下（fly の
// シーンだけ）、左スティックの押し込み = 走る。リグは当たり判定を見ない（CharonCore の
// HMD のカメラと同じ = 頭は実際に動くので、リグだけが段差や壁で止まると体の感覚と食い違う）。
//
// 重い処理は遅らせてよい（性能はシーン設計の責任）。ただし Android はイベント処理を
// 止めると OS に「応答なし」とされるので、呼び手の pump を毎フレーム（待っている間も）呼ぶ。
#include <functional>
#include <string>

namespace wizengine::xrviewer {

struct Options {
    std::string scene = "xr_gallery";  // assets/scenes/<名前>.xml
    // 毎フレーム呼ぶ（Android のイベントの処理）。false を返したら終わる。
    std::function<bool()> pump;
    // true = OpenXR を使わず、ヘッドレスの Filament でシーンを読み込んで終わる（HMD の無い
    // PC で、シーン・アセット・マテリアルが読めるかを確かめる）。
    bool check = false;
};

// 終わるまで回す。戻り値はプロセスの終了コード（0 = 正常）。
int run(const Options& options);

}  // namespace wizengine::xrviewer
