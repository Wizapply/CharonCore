#include "streaming/VideoStreamer.h"
#include "core/Ascii.h"
#include "core/Log.h"
#include "streaming/X11Window.h"

#include <gst/app/gstappsrc.h>
#include <gst/video/navigation.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include <stdexcept>
#include <string>
#include <utility>

namespace {
bool hasElement(const char* factory) {
    GstElementFactory* f = gst_element_factory_find(factory);
    if (!f) return false;
    gst_object_unref(f);
    return true;
}
}  // namespace

VideoStreamer::VideoStreamer(OutputMode mode, int width, int height, int fps,
                             const std::string& host, int port,
                             const WindowOptions& window)
    : width_(width), height_(height), fps_(fps) {
    gst_init(nullptr, nullptr);
    // See WebRtcStreamer: GLib output goes through the logger.
    g_set_print_handler([](const gchar* text) { LOGI("gst", "%s", text); });
    g_set_printerr_handler([](const gchar* text) { LOGW("gst", "%s", text); });

    // "web" / None mode: no GStreamer output. Frames reach the browser via the
    // browser via WebRtcStreamer instead, so leave the GStreamer pipeline null.
    if (mode == OutputMode::None) return;

    // Common source. Note: no vertical flip - Filament's Vulkan backend returns
    // readPixels data top-down already. (If you switch to the OpenGL backend,
    // which returns bottom-up, re-add "videoflip method=vertical-flip ! " here.)
    const std::string src =
        "appsrc name=src is-live=true format=time do-timestamp=true ! "
        "videoconvert ! ";

    std::string desc;
    if (mode == OutputMode::Window) {
        // Local preview window on this machine - no encoding needed.
        // シンクは名指しで選ぶ（autovideosink の中身では全画面の口が分からないため）:
        // d3d12videosink（Windows の既定）→ d3d11videosink → autovideosink（それ以外の OS）。
        // どちらの D3D シンクも Alt+Enter で全画面を切り替えられ、fullscreen プロパティで
        // こちらからも切り替える（F11）。
        std::string sink;
        if (hasElement("d3d12videosink")) {
            sink = "d3d12videosink name=vsink sync=false fullscreen-on-alt-enter=true";
        } else if (hasElement("d3d11videosink")) {
            sink = "d3d11videosink name=vsink sync=false "
                   "fullscreen-toggle-mode=alt-enter+property";
        } else {
            sink = "autovideosink name=vsink sync=false";
        }
        desc = src + sink;
    } else if (mode == OutputMode::Rtsp) {
        // Encode and PUBLISH to an RTSP server (e.g. MediaMTX). MediaMTX then
        // re-serves it as WebRTC/HLS for browsers. `host` carries the full RTSP
        // URL here (e.g. rtsp://127.0.0.1:8554/wiz).
        desc = src +
               "x264enc tune=zerolatency speed-preset=ultrafast key-int-max=" +
               std::to_string(fps_) +
               " ! h264parse ! rtspclientsink latency=0 location=" + host;
    } else {
        // Encode to H.264 and send as RTP/UDP. key-int-max = fps -> ~1 keyframe/s.
        desc = src +
               "x264enc tune=zerolatency speed-preset=ultrafast key-int-max=" +
               std::to_string(fps_) +
               " ! rtph264pay config-interval=1 pt=96 ! "
               "udpsink host=" + host + " port=" + std::to_string(port);
    }

    GError* err = nullptr;
    pipeline_ = gst_parse_launch(desc.c_str(), &err);
    if (!pipeline_) {
        const std::string msg = err ? err->message : "gst_parse_launch failed";
        if (err) g_error_free(err);
        throw std::runtime_error(msg);
    }
    if (err) g_error_free(err);

    appsrc_ = gst_bin_get_by_name(GST_BIN(pipeline_), "src");
    if (mode == OutputMode::Window) {
        title_ = window.title;
        hideCursor_ = window.hideCursor;
        videosink_ = gst_bin_get_by_name(GST_BIN(pipeline_), "vsink");
        fullscreenProp_ =
            videosink_ &&
            g_object_class_find_property(G_OBJECT_GET_CLASS(videosink_), "fullscreen");
#if !defined(_WIN32)
        // Linux: X11 につながれば、窓のモニターへの移動と全画面はこちらが X11 で受け持つ
        // （autovideosink は fullscreen を持たない）。窓の ID はシンクが窓を作ったときに
        // バスへ出す have-window-handle で知る。
        {
            auto x = std::make_unique<wizengine::x11::Connection>();
            if (x->open()) {
                x11_ = std::move(x);
                if (GstBus* bus = gst_element_get_bus(pipeline_)) {
                    gst_bus_set_sync_handler(bus, &VideoStreamer::onBusSync, this, nullptr);
                    gst_object_unref(bus);
                }
            }
        }
        // 窓を探せるか: X11 につながっている。
        const bool canFind = x11_ != nullptr;
#else
        // 窓を探せるか: タイトルで探すので、タイトルがある。
        const bool canFind = !title_.empty();
#endif
        // 出すモニター。番号が無ければ警告して OS 任せ。
        if (window.monitor > 0) {
            const auto mons = monitors();
            if (mons.empty()) {
                LOGW("video", "monitor %d: choosing a monitor needs Windows or X11 (DISPLAY) - "
                              "the OS places the window",
                     window.monitor);
            } else if (window.monitor <= int(mons.size())) {
                target_ = mons[std::size_t(window.monitor - 1)];
                hasTarget_ = canFind;
                placed_ = !hasTarget_;
            } else {
                LOGW("video", "monitor %d does not exist (this machine has %zu) - "
                              "the OS places the window",
                     window.monitor, mons.size());
            }
        }
        // 始めの窓の大きさ（決めるのは窓が見つかってから = maintainWindow）。
        if (window.width != 0 || window.height != 0) {
            if (canFind) {
                wantW_ = window.width;
                wantH_ = window.height;
                placed_ = false;
            } else {
                LOGW("video", "window size: needs Windows or X11 (DISPLAY) - the sink decides it");
            }
        }
        const bool canFullscreen = fullscreenProp_ || x11_ != nullptr;
        if (window.fullscreen) {
            if (!canFullscreen) {
                LOGW("video", "this video sink has no fullscreen mode - starting windowed");
            } else if (!placed_ || x11_) {
                // 全画面は窓のいるモニターに広がるので、そのモニターへ動かしてから（大きさも
                // 先に決める = 全画面をやめるとその大きさに戻る）。X11 は
                // 窓が出て（map されて）からでないとウィンドウマネージャが頼みを受けない。
                fullscreenPending_ = true;
            } else {
                g_object_set(videosink_, "fullscreen", TRUE, nullptr);
            }
        }
        LOGI("video", "window sink: %s%s%s%s",
             videosink_ ? GST_OBJECT_NAME(gst_element_get_factory(videosink_)) : "?",
             window.fullscreen && canFullscreen ? " (fullscreen)" : "",
             hasTarget_ ? (" on monitor " + std::to_string(window.monitor)).c_str() : "",
             x11_ ? " [x11]" : "");
    }

    // 窓のキー / マウスはシンクから上流へ navigation イベントとして流れてくる
    // （videoconvert は上流へそのまま通す）。appsrc の出口で拾う。
    if (mode == OutputMode::Window) {
        if (GstPad* pad = gst_element_get_static_pad(appsrc_, "src")) {
            gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_EVENT_UPSTREAM,
                              &VideoStreamer::onUpstreamEvent, this, nullptr);
            gst_object_unref(pad);
        }
    }

    const std::string caps =
        "video/x-raw,format=RGBA,width=" + std::to_string(width_) +
        ",height=" + std::to_string(height_) +
        ",framerate=" + std::to_string(fps_) + "/1";
    GstCaps* c = gst_caps_from_string(caps.c_str());
    g_object_set(appsrc_, "caps", c, nullptr);
    gst_caps_unref(c);

    gst_element_set_state(pipeline_, GST_STATE_PLAYING);

    // 窓のタイトル: シンクはタイトルのタグ（GST_TAG_TITLE）を窓のタイトルにする。appsrc に
    // 送ると最初のバッファの前に流れる（basesrc が流れの中へ差し込む）。
    if (mode == OutputMode::Window && !window.title.empty()) {
        GstTagList* tags = gst_tag_list_new(GST_TAG_TITLE, window.title.c_str(), nullptr);
        gst_element_send_event(appsrc_, gst_event_new_tag(tags));
    }
}

