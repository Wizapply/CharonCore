// Android の音の出口 = AAudio（AudioDevice.h の冒頭が全体）。
//
// AudioOutput（音声のスレッド）が 10 ms ごとに作るブロックを、1 本の読み手・1 本の書き手の
// リングバッファへ書き、AAudio のデータのコールバック（AAudio のスレッド）が取り出す。
//   * 溜まり始め・足りなくなった後は kPrimeFrames 溜まるまで無音で待つ（途切れを繰り返さない）。
//   * 溜まりすぎ（kHighFrames を超える = デバイスの時計が AudioOutput の時計より遅い）は、
//     古い分を捨てて kTargetFrames に戻す（遅れが伸び続けない）。
//   * デバイスが外れた（ヘッドホンの抜き差し・Bluetooth の切り替え = AAUDIO_ERROR_DISCONNECTED）
//     ときは、エラーのコールバックで印を立て、次の push で開き直す（コールバックの中では閉じない）。
// AAudio に 48 kHz・ステレオ・int16 を頼み、違う値で開いたら（共有モードでは AAudio が変換する
// はずだが）警告して開き直さない。
#include <aaudio/AAudio.h>

#include <atomic>
#include <cstring>
#include <mutex>
#include <vector>

#include "core/Log.h"
#include "xrviewer/AudioDevice.h"

namespace wizengine::xrviewer {

namespace {

constexpr int kRate = 48000;
constexpr int kChannels = 2;
constexpr std::size_t kCapacityFrames = kRate / 2;        // 0.5 s
constexpr std::size_t kPrimeFrames = kRate * 30 / 1000;   // 30 ms 溜まってから鳴らす
constexpr std::size_t kTargetFrames = kRate * 50 / 1000;  // 捨てるときはここまで
constexpr std::size_t kHighFrames = kRate * 150 / 1000;   // これを超えたら捨てる

class AAudioDevice final : public AudioDevice {
public:
    AAudioDevice() : ring_(kCapacityFrames * kChannels, 0) {}
    ~AAudioDevice() override { close(); }

    bool open(std::string& why) {
        std::lock_guard<std::mutex> lk(streamMutex_);
        return openLocked(why);
    }

    void push(const std::int16_t* pcm, std::size_t frames, double) override {
        if (disconnected_.exchange(false)) {
            LOGW("audio", "AAudio stream disconnected - reopening");
            std::lock_guard<std::mutex> lk(streamMutex_);
            closeLocked();
            std::string why;
            if (!openLocked(why)) LOGW("audio", "could not reopen AAudio: %s", why.c_str());
        }
        if (paused_.load(std::memory_order_relaxed)) return;
        // 書き手は 1 本（音声のスレッド）。満杯なら書けない分を捨てる（読み手が止まっている）。
        const std::size_t w = write_.load(std::memory_order_relaxed);
        const std::size_t r = read_.load(std::memory_order_acquire);
        const std::size_t freeFrames = kCapacityFrames - (w - r);
        const std::size_t n = frames < freeFrames ? frames : freeFrames;
        for (std::size_t i = 0; i < n; ++i) {
            const std::size_t slot = ((w + i) % kCapacityFrames) * kChannels;
            ring_[slot] = pcm[i * kChannels];
            ring_[slot + 1] = pcm[i * kChannels + 1];
        }
        write_.store(w + n, std::memory_order_release);
    }

    void setPaused(bool paused) override {
        if (paused_.exchange(paused) == paused) return;
        std::lock_guard<std::mutex> lk(streamMutex_);
        if (!stream_) return;
        if (paused) {
            AAudioStream_requestPause(stream_);
            // 溜まりは読み手（コールバック）が次に呼ばれたときに捨てる（requestPause は非同期で、
            // ここで read_ を書くとまだ走っているコールバックと取り合う）。
            flush_.store(true, std::memory_order_release);
        } else {
            AAudioStream_requestStart(stream_);
        }
        LOGI("audio", "AAudio %s", paused ? "paused" : "resumed");
    }

