#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>

typedef struct _GstElement GstElement;
typedef struct _GMainLoop GMainLoop;

// Streams the rendered frames to a browser over WebRTC using GStreamer's
// webrtcbin - no external media server. Signaling is WHEP-style: the browser
// POSTs an SDP offer and handleOffer() returns the SDP answer. Frames are fed
// with pushFrame(). Requires the GStreamer webrtc/nice plugins.
//
// The WebRTC pipeline is rebuilt on every offer, so reloading the browser (or a
// new viewer) starts a fresh session. One viewer at a time.
// Video codec used for the WebRTC stream.
// - VP9:  CPU (software) encode; the fallback when no hardware exists.
// - H264: hardware encode when available (AMD AMF -> Media Foundation ->
//         software fallback). Frees the CPU almost entirely; every browser
//         and device decodes it - the compatibility baseline.
// - H265: hardware encode; better quality per bit than H264, but viewers are
//         Chrome 136+ / Safari 18+ only (Edge and Firefox never offer it).
//         Falls back to H264 at startup when no encoder exists.
// - AV1:  hardware encode (RDNA3+/RTX40+/Arc); best compression, royalty
//         free, Chrome/Edge/Firefox viewers. Needs rtpav1pay
//         (gst-plugins-rs); missing pieces fall back to H264 at startup.
enum class VideoCodec { VP9, H264, H265, AV1 };

class WebRtcStreamer {
public:
    WebRtcStreamer(int width, int height, int fps,
                   VideoCodec codec = VideoCodec::H264, int bitrateBps = 6000000);

    const char* codecName() const;
    int bitrateBps() const { return bitrate_; }
    int width() const { return width_; }
    int height() const { return height_; }
    int fps() const { return fps_; }

    // Changes the stream format for the NEXT negotiation (the pipeline is
    // rebuilt on every offer, so a reconnect picks this up). Frames of the
    // old size that are still in flight are dropped, not pushed into a
    // mismatched pipeline. Any thread.
    void setStreamFormat(int width, int height, int fps, int bitrateBps);

    // Forces a specific H.264 encoder element instead of the automatic
    // hardware-first pick - set once at startup (from --encoder) before any
    // streamer negotiates. The point is GPU selection: GStreamer registers
    // one element per GPU (amfh264enc = primary adapter, amfh264device1enc =
    // the next one, nvh264device0enc, ...), so choosing the element chooses
    // the GPU. An element that is not installed logs a warning and falls
    // back to the automatic pick. Applies to the H264, H265 and AV1 pickers
    // (whichever codec is active); VP9 is software and unaffected.
    static void setEncoderOverride(const std::string& name);

    // Colour conversion (RGBA -> NV12) on the GPU via d3d11convert instead of
    // CPU videoconvert - saves roughly one core per camera at 1080p60. Only
    // taken when the encoder is a D3D11-capable hardware family (amf/mf/
    // nvd3d11) and the d3d11 elements exist; otherwise the CPU path is used
    // regardless of this setting. Set from main (kGpuConvert) before
    // the endpoints are created.
    static void setPreferGpuConvert(bool prefer);
    ~WebRtcStreamer();

    WebRtcStreamer(const WebRtcStreamer&) = delete;
    WebRtcStreamer& operator=(const WebRtcStreamer&) = delete;

    void pushFrame(const uint8_t* rgba, std::size_t size);

    // 音（48 kHz ステレオ int16 の交互配置、frames フレーム）を音声のトラックへ。
    // latencySec = 映像の遅れ（描いてからエンコーダへ押し込むまで）。PTS は
    // 「パイプラインの時計の今 + latencySec」から始めて、以後は標本の数で途切れなく
    // 進める（映像の PTS = 押し込んだ時刻なので、同じ瞬間の絵と音が同じ時刻になる）。
    // 遅れが大きく変わった・音声のスレッドが遅れた（40 ms 以上ずれた）ときだけ
    // 付け直す。ブラウザの offer に音声（Opus）が無い回線・opusenc の無い環境では
    // 何もしない。音声のスレッドから。
    void pushAudio(const int16_t* pcm, std::size_t frames, double latencySec);
    // いまの回線に音声のトラックがあるか。
    bool hasAudio();

    // Given the browser's SDP offer, returns the SDP answer (blocking, with a
    // timeout). Empty string on failure.
    std::string handleOffer(const std::string& offerSdp);

    // Tear down the current WebRTC session (called when the viewer leaves), so
    // the next viewer starts from a clean pipeline.
    void stopSession();

private:
    // Create a fresh appsrc->encoder->webrtcbin pipeline. payloadType is the
    // RTP payload number the browser assigned to our codec in its offer: as
    // the answering side we must send with exactly that PT, or the browser
    // silently discards every packet (black picture, no errors anywhere).
    // audioPayloadType: ブラウザの offer が Opus に付けた番号（-1 = 音声なし）。
    void buildPipeline(int payloadType, const std::string& h264ProfileLevelId,
                       int audioPayloadType);
    void teardownPipeline();  // stop and free the current pipeline
    // 今の回線がこの大きさ（バイト数）の絵を受け取れるか: 回線がある・caps の大きさと合う・
    // appsrc に溜まり過ぎていない。pipelineMutex_ を持って呼ぶ（pushFrame）。
    bool acceptsFrameLocked(std::size_t size);

    // 次の回線の大きさ（setStreamFormat が書く。buildPipeline が caps に使う）。
    // /stats（HTTP スレッド）がロック無しで読むので atomic。
    std::atomic<int> width_;
    std::atomic<int> height_;
    // 今の回線の大きさ（buildPipeline が caps を決めたときだけ書く）。pushFrame は
    // こちらと比べる: 解像度を変えて再接続を頼んだ直後は width_ / height_ が先に
    // 新しい値になるが、回線はブラウザの読み込み直しまで古い大きさのままなので、
    // 新しい大きさの絵を入れると砂嵐になる。
    int sessionWidth_ = 0;
    int sessionHeight_ = 0;
    std::atomic<int> fps_;
    VideoCodec codec_;
    std::atomic<int> bitrate_;
    GstElement* pipeline_ = nullptr;
    GstElement* appsrc_ = nullptr;
    GstElement* audioSrc_ = nullptr;   // 音声の appsrc（無ければ null）
    unsigned long long audioNextPts_ = 0;  // 次の音のブロックの PTS (ns)
    bool audioStarted_ = false;
    // Keyframe warm-up: ask for an IDR every second for the first 5 seconds of
    // a session, so a keyframe lost during the handshake cannot leave the
    // browser stuck on a black frame.
    static constexpr unsigned kKeyframeEveryFrames = 60;
    static constexpr unsigned kKeyframeWarmupFrames = 300;
    unsigned framesSinceStart_ = 0;
    GstElement* webrtc_ = nullptr;
    GMainLoop* loop_ = nullptr;
    unsigned busWatchId_ = 0;  // must be removed before the pipeline is freed
    std::thread loopThread_;

    // guards pipeline_/appsrc_/webrtc_ vs pushFrame（回線の大きさ・fps・ビットレートの値も守る）
    std::mutex pipelineMutex_;
    std::mutex handleMutex_;    // serializes offers (one negotiation at a time)
};
