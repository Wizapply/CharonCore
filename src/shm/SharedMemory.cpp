// 名前付きの共有メモリの領域（SharedMemory.h の冒頭が全体）。
#include "shm/SharedMemory.h"

#include <utility>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#elif !defined(__ANDROID__)
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#else
#include <unistd.h>
#endif

namespace wizengine {
namespace shm {

bool validRegionName(const std::string& name, std::string* error) {
    if (name.empty() || name.size() > 100) {
        if (error) *error = "shared memory name must be 1-100 characters";
        return false;
    }
    for (char c : name) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                        c == '_' || c == '-' || c == '.';
        if (!ok) {
            if (error) {
                *error = "shared memory name \"" + name +
                         "\" may only use letters, digits, '_', '-' and '.'";
            }
            return false;
        }
    }
    return true;
}

SharedMemory::~SharedMemory() { close(false); }

SharedMemory::SharedMemory(SharedMemory&& o) noexcept { *this = std::move(o); }

SharedMemory& SharedMemory::operator=(SharedMemory&& o) noexcept {
    if (this != &o) {
        close(false);
        data_ = std::exchange(o.data_, nullptr);
        size_ = std::exchange(o.size_, 0);
        name_ = std::move(o.name_);
#if defined(_WIN32)
        handle_ = std::exchange(o.handle_, nullptr);
#else
        fd_ = std::exchange(o.fd_, -1);
#endif
    }
    return *this;
}

#if defined(_WIN32)

namespace {

std::wstring wide(const std::string& s) {
    // 名前は ASCII だけ（validRegionName）なので 1 文字ずつ広げればよい。
    return std::wstring(s.begin(), s.end());
}

std::string lastErrorText(const char* what) {
    return std::string(what) + " failed (Windows error " + std::to_string(GetLastError()) + ")";
}

std::size_t viewSize(void* view) {
    MEMORY_BASIC_INFORMATION info{};
    if (VirtualQuery(view, &info, sizeof(info)) == 0) return 0;
    return std::size_t(info.RegionSize);
}

}  // namespace

std::uint64_t currentProcessId() { return GetCurrentProcessId(); }

bool processAlive(std::uint64_t pid) {
    if (pid == 0) return false;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, DWORD(pid));
    if (!h) return GetLastError() == ERROR_ACCESS_DENIED;  // 見えないが居る
    DWORD code = 0;
    const bool alive = GetExitCodeProcess(h, &code) && code == STILL_ACTIVE;
    CloseHandle(h);
    return alive;
}

bool SharedMemory::create(const std::string& name, std::size_t bytes, bool& existed,
                          std::string& error) {
    close(false);
    existed = false;
    if (!validRegionName(name, &error)) return false;
    const std::uint64_t b = bytes;
    HANDLE h = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, DWORD(b >> 32),
                                  DWORD(b & 0xffffffffu), wide(name).c_str());
    if (!h) {
        error = lastErrorText("CreateFileMappingW");
        return false;
    }
    existed = GetLastError() == ERROR_ALREADY_EXISTS;
    void* view = MapViewOfFile(h, FILE_MAP_ALL_ACCESS, 0, 0, 0);
    if (!view) {
        error = lastErrorText("MapViewOfFile");
        CloseHandle(h);
        return false;
    }
    const std::size_t have = existed ? viewSize(view) : bytes;
    if (have < bytes) {
        error = "shared memory \"" + name + "\" already exists with " + std::to_string(have) +
                " bytes but " + std::to_string(bytes) +
                " are needed (close the programs that still hold it)";
        UnmapViewOfFile(view);
        CloseHandle(h);
        return false;
    }
    handle_ = h;
    data_ = view;
    size_ = have;
    name_ = name;
    return true;
}

bool SharedMemory::open(const std::string& name, std::string& error) {
    close(false);
    if (!validRegionName(name, &error)) return false;
    HANDLE h = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, wide(name).c_str());
    if (!h) {
        error = GetLastError() == ERROR_FILE_NOT_FOUND
                    ? "shared memory \"" + name + "\" does not exist (is the engine running?)"
                    : lastErrorText("OpenFileMappingW");
        return false;
    }
    void* view = MapViewOfFile(h, FILE_MAP_ALL_ACCESS, 0, 0, 0);
    if (!view) {
        error = lastErrorText("MapViewOfFile");
        CloseHandle(h);
        return false;
    }
    handle_ = h;
    data_ = view;
    size_ = viewSize(view);
    name_ = name;
    return true;
}

