// XR ビューアの PC の入口（Windows / Linux）。Android 版（android/app/src/main/cpp/
// android_main.cpp）と同じ xrviewer::run を、PC の OpenXR ランタイム（SteamVR・Quest Link /
// Air Link・Pico Connect）で回す = スタンドアロン版と同じ描画を PC で先に確かめる。
//
//   CharonXrViewer [シーン名] [--root <assets/ のある場所>] [--check] [--screen]
//   （--check = OpenXR を使わずにシーンを読み込んで終わる。HMD の無い PC での確かめ）
//   （--screen = OpenXR を試さずに画面モード = 窓に描く。スマホと同じ経路を PC で確かめる）
//
// OpenXR が使えない（HMD が無い）ときも画面モードの窓で開く（Windows だけ。Linux は窓を
// 持たないので終わる）。窓の操作: 左ドラッグ = 物の上なら掴む（エンジン版。既定の pickup）、
// 右ドラッグ = 見回す、W / A / S / D = 歩く、
// Space / C = 上下（fly のシーン）、Shift = 走る、Esc = 閉じる。
//
// assets/ はカレントディレクトリから読む（CharonCore と同じ）。カレントの assets/ に
// マテリアルが無ければ、実行ファイルの隣（Steam Frame）か 1 つ上（Visual Studio）を探す。
#include <cstdio>
#include <filesystem>
#include <string>
#include <system_error>

#include "core/FileBytes.h"
#include "core/Log.h"
#include "xrviewer/XrViewerApp.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <windowsx.h>

