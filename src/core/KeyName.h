#pragma once

#include <string>

namespace wizengine {

// キーボードのキーの名前を 1 つの綴りへ揃える（制御器のセンサ key:<名前> と `key` コマンド）。
// ブラウザ（KeyboardEvent.key）と Window モードの窓（GStreamer の navigation のキー名）で
// 綴りが違うので、小文字にして別名をまとめ、英数字と _ だけを残す（32 文字まで）。
// 例: " " / "Spacebar" → "space"、"Return" → "enter"、"Esc" → "escape"、"S" → "s"、
// "ArrowLeft" / "Left" → "left"。揃えられない名前は空。
inline std::string normalizeKeyName(const std::string& raw) {
    std::string low;
    for (char ch : raw) {
        const char c = (ch >= 'A' && ch <= 'Z') ? char(ch - 'A' + 'a') : ch;
        low += c;
    }
    if (low == " " || low == "spacebar") return "space";
    if (low == "return") return "enter";
    if (low == "esc") return "escape";
    if (low.rfind("arrow", 0) == 0) low = low.substr(5);  // arrowleft → left
    std::string out;
    for (char c : low) {
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_') out += c;
        if (out.size() >= 32) break;
    }
    return out;
}

}  // namespace wizengine