VideoStreamer::~VideoStreamer() {
    if (pipeline_ && x11_) {
        if (GstBus* bus = gst_element_get_bus(pipeline_)) {
            gst_bus_set_sync_handler(bus, nullptr, nullptr, nullptr);
            gst_object_unref(bus);
        }
    }
    if (videosink_) gst_object_unref(videosink_);
    if (appsrc_) {
        gst_app_src_end_of_stream(GST_APP_SRC(appsrc_));
        gst_object_unref(appsrc_);
    }
    if (pipeline_) {
        gst_element_set_state(pipeline_, GST_STATE_NULL);
        gst_object_unref(pipeline_);
    }
}

GstBusSyncReply VideoStreamer::onBusSync(GstBus*, GstMessage* msg, gpointer user) {
    // gst_video_overlay_got_window_handle() が出す要素メッセージ
    // （"have-window-handle"、窓の ID は guint64 の "window-handle"）。
    if (GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ELEMENT) {
        const GstStructure* s = gst_message_get_structure(msg);
        guint64 handle = 0;
        if (s && gst_structure_has_name(s, "have-window-handle") &&
            gst_structure_get_uint64(s, "window-handle", &handle) && handle != 0) {
            static_cast<VideoStreamer*>(user)->sinkWindow_.store(handle);
        }
    }
    return GST_BUS_PASS;
}

