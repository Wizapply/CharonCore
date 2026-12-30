#pragma once

// Window モードの窓を X11 で世話する口（Linux。Windows の Win32 版は VideoStreamer.cpp）。
// GStreamer の X11 のシンク（xvimagesink / ximagesink / glimagesink）が作った窓を、
// モニターへ動かし、EWMH の _NET_WM_STATE_FULLSCREEN で全画面にする。
//
// ・Xlib のヘッダはここに出さない（None / Bool / Status などのマクロが他の TU を汚すため）。
//   窓は X の窓 ID（unsigned long）のまま運ぶ。
// ・接続（Display）はシンクとは別に自分で 1 本持ち、描画スレッドだけが使う。
// ・WIZ_HAVE_X11 の無いビルドでは open() が false を返すだけ（全部何もしない）。
// ・Wayland の上では動かない（アプリから窓の位置を決める口が無い）。XWayland なら効く。

#include <memory>
#include <string>
#include <vector>

#include "streaming/VideoStreamer.h"

namespace wizengine::x11 {

class Connection {
public:
    Connection();
    ~Connection();
    Connection(const Connection&) = delete;
    Connection& operator=(const Connection&) = delete;

    // DISPLAY へつなぐ。つながらなければ（Wayland だけ・X11 の無いビルド）false。
    bool open();
    bool ok() const { return dpy_ != nullptr; }

    // このマシンのモニター（XRandR 1.5。無ければ画面全体を 1 台）。並べ替えはしない。
    std::vector<MonitorInfo> monitors();
    // 文字列（_NET_WM_NAME か WM_NAME）がタイトルそのもの、または「タイトル : 」で
    // 始まる窓を探す（シンクが窓の ID を知らせてこなかったときの予備）。0 = 無い。
    unsigned long findByTitle(const std::string& title);
    // 窓がまだあって、画面に出ている（map 済み）か。
    bool viewable(unsigned long win);
    bool focused(unsigned long win);
    bool exists(unsigned long win);
    // 窓の中心がモニターの中にあるか。
    bool isOn(unsigned long win, const MonitorInfo& m);
    // 窓が頼んだ大きさ（作業領域に収めたもの。0 = 問わない）になっているか。
    bool isSized(unsigned long win, const MonitorInfo& m, int width, int height);
    // モニターの作業領域の中央へ。大きさは width x height（0 = 今のまま）を作業領域に収めて。
    void moveToCenter(unsigned long win, const MonitorInfo& m, int width = 0, int height = 0);
    // 全画面（action: 0 = 戻す、1 = 全画面、2 = 切り替え）。ウィンドウマネージャへ頼むだけ。
    void setFullscreen(unsigned long win, int action);
    // いま全画面か（_NET_WM_STATE に _NET_WM_STATE_FULLSCREEN がある）。
    bool isFullscreen(unsigned long win);
    // マウスの位置（根の窓の px）。別のスクリーンにいる・窓が無いときは false。
    bool pointer(unsigned long win, int& x, int& y);
    // この窓の上のカーソルを消す（透明な形にする）/ 出す（親の形へ戻す）。
    void setCursorHidden(unsigned long win, bool hidden);

private:
    void* dpy_ = nullptr;  // Display*
};

}  // namespace wizengine::x11
