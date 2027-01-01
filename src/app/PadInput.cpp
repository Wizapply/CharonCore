#include "app/PadInput.h"

#include <chrono>

#include "core/Log.h"

namespace pad = wizengine::pad;
using Clock = std::chrono::steady_clock;

#if defined(_WIN32)

#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <Xinput.h>

struct PadInput::Impl {
    using GetState = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);
    HMODULE dll = nullptr;
    GetState get = nullptr;
    std::array<bool, pad::kPads> connected{};
    // つながっていない番号を尋ねるのは遅い（機器を探しに行く）ので、0.5 秒に 1 つずつ。
    Clock::time_point nextProbe{};
    int probe = 0;
};

PadInput::PadInput() : impl_(std::make_unique<Impl>()) {
    impl_->dll = LoadLibraryExW(L"xinput1_4.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (impl_->dll) {
        impl_->get = reinterpret_cast<Impl::GetState>(GetProcAddress(impl_->dll, "XInputGetState"));
    }
    if (!impl_->get) LOGW("input", "XInput is not available - gamepads are disabled");
    // 起動の時点でつながっているものは、最初の読み取りから使う。
    if (impl_->get) impl_->connected.fill(true);
}

PadInput::~PadInput() {
    if (impl_->dll) FreeLibrary(impl_->dll);
}

std::array<pad::State, pad::kPads> PadInput::read() {
    std::array<pad::State, pad::kPads> out{};
    Impl& im = *impl_;
    if (!im.get) return out;
    const auto now = Clock::now();
    int probe = -1;
    if (now >= im.nextProbe) {
        im.nextProbe = now + std::chrono::milliseconds(500);
        probe = im.probe;
        im.probe = (im.probe + 1) % pad::kPads;
    }
    static const std::pair<WORD, pad::Button> kMap[] = {
        {XINPUT_GAMEPAD_A, pad::A},
        {XINPUT_GAMEPAD_B, pad::B},
        {XINPUT_GAMEPAD_X, pad::X},
        {XINPUT_GAMEPAD_Y, pad::Y},
        {XINPUT_GAMEPAD_LEFT_SHOULDER, pad::Lb},
        {XINPUT_GAMEPAD_RIGHT_SHOULDER, pad::Rb},
        {XINPUT_GAMEPAD_BACK, pad::Back},
        {XINPUT_GAMEPAD_START, pad::Start},
        {XINPUT_GAMEPAD_LEFT_THUMB, pad::Ls},
        {XINPUT_GAMEPAD_RIGHT_THUMB, pad::Rs},
        {XINPUT_GAMEPAD_DPAD_UP, pad::Up},
        {XINPUT_GAMEPAD_DPAD_DOWN, pad::Down},
        {XINPUT_GAMEPAD_DPAD_LEFT, pad::Left},
        {XINPUT_GAMEPAD_DPAD_RIGHT, pad::Right},
    };
    const auto stick = [](SHORT v) { return v < 0 ? v / 32768.0 : v / 32767.0; };
    for (int i = 0; i < pad::kPads; ++i) {
        if (!im.connected[std::size_t(i)] && probe != i) continue;
        XINPUT_STATE st{};
        im.connected[std::size_t(i)] = im.get(DWORD(i), &st) == ERROR_SUCCESS;
        if (!im.connected[std::size_t(i)]) continue;
        pad::State& s = out[std::size_t(i)];
        s.connected = true;
        for (const auto& m : kMap) {
            if (st.Gamepad.wButtons & m.first) s.buttons |= 1u << m.second;
        }
        s.axis = {stick(st.Gamepad.sThumbLX), stick(st.Gamepad.sThumbLY),
                  stick(st.Gamepad.sThumbRX), stick(st.Gamepad.sThumbRY),
                  st.Gamepad.bLeftTrigger / 255.0, st.Gamepad.bRightTrigger / 255.0};
    }
    return out;
}

#elif defined(__linux__) && !defined(__ANDROID__)

#include <dirent.h>
#include <fcntl.h>
#include <linux/input.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <string>
#include <vector>

namespace {
constexpr std::size_t kWordBits = sizeof(unsigned long) * 8;
bool hasBit(const unsigned long* bits, int i) {
    return (bits[std::size_t(i) / kWordBits] >> (std::size_t(i) % kWordBits)) & 1ul;
}
template <int Max>
struct Bits {
    unsigned long w[std::size_t(Max) / kWordBits + 1] = {};
    bool operator[](int i) const { return hasBit(w, i); }
};
}  // namespace

struct PadInput::Impl {
    struct Device {
        int fd = -1;
        std::string path;
        Bits<ABS_MAX> abs;
        bool byPosition = false;  // BTN_NORTH / BTN_WEST が位置どおり（下の read）
    };
    std::array<Device, pad::kPads> devices;
    Clock::time_point nextLook{};
    Clock::time_point lookUntil{};
    struct timespec seen {};

    // /dev/input の中身が変わったときだけ探す（全部の機器を開いてみるのは遅い）。権限は
    // udev が少し遅れて付けるので、変わってから 3 秒は探し直す。
    void look() {
        const auto now = Clock::now();
        if (now < nextLook) return;
        nextLook = now + std::chrono::seconds(1);
        struct stat st {};
        if (::stat("/dev/input", &st) != 0) return;
        if (st.st_mtim.tv_sec != seen.tv_sec || st.st_mtim.tv_nsec != seen.tv_nsec) {
            seen = st.st_mtim;
            lookUntil = now + std::chrono::seconds(3);
        }
        if (now > lookUntil) return;
        std::vector<std::string> paths;
        if (DIR* dir = ::opendir("/dev/input")) {
            while (const dirent* e = ::readdir(dir)) {
                const std::string name = e->d_name;
                if (name.compare(0, 5, "event") == 0) paths.push_back("/dev/input/" + name);
            }
            ::closedir(dir);
        }
        std::sort(paths.begin(), paths.end());
        for (const auto& path : paths) open(path);
    }

