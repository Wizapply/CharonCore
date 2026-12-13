// PC の音の出口 = 本体の streaming::AudioPlayer（GStreamer。Window / OpenXR モードと同じ出口 =
// OS の既定の音声デバイス。HMD の音は Quest Link / SteamVR などが既定のデバイスを HMD に切り替える）。
// AudioDevice.h の冒頭が全体。GStreamer の無いビルドは AudioDeviceNone.cpp。
#include <atomic>

#include "streaming/AudioDecode.h"
#include "streaming/AudioPlayer.h"
#include "xrviewer/AudioDevice.h"

namespace wizengine::xrviewer {

namespace {

class GstAudioDevice final : public AudioDevice {
public:
    GstAudioDevice() : player_(streaming::AudioPlayer::Options{}) {}
    void push(const std::int16_t* pcm, std::size_t frames, double latencySec) override {
        if (paused_.load(std::memory_order_relaxed)) return;
        player_.push(pcm, frames, latencySec);
    }
    void setPaused(bool paused) override {
        paused_.store(paused);
        player_.setMuted(paused);
    }
    const char* name() const override { return "GStreamer"; }

private:
    streaming::AudioPlayer player_;
    std::atomic<bool> paused_{false};
};

}  // namespace

std::unique_ptr<AudioDevice> createAudioDevice(std::string&) {
    return std::make_unique<GstAudioDevice>();
}

audio::ClipDecoder audioClipDecoder() { return streaming::decodeAudioFileGst; }

}  // namespace wizengine::xrviewer
