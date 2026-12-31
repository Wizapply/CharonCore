#pragma once

#include <cstdint>
#include <cstdio>
#include <string>

namespace wizengine {

// FNV-1a 64bit の 16 進 16 桁。中身が同じかを見分ける印（暗号の用途には使わない）。
// AI の生成物のキャッシュのキーと、シーン文書の版（/scene.xml の ETag）が使う。
inline std::string fnv1aHex(const std::string& text) {
    std::uint64_t h = 1469598103934665603ull;
    for (const unsigned char c : text) {
        h ^= c;
        h *= 1099511628211ull;
    }
    char buf[17];
    std::snprintf(buf, sizeof buf, "%016llx", (unsigned long long)h);
    return buf;
}

}  // namespace wizengine