void VideoStreamer::applyFullscreen() {
    fullscreenPending_ = false;
#if !defined(_WIN32)
    if (x11_ && xwin_) {
        x11_->setFullscreen(xwin_, 1);
        return;
    }
#endif
    if (videosink_ && fullscreenProp_) {
        g_object_set(videosink_, "fullscreen", TRUE, nullptr);
    } else {
        LOGW("video", "this video sink has no fullscreen mode - staying windowed");
    }
}

void VideoStreamer::setTitle(const std::string& title) {
    if (!videosink_ || !appsrc_ || title.empty() || title == title_) return;
    title_ = title;
    // 次の maintainWindow ですぐ書き直す（間引きの数え待ちをしない）。
    titleTick_ = 1 << 20;
    GstTagList* tags = gst_tag_list_new(GST_TAG_TITLE, title.c_str(), nullptr);
    gst_element_send_event(appsrc_, gst_event_new_tag(tags));
}

bool VideoStreamer::toggleFullscreen() {
#if !defined(_WIN32)
    if (x11_ && xwin_ && x11_->exists(xwin_)) {
        x11_->setFullscreen(xwin_, 2);
        LOGI("video", "window fullscreen toggled (x11)");
        return true;
    }
#endif
    if (!videosink_ || !fullscreenProp_) return false;
    gboolean cur = FALSE;
    g_object_get(videosink_, "fullscreen", &cur, nullptr);
    g_object_set(videosink_, "fullscreen", cur ? FALSE : TRUE, nullptr);
    LOGI("video", "window %s", cur ? "windowed" : "fullscreen");
    return true;
}

std::vector<MonitorInfo> VideoStreamer::monitors() {
    std::vector<MonitorInfo> out;
#ifdef _WIN32
    EnumDisplayMonitors(
        nullptr, nullptr,
        [](HMONITOR m, HDC, LPRECT, LPARAM lp) -> BOOL {
            MONITORINFOEXW mi{};
            mi.cbSize = sizeof(mi);
            if (!GetMonitorInfoW(m, &mi)) return TRUE;
            MonitorInfo info;
            info.x = mi.rcMonitor.left;
            info.y = mi.rcMonitor.top;
            info.width = mi.rcMonitor.right - mi.rcMonitor.left;
            info.height = mi.rcMonitor.bottom - mi.rcMonitor.top;
            info.workX = mi.rcWork.left;
            info.workY = mi.rcWork.top;
            info.workW = mi.rcWork.right - mi.rcWork.left;
            info.workH = mi.rcWork.bottom - mi.rcWork.top;
            info.primary = (mi.dwFlags & MONITORINFOF_PRIMARY) != 0;
            char name[64] = {0};
            WideCharToMultiByte(CP_UTF8, 0, mi.szDevice, -1, name, sizeof(name), nullptr,
                                nullptr);
            info.name = name;
            // "\\.\DISPLAY1" の頭は読みにくいので落とす。
            if (info.name.rfind("\\\\.\\", 0) == 0) info.name.erase(0, 4);
            reinterpret_cast<std::vector<MonitorInfo>*>(lp)->push_back(info);
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&out));
#else
    // Linux の X11（XRandR）。つながらなければ（Wayland だけ）空。
    wizengine::x11::Connection x;
    if (x.open()) out = x.monitors();
#endif
    // 1 = 主モニター、残りは左から（同じ左端なら上から）。
    std::stable_sort(out.begin(), out.end(), [](const MonitorInfo& a, const MonitorInfo& b) {
        if (a.primary != b.primary) return a.primary;
        if (a.x != b.x) return a.x < b.x;
        return a.y < b.y;
    });
    return out;
}

