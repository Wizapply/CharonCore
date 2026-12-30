// Filament 1.81.2 の arm-linux 配布物は glibc 2.38 以降の C23 の読み取り関数を参照する。
// 古い sysroot へのリンク時に限り、配布物の参照を --wrap で従来の関数へ転送する。
// C23 で追加された 0b 接頭辞や %b は扱わない。通常のソースビルドでは使わない。
#include <cstdarg>
#include <cstdio>
#include <cstdlib>

extern "C" {

long __wrap___isoc23_strtol(const char* s, char** end, int base) {
    return std::strtol(s, end, base);
}

unsigned long __wrap___isoc23_strtoul(const char* s, char** end, int base) {
    return std::strtoul(s, end, base);
}

long long __wrap___isoc23_strtoll(const char* s, char** end, int base) {
    return std::strtoll(s, end, base);
}

unsigned long long __wrap___isoc23_strtoull(const char* s, char** end, int base) {
    return std::strtoull(s, end, base);
}

int __wrap___isoc23_sscanf(const char* s, const char* format, ...) {
    std::va_list args;
    va_start(args, format);
    const int count = std::vsscanf(s, format, args);
    va_end(args);
    return count;
}

}  // extern "C"
