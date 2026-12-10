#include "streaming/AudioPlayer.h"

#include <gst/app/gstappsrc.h>
#include <gst/gst.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <mutex>
#include <vector>

#include "core/Log.h"

namespace wizengine {
namespace streaming {

namespace {

// 作ってから押し込むまでの揺れとして申告する遅れ（appsrc の min-latency）。音声の
// スレッドは 10 ms のブロックを実時間に追いつくまで作るので、寝坊で 1〜2 ブロック
// 遅れて着く。これより遅れて着いた標本は sink が捨てる（プチッと鳴る）。
constexpr GstClockTime kPushSlack = 40 * GST_MSECOND;
// PTS を付け直すずれ（WebRtcStreamer::pushAudio と同じ）。
constexpr long long kResyncNs = 40 * (long long)GST_MSECOND;
// エラーで畳んだ後、作り直しを試すまでの間。
constexpr std::chrono::seconds kRetryAfter{3};
// 作ってからこの間エラーが無ければ「出せている」と見なす。
constexpr std::chrono::milliseconds kConfirmAfter{1000};

// 試す sink の並び。利用者が選んだ sink（audio.sink）はそれだけ。既定（autoaudiosink）の
// ときは、開けなければ OS ごとの別の口も試す: Windows の autoaudiosink は WASAPI を選ぶが、
// 端点を作れない状態（AUDCLNT_E_ENDPOINT_CREATE_FAILED。実機で、既定のスピーカーがこれで
// 開けず DirectSound では開けた）がある。
std::vector<std::string> sinkCandidates(const std::string& chosen) {
    if (!chosen.empty() && chosen != "autoaudiosink") return {chosen};
    std::vector<std::string> out{"autoaudiosink"};
#ifdef _WIN32
    out.push_back("directsoundsink");
#else
    out.push_back("pulsesink");
    out.push_back("alsasink");
#endif
    return out;
}

}  // namespace

struct AudioPlayer::Impl {
    Options options;
    mutable std::mutex mutex;  // pipeline / src / volume / PTS
    GstElement* pipeline = nullptr;
    GstElement* src = nullptr;
    GstElement* volume = nullptr;
    bool started = false;              // PTS を付け始めた
    unsigned long long nextPts = 0;
    std::atomic<bool> muted{false};
    std::atomic<bool> playing{false};
    std::chrono::steady_clock::time_point retryAt{};
    std::vector<std::string> candidates;  // 試す sink（sinkCandidates）
    std::size_t candidate = 0;            // いま使っている / 次に試す番号
    std::size_t untried = 0;              // 最後に鳴ってから、まだ試していない候補の数
    // デバイスを開けたかはパイプラインを作った後に（バスのエラーで）分かるので、作ってから
    // kConfirmAfter エラー無しで流れたら「出せている」と見なす（ログと playing はそこで）。
    // 警告は sink ごとに 1 回（出せたら出し直せるように戻す）= 開けないデバイスを数秒おきに
    // 試している間、同じ警告を並べない。
    std::chrono::steady_clock::time_point builtAt{};
    bool confirmed = false;
    std::vector<char> warned;

    // 候補 candidate の警告をまだ出していなければ true（出した印を付ける）。
    bool firstWarning() {
        if (warned.size() != candidates.size()) warned.assign(candidates.size(), 0);
        if (warned[candidate]) return false;
        warned[candidate] = 1;
        return true;
    }

    // 失敗した: 次の候補へ。まだ試していない候補が残っていればすぐ、一巡したら
    // kRetryAfter 待ってから作り直す。mutex の下で呼ぶ。
    void scheduleRetry() {
        candidate = (candidate + 1) % candidates.size();
        const auto now = std::chrono::steady_clock::now();
        if (untried > 0) {
            --untried;
            retryAt = now;
        } else {
            untried = candidates.size() - 1;
            retryAt = now + kRetryAfter;
        }
    }

    // mutex の下で呼ぶ。
    void teardown() {
        if (pipeline) gst_element_set_state(pipeline, GST_STATE_NULL);
        if (src) gst_object_unref(src);
        if (volume) gst_object_unref(volume);
        if (pipeline) gst_object_unref(pipeline);
        pipeline = src = volume = nullptr;
        started = false;
        playing.store(false);
    }

