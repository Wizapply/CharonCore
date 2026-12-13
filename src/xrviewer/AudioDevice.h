#pragma once
// XR ビューア（エンジン版）の音の出口。混ぜ合わせは本体と同じ audio/（AudioOutput が 10 ms ごとに
// 48 kHz ステレオ int16 のブロックを作る）で、ここはそのブロックを機器の音声デバイスへ渡すだけ。
//
//   Android … AAudio（AudioDeviceAAudio.cpp）。リングバッファに溜め、AAudio のデータの
//             コールバックが取り出す（デバイスの時計と AudioOutput の時計のずれは、溜まりすぎたら
//             古い分を捨てる・足りなければ無音で待つ、で吸収する）。
//   PC     … GStreamer があれば本体の streaming::AudioPlayer（Window / OpenXR モードと同じ出口。
//             AudioDeviceGst.cpp）。無ければ音なし（AudioDeviceNone.cpp）。
//
// push は音声のスレッド（AudioOutput）から、setPaused は描画のループから（Android の
// バックグラウンド・HMD を外した間は止める）。
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

#include "audio/AudioClip.h"

namespace wizengine::xrviewer {

class AudioDevice {
public:
    virtual ~AudioDevice() = default;
    // pcm: 48 kHz ステレオ int16 の交互配置、latencySec: 映像の遅れ（HMD・画面は 0）。
    virtual void push(const std::int16_t* pcm, std::size_t frames, double latencySec) = 0;
    // true の間は音を出さない（溜まった分も捨てる）。
    virtual void setPaused(bool paused) = 0;
    virtual const char* name() const = 0;
};

// この機器の出口を作る。作れなければ null と理由（音なしで続ける）。
std::unique_ptr<AudioDevice> createAudioDevice(std::string& why);

// WAV 以外のクリップ（.ogg .mp3 …）の読み手。無ければ null（WAV だけ = audio/ の自前の読み手）。
audio::ClipDecoder audioClipDecoder();

}  // namespace wizengine::xrviewer