void VideoStreamer::contentSize(int maxW, int maxH, int& w, int& h) const {
    w = wantW_ < 0 ? maxW : std::min(wantW_, maxW);
    h = wantH_ < 0 ? maxH : std::min(wantH_, maxH);
    // 0 = もう片方から映像の縦横比で。
    if (w == 0) w = std::min(maxW, h * width_ / height_);
    if (h == 0) h = std::min(maxH, w * height_ / width_);
    w = std::max(1, w);
    h = std::max(1, h);
}

bool VideoStreamer::windowFocused() const {
#ifdef _WIN32
    return !hwnd_ || GetForegroundWindow() == static_cast<HWND>(hwnd_);
#else
    return !x11_ || !xwin_ || x11_->focused(xwin_);
#endif
}

void VideoStreamer::maintainWindow() {
    if (!videosink_) return;
#ifdef _WIN32
    // 動かし終えるまでは 3 フレームに 1 回、その後はタイトルの見張りだけ 30 フレームに 1 回。
    const bool settling = !placed_ || fullscreenPending_ || !hwnd_;
    if (++titleTick_ < (settling ? 3 : 30)) return;
    titleTick_ = 0;
    if (title_.empty()) {
        if (fullscreenPending_) applyFullscreen();
        return;
    }
    std::wstring want;
    {
        const int n = MultiByteToWideChar(CP_UTF8, 0, title_.c_str(), -1, nullptr, 0);
        if (n <= 1) return;
        want.resize(std::size_t(n - 1));
        MultiByteToWideChar(CP_UTF8, 0, title_.c_str(), -1, want.data(), n);
    }
    HWND hwnd = static_cast<HWND>(hwnd_);
    if (hwnd && !IsWindow(hwnd)) hwnd = nullptr;
    if (!hwnd) {
        // このプロセスの見えているトップレベルの窓（コンソールを除く）のうち、文字列が
        // タイトルそのもの（書き直した後）か「タイトル : 」で始まるもの（シンクが付けた後）。
        struct Ctx {
            DWORD pid;
            HWND console;
            const std::wstring* want;
            HWND found;
        } ctx{GetCurrentProcessId(), GetConsoleWindow(), &want, nullptr};
        EnumWindows(
            [](HWND h, LPARAM lp) -> BOOL {
                auto& c = *reinterpret_cast<Ctx*>(lp);
                DWORD pid = 0;
                GetWindowThreadProcessId(h, &pid);
                if (pid != c.pid || h == c.console || !IsWindowVisible(h)) return TRUE;
                wchar_t cur[512] = {0};
                GetWindowTextW(h, cur, 512);
                const std::wstring text(cur);
                if (text == *c.want || text.rfind(*c.want + L" : ", 0) == 0) {
                    c.found = h;
                    return FALSE;
                }
                return TRUE;
            },
            reinterpret_cast<LPARAM>(&ctx));
        hwnd = ctx.found;
        hwnd_ = hwnd;
        if (!hwnd) {
            // 10 秒ほど探して見つからなければ（タイトルが付かないシンクなど）動かすのを
            // 諦め、全画面の頼みだけ当てる。
            if (++findTries_ == 200) {
                LOGW("video", "could not find the window \"%s\" - not placing it",
                     title_.c_str());
                placed_ = true;
                if (fullscreenPending_) applyFullscreen();
            }
            return;
        }
        // シンクの窓は無地のアイコンなので、exe のアイコン（CharonCore.rc の 1 番）を付ける。
        for (const auto [which, metric] : {std::pair{ICON_BIG, SM_CXICON}, std::pair{ICON_SMALL, SM_CXSMICON}}) {
            const int px = GetSystemMetrics(metric);
            if (HANDLE icon = LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1), IMAGE_ICON,
                                         px, px, LR_SHARED)) {
                SendMessageTimeoutW(hwnd, WM_SETICON, WPARAM(which), reinterpret_cast<LPARAM>(icon),
                                    SMTO_ABORTIFHUNG, 50, nullptr);
            }
        }
    }
    // 送るだけ（SetWindowText は窓のスレッドへ同期で送られ、窓が詰まると待つ）。
    {
        wchar_t cur[512] = {0};
        GetWindowTextW(hwnd, cur, 512);
        if (want != cur) {
            SendMessageTimeoutW(hwnd, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(want.c_str()),
                                SMTO_ABORTIFHUNG, 50, nullptr);
        }
    }
    if (!placed_) {
        if (!hasTarget_) {  // モニターの指定なし: 窓の出たモニターで大きさだけ決める
            MONITORINFO mi{};
            mi.cbSize = sizeof(mi);
            GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi);
            target_.x = mi.rcMonitor.left;
            target_.y = mi.rcMonitor.top;
            target_.width = mi.rcMonitor.right - mi.rcMonitor.left;
            target_.height = mi.rcMonitor.bottom - mi.rcMonitor.top;
            target_.workX = mi.rcWork.left;
            target_.workY = mi.rcWork.top;
            target_.workW = mi.rcWork.right - mi.rcWork.left;
            target_.workH = mi.rcWork.bottom - mi.rcWork.top;
            target_.name = "(current)";
            hasTarget_ = true;
        }
        // 外枠の大きさ: 指定があれば中身 + 枠、無ければ今のまま。作業領域に収まるように縮める。
        // 最大化は、モニターへ着いてから窓に頼む（大きさは窓が決める）。
        RECT r{}, c{};
        GetWindowRect(hwnd, &r);
        GetClientRect(hwnd, &c);
        const int curW = r.right - r.left, curH = r.bottom - r.top;
        int w = std::min(curW, target_.workW), h = std::min(curH, target_.workH);
        bool sized = true;
        if (wantMaximize()) {
            sized = IsZoomed(hwnd) != FALSE;
        } else if (wantSize()) {
            const int frameW = curW - int(c.right), frameH = curH - int(c.bottom);
            contentSize(target_.workW - frameW, target_.workH - frameH, w, h);
            w += frameW;
            h += frameH;
            sized = std::abs(curW - w) <= 1 && std::abs(curH - h) <= 1;
        }
        const POINT center{target_.x + target_.width / 2, target_.y + target_.height / 2};
        const HMONITOR wantMon = MonitorFromPoint(center, MONITOR_DEFAULTTONEAREST);
        const bool there = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST) == wantMon;
        if (sized && there) {
            placed_ = true;
            LOGI("video", "window \"%s\" is on monitor %s (%ldx%ld)", title_.c_str(),
                 target_.name.c_str(), c.right, c.bottom);
        } else if (++placeTries_ > 20) {
            placed_ = true;
            LOGW("video", "could not place the window \"%s\" on monitor %s (%ldx%ld)",
                 title_.c_str(), target_.name.c_str(), c.right, c.bottom);
        } else if (there && wantMaximize()) {
            ShowWindowAsync(hwnd, SW_MAXIMIZE);
            return;
        } else {
            // 作業領域の中央へ。非同期 = 窓のスレッドを待たない。着いたかは次の回に確かめる。
            const int x = target_.workX + (target_.workW - w) / 2;
            const int y = target_.workY + (target_.workH - h) / 2;
            SetWindowPos(hwnd, nullptr, x, y, w, h,
                         SWP_NOZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
            return;
        }
    }
    if (placed_ && fullscreenPending_) applyFullscreen();