    bool build() {
        const std::string& sink = candidates[candidate];
        const std::string desc =
            "appsrc name=asrc is-live=true format=time do-timestamp=false ! "
            "queue max-size-time=500000000 max-size-buffers=0 max-size-bytes=0 leaky=downstream ! "
            "audioconvert ! audioresample ! volume name=vol ! " + sink;
        GError* err = nullptr;
        pipeline = gst_parse_launch(desc.c_str(), &err);
        if (!pipeline) {
            if (firstWarning()) {
                LOGW("audio", "local audio output (%s): the pipeline failed: %s", sink.c_str(),
                     err ? err->message : "unknown");
            }
            if (err) g_error_free(err);
            return false;
        }
        if (err) g_error_free(err);
        src = gst_bin_get_by_name(GST_BIN(pipeline), "asrc");
        volume = gst_bin_get_by_name(GST_BIN(pipeline), "vol");
        if (!src || !volume) {
            teardown();
            return false;
        }
        GstCaps* caps = gst_caps_from_string(
            "audio/x-raw,format=S16LE,channels=2,rate=48000,layout=interleaved");
        g_object_set(src, "caps", caps, nullptr);
        gst_caps_unref(caps);
        gst_app_src_set_latency(GST_APP_SRC(src), kPushSlack, GST_CLOCK_TIME_NONE);
        g_object_set(volume, "volume", std::min(2.0, std::max(0.0, options.volume)), "mute",
                     gboolean(muted.load()), nullptr);
        if (gst_element_set_state(pipeline, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) {
            if (firstWarning()) {
                LOGW("audio", "local audio output (%s): the audio device could not be opened",
                     sink.c_str());
            }
            teardown();
            return false;
        }
        builtAt = std::chrono::steady_clock::now();
        confirmed = false;
        return true;
    }

    // 作ってからエラー無しで流れ続けたら「出せている」。mutex の下で呼ぶ。
    void confirmIfSteady() {
        if (confirmed || !pipeline) return;
        if (std::chrono::steady_clock::now() - builtAt < kConfirmAfter) return;
        confirmed = true;
        LOGI("audio", "local audio output: %s (48 kHz stereo)", candidates[candidate].c_str());
        playing.store(true);
        untried = candidates.size() - 1;
        warned.assign(candidates.size(), 0);
    }

    // バスのエラー（デバイスが消えた等）を見る。エラーなら畳んで true。mutex の下で呼ぶ。
    bool pollError() {
        if (!pipeline) return false;
        GstBus* bus = gst_element_get_bus(pipeline);
        bool failed = false;
        while (GstMessage* msg = gst_bus_pop_filtered(bus, GST_MESSAGE_ERROR)) {
            GError* err = nullptr;
            gst_message_parse_error(msg, &err, nullptr);
            if (!failed && firstWarning()) {
                LOGW("audio", "local audio output (%s) failed: %s", candidates[candidate].c_str(),
                     err ? err->message : "unknown");
            }
            if (err) g_error_free(err);
            gst_message_unref(msg);
            failed = true;
        }
        gst_object_unref(bus);
        if (failed) teardown();
        return failed;
    }
};

AudioPlayer::AudioPlayer(const Options& options) : impl_(std::make_unique<Impl>()) {
    gst_init(nullptr, nullptr);
    impl_->options = options;
    impl_->candidates = sinkCandidates(options.sink);
    impl_->untried = impl_->candidates.size() - 1;
    std::lock_guard<std::mutex> lk(impl_->mutex);
    if (!impl_->build()) impl_->scheduleRetry();
}

AudioPlayer::~AudioPlayer() {
    std::lock_guard<std::mutex> lk(impl_->mutex);
    impl_->teardown();
}

void AudioPlayer::push(const std::int16_t* pcm, std::size_t frames, double latencySec) {
    if (frames == 0) return;
    Impl& d = *impl_;
    std::lock_guard<std::mutex> lk(d.mutex);
    if (d.pollError()) d.scheduleRetry();
    if (!d.pipeline) {
        // 出せない間の音は捨てる。別の sink を試し、一巡したら数秒おきに作り直す
        // （デバイスが後から現れる・戻る）。
        if (std::chrono::steady_clock::now() < d.retryAt) return;
        if (!d.build()) {
            d.scheduleRetry();
            return;
        }
    }
    d.confirmIfSteady();
    GstClock* clock = gst_element_get_clock(d.pipeline);
    if (!clock) return;  // まだ PLAYING になっていない
    const GstClockTime now = gst_clock_get_time(clock);
    gst_object_unref(clock);
    const GstClockTime base = gst_element_get_base_time(d.pipeline);
    if (now < base) return;
    const long long running = (long long)(now - base);
    const long long want =
        running + (long long)(std::max(0.0, latencySec) * double(GST_SECOND));
    const long long dur = (long long)(frames) * (long long)GST_SECOND / 48000;
    if (!d.started || std::llabs(want - (long long)d.nextPts) > kResyncNs) {
        d.nextPts = (unsigned long long)want;
        d.started = true;
    }
    const std::size_t bytes = frames * 2 * sizeof(std::int16_t);
    GstBuffer* buffer = gst_buffer_new_allocate(nullptr, bytes, nullptr);
    gst_buffer_fill(buffer, 0, pcm, bytes);
    GST_BUFFER_PTS(buffer) = GstClockTime(d.nextPts);
    GST_BUFFER_DURATION(buffer) = GstClockTime(dur);
    gst_app_src_push_buffer(GST_APP_SRC(d.src), buffer);
    d.nextPts += (unsigned long long)dur;
}

void AudioPlayer::setMuted(bool muted) {
    impl_->muted.store(muted);
    std::lock_guard<std::mutex> lk(impl_->mutex);
    if (impl_->volume) g_object_set(impl_->volume, "mute", gboolean(muted), nullptr);
}

bool AudioPlayer::muted() const { return impl_->muted.load(); }

bool AudioPlayer::toggleMuted() {
    const bool next = !impl_->muted.load();
    setMuted(next);
    return next;
}

bool AudioPlayer::playing() const { return impl_->playing.load(); }

}  // namespace streaming
}  // namespace wizengine
