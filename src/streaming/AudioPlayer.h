#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

// このマシンの音声デバイスへ音を出す係（Window / OpenXR モード。web モードは
// WebRtcStreamer が音声のトラックとしてブラウザへ送るので使わない）。
//
//   appsrc（48 kHz ステレオ S16LE）! queue ! audioconvert ! audioresample !
//   volume ! <sink>
//
// sink は config.json の audio.sink（GStreamer の要素の記述。既定 autoaudiosink =
// OS の既定のデバイス。HMD の音は、ランタイム（Quest Link・SteamVR など）が OS の既定の
// デバイスを HMD に切り替えるので、そのまま HMD から出る）。
//
// **時刻の付け方は WebRtcStreamer::pushAudio と同じ**: PTS = パイプラインの時計の今 +
// 映像の遅れ（描いてから窓へ押し込むまで = Renderer::readbackLatency。HMD は 0）から始め、
// 以後は標本の数で途切れなく進める（40 ms 以上ずれたら付け直す）。sink は時計に合わせて
// 出すので、音声デバイスの時計のずれも sink が吸収する（audiobasesink の skew）。
// ブロックは作ってから押し込むまでに揺れる（音声のスレッドの寝坊）ので、appsrc の
// 遅れ（min-latency）を kPushSlack だけ申告して、遅れて着いたブロックが捨てられない
// ようにする。
//
// push は音声のスレッド（audio::AudioOutput）から、setMuted / setVolume はどのスレッド
// からでも。デバイスが無い・開けない・途中で消えた（エラー）ときは音を捨てて、別の sink
// （既定の autoaudiosink のときだけ。Windows は directsoundsink）を試し、一巡したら数秒おきに
// 作り直す（映像と物理は止めない）。
namespace wizengine {
namespace streaming {

class AudioPlayer {
public:
    struct Options {
        std::string sink = "autoaudiosink";  // GStreamer の sink の記述
        double volume = 1.0;                 // 0..2（全体の音量。ミュートとは別）
    };

    explicit AudioPlayer(const Options& options);
    ~AudioPlayer();

    AudioPlayer(const AudioPlayer&) = delete;
    AudioPlayer& operator=(const AudioPlayer&) = delete;

    // pcm: 48 kHz ステレオ int16 の交互配置、latencySec: 映像の遅れ。
    void push(const std::int16_t* pcm, std::size_t frames, double latencySec);

    void setMuted(bool muted);
    bool muted() const;
    // ミュートを反転して、反転した後の状態を返す。
    bool toggleMuted();

    // いま音声デバイスへ出せているか（作れなかった・エラーで畳んだ間は false）。
    bool playing() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace streaming
}  // namespace wizengine