namespace {

// 画面モードの窓（1 つだけ。xrviewer::run と同じスレッドで作り、メッセージも pump で回す）。
struct DesktopWindow {
    HWND hwnd = nullptr;
    bool closed = false;
    bool dragging = false;   // 左ボタン = 掴み
    POINT lastMouse{};
    bool looking = false;    // 右ボタン = 見回し
    POINT lastLook{};
    // 前回の input() から溜めた左ボタンの押す / 動かす / 離す（物の上なら掴む）と、右ドラッグの
    // 見回しの量（lookDx / lookDy）。
    wizengine::xrviewer::ScreenInput acc;
    std::string title;
};
DesktopWindow g_win;

void pushPointer(wizengine::xrviewer::ScreenPointer::Phase phase, POINT p) {
    wizengine::xrviewer::ScreenPointer e;
    e.phase = phase;
    e.id = 0;
    e.x = p.x;
    e.y = p.y;
    e.touch = false;  // マウス = OnGrab の入力の種類 mouse（既定の pickup が引く）
    g_win.acc.pointers.push_back(e);
}

LRESULT CALLBACK windowProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_LBUTTONDOWN:
            g_win.dragging = true;
            g_win.lastMouse = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            pushPointer(wizengine::xrviewer::ScreenPointer::Phase::Down, g_win.lastMouse);
            SetCapture(hwnd);
            return 0;
        case WM_LBUTTONUP:
            if (g_win.dragging) {
                pushPointer(wizengine::xrviewer::ScreenPointer::Phase::Up,
                            {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
            }
            g_win.dragging = false;
            if (!g_win.looking) ReleaseCapture();
            return 0;
        case WM_RBUTTONDOWN:
            g_win.looking = true;
            g_win.lastLook = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            SetCapture(hwnd);
            return 0;
        case WM_RBUTTONUP:
            g_win.looking = false;
            if (!g_win.dragging) ReleaseCapture();
            return 0;
        case WM_CAPTURECHANGED:
            // 窓の外で離した・別の窓に取られた: 掴みと見回しを終える。
            if (g_win.dragging) {
                pushPointer(wizengine::xrviewer::ScreenPointer::Phase::Up, g_win.lastMouse);
                g_win.dragging = false;
            }
            g_win.looking = false;
            return 0;
        case WM_MOUSEMOVE:
            if (g_win.looking) {
                const POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                g_win.acc.lookDx += double(p.x - g_win.lastLook.x);
                g_win.acc.lookDy += double(p.y - g_win.lastLook.y);
                g_win.lastLook = p;
            }
            if (g_win.dragging) {
                const POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                if (p.x != g_win.lastMouse.x || p.y != g_win.lastMouse.y) {
                    pushPointer(wizengine::xrviewer::ScreenPointer::Phase::Move, p);
                }
                g_win.lastMouse = p;
            }
            return 0;
        case WM_KEYDOWN:
            if (wp == VK_ESCAPE) DestroyWindow(hwnd);
            return 0;
        case WM_CLOSE:
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            g_win.closed = true;
            return 0;
        default:
            return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

// 初めて呼ばれたときに窓を作る（OpenXR で走るときは作らない）。
HWND ensureWindow() {
    if (g_win.hwnd || g_win.closed) return g_win.hwnd;
    const HINSTANCE inst = GetModuleHandleW(nullptr);
    WNDCLASSW wc{};
    wc.lpfnWndProc = windowProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.lpszClassName = L"CharonXrViewer";
    RegisterClassW(&wc);
    RECT r{0, 0, 1280, 720};
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    const std::wstring title(g_win.title.begin(), g_win.title.end());  // ASCII だけ
    g_win.hwnd = CreateWindowExW(0, wc.lpszClassName, title.c_str(), WS_OVERLAPPEDWINDOW,
                                 CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left,
                                 r.bottom - r.top, nullptr, nullptr, inst, nullptr);
    if (g_win.hwnd) ShowWindow(g_win.hwnd, SW_SHOW);
    return g_win.hwnd;
}

bool keyDown(int vk) { return (GetKeyState(vk) & 0x8000) != 0; }

void setupScreen(wizengine::xrviewer::Options& options) {
    g_win.title = "Charon XR Viewer - " + options.scene;
    options.screen.window = [](int& w, int& h) -> void* {
        const HWND hwnd = ensureWindow();
        if (!hwnd || g_win.closed || IsIconic(hwnd)) return nullptr;
        RECT rc{};
        GetClientRect(hwnd, &rc);
        w = rc.right - rc.left;
        h = rc.bottom - rc.top;
        return hwnd;
    };
    options.screen.input = []() {
        wizengine::xrviewer::ScreenInput in = g_win.acc;
        g_win.acc = {};
        if (GetForegroundWindow() == g_win.hwnd) {
            in.moveZ = (keyDown('W') ? 1.0 : 0.0) - (keyDown('S') ? 1.0 : 0.0);
            in.moveX = (keyDown('D') ? 1.0 : 0.0) - (keyDown('A') ? 1.0 : 0.0);
            in.moveY = (keyDown(VK_SPACE) ? 1.0 : 0.0) - (keyDown('C') ? 1.0 : 0.0);
            in.run = keyDown(VK_SHIFT);
        }
        return in;
    };
    options.pump = []() {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        return !g_win.closed;  // 窓を閉じたら終わる
    };
}

}  // namespace
#endif  // _WIN32

int main(int argc, char** argv) {
    namespace fs = std::filesystem;
    wizengine::logging::init();

    wizengine::xrviewer::Options options;
    std::string root;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--root" && i + 1 < argc) {
            root = argv[++i];
        } else if (a == "--check") {
            options.check = true;
        } else if (a == "--check-controllers") {
            options.checkControllers = true;
        } else if (a == "--generic-controllers") {
            options.genericControllers = true;
        } else if (a == "--runtime-controllers") {
            options.genericControllers = false;
        } else if (a == "--screen") {
            options.forceScreen = true;
        } else if (a == "--help" || a == "-h") {
            std::puts(
                "usage: CharonXrViewer [scene] [--root <folder that has assets/>] [--check] "
                "[--check-controllers] [--generic-controllers | --runtime-controllers] [--screen]\n"
                "  --check   load the scene headless (no OpenXR) and exit\n"
                "  --check-controllers  test controller rendering without OpenXR (engine build)\n"
                "  --generic-controllers  use bundled models (engine build)\n"
                "  --runtime-controllers  prefer OpenXR models (default, engine build)\n"
                "  --screen  skip OpenXR and draw to a window (the phone path)");
            return 0;
        } else {
            options.scene = a;
        }
    }

    std::error_code ec;
    if (!root.empty()) {
        fs::current_path(wizengine::utf8Path(root), ec);
    } else if (!fs::exists("assets/shaded.filamat", ec) && argc > 0) {
        // マテリアルの入った（ビルドした）assets/ を探す。リポジトリの直下の assets/ は
        // ソースなので .filamat が無い。
        const fs::path dir = fs::absolute(fs::path(argv[0]), ec).parent_path();
        for (const auto& candidate : {dir, dir.parent_path()}) {
            if (fs::exists(candidate / "assets" / "shaded.filamat", ec)) {
                fs::current_path(candidate, ec);
                break;
            }
        }
    }
    if (ec) LOGW("viewer", "could not change the working directory: %s", ec.message().c_str());

#ifdef _WIN32
    setupScreen(options);
#endif
    return wizengine::xrviewer::run(options);
}