#else
    // ---- Linux（X11） ----
    if (!x11_) {  // X11 につながらない（Wayland だけ）: 全画面の頼みだけシンクへ
        if (fullscreenPending_) applyFullscreen();
        return;
    }
    // X11 ではタイトルの書き直しは要らない（シンクがタグのとおりに付ける）ので、窓を
    // 見つけて（F11 の全画面に要る）動かし終え、全画面を当てたら何もしない。それまでは
    // 3 フレームに 1 回。
    if (placed_ && !fullscreenPending_ && (xwin_ || findTries_ >= 200)) return;
    if (++titleTick_ < 3) return;
    titleTick_ = 0;
    if (xwin_ && !x11_->exists(xwin_)) xwin_ = 0;
    if (!xwin_) {
        xwin_ = static_cast<unsigned long>(sinkWindow_.load());
        if (!xwin_) xwin_ = x11_->findByTitle(title_);
        if (!xwin_) {
            // 10 秒ほど探して見つからなければ動かすのを諦め、全画面はシンクのプロパティで。
            if (++findTries_ == 200) {
                LOGW("video", "could not find the X11 window \"%s\" - not placing it",
                     title_.c_str());
                placed_ = true;
                if (fullscreenPending_) applyFullscreen();
            }
            return;
        }
        LOGD("video", "X11 window 0x%lx for \"%s\"", xwin_, title_.c_str());
    }
    // 画面に出る（map される）前の頼みは、ウィンドウマネージャが受けない（全画面は捨てられ、
    // 位置は map のときに置き直される）。
    if (!x11_->viewable(xwin_)) return;
    if (!placed_) {
        if (!hasTarget_) {  // モニターの指定なし: 窓の出たモニターで大きさだけ決める
            for (const MonitorInfo& m : x11_->monitors()) {
                if (target_.workW == 0 || x11_->isOn(xwin_, m)) target_ = m;
            }
            hasTarget_ = true;
        }
        int w = 0, h = 0;  // 0 = 大きさは今のまま
        if (wantSize()) contentSize(target_.workW, target_.workH, w, h);
        if (x11_->isOn(xwin_, target_) && x11_->isSized(xwin_, target_, w, h)) {
            placed_ = true;
            LOGI("video", "window \"%s\" is on monitor %s", title_.c_str(),
                 target_.name.c_str());
        } else if (++placeTries_ > 20) {
            placed_ = true;
            LOGW("video", "could not place the window \"%s\" on monitor %s", title_.c_str(),
                 target_.name.c_str());
        } else {
            x11_->moveToCenter(xwin_, target_, w, h);
            return;
        }
    }
    if (fullscreenPending_) applyFullscreen();
