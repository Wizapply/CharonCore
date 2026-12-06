#include "streaming/VideoStreamer.h"
#include "core/Log.h"

#include <gst/app/gstappsrc.h>
#include <gst/video/navigation.h>

#include <cctype>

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
        videosink_ = gst_bin_get_by_name(GST_BIN(pipeline_), "vsink");
        fullscreenProp_ =
            videosink_ &&
            g_object_class_find_property(G_OBJECT_GET_CLASS(videosink_), "fullscreen");
        if (window.fullscreen) {
            if (fullscreenProp_) {
                g_object_set(videosink_, "fullscreen", TRUE, nullptr);
            } else {
                LOGW("video", "this video sink has no fullscreen mode - starting windowed");
            }
        }
        LOGI("video", "window sink: %s%s",
             videosink_ ? GST_OBJECT_NAME(gst_element_get_factory(videosink_)) : "?",
             window.fullscreen && fullscreenProp_ ? " (fullscreen)" : "");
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

bool VideoStreamer::toggleFullscreen() {
    if (!videosink_ || !fullscreenProp_) return false;
    gboolean cur = FALSE;
    g_object_get(videosink_, "fullscreen", &cur, nullptr);
    g_object_set(videosink_, "fullscreen", cur ? FALSE : TRUE, nullptr);
    LOGI("video", "window %s", cur ? "windowed" : "fullscreen");
    return true;
}

void VideoStreamer::maintainWindowTitle() {
#ifdef _WIN32
    if (title_.empty() || ++titleTick_ < 30) return;
    titleTick_ = 0;
    // このプロセスの見えているトップレベルの窓（コンソールを除く）= シンクの窓。
    struct Ctx {
        DWORD pid;
        HWND console;
        std::wstring title;
    } ctx{GetCurrentProcessId(), GetConsoleWindow(), {}};
    const int n = MultiByteToWideChar(CP_UTF8, 0, title_.c_str(), -1, nullptr, 0);
    if (n <= 1) return;
    ctx.title.resize(std::size_t(n - 1));
    MultiByteToWideChar(CP_UTF8, 0, title_.c_str(), -1, ctx.title.data(), n);
    EnumWindows(
        [](HWND h, LPARAM lp) -> BOOL {
            const auto& c = *reinterpret_cast<const Ctx*>(lp);
            DWORD pid = 0;
            GetWindowThreadProcessId(h, &pid);
            if (pid != c.pid || h == c.console || !IsWindowVisible(h)) return TRUE;
            wchar_t cur[512] = {0};
            GetWindowTextW(h, cur, 512);
            // 送るだけ（SetWindowText は窓のスレッドへ同期で送られ、窓が詰まると待つ）。
            if (c.title != cur) {
                SendMessageTimeoutW(h, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(c.title.c_str()),
                                    SMTO_ABORTIFHUNG, 50, nullptr);
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&ctx));
#endif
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
            n.key = key;
            for (auto& c : n.key) c = char(std::tolower(static_cast<unsigned char>(c)));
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
    GstBuffer* buffer = gst_buffer_new_allocate(nullptr, size, nullptr);
    gst_buffer_fill(buffer, 0, rgba, size);
    // push_buffer takes ownership of the buffer.
    gst_app_src_push_buffer(GST_APP_SRC(appsrc_), buffer);
}
