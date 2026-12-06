#pragma once

#include <gst/gst.h>

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>

// How rendered frames are presented.
enum class OutputMode {
    None,    // no GStreamer output; browser views via WebRTC (WebRtcStreamer)
    Window,  // show locally in a GStreamer preview window (no encoding)
    Stream,  // encode to H.264 and send as RTP/UDP to host:port
    Rtsp,    // encode to H.264 and publish to an RTSP server (e.g. MediaMTX)
};

// キー / マウスの入力（Window モードの窓に来た GStreamer の navigation イベント）。
// 座標は映像のピクセル（窓の大きさに依らない。シンクが縮尺を戻して送る）。
struct NavEvent {
    enum class Type { KeyPress, KeyRelease, MousePress, MouseRelease, MouseMove, Scroll };
    Type type = Type::MouseMove;
    std::string key;  // キーの名前（小文字。シンクにより "w" / "space" / "left" など）
    int button = 0;   // 1 = 左、2 = 中、3 = 右
    double x = 0.0, y = 0.0;    // マウスの位置
    double dx = 0.0, dy = 0.0;  // スクロール量（上 = +dy）
    // 押していた修飾キー（GStreamer 1.22 以降のシンクが付ける。付けない古い版・
    // シンクでは false のまま = main がキーの押し離しから補う）。
    bool ctrl = false, shift = false, alt = false;
};

// Window モードの窓の作り（タイトルと、起動時に全画面にするか）。
struct WindowOptions {
    std::string title;        // 空 = シンクの既定のまま
    bool fullscreen = false;  // 起動時に全画面（F11 / Alt+Enter で切り替え）
};

// Wraps a GStreamer pipeline. Feed RGBA frames with pushFrame().
//   Window: appsrc -> videoconvert -> d3d12videosink / d3d11videosink / autovideosink
//   Stream: appsrc -> videoconvert -> videoflip -> x264enc -> rtph264pay -> udpsink
class VideoStreamer {
public:
    VideoStreamer(OutputMode mode, int width, int height, int fps,
                  const std::string& host, int port,
                  const WindowOptions& window = WindowOptions());
    ~VideoStreamer();

    VideoStreamer(const VideoStreamer&) = delete;
    VideoStreamer& operator=(const VideoStreamer&) = delete;

    void pushFrame(const uint8_t* rgba, size_t size);

    // Window モードの窓のキー / マウス。呼ばれるのは GStreamer のスレッド（窓の
    // メッセージループ）なので、受け手は短く済ませる（コマンドのキューに積む等）。
    void setNavigationHandler(std::function<void(const NavEvent&)> handler);
    // パイプラインがエラーで止まったか（Window モードでは窓を閉じたとき = シンクが
    // "Output window was closed" を出す）。描画スレッドが毎フレーム呼ぶ（バスを覗くだけ）。
    // 理由は why へ。
    bool pollError(std::string& why);

    // 全画面の切り替え（Window モード。シンクが fullscreen を持たなければ何もせず false）。
    // シンクのプロパティを触るので、窓のスレッド（navigation の受け手）からではなく
    // 描画スレッドから呼ぶ。
    bool toggleFullscreen();
    bool fullscreenSupported() const { return fullscreenProp_; }
    // 窓のタイトルを WindowOptions::title のとおりに保つ（Windows。d3d12videosink は
    // タグのタイトルに「 : 実行ファイル名」を足すので、窓の文字列を直接書き直す）。
    // 描画スレッドが毎フレーム呼ぶ（中で 0.5 秒に 1 回に間引く）。他の OS は何もしない。
    void maintainWindowTitle();

private:
    static GstPadProbeReturn onUpstreamEvent(GstPad* pad, GstPadProbeInfo* info,
                                             gpointer self);

    std::mutex navMutex_;
    std::function<void(const NavEvent&)> navHandler_;
    GstElement* pipeline_ = nullptr;
    GstElement* appsrc_ = nullptr;
    GstElement* videosink_ = nullptr;  // Window モードのシンク（名前 vsink）
    bool fullscreenProp_ = false;      // シンクが fullscreen プロパティを持つ
    std::string title_;                // Window モードの窓のタイトル
    int titleTick_ = 0;
    int width_;
    int height_;
    int fps_;
};
