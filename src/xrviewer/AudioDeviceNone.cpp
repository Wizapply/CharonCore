// 音の出口の無いビルド（PC で GStreamer が見つからないとき）。AudioDevice.h の冒頭が全体。
#include "xrviewer/AudioDevice.h"

namespace wizengine::xrviewer {

std::unique_ptr<AudioDevice> createAudioDevice(std::string& why) {
    why = "this build has no audio output (GStreamer was not found when it was configured)";
    return nullptr;
}

audio::ClipDecoder audioClipDecoder() { return nullptr; }

}  // namespace wizengine::xrviewer
