#pragma once

#include <gst/gst.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "streaming/CursorHider.h"

namespace wizengine::x11 {
class Connection;  // streaming/X11Window.h（Linux の X11 で窓を動かす・全画面にする）
}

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

// Window モードの窓の作り（タイトル・起動時に全画面にするか・出すモニター）。
struct WindowOptions {
    std::string title;        // 空 = シンクの既定のまま。窓を探す手掛かりなので窓ごとに別の文字列
    bool fullscreen = false;  // 起動時に全画面（F11 / Alt+Enter で切り替え）
    bool hideCursor = true;   // 全画面の間、動かさないマウスカーソルを消す（CursorHider）
    int monitor = 0;          // 出すモニター（VideoStreamer::monitors() の番号 1..N、0 = OS 任せ）
    // 始めの窓の中身の大きさ（-1 = 作業領域いっぱい、両方 -1 = 最大化。0 = もう片方から映像の
    // 縦横比で。両方 0 = 映像と同じ）。
    int width = 0, height = 0;
};

// このマシンのモニター（Windows と Linux の X11。XRandR。どちらでもなければ空）。番号は
// 1 = 主モニター、2.. = 残りを左から（同じ左端なら上から）。config.json の window.monitors は
// この番号で書く。
struct MonitorInfo {
    int x = 0, y = 0, width = 0, height = 0;          // 画面全体（仮想デスクトップの座標）
    int workX = 0, workY = 0, workW = 0, workH = 0;   // タスクバーを除いた作業領域
    bool primary = false;
    std::string name;  // OS の名前（Windows は DISPLAY1、X11 は XRandR の HDMI-1 など）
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

    // 全画面の切り替え（Window モード。X11 では窓が見つかっていればウィンドウマネージャへ
    // 頼む。それ以外でシンクが fullscreen を持たなければ何もせず false）。
    // シンクのプロパティを触るので、窓のスレッド（navigation の受け手）からではなく
    // 描画スレッドから呼ぶ。
    bool toggleFullscreen();
    // Window モードの窓のタイトルを付け直す（イベントでシーンを切り替えたとき。描画
    // スレッドから）。タイトルのタグを流れへ送り（シンクが窓に付ける）、Windows は次の
    // maintainWindow が WindowOptions::title と同じく書き直す。Window モード以外は何もしない。
    void setTitle(const std::string& title);
    bool fullscreenSupported() const { return fullscreenProp_ || x11_ != nullptr; }
    // 窓の世話（Windows。描画スレッドが毎フレーム呼ぶ。中で間引く）:
    //  ・この窓を探す（このプロセスの見えている窓のうち、文字列がタイトルそのものか
    //    「タイトル : 」で始まるもの。d3d12videosink はタグのタイトルに「 : 実行ファイル名」を
    //    足す）。だから複数の窓のタイトルは別々にしておく。
    //  ・タイトルを WindowOptions::title のとおりに書き直す。
    //  ・WindowOptions::monitor があれば、そのモニターの作業領域の中央へ動かし、着いてから
    //    全画面にする（シンクの全画面は窓のいるモニターに広がるため）。
    //  ・WindowOptions::width / height があれば、動かすときに大きさも決める（モニターの指定が
    //    無ければ、窓の出たモニターの中央へ）。
    // Linux の X11: 窓はシンクがバスに出す have-window-handle の ID（無ければタイトル）で
    // 知り、XRandR のモニターへ動かして、全画面は EWMH（_NET_WM_STATE_FULLSCREEN）で頼む
    // （streaming/X11Window）。X11 につながらなければ（Wayland だけ）全画面の頼みを
    // シンクのプロパティで当てるだけ。
    void maintainWindow();
    // 窓がフォーカスを失ったら長押しを解除する（描画スレッド）。
    bool windowFocused() const;
    // 全画面の窓のマウスカーソルを、しばらく動かさなければ消す・動いたら出す
    // （WindowOptions::hideCursor。描画スレッドが毎フレーム、maintainWindow の後に呼ぶ）。
    void updateCursor();

    // このマシンのモニターの一覧（番号順。Windows 以外は空）。
    static std::vector<MonitorInfo> monitors();

private:
    static GstPadProbeReturn onUpstreamEvent(GstPad* pad, GstPadProbeInfo* info,
                                             gpointer self);
    // バスの同期の受け手（ストリーミングのスレッド）: シンクが窓を作ったときの
    // have-window-handle から窓の ID を拾う（Linux の X11）。
    static GstBusSyncReply onBusSync(GstBus* bus, GstMessage* msg, gpointer self);
    // 頼まれていた全画面を当てる（X11 の窓が分かっていれば EWMH、無ければシンクのプロパティ）。
    void applyFullscreen();

    std::mutex navMutex_;
    std::function<void(const NavEvent&)> navHandler_;
    GstElement* pipeline_ = nullptr;
    GstElement* appsrc_ = nullptr;
    GstElement* videosink_ = nullptr;  // Window モードのシンク（名前 vsink）
    bool fullscreenProp_ = false;      // シンクが fullscreen プロパティを持つ
    std::string title_;                // Window モードの窓のタイトル
    int titleTick_ = 0;
    void* hwnd_ = nullptr;             // 見つけた窓（HWND）
    bool hideCursor_ = false;          // 全画面で動かさないカーソルを消す
    wizengine::streaming::CursorIdle cursorIdle_;
    int findTries_ = 0;                // 窓を探した回数（見つからなければ諦めて全画面だけ当てる）
    bool hasTarget_ = false;           // 動かす先のモニターがある
    MonitorInfo target_;
    int wantW_ = 0, wantH_ = 0;        // WindowOptions::width / height
    bool wantSize() const { return wantW_ != 0 || wantH_ != 0; }
    bool wantMaximize() const { return wantW_ < 0 && wantH_ < 0; }
    // 頼まれた大きさを、中身に使える上限の中で決める（wantSize() のとき）。
    void contentSize(int maxW, int maxH, int& w, int& h) const;
    bool placed_ = true;               // 動かし終えた（動かす先も大きさの指定も無ければ最初から true）
    int placeTries_ = 0;
    bool fullscreenPending_ = false;   // 動かし終えてから全画面にする
    std::unique_ptr<wizengine::x11::Connection> x11_;  // Linux の X11（つながらなければ null）
    std::atomic<std::uint64_t> sinkWindow_{0};         // シンクが知らせた窓の ID
    unsigned long xwin_ = 0;                           // 使っている X の窓
    int width_;
    int height_;
    int fps_;
};