void SharedMemory::close(bool unlinkName) {
    (void)unlinkName;
    if (data_) UnmapViewOfFile(data_);
    if (handle_) CloseHandle(static_cast<HANDLE>(handle_));
    data_ = nullptr;
    handle_ = nullptr;
    size_ = 0;
    name_.clear();
}

#elif !defined(__ANDROID__)

namespace {

std::string errnoText(const char* what) {
    return std::string(what) + " failed: " + std::strerror(errno);
}

}  // namespace

std::uint64_t currentProcessId() { return std::uint64_t(getpid()); }

bool processAlive(std::uint64_t pid) {
    if (pid == 0) return false;
    if (kill(pid_t(pid), 0) == 0) return true;
    return errno == EPERM;  // 別の利用者のプロセスとして居る
}

bool SharedMemory::create(const std::string& name, std::size_t bytes, bool& existed,
                          std::string& error) {
    close(false);
    existed = false;
    if (!validRegionName(name, &error)) return false;
    const std::string path = "/" + name;
    const int fd = shm_open(path.c_str(), O_RDWR | O_CREAT, 0600);
    if (fd < 0) {
        error = errnoText("shm_open");
        return false;
    }
    struct stat st {};
    if (fstat(fd, &st) != 0) {
        error = errnoText("fstat");
        ::close(fd);
        return false;
    }
    existed = st.st_size > 0;
    std::size_t have = std::size_t(st.st_size);
    if (have < bytes) {
        // 広げるだけ（縮めると、前の大きさで写している他のプロセスが SIGBUS で落ちる）。
        if (ftruncate(fd, off_t(bytes)) != 0) {
            error = errnoText("ftruncate");
            ::close(fd);
            return false;
        }
        have = bytes;
    }
    void* view = mmap(nullptr, have, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (view == MAP_FAILED) {
        error = errnoText("mmap");
        ::close(fd);
        return false;
    }
    fd_ = fd;
    data_ = view;
    size_ = have;
    name_ = name;
    return true;
}

bool SharedMemory::open(const std::string& name, std::string& error) {
    close(false);
    if (!validRegionName(name, &error)) return false;
    const std::string path = "/" + name;
    const int fd = shm_open(path.c_str(), O_RDWR, 0600);
    if (fd < 0) {
        error = errno == ENOENT
                    ? "shared memory \"" + name + "\" does not exist (is the engine running?)"
                    : errnoText("shm_open");
        return false;
    }
    struct stat st {};
    if (fstat(fd, &st) != 0) {
        error = errnoText("fstat");
        ::close(fd);
        return false;
    }
    if (st.st_size <= 0) {
        // エンジンが作った直後（広げる前）か、Charon ではない空の領域。
        error = "shared memory \"" + name + "\" is empty (not initialized yet?)";
        ::close(fd);
        return false;
    }
    void* view = mmap(nullptr, std::size_t(st.st_size), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (view == MAP_FAILED) {
        error = errnoText("mmap");
        ::close(fd);
        return false;
    }
    fd_ = fd;
    data_ = view;
    size_ = std::size_t(st.st_size);
    name_ = name;
    return true;
}

void SharedMemory::close(bool unlinkName) {
    if (data_) munmap(data_, size_);
    if (fd_ >= 0) ::close(fd_);
    if (unlinkName && !name_.empty()) shm_unlink(("/" + name_).c_str());
    data_ = nullptr;
    fd_ = -1;
    size_ = 0;
    name_.clear();
}

#else  // __ANDROID__: bionic に shm_open が無い（ASharedMemory は名前で開けない）

std::uint64_t currentProcessId() { return std::uint64_t(getpid()); }
bool processAlive(std::uint64_t pid) { return pid != 0; }

bool SharedMemory::create(const std::string&, std::size_t, bool& existed, std::string& error) {
    existed = false;
    error = "shared memory is not supported on Android";
    return false;
}

bool SharedMemory::open(const std::string&, std::string& error) {
    error = "shared memory is not supported on Android";
    return false;
}

void SharedMemory::close(bool) {
    data_ = nullptr;
    size_ = 0;
    name_.clear();
}

#endif

}  // namespace shm
}  // namespace wizengine