#endif
}

void VideoStreamer::updateCursor() {
    if (!hideCursor_) return;
    const bool was = cursorIdle_.hidden();
    const auto now = std::chrono::steady_clock::now();
    int x = 0, y = 0;
#ifdef _WIN32
    namespace st = wizengine::streaming;
    if (!hwnd_ || !IsWindow(static_cast<HWND>(hwnd_)) || !st::cursorPosition(x, y)) return;
    const bool hide = cursorIdle_.update(st::isFullscreenWindow(hwnd_), x, y, now);
    if (hide != was) st::setWindowCursorHidden(hwnd_, hide);
#else
    if (!x11_ || !xwin_ || !x11_->pointer(xwin_, x, y)) return;
    const bool hide = cursorIdle_.update(x11_->isFullscreen(xwin_), x, y, now);
    if (hide != was) x11_->setCursorHidden(xwin_, hide);
#endif
    if (hide != was) LOGD("video", "mouse cursor %s", hide ? "hidden (idle)" : "shown");
}

bool VideoStreamer::pollError(std::string& why) {
    if (!pipeline_) return false;
    GstBus* bus = gst_element_get_bus(pipeline_);
    if (!bus) return false;
    GstMessage* msg = gst_bus_pop_filtered(bus, GST_MESSAGE_ERROR);
    gst_object_unref(bus);
    if (!msg) return false;
    GError* err = nullptr;
    gst_message_parse_error(msg, &err, nullptr);
    why = err ? err->message : "pipeline error";
    if (err) g_error_free(err);
    gst_message_unref(msg);
    return true;
}

