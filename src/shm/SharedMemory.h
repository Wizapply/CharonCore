#pragma once

// 名前付きの共有メモリの領域（OS の窓口）。Windows は名前付きのファイルマッピング
// （CreateFileMappingW / OpenFileMappingW、ページファイルが裏付け）、Linux（POSIX）は
// shm_open + mmap（/dev/shm/<名前>）。中身の並びは知らない（ShmTable / ShmLayout.h）。
//
// 名前の約束（両方の OS で同じ文字列が使えるように）: 英数字と _ - . だけ、1〜100 文字。
// Windows ではそのまま（= ログオンセッションの名前空間。Global\ は管理者権限が要るので
// 使わない）、POSIX では先頭に / を付ける。
//
// エンジンの他の部分（Log など）には依存しない = 外のプログラムもこのファイルだけで使える。
#include <cstddef>
#include <cstdint>
#include <string>

namespace wizengine {
namespace shm {

// 名前が約束どおりか。違えば false と理由（英語）。
bool validRegionName(const std::string& name, std::string* error = nullptr);

// このプロセスの ID と、ID のプロセスが生きているか（持ち主の確かめ）。
std::uint64_t currentProcessId();
bool processAlive(std::uint64_t pid);

class SharedMemory {
public:
    SharedMemory() = default;
    ~SharedMemory();
    SharedMemory(const SharedMemory&) = delete;
    SharedMemory& operator=(const SharedMemory&) = delete;
    SharedMemory(SharedMemory&& o) noexcept;
    SharedMemory& operator=(SharedMemory&& o) noexcept;

    // 作る（無ければ作り、あれば開く）。bytes より小さい既存の領域は、POSIX は広げ、
    // Windows は広げられないので失敗する。existed = 既にあった（他のプロセスが開いている /
    // 前のエンジンの残り）。中身は 0 とは限らない（既存なら前の中身のまま）。
    bool create(const std::string& name, std::size_t bytes, bool& existed, std::string& error);
    // 既にある領域を開く（読み書き）。無ければ失敗。大きさは OS から測る。
    bool open(const std::string& name, std::string& error);
    // 閉じる。unlinkName = POSIX で名前も消す（作った側が閉じるとき。開いている他の
    // プロセスの写像はそのまま使える）。Windows では無視（最後のハンドルで消える）。
    void close(bool unlinkName = false);

    bool valid() const { return data_ != nullptr; }
    void* data() const { return data_; }
    std::size_t size() const { return size_; }
    const std::string& name() const { return name_; }

private:
    void* data_ = nullptr;
    std::size_t size_ = 0;
    std::string name_;
#if defined(_WIN32)
    void* handle_ = nullptr;  // HANDLE
#else
    int fd_ = -1;
#endif
};

}  // namespace shm
}  // namespace wizengine
