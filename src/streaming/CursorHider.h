#pragma once

// 全画面の窓のマウスカーソルを、しばらく動かさなければ消す（Window / OpenXR モード。
// config.json の window.hideCursor）。
//
// ・いつ消すかは CursorIdle（純粋な判定。OS を知らない）: 全画面のまま kIdleSeconds 秒、
//   基準の点から kWakePixels px 未満しか動いていなければ消し、それ以上動いたら出して、そこを
//   新しい基準にして数え直す。机の振動などの小さな揺れでは出さず、数え直しもしない。
//   全画面でなくなったらすぐ出す。
// ・Windows の消し方は下の 2 つ。カーソルの形は窓を持つスレッド（シンクの窓のスレッド）しか
//   決められないので、窓の手続きに割り込んで WM_SETCURSOR で形を無しにする。ファイル選択
//   ダイアログなど他の窓の上のカーソルには触らない。Linux の X11 は streaming/X11Window。

#include <chrono>

namespace wizengine::streaming {

class CursorIdle {
public:
    static constexpr double kIdleSeconds = 5.0;
    static constexpr int kWakePixels = 10;

    // 毎フレーム呼ぶ。返り値 = いまカーソルを消しておくか。x, y は画面の px。
    bool update(bool fullscreen, int x, int y, std::chrono::steady_clock::time_point now);
    bool hidden() const { return hidden_; }

private:
    bool active_ = false;  // 全画面の間（基準の点がある）
    bool hidden_ = false;
    int x_ = 0, y_ = 0;    // 基準の点
    std::chrono::steady_clock::time_point since_{};
};

#ifdef _WIN32
// 窓（HWND）がいまいるモニターいっぱいに広がっているか。全画面にする口がいくつもある
// （F11・Alt+Enter = シンク自身・起動時の指定）ので、頼んだかではなく窓の形で見る。
bool isFullscreenWindow(void* hwnd);
// マウスの位置（画面の px）。読めなければ false（画面のロック中など）。
bool cursorPosition(int& x, int& y);
// この窓の上のカーソルを消す / 出す。どのスレッドからでも（窓のスレッドを待たない）。
void setWindowCursorHidden(void* hwnd, bool hidden);
#endif

}  // namespace wizengine::streaming