    void open(const std::string& path) {
        Device* slot = nullptr;
        for (Device& d : devices) {
            if (d.fd >= 0 && d.path == path) return;
            if (d.fd < 0 && !slot) slot = &d;
        }
        if (!slot) return;
        const int fd = ::open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) return;
        Bits<KEY_MAX> keys;
        Device d;
        d.fd = fd;
        d.path = path;
        input_id id{};
        if (::ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(keys.w)), keys.w) < 0 ||
            ::ioctl(fd, EVIOCGBIT(EV_ABS, sizeof(d.abs.w)), d.abs.w) < 0 || !keys[BTN_GAMEPAD] ||
            !d.abs[ABS_X] || !d.abs[ABS_Y]) {
            ::close(fd);
            return;
        }
        // Xbox のドライバは X を BTN_X（= BTN_NORTH）、Y を BTN_Y（= BTN_WEST）で出す。Sony と
        // 任天堂のドライバは位置どおり（上 = NORTH、左 = WEST）。
        if (::ioctl(fd, EVIOCGID, &id) >= 0) d.byPosition = id.vendor == 0x054c || id.vendor == 0x057e;
        char name[128] = "";
        ::ioctl(fd, EVIOCGNAME(sizeof(name) - 1), name);
        LOGI("input", "gamepad %d: %s (%s)", int(slot - devices.data()) + 1, name, path.c_str());
        *slot = d;
    }
};

PadInput::PadInput() : impl_(std::make_unique<Impl>()) {}

PadInput::~PadInput() {
    for (auto& d : impl_->devices) {
        if (d.fd >= 0) ::close(d.fd);
    }
}

std::array<pad::State, pad::kPads> PadInput::read() {
    std::array<pad::State, pad::kPads> out{};
    impl_->look();
    for (int i = 0; i < pad::kPads; ++i) {
        Impl::Device& d = impl_->devices[std::size_t(i)];
        if (d.fd < 0) continue;
        // いまの状態を直接尋ねる（出来事の列は読まない = 溢れても困らない）。
        Bits<KEY_MAX> keys;
        if (::ioctl(d.fd, EVIOCGKEY(sizeof(keys.w)), keys.w) < 0) {
            if (errno == EINTR) continue;
            LOGI("input", "gamepad %d: disconnected", i + 1);
            ::close(d.fd);
            d = Impl::Device{};
            continue;
        }
        // 軸を 0..1 に（無ければ fallback）。
        const auto unit = [&](int code, double fallback) {
            input_absinfo a{};
            if (!d.abs[code] || ::ioctl(d.fd, EVIOCGABS(code), &a) < 0 || a.maximum <= a.minimum) {
                return fallback;
            }
            return (double(a.value) - a.minimum) / (double(a.maximum) - a.minimum);
        };
        const auto stick = [&](int code) { return unit(code, 0.5) * 2.0 - 1.0; };
        pad::State& s = out[std::size_t(i)];
        s.connected = true;
        const auto set = [&](pad::Button b, bool on) {
            if (on) s.buttons |= 1u << b;
        };
        set(pad::A, keys[BTN_SOUTH]);
        set(pad::B, keys[BTN_EAST]);
        set(pad::X, keys[d.byPosition ? BTN_WEST : BTN_X]);
        set(pad::Y, keys[d.byPosition ? BTN_NORTH : BTN_Y]);
        set(pad::Lb, keys[BTN_TL]);
        set(pad::Rb, keys[BTN_TR]);
        set(pad::Back, keys[BTN_SELECT]);
        set(pad::Start, keys[BTN_START]);
        set(pad::Guide, keys[BTN_MODE]);
        set(pad::Ls, keys[BTN_THUMBL]);
        set(pad::Rs, keys[BTN_THUMBR]);
        const double hatX = stick(ABS_HAT0X), hatY = stick(ABS_HAT0Y);
        set(pad::Left, keys[BTN_DPAD_LEFT] || hatX < -0.5);
        set(pad::Right, keys[BTN_DPAD_RIGHT] || hatX > 0.5);
        set(pad::Up, keys[BTN_DPAD_UP] || hatY < -0.5);
        set(pad::Down, keys[BTN_DPAD_DOWN] || hatY > 0.5);
        // 多くは右スティック = RX / RY、トリガー = Z / RZ。Bluetooth の Xbox は右スティックが
        // Z / RZ で、トリガーが BRAKE / GAS。トリガーの軸が無い物はボタン（Switch Pro）。
        const bool pedals = d.abs[ABS_GAS] && d.abs[ABS_BRAKE];
        s.axis = {stick(ABS_X),
                  -stick(ABS_Y),
                  stick(pedals ? ABS_Z : ABS_RX),
                  -stick(pedals ? ABS_RZ : ABS_RY),
                  unit(pedals ? ABS_BRAKE : ABS_Z, keys[BTN_TL2] ? 1.0 : 0.0),
                  unit(pedals ? ABS_GAS : ABS_RZ, keys[BTN_TR2] ? 1.0 : 0.0)};
    }
    return out;
}

#else

struct PadInput::Impl {};
PadInput::PadInput() = default;
PadInput::~PadInput() = default;
std::array<pad::State, pad::kPads> PadInput::read() { return {}; }

#endif