void VideoStreamer::setNavigationHandler(std::function<void(const NavEvent&)> handler) {
    std::lock_guard<std::mutex> lk(navMutex_);
    navHandler_ = std::move(handler);
}

GstPadProbeReturn VideoStreamer::onUpstreamEvent(GstPad*, GstPadProbeInfo* info,
                                                 gpointer user) {
    GstEvent* ev = GST_PAD_PROBE_INFO_EVENT(info);
    if (!ev || GST_EVENT_TYPE(ev) != GST_EVENT_NAVIGATION) return GST_PAD_PROBE_OK;
    auto* self = static_cast<VideoStreamer*>(user);
    NavEvent n;
    switch (gst_navigation_event_get_type(ev)) {
        case GST_NAVIGATION_EVENT_KEY_PRESS:
        case GST_NAVIGATION_EVENT_KEY_RELEASE: {
            const gchar* key = nullptr;
            if (!gst_navigation_event_parse_key_event(ev, &key) || !key || !*key) {
                return GST_PAD_PROBE_OK;
            }
            n.type = gst_navigation_event_get_type(ev) == GST_NAVIGATION_EVENT_KEY_PRESS
                         ? NavEvent::Type::KeyPress
                         : NavEvent::Type::KeyRelease;
            n.key = wizengine::toLowerAscii(key);
            break;
        }
        case GST_NAVIGATION_EVENT_MOUSE_BUTTON_PRESS:
        case GST_NAVIGATION_EVENT_MOUSE_BUTTON_RELEASE: {
            if (!gst_navigation_event_parse_mouse_button_event(ev, &n.button, &n.x, &n.y)) {
                return GST_PAD_PROBE_OK;
            }
            n.type = gst_navigation_event_get_type(ev) == GST_NAVIGATION_EVENT_MOUSE_BUTTON_PRESS
                         ? NavEvent::Type::MousePress
                         : NavEvent::Type::MouseRelease;
            break;
        }
        case GST_NAVIGATION_EVENT_MOUSE_MOVE:
            if (!gst_navigation_event_parse_mouse_move_event(ev, &n.x, &n.y)) {
                return GST_PAD_PROBE_OK;
            }
            n.type = NavEvent::Type::MouseMove;
            break;
        case GST_NAVIGATION_EVENT_MOUSE_SCROLL:
            if (!gst_navigation_event_parse_mouse_scroll_event(ev, &n.x, &n.y, &n.dx, &n.dy)) {
                return GST_PAD_PROBE_OK;
            }
            n.type = NavEvent::Type::Scroll;
            break;
        default:
            return GST_PAD_PROBE_OK;
    }
#if GST_CHECK_VERSION(1, 22, 0)
    GstNavigationModifierType mods = GST_NAVIGATION_MODIFIER_NONE;
    if (gst_navigation_event_parse_modifier_state(ev, &mods)) {
        n.ctrl = (mods & GST_NAVIGATION_MODIFIER_CONTROL_MASK) != 0;
        n.shift = (mods & GST_NAVIGATION_MODIFIER_SHIFT_MASK) != 0;
        n.alt = (mods & GST_NAVIGATION_MODIFIER_MOD1_MASK) != 0;
    }
#endif
    std::lock_guard<std::mutex> lk(self->navMutex_);
    if (self->navHandler_) self->navHandler_(n);
    return GST_PAD_PROBE_OK;
}

void VideoStreamer::pushFrame(const uint8_t* rgba, size_t size) {
    if (!appsrc_) return;  // None mode: nothing to push to.
    // 下流（エンコーダ・シンク）が詰まっている間は絵を捨てる。appsrc には上限が無く、
    // 止まったパイプラインへ押し込み続けると 1080p で毎秒数百 MB 溜まる。流れている間は
    // 1〜2 枚しか溜まらないので、ふだんは何も捨てない。
    if (gst_app_src_get_current_level_bytes(GST_APP_SRC(appsrc_)) > 4 * guint64(size)) return;
    GstBuffer* buffer = gst_buffer_new_allocate(nullptr, size, nullptr);
    gst_buffer_fill(buffer, 0, rgba, size);
    // push_buffer takes ownership of the buffer.
    gst_app_src_push_buffer(GST_APP_SRC(appsrc_), buffer);
}
