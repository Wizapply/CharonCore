#include "streaming/CursorHider.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace wizengine::streaming {

bool CursorIdle::update(bool fullscreen, int x, int y,
                        std::chrono::steady_clock::time_point now) {
    if (!fullscreen) {
        active_ = hidden_ = false;
        return false;
    }
    const long long dx = (long long)x - x_, dy = (long long)y - y_;
    if (!active_ || dx * dx + dy * dy >= (long long)kWakePixels * kWakePixels) {
        active_ = true;
        hidden_ = false;
        x_ = x;
        y_ = y;
        since_ = now;
    } else if (!hidden_) {
        hidden_ = std::chrono::duration<double>(now - since_).count() >= kIdleSeconds;
    }
    return hidden_;
}

#ifdef _WIN32

namespace {

// 窓に付ける印（SetProp）: 元の窓の手続きと、カーソルを消しているか。
constexpr wchar_t kOldProcProp[] = L"CharonCursorOldProc";
constexpr wchar_t kHiddenProp[] = L"CharonCursorHidden";

LRESULT CALLBACK cursorProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    const auto old = reinterpret_cast<WNDPROC>(GetPropW(h, kOldProcProp));
    if (!old) return DefWindowProcW(h, msg, wp, lp);
    if (msg == WM_SETCURSOR && LOWORD(lp) == HTCLIENT) {
        if (GetPropW(h, kHiddenProp)) {
            SetCursor(nullptr);
            return TRUE;
        }
        // 窓のクラスにカーソルの形が無いと、消した後に誰も形を戻さない。
        if (!GetClassLongPtrW(h, GCLP_HCURSOR)) SetCursor(LoadCursor(nullptr, IDC_ARROW));
    }
    if (msg == WM_NCDESTROY) {  // 窓が消える: 印を外す（付けたままにすると漏れる）
        RemovePropW(h, kHiddenProp);
        RemovePropW(h, kOldProcProp);
    }
    return IsWindowUnicode(h) ? CallWindowProcW(old, h, msg, wp, lp)
                              : CallWindowProcA(old, h, msg, wp, lp);
}

// 窓の手続きに割り込む（初めて消すときに 1 回）。元の手続きを先に印へ入れてから替える =
// 替えた直後に窓のスレッドが呼んでも元へ渡せる。文字の扱い（A / W）は窓のまま。
bool hook(HWND h) {
    if (GetPropW(h, kOldProcProp)) return true;
    const bool wide = IsWindowUnicode(h) != 0;
    const LONG_PTR old = wide ? GetWindowLongPtrW(h, GWLP_WNDPROC)
                              : GetWindowLongPtrA(h, GWLP_WNDPROC);
    if (!old || !SetPropW(h, kOldProcProp, reinterpret_cast<HANDLE>(old))) return false;
    const LONG_PTR mine = reinterpret_cast<LONG_PTR>(&cursorProc);
    const LONG_PTR prev = wide ? SetWindowLongPtrW(h, GWLP_WNDPROC, mine)
                               : SetWindowLongPtrA(h, GWLP_WNDPROC, mine);
    if (!prev) RemovePropW(h, kOldProcProp);
    return prev != 0;
}

}  // namespace

bool isFullscreenWindow(void* hwnd) {
    const HWND h = static_cast<HWND>(hwnd);
    if (!h || !IsWindowVisible(h) || IsIconic(h)) return false;
    // 枠のある窓（最大化も）は全画面ではない。
    if ((GetWindowLongPtrW(h, GWL_STYLE) & WS_CAPTION) == WS_CAPTION) return false;
    RECT r{};
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetWindowRect(h, &r) ||
        !GetMonitorInfoW(MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST), &mi)) {
        return false;
    }
    const RECT& m = mi.rcMonitor;
    return r.left <= m.left && r.top <= m.top && r.right >= m.right && r.bottom >= m.bottom;
}

bool cursorPosition(int& x, int& y) {
    // このプロセスは画面の拡大率を申告していないので、そのままでは座標が拡大率で割られる
    // （150% なら 10 px 動いても 6.7）。読む間だけこのスレッドを「拡大率を知っている」に
    // して、実際の画面の px で測る。
    const DPI_AWARENESS_CONTEXT old =
        SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE);
    POINT p{};
    const bool ok = GetCursorPos(&p) != 0;
    if (old) SetThreadDpiAwarenessContext(old);
    if (!ok) return false;
    x = p.x;
    y = p.y;
    return true;
}

void setWindowCursorHidden(void* hwnd, bool hidden) {
    const HWND h = static_cast<HWND>(hwnd);
    if (!h || !IsWindow(h)) return;
    if (hidden) {
        if (!hook(h) || !SetPropW(h, kHiddenProp, reinterpret_cast<HANDLE>(1))) return;
    } else {
        RemovePropW(h, kHiddenProp);
    }
    // 動かしていない間は WM_SETCURSOR が来ないので、カーソルがこの窓の上にあれば自分で送る
    // （積むだけ = 窓のスレッドを待たない）。
    POINT p{};
    if (!GetCursorPos(&p)) return;
    const HWND under = WindowFromPoint(p);
    if (under == h || (under && IsChild(h, under))) {
        PostMessageW(h, WM_SETCURSOR, reinterpret_cast<WPARAM>(h),
                     MAKELPARAM(HTCLIENT, WM_MOUSEMOVE));
    }
}

#endif  // _WIN32

}  // namespace wizengine::streaming