    const char* name() const override { return "AAudio"; }

private:
    bool openLocked(std::string& why) {
        AAudioStreamBuilder* b = nullptr;
        aaudio_result_t res = AAudio_createStreamBuilder(&b);
        if (res != AAUDIO_OK) {
            why = std::string("AAudio_createStreamBuilder: ") + AAudio_convertResultToText(res);
            return false;
        }
        AAudioStreamBuilder_setDirection(b, AAUDIO_DIRECTION_OUTPUT);
        AAudioStreamBuilder_setFormat(b, AAUDIO_FORMAT_PCM_I16);
        AAudioStreamBuilder_setChannelCount(b, kChannels);
        AAudioStreamBuilder_setSampleRate(b, kRate);
        AAudioStreamBuilder_setSharingMode(b, AAUDIO_SHARING_MODE_SHARED);
        AAudioStreamBuilder_setPerformanceMode(b, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
        AAudioStreamBuilder_setDataCallback(b, &AAudioDevice::onData, this);
        AAudioStreamBuilder_setErrorCallback(b, &AAudioDevice::onError, this);
        res = AAudioStreamBuilder_openStream(b, &stream_);
        AAudioStreamBuilder_delete(b);
        if (res != AAUDIO_OK) {
            stream_ = nullptr;
            why = std::string("AAudioStreamBuilder_openStream: ") + AAudio_convertResultToText(res);
            return false;
        }
        const int rate = AAudioStream_getSampleRate(stream_);
        const int ch = AAudioStream_getChannelCount(stream_);
        const aaudio_format_t fmt = AAudioStream_getFormat(stream_);
        if (rate != kRate || ch != kChannels || fmt != AAUDIO_FORMAT_PCM_I16) {
            LOGW("audio", "AAudio opened %d Hz x%d (format %d) instead of 48000 Hz x2 int16 - "
                          "the sound will be off",
                 rate, ch, int(fmt));
        }
        // 1 回のコールバックの量の 2 倍を溜める（低遅延の既定より途切れにくい）。
        AAudioStream_setBufferSizeInFrames(stream_, AAudioStream_getFramesPerBurst(stream_) * 2);
        primed_.store(false, std::memory_order_relaxed);
        if (!paused_.load()) {
            res = AAudioStream_requestStart(stream_);
            if (res != AAUDIO_OK) {
                why = std::string("AAudioStream_requestStart: ") + AAudio_convertResultToText(res);
                closeLocked();
                return false;
            }
        }
        LOGI("audio", "AAudio output: %d Hz, burst %d frames, buffer %d frames", rate,
             AAudioStream_getFramesPerBurst(stream_), AAudioStream_getBufferSizeInFrames(stream_));
        return true;
    }

    void closeLocked() {
        if (!stream_) return;
        AAudioStream_requestStop(stream_);
        AAudioStream_close(stream_);
        stream_ = nullptr;
    }
    void close() {
        std::lock_guard<std::mutex> lk(streamMutex_);
        closeLocked();
    }

    // AAudio のスレッド: リングバッファから取り出す（ロックを取らない）。
    static aaudio_data_callback_result_t onData(AAudioStream*, void* user, void* audioData,
                                                int32_t numFrames) {
        auto* self = static_cast<AAudioDevice*>(user);
        auto* out = static_cast<std::int16_t*>(audioData);
        const std::size_t w = self->write_.load(std::memory_order_acquire);
        std::size_t r = self->read_.load(std::memory_order_relaxed);
        if (self->flush_.exchange(false, std::memory_order_acq_rel)) {  // 一時停止の後
            r = w;
            self->primed_.store(false, std::memory_order_relaxed);
        }
        std::size_t avail = w - r;
        if (avail > kHighFrames) {  // 溜まりすぎ: 古い分を捨てる
            r = w - kTargetFrames;
            avail = kTargetFrames;
        }
        if (!self->primed_.load(std::memory_order_relaxed)) {
            if (avail < kPrimeFrames) {
                std::memset(out, 0, std::size_t(numFrames) * kChannels * sizeof(std::int16_t));
                self->read_.store(r, std::memory_order_release);
                return AAUDIO_CALLBACK_RESULT_CONTINUE;
            }
            self->primed_.store(true, std::memory_order_relaxed);
        }
        const std::size_t want = std::size_t(numFrames);
        const std::size_t n = avail < want ? avail : want;
        for (std::size_t i = 0; i < n; ++i) {
            const std::size_t slot = ((r + i) % kCapacityFrames) * kChannels;
            out[i * kChannels] = self->ring_[slot];
            out[i * kChannels + 1] = self->ring_[slot + 1];
        }
        if (n < want) {  // 足りない: 残りは無音、次は溜まるまで待つ
            std::memset(out + n * kChannels, 0, (want - n) * kChannels * sizeof(std::int16_t));
            self->primed_.store(false, std::memory_order_relaxed);
        }
        self->read_.store(r + n, std::memory_order_release);
        return AAUDIO_CALLBACK_RESULT_CONTINUE;
    }

    static void onError(AAudioStream*, void* user, aaudio_result_t error) {
        auto* self = static_cast<AAudioDevice*>(user);
        if (error == AAUDIO_ERROR_DISCONNECTED) self->disconnected_.store(true);
    }

    std::mutex streamMutex_;  // stream_ の開け閉め（push と setPaused）
    AAudioStream* stream_ = nullptr;
    std::vector<std::int16_t> ring_;
    std::atomic<std::size_t> write_{0};  // 書いたフレームの通し数（書き手 = 音声のスレッド）
    std::atomic<std::size_t> read_{0};   // 読んだフレームの通し数（読み手 = AAudio のスレッド）
    std::atomic<bool> primed_{false};
    std::atomic<bool> paused_{false};
    std::atomic<bool> disconnected_{false};
    std::atomic<bool> flush_{false};  // 次のコールバックで溜まりを捨てる
};

}  // namespace

std::unique_ptr<AudioDevice> createAudioDevice(std::string& why) {
    auto dev = std::make_unique<AAudioDevice>();
    if (!dev->open(why)) return nullptr;
    return dev;
}

// Android は WAV だけ（.ogg などは未。NDK の AMediaExtractor / AMediaCodec で読める）。
audio::ClipDecoder audioClipDecoder() { return nullptr; }

}  // namespace wizengine::xrviewer
