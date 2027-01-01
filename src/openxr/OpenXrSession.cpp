// OpenXR モードの係（OpenXrSession.h の冒頭が全体）。
//
// Filament との継ぎ目は VulkanPlatform の派生（XrVulkanPlatform）の 2 か所:
//   * Vulkan の作成: createVkInstance / selectVkPhysicalDevice / createVkDevice を
//     XR_KHR_vulkan_enable2 の xrCreateVulkanInstanceKHR / xrGetVulkanGraphicsDevice2KHR /
//     xrCreateVulkanDeviceKHR に置き換える（ランタイムが要る拡張を足し、HMD がつながった
//     GPU を選ぶ）。
//   * スワップチェーン: createSwapChain に目ごとの印（EyeSwap*）が来たら、OpenXR の
//     スワップチェーンの画像を Filament のスワップチェーンとして見せる。acquire =
//     xrAcquireSwapchainImage + xrWaitSwapchainImage、present = 描き終わりのセマフォを
//     空の submit で待ってから xrReleaseSwapchainImage（どちらも Filament の driver
//     スレッド。present の前に Filament が命令を submit 済み = OpenXR の「返す前に
//     キューへ積んであること」を満たす）。それ以外（null = ヘッドレス）は基底へ。
//
// 色: スワップチェーンは sRGB の形式（ランタイムは中身をリニアとして合成するので、sRGB の
// 形式なら読むときに戻る）で作り、Filament には同じ大きさの UNORM の形式で見せる
// （MUTABLE_FORMAT）。Filament は普段どおり sRGB に符号化した値を書くので、二重に
// 符号化されず、色作り（ColorGrading）もそのまま使える。
// 深度: スワップチェーンの深度は自前の VkImage（D32）を目ごとに 1 枚。
#include "openxr/OpenXrSession.h"

#include "core/Log.h"

#ifndef WIZ_HAVE_OPENXR

namespace wizengine::openxr {

struct Session::Impl {};
void Session::setAndroidContext(void*, void*) {}
Session::Session() : impl_(std::make_unique<Impl>()) {}
Session::~Session() = default;
bool Session::createInstance(std::string& error, bool) {
    error = "this build has no OpenXR (configure with the OpenXR SDK: third_parties/openxr)";
    return false;
}
filament::backend::Platform* Session::platform() { return nullptr; }
std::string Session::runtimeName() const { return {}; }
std::string Session::systemName() const { return {}; }
bool Session::start(std::string& error) {
    error = "no OpenXR";
    return false;
}
int Session::eyeCount() const { return 0; }
int Session::eyeWidth() const { return 0; }
int Session::eyeHeight() const { return 0; }
void* Session::eyeSwapChainToken(int) const { return nullptr; }
Session::Frame Session::beginFrame(EyeView*, bool&) { return Frame::Quit; }
void Session::endFrame(bool) {}
ControllerInput Session::controllers() const { return {}; }
void Session::hands(HandPose out[2]) const {
    out[0] = HandPose{};
    out[1] = HandPose{};
}
void Session::controllerModels(ControllerModel out[2]) const {
    out[0] = ControllerModel{};
    out[1] = ControllerModel{};
}
void Session::releaseEyes() {}
void Session::shutdown() {}

}  // namespace wizengine::openxr

#else  // WIZ_HAVE_OPENXR

#include <backend/platforms/VulkanPlatform.h>  // bluevk（Vulkan の型と関数の入れ物）
#if defined(__ANDROID__)
#include <backend/platforms/VulkanPlatformAndroid.h>
#elif defined(_WIN32)
#include <backend/platforms/VulkanPlatformWindows.h>
#else
#include <backend/platforms/VulkanPlatformLinux.h>
#endif

#define XR_USE_GRAPHICS_API_VULKAN
#if defined(__ANDROID__)
// Quest / Pico のスタンドアロン: ローダーの初期化（XR_KHR_loader_init_android）と
// インスタンスの作成（XR_KHR_android_create_instance）に JavaVM と Activity を渡す。
#define XR_USE_PLATFORM_ANDROID
#include <jni.h>
#endif
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

#include "openxr/OpenXrRenderModels.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <vector>

namespace wizengine::openxr {

using namespace bluevk;
using filament::backend::Platform;
using filament::backend::VulkanPlatform;
#if defined(__ANDROID__)
using PlatformBase = filament::backend::VulkanPlatformAndroid;
#elif defined(_WIN32)
using PlatformBase = filament::backend::VulkanPlatformWindows;
#else
using PlatformBase = filament::backend::VulkanPlatformLinux;
#endif

namespace {

// Android の JavaVM* と Activity の jobject（setAndroidContext）。
void* g_androidVm = nullptr;
void* g_androidActivity = nullptr;

// ランタイムが持っていれば有効にする拡張（無くても動く）。
// Pico 4 / Steam Frame のコントローラ。古いランタイムにも Touch の割り当てを提案する。
constexpr const char* kFrameController = "XR_VALVE_frame_controller_interaction";
constexpr const char* kOptionalExtensions[] = {"XR_BD_controller_interaction", kFrameController};

#ifdef CHARON_STEAM_FRAME
// 片手だけに結び付ける表示用の操作。トリガーと握りは左右の subaction で別に読む。
struct FrameClick {
    bool FrameButtons::*pressed;
    const char* name;
    const char* label;
    const char* path;
    const char* touchPath = nullptr;  // SteamVR が Touch 互換で動く場合
};
constexpr FrameClick kFrameClicks[] = {
    {&FrameButtons::a, "face_a", "Button A", "right/input/a", "right/input/a"},
    {&FrameButtons::b, "face_b", "Button B", "right/input/b", "right/input/b"},
    {&FrameButtons::x, "face_x", "Button X", "right/input/x"},
    {&FrameButtons::y, "face_y", "Button Y", "right/input/y"},
    {&FrameButtons::up, "pad_up", "D-pad up", "left/input/dpad_up", "left/input/y"},
    {&FrameButtons::down, "pad_down", "D-pad down", "left/input/dpad_down", "left/input/x"},
    {&FrameButtons::left, "pad_left", "D-pad left", "left/input/dpad_left"},
    {&FrameButtons::right, "pad_right", "D-pad right", "left/input/dpad_right"},
    {&FrameButtons::view, "view_click", "View button", "left/input/view", "left/input/menu"},
    {&FrameButtons::menu, "menu_click", "Menu button", "right/input/menu"},
    {&FrameButtons::leftBumper, "bumper_left", "Left bumper", "left/input/bumper"},
    {&FrameButtons::rightBumper, "bumper_right", "Right bumper", "right/input/bumper"},
    {&FrameButtons::rightStick, "stick_right", "Right stick click", "right/input/thumbstick",
     "right/input/thumbstick"},
};
#endif

// 計算式の hand: とイベントの onHand へ渡すボタン。機種ごとにある道だけを結び付ける。
struct HandClick {
    int button;  // pad::Button
    const char* name;
    const char* label;
};
constexpr HandClick kHandClicks[] = {
    {pad::A, "input_a", "A"},         {pad::B, "input_b", "B"},
    {pad::X, "input_x", "X"},         {pad::Y, "input_y", "Y"},
    {pad::Ls, "input_stick", "Stick click"}, {pad::Start, "input_menu", "Menu"},
    {pad::Lb, "input_bumper", "Bumper"},
    {pad::Up, "input_up", "D-pad up (button)"},     {pad::Down, "input_down", "D-pad down (button)"},
    {pad::Left, "input_left", "D-pad left (button)"}, {pad::Right, "input_right", "D-pad right (button)"},
};
struct HandPath {
    int button;
    const char* path;  // "/user/hand/" の後ろ
};

std::string xrResultText(XrInstance instance, XrResult r) {
    char buf[XR_MAX_RESULT_STRING_SIZE] = {0};
    if (instance != XR_NULL_HANDLE && xrResultToString(instance, r, buf) == XR_SUCCESS) {
        return buf;
    }
    return "XrResult " + std::to_string(int(r));
}

// sRGB の形式と、同じ並びの UNORM（Filament に見せる形式）。
VkFormat unormOf(VkFormat f) {
    switch (f) {
        case VK_FORMAT_R8G8B8A8_SRGB: return VK_FORMAT_R8G8B8A8_UNORM;
        case VK_FORMAT_B8G8R8A8_SRGB: return VK_FORMAT_B8G8R8A8_UNORM;
        default: return f;
    }
}

// 目 1 つぶんのスワップチェーン（Filament の Platform::SwapChain として渡す）。
struct EyeSwap : Platform::SwapChain {
    XrSwapchain swapchain = XR_NULL_HANDLE;
    std::vector<VkImage> images;
    VkFormat viewFormat = VK_FORMAT_UNDEFINED;  // Filament に見せる形式
    VkExtent2D extent{0, 0};
    VkImage depth = VK_NULL_HANDLE;
    VkDeviceMemory depthMemory = VK_NULL_HANDLE;
    std::atomic<bool> acquired{false};
};

}  // namespace

class XrVulkanPlatform;

struct Session::Impl {
    XrInstance instance = XR_NULL_HANDLE;
    XrSystemId systemId = XR_NULL_SYSTEM_ID;
    XrSession session = XR_NULL_HANDLE;
    XrSpace space = XR_NULL_HANDLE;
    bool floorLevel = false;
    std::string runtime, system;
    XrEnvironmentBlendMode blendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
    // 有効にしたインスタンスの拡張（任意の物を使えるかの判定に）。
    std::vector<std::string> extensions;
    bool hasExtension(const char* name) const {
        return std::find(extensions.begin(), extensions.end(), name) != extensions.end();
    }

    PFN_xrGetVulkanGraphicsRequirements2KHR getRequirements = nullptr;
    PFN_xrCreateVulkanInstanceKHR createVkInstance = nullptr;
    PFN_xrGetVulkanGraphicsDevice2KHR getVkDevice = nullptr;
    PFN_xrCreateVulkanDeviceKHR createVkDevice = nullptr;
    XrVersion minVulkan = 0;

    std::unique_ptr<XrVulkanPlatform> platform;
    VkPhysicalDevice physicalDevice = VK_NULL_HANDLE;

    std::array<EyeSwap, 2> eyes;
    int eyeW = 0, eyeH = 0;

    // セッションの状態（beginFrame のイベントで変わる）。
    XrSessionState state = XR_SESSION_STATE_UNKNOWN;
    bool running = false;
    bool quit = false;
    XrTime displayTime = 0;
    bool frameBegun = false;
    std::array<XrView, 2> views{};

    // コントローラ。
    XrActionSet actionSet = XR_NULL_HANDLE;
    XrAction moveAction = XR_NULL_HANDLE;   // 左スティック = 歩く
    XrAction turnAction = XR_NULL_HANDLE;   // 右スティック X = 回る、Y = 上下（fly）
    XrAction runAction = XR_NULL_HANDLE;    // 左スティックの押し込み = 走る
#ifdef CHARON_STEAM_FRAME
    std::array<XrAction, std::size(kFrameClicks)> frameClicks{};
    XrAction triggerTravel = XR_NULL_HANDLE, squeezeTravel = XR_NULL_HANDLE;
    bool reportedTrigger[2]{}, reportedSqueeze[2]{};
#endif
    // 手（左右の subaction で 1 つずつ）。
    XrAction grabAction = XR_NULL_HANDLE;      // 握りボタン = 掴む
    XrAction teleportAction = XR_NULL_HANDLE;  // トリガー = テレポート
    std::array<XrAction, std::size(kHandClicks)> handClicks{};  // シーンが使うボタン
    XrAction triggerValueAction = XR_NULL_HANDLE;                // トリガーの押し込み 0..1
    XrAction gripPoseAction = XR_NULL_HANDLE;  // 握りの姿勢
    XrAction aimPoseAction = XR_NULL_HANDLE;   // 指す向き
    std::array<XrSpace, 2> gripSpaces{XR_NULL_HANDLE, XR_NULL_HANDLE};
    std::array<XrSpace, 2> aimSpaces{XR_NULL_HANDLE, XR_NULL_HANDLE};
    XrPath leftHand = XR_NULL_PATH, rightHand = XR_NULL_PATH;
    ControllerInput input;
    std::array<HandPose, 2> handPoses;
    // コントローラの見た目（ランタイムの拡張がくれる glTF）。
    RenderModels renderModels;

    bool probeVulkanDevice(std::string& error);
    bool createSwapchains(std::string& error);
    bool createActions();
    void syncActions();
    void locateHands(XrTime time);
    void pollEvents();
    void destroySwapchains();
    void endSessionHandles();
};

// ---- Filament の Vulkan の platform -----------------------------------------

class XrVulkanPlatform : public PlatformBase {
public:
    explicit XrVulkanPlatform(Session::Impl* s) : s_(s) {}

    bool owns(void* p) const {
        for (const auto& e : s_->eyes) {
            if (p == static_cast<const void*>(&e)) return true;
        }
        return false;
    }

    Customization getCustomization() const noexcept override {
        Customization c;
        // OpenXR へ返す画像は COLOR_ATTACHMENT_OPTIMAL のままにする（表示用の PRESENT へ
        // 移さない）。ヘッドレスのスワップチェーンには効かない（present しない）。
        c.transitionSwapChainImageLayoutForPresent = false;
        return c;
    }

    SwapChainPtr createSwapChain(void* nativeWindow, uint64_t flags,
                                 VkExtent2D extent) override {
        if (owns(nativeWindow)) return static_cast<EyeSwap*>(nativeWindow);
        return PlatformBase::createSwapChain(nativeWindow, flags, extent);
    }

    SwapChainBundle getSwapChainBundle(SwapChainPtr handle) override {
        if (!owns(handle)) return PlatformBase::getSwapChainBundle(handle);
        auto* e = static_cast<EyeSwap*>(handle);
        SwapChainBundle b;
        b.colors = utils::FixedCapacityVector<VkImage>::with_capacity(e->images.size());
        for (VkImage img : e->images) b.colors.push_back(img);
        b.depth = e->depth;
        b.colorFormat = e->viewFormat;
        b.depthFormat = VK_FORMAT_D32_SFLOAT;
        b.extent = e->extent;
        b.layerCount = 1;
        b.isProtected = false;
        return b;
    }

    VkResult acquire(SwapChainPtr handle, ImageSyncData* out) override {
        if (!owns(handle)) return PlatformBase::acquire(handle, out);
        auto* e = static_cast<EyeSwap*>(handle);
        uint32_t index = 0;
        XrSwapchainImageAcquireInfo ai{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
        XrResult r = xrAcquireSwapchainImage(e->swapchain, &ai, &index);
        if (XR_FAILED(r)) {
            LOGW("xr", "xrAcquireSwapchainImage failed: %s",
                 xrResultText(s_->instance, r).c_str());
            return VK_NOT_READY;  // Filament はこのフレームの present を飛ばす
        }
        XrSwapchainImageWaitInfo wi{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
        wi.timeout = XR_INFINITE_DURATION;
        r = xrWaitSwapchainImage(e->swapchain, &wi);
        if (XR_FAILED(r)) {
            LOGW("xr", "xrWaitSwapchainImage failed: %s", xrResultText(s_->instance, r).c_str());
        }
        e->acquired.store(true);
        out->imageIndex = index;
        out->imageReadySemaphore = VK_NULL_HANDLE;  // xrWaitSwapchainImage で書いてよい
        return VK_SUCCESS;
    }

    VkResult present(SwapChainPtr handle, uint32_t index, VkSemaphore finished) override {
        if (!owns(handle)) return PlatformBase::present(handle, index, finished);
        auto* e = static_cast<EyeSwap*>(handle);
        // 描き終わりのセマフォは誰かが待たないと次に使えない（シグナルしたままの
        // バイナリセマフォ）。空の submit で待つ = 描き終わってから後ろの仕事が進む。
        if (finished != VK_NULL_HANDLE) {
            const VkPipelineStageFlags stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
            VkSubmitInfo si{};
            si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
            si.waitSemaphoreCount = 1;
            si.pWaitSemaphores = &finished;
            si.pWaitDstStageMask = &stage;
            vkQueueSubmit(getGraphicsQueue(), 1, &si, VK_NULL_HANDLE);
        }
        if (e->acquired.exchange(false)) {
            XrSwapchainImageReleaseInfo ri{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
            const XrResult r = xrReleaseSwapchainImage(e->swapchain, &ri);
            if (XR_FAILED(r)) {
                LOGW("xr", "xrReleaseSwapchainImage failed: %s",
                     xrResultText(s_->instance, r).c_str());
            }
        }
        return VK_SUCCESS;
    }

    bool hasResized(SwapChainPtr handle) override {
        return owns(handle) ? false : PlatformBase::hasResized(handle);
    }
    bool isProtected(SwapChainPtr handle) override {
        return owns(handle) ? false : PlatformBase::isProtected(handle);
    }
    VkResult recreate(SwapChainPtr handle) override {
        return owns(handle) ? VK_SUCCESS : PlatformBase::recreate(handle);
    }
    void destroy(SwapChainPtr handle) override {
        // 目のスワップチェーンは Session が持つ（Filament の SwapChain を壊しても残す）。
        if (!owns(handle)) PlatformBase::destroy(handle);
    }

protected:
    VkInstance createVkInstance(VkInstanceCreateInfo const& createInfo) noexcept override {
        // ランタイムが求める版より Filament の版が低ければ上げる（写しを直す）。
        VkInstanceCreateInfo ci = createInfo;
        VkApplicationInfo app{};
        if (createInfo.pApplicationInfo) app = *createInfo.pApplicationInfo;
        app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
        const uint32_t need = VK_MAKE_API_VERSION(0, XR_VERSION_MAJOR(s_->minVulkan),
                                                  XR_VERSION_MINOR(s_->minVulkan), 0);
        if (app.apiVersion < need) app.apiVersion = need;
        ci.pApplicationInfo = &app;

        XrVulkanInstanceCreateInfoKHR info{XR_TYPE_VULKAN_INSTANCE_CREATE_INFO_KHR};
        info.systemId = s_->systemId;
        info.pfnGetInstanceProcAddr = vkGetInstanceProcAddr;
        info.vulkanCreateInfo = &ci;
        info.vulkanAllocator = nullptr;
        VkInstance inst = VK_NULL_HANDLE;
        VkResult vr = VK_SUCCESS;
        const XrResult r = s_->createVkInstance(s_->instance, &info, &inst, &vr);
        if (XR_FAILED(r) || vr != VK_SUCCESS) {
            LOGE("xr", "xrCreateVulkanInstanceKHR failed: %s (VkResult %d)",
                 xrResultText(s_->instance, r).c_str(), int(vr));
            return VK_NULL_HANDLE;
        }
        return inst;
    }

    VkPhysicalDevice selectVkPhysicalDevice(VkInstance instance) noexcept override {
        XrVulkanGraphicsDeviceGetInfoKHR gi{XR_TYPE_VULKAN_GRAPHICS_DEVICE_GET_INFO_KHR};
        gi.systemId = s_->systemId;
        gi.vulkanInstance = instance;
        VkPhysicalDevice pd = VK_NULL_HANDLE;
        const XrResult r = s_->getVkDevice(s_->instance, &gi, &pd);
        if (XR_FAILED(r) || pd == VK_NULL_HANDLE) {
            LOGE("xr", "xrGetVulkanGraphicsDevice2KHR failed: %s",
                 xrResultText(s_->instance, r).c_str());
            return VK_NULL_HANDLE;
        }
        VkPhysicalDeviceProperties props{};
        vkGetPhysicalDeviceProperties(pd, &props);
        LOGI("xr", "GPU for the headset: %s", props.deviceName);
        s_->physicalDevice = pd;
        return pd;
    }

    VkDevice createVkDevice(VkDeviceCreateInfo const& createInfo) noexcept override {
        XrVulkanDeviceCreateInfoKHR info{XR_TYPE_VULKAN_DEVICE_CREATE_INFO_KHR};
        info.systemId = s_->systemId;
        info.pfnGetInstanceProcAddr = vkGetInstanceProcAddr;
        info.vulkanPhysicalDevice = s_->physicalDevice;
        info.vulkanCreateInfo = &createInfo;
        info.vulkanAllocator = nullptr;
        VkDevice dev = VK_NULL_HANDLE;
        VkResult vr = VK_SUCCESS;
        const XrResult r = s_->createVkDevice(s_->instance, &info, &dev, &vr);
        if (XR_FAILED(r) || vr != VK_SUCCESS) {
            LOGE("xr", "xrCreateVulkanDeviceKHR failed: %s (VkResult %d)",
                 xrResultText(s_->instance, r).c_str(), int(vr));
            return VK_NULL_HANDLE;
        }
        return dev;
    }

private:
    Session::Impl* s_;
};

// ---- Vulkan の下見 ------------------------------------------------------------

namespace {

std::string luidText(const VkPhysicalDeviceIDProperties& id) {
    if (!id.deviceLUIDValid) return "none";
    char buf[3 * VK_LUID_SIZE + 1] = {};
    for (uint32_t i = 0; i < VK_LUID_SIZE; ++i) {
        std::snprintf(buf + 2 * i, 3, "%02x", id.deviceLUID[i]);
    }
    return buf;
}

}  // namespace

// 一時的な VkInstance を OpenXR に作らせ、xrGetVulkanGraphicsDevice2KHR で HMD の GPU が
// 返るかを見る（失敗したら Vulkan の GPU の一覧をログに出す）。下見のインスタンスは壊す。
bool Session::Impl::probeVulkanDevice(std::string& error) {
    Impl& s = *this;
    if (!bluevk::initialize()) {
        error = "the Vulkan loader (vulkan-1) could not be loaded - install or update the GPU driver";
        return false;
    }
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "Charon Core (probe)";
    app.apiVersion = VK_API_VERSION_1_1;  // LUID（VkPhysicalDeviceIDProperties）に 1.1 が要る
    const uint32_t need = VK_MAKE_API_VERSION(0, XR_VERSION_MAJOR(s.minVulkan),
                                              XR_VERSION_MINOR(s.minVulkan), 0);
    if (app.apiVersion < need) app.apiVersion = need;
    VkInstanceCreateInfo ci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ci.pApplicationInfo = &app;
    XrVulkanInstanceCreateInfoKHR info{XR_TYPE_VULKAN_INSTANCE_CREATE_INFO_KHR};
    info.systemId = s.systemId;
    info.pfnGetInstanceProcAddr = vkGetInstanceProcAddr;
    info.vulkanCreateInfo = &ci;
    VkInstance inst = VK_NULL_HANDLE;
    VkResult vr = VK_SUCCESS;
    XrResult r = s.createVkInstance(s.instance, &info, &inst, &vr);
    if (XR_FAILED(r) || vr != VK_SUCCESS || inst == VK_NULL_HANDLE) {
        error = "xrCreateVulkanInstanceKHR failed: " + xrResultText(s.instance, r) +
                " (VkResult " + std::to_string(int(vr)) + ")";
        return false;
    }
    bluevk::bindInstance(inst);

    XrVulkanGraphicsDeviceGetInfoKHR gi{XR_TYPE_VULKAN_GRAPHICS_DEVICE_GET_INFO_KHR};
    gi.systemId = s.systemId;
    gi.vulkanInstance = inst;
    VkPhysicalDevice pd = VK_NULL_HANDLE;
    r = s.getVkDevice(s.instance, &gi, &pd);

    // Vulkan から見える GPU の一覧（成功しても HMD の GPU がどれかを出す）。
    uint32_t n = 0;
    vkEnumeratePhysicalDevices(inst, &n, nullptr);
    std::vector<VkPhysicalDevice> devices(n);
    if (n > 0) vkEnumeratePhysicalDevices(inst, &n, devices.data());
    std::string list;
    for (VkPhysicalDevice d : devices) {
        VkPhysicalDeviceIDProperties id{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
        VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
        p2.pNext = &id;
        vkGetPhysicalDeviceProperties2(d, &p2);
        const auto& p = p2.properties;
        LOGI("xr", "Vulkan GPU: %s (type %d, api %u.%u, driver 0x%x, LUID %s)%s", p.deviceName,
             int(p.deviceType), VK_API_VERSION_MAJOR(p.apiVersion),
             VK_API_VERSION_MINOR(p.apiVersion), p.driverVersion, luidText(id).c_str(),
             d == pd ? "  <- headset" : "");
        if (!list.empty()) list += ", ";
        list += p.deviceName;
    }
    vkDestroyInstance(inst, nullptr);

    if (XR_FAILED(r) || pd == VK_NULL_HANDLE) {
        error = "xrGetVulkanGraphicsDevice2KHR failed: " + xrResultText(s.instance, r) +
                " - the runtime's GPU is not among the Vulkan GPUs [" +
                (list.empty() ? std::string("none") : list) +
                "] (connect the headset to the GPU the runtime uses, update that GPU's driver, "
                "or set Windows graphics settings to the high-performance GPU)";
        return false;
    }
    return true;
}

// ---- Session ----------------------------------------------------------------

Session::Session() : impl_(std::make_unique<Impl>()) {}

Session::~Session() { shutdown(); }

void Session::setAndroidContext(void* javaVm, void* activityObject) {
    g_androidVm = javaVm;
    g_androidActivity = activityObject;
}

bool Session::createInstance(std::string& error, bool useRuntimeModels) {
    Impl& s = *impl_;
    XrResult r = XR_SUCCESS;
#if defined(__ANDROID__)
    // Android のローダーは、他の何より先に JavaVM と Activity で初期化する
    // （XR_KHR_loader_init_android。ランタイムの選び方 = Quest / Pico の OpenXR を探すのに要る）。
    if (!g_androidVm || !g_androidActivity) {
        error = "Session::setAndroidContext was not called before createInstance";
        return false;
    }
    {
        PFN_xrInitializeLoaderKHR initLoader = nullptr;
        r = xrGetInstanceProcAddr(XR_NULL_HANDLE, "xrInitializeLoaderKHR",
                                  reinterpret_cast<PFN_xrVoidFunction*>(&initLoader));
        if (XR_FAILED(r) || !initLoader) {
            error = "the OpenXR loader has no xrInitializeLoaderKHR (" +
                    xrResultText(XR_NULL_HANDLE, r) + ")";
            return false;
        }
        XrLoaderInitInfoAndroidKHR li{XR_TYPE_LOADER_INIT_INFO_ANDROID_KHR};
        li.applicationVM = g_androidVm;
        li.applicationContext = g_androidActivity;
        r = initLoader(reinterpret_cast<const XrLoaderInitInfoBaseHeaderKHR*>(&li));
        if (XR_FAILED(r)) {
            error = "xrInitializeLoaderKHR failed: " + xrResultText(XR_NULL_HANDLE, r);
            return false;
        }
    }
#endif
    // ランタイムが XR_KHR_vulkan_enable2 を持つか。
    uint32_t n = 0;
    r = xrEnumerateInstanceExtensionProperties(nullptr, 0, &n, nullptr);
    if (XR_FAILED(r)) {
        error = "no OpenXR runtime is installed or active (xrEnumerateInstanceExtensionProperties: " +
                xrResultText(XR_NULL_HANDLE, r) + ")";
        return false;
    }
    std::vector<XrExtensionProperties> exts(n, {XR_TYPE_EXTENSION_PROPERTIES});
    xrEnumerateInstanceExtensionProperties(nullptr, n, &n, exts.data());
    bool hasVulkan2 = false;
    for (const auto& e : exts) {
        if (std::strcmp(e.extensionName, XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME) == 0) {
            hasVulkan2 = true;
        }
    }
    if (!hasVulkan2) {
        error = "the active OpenXR runtime does not support Vulkan (XR_KHR_vulkan_enable2)";
        return false;
    }

    auto offered = [&](const char* name) {
        for (const auto& e : exts) {
            if (std::strcmp(e.extensionName, name) == 0) return true;
        }
        return false;
    };
    std::vector<const char*> enabled = {XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME};
#if defined(__ANDROID__)
    if (!offered(XR_KHR_ANDROID_CREATE_INSTANCE_EXTENSION_NAME)) {
        error = "the OpenXR runtime does not offer XR_KHR_android_create_instance";
        return false;
    }
    enabled.push_back(XR_KHR_ANDROID_CREATE_INSTANCE_EXTENSION_NAME);
#endif
    for (const char* name : kOptionalExtensions) {
        if (offered(name)) enabled.push_back(name);
    }
    // コントローラのモデル（EXT > FB > MSFT のうちランタイムが持つ最初の 1 つ）。
    if (useRuntimeModels) RenderModels::chooseExtensions(offered, enabled);
    XrInstanceCreateInfo ci{XR_TYPE_INSTANCE_CREATE_INFO};
#if defined(__ANDROID__)
    XrInstanceCreateInfoAndroidKHR androidInfo{XR_TYPE_INSTANCE_CREATE_INFO_ANDROID_KHR};
    androidInfo.applicationVM = g_androidVm;
    androidInfo.applicationActivity = g_androidActivity;
    ci.next = &androidInfo;
#endif
    std::snprintf(ci.applicationInfo.applicationName, XR_MAX_APPLICATION_NAME_SIZE, "%s",
                  "Charon Core");
    ci.applicationInfo.applicationVersion = 1;
    std::snprintf(ci.applicationInfo.engineName, XR_MAX_ENGINE_NAME_SIZE, "%s", "WizEngine");
    ci.applicationInfo.engineVersion = 1;
    ci.applicationInfo.apiVersion = XR_API_VERSION_1_0;  // 1.0 のランタイムでも動く
    ci.enabledExtensionCount = uint32_t(enabled.size());
    ci.enabledExtensionNames = enabled.data();
    r = xrCreateInstance(&ci, &s.instance);
    if (XR_FAILED(r)) {
        error = "xrCreateInstance failed: " + xrResultText(XR_NULL_HANDLE, r);
        return false;
    }
    s.extensions.assign(enabled.begin(), enabled.end());
    XrInstanceProperties ip{XR_TYPE_INSTANCE_PROPERTIES};
    if (XR_SUCCEEDED(xrGetInstanceProperties(s.instance, &ip))) {
        s.runtime = std::string(ip.runtimeName) + " " +
                    std::to_string(XR_VERSION_MAJOR(ip.runtimeVersion)) + "." +
                    std::to_string(XR_VERSION_MINOR(ip.runtimeVersion)) + "." +
                    std::to_string(XR_VERSION_PATCH(ip.runtimeVersion));
    }

    XrSystemGetInfo gi{XR_TYPE_SYSTEM_GET_INFO};
    gi.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
    r = xrGetSystem(s.instance, &gi, &s.systemId);
    if (XR_FAILED(r)) {
        error = r == XR_ERROR_FORM_FACTOR_UNAVAILABLE
                    ? "no headset is connected (or the runtime is not ready): " +
                          xrResultText(s.instance, r)
                    : "xrGetSystem failed: " + xrResultText(s.instance, r);
        return false;
    }
    XrSystemProperties sp{XR_TYPE_SYSTEM_PROPERTIES};
    if (XR_SUCCEEDED(xrGetSystemProperties(s.instance, s.systemId, &sp))) s.system = sp.systemName;
    s.renderModels.init(s.instance, s.systemId,
                        [&s](const char* name) { return s.hasExtension(name); });

    // 合成の混ぜ方（VR = 不透明が基本。無ければランタイムの最初の物）。
    uint32_t bn = 0;
    xrEnumerateEnvironmentBlendModes(s.instance, s.systemId,
                                     XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 0, &bn, nullptr);
    std::vector<XrEnvironmentBlendMode> modes(bn);
    if (bn > 0) {
        xrEnumerateEnvironmentBlendModes(s.instance, s.systemId,
                                         XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, bn, &bn,
                                         modes.data());
        s.blendMode = modes[0];
        for (auto m : modes) {
            if (m == XR_ENVIRONMENT_BLEND_MODE_OPAQUE) s.blendMode = m;
        }
    }

    auto proc = [&](const char* name, PFN_xrVoidFunction* fn) {
        return XR_SUCCEEDED(xrGetInstanceProcAddr(s.instance, name, fn)) && *fn;
    };
    if (!proc("xrGetVulkanGraphicsRequirements2KHR",
              reinterpret_cast<PFN_xrVoidFunction*>(&s.getRequirements)) ||
        !proc("xrCreateVulkanInstanceKHR", reinterpret_cast<PFN_xrVoidFunction*>(&s.createVkInstance)) ||
        !proc("xrGetVulkanGraphicsDevice2KHR", reinterpret_cast<PFN_xrVoidFunction*>(&s.getVkDevice)) ||
        !proc("xrCreateVulkanDeviceKHR", reinterpret_cast<PFN_xrVoidFunction*>(&s.createVkDevice))) {
        error = "the runtime did not provide the XR_KHR_vulkan_enable2 functions";
        return false;
    }
    // セッションの前に必ず呼ぶ（呼ばないとランタイムが xrCreateSession を断る）。
    XrGraphicsRequirementsVulkan2KHR req{XR_TYPE_GRAPHICS_REQUIREMENTS_VULKAN2_KHR};
    r = s.getRequirements(s.instance, s.systemId, &req);
    if (XR_FAILED(r)) {
        error = "xrGetVulkanGraphicsRequirements2KHR failed: " + xrResultText(s.instance, r);
        return false;
    }
    s.minVulkan = req.minApiVersionSupported;
    // Filament へ渡す前に、ランタイムが HMD の GPU を Vulkan で選べるかを試す。Filament の
    // selectVkPhysicalDevice が失敗すると Engine が止まり、窓モードへ戻れないため。
    if (!s.probeVulkanDevice(error)) return false;
    s.platform = std::make_unique<XrVulkanPlatform>(&s);
    return true;
}

filament::backend::Platform* Session::platform() { return impl_->platform.get(); }
std::string Session::runtimeName() const { return impl_->runtime; }
std::string Session::systemName() const { return impl_->system; }
int Session::eyeCount() const { return 2; }
int Session::eyeWidth() const { return impl_->eyeW; }
int Session::eyeHeight() const { return impl_->eyeH; }
void* Session::eyeSwapChainToken(int eye) const {
    if (eye < 0 || eye > 1) return nullptr;
    return const_cast<EyeSwap*>(&impl_->eyes[std::size_t(eye)]);
}

bool Session::start(std::string& error) {
    Impl& s = *impl_;
    if (!s.platform || s.platform->getDevice() == VK_NULL_HANDLE) {
        error = "the Vulkan device was not created through OpenXR";
        return false;
    }
    XrGraphicsBindingVulkan2KHR binding{XR_TYPE_GRAPHICS_BINDING_VULKAN2_KHR};
    binding.instance = s.platform->getInstance();
    binding.physicalDevice = s.platform->getPhysicalDevice();
    binding.device = s.platform->getDevice();
    binding.queueFamilyIndex = s.platform->getGraphicsQueueFamilyIndex();
    binding.queueIndex = s.platform->getGraphicsQueueIndex();
    XrSessionCreateInfo sci{XR_TYPE_SESSION_CREATE_INFO};
    sci.next = &binding;
    sci.systemId = s.systemId;
    XrResult r = xrCreateSession(s.instance, &sci, &s.session);
    if (XR_FAILED(r)) {
        error = "xrCreateSession failed: " + xrResultText(s.instance, r);
        return false;
    }

    // 参照空間: ステージ（床が y = 0）があればそれ、無ければ LOCAL（起動時の頭が原点）。
    uint32_t sn = 0;
    xrEnumerateReferenceSpaces(s.session, 0, &sn, nullptr);
    std::vector<XrReferenceSpaceType> spaces(sn);
    if (sn > 0) xrEnumerateReferenceSpaces(s.session, sn, &sn, spaces.data());
    const bool hasStage = std::find(spaces.begin(), spaces.end(),
                                    XR_REFERENCE_SPACE_TYPE_STAGE) != spaces.end();
    XrReferenceSpaceCreateInfo rs{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
    rs.referenceSpaceType = hasStage ? XR_REFERENCE_SPACE_TYPE_STAGE : XR_REFERENCE_SPACE_TYPE_LOCAL;
    rs.poseInReferenceSpace.orientation.w = 1.0f;
    r = xrCreateReferenceSpace(s.session, &rs, &s.space);
    if (XR_FAILED(r)) {
        error = "xrCreateReferenceSpace failed: " + xrResultText(s.instance, r);
        return false;
    }
    s.floorLevel = hasStage;
    LOGI("xr", "reference space: %s", hasStage ? "stage (floor = 0)" : "local (head = origin)");

    if (!s.createSwapchains(error)) return false;
    if (!s.createActions()) {
        LOGW("xr", "controller actions could not be set up - move with the keyboard instead");
    }
    s.renderModels.start(s.session, s.leftHand, s.rightHand);
    return true;
}

bool Session::Impl::createSwapchains(std::string& error) {
    uint32_t vn = 0;
    xrEnumerateViewConfigurationViews(instance, systemId, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,
                                      0, &vn, nullptr);
    if (vn != 2) {
        error = "the headset does not offer a stereo view (views: " + std::to_string(vn) + ")";
        return false;
    }
    std::vector<XrViewConfigurationView> cv(vn, {XR_TYPE_VIEW_CONFIGURATION_VIEW});
    xrEnumerateViewConfigurationViews(instance, systemId, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,
                                      vn, &vn, cv.data());
    eyeW = int(cv[0].recommendedImageRectWidth);
    eyeH = int(cv[0].recommendedImageRectHeight);

    uint32_t fn = 0;
    xrEnumerateSwapchainFormats(session, 0, &fn, nullptr);
    std::vector<int64_t> formats(fn);
    if (fn > 0) xrEnumerateSwapchainFormats(session, fn, &fn, formats.data());
    VkFormat chosen = VK_FORMAT_UNDEFINED;
    for (VkFormat want : {VK_FORMAT_R8G8B8A8_SRGB, VK_FORMAT_B8G8R8A8_SRGB,
                          VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_B8G8R8A8_UNORM}) {
        if (std::find(formats.begin(), formats.end(), int64_t(want)) != formats.end()) {
            chosen = want;
            break;
        }
    }
    if (chosen == VK_FORMAT_UNDEFINED) {
        error = "the runtime offers no 8-bit RGBA swapchain format";
        return false;
    }
    if (unormOf(chosen) == chosen) {
        LOGW("xr", "no sRGB swapchain format - colors in the headset will look too bright");
    }

    VkPhysicalDeviceMemoryProperties mem{};
    vkGetPhysicalDeviceMemoryProperties(platform->getPhysicalDevice(), &mem);
    const VkDevice device = platform->getDevice();

    for (int i = 0; i < 2; ++i) {
        EyeSwap& e = eyes[std::size_t(i)];
        XrSwapchainCreateInfo sc{XR_TYPE_SWAPCHAIN_CREATE_INFO};
        sc.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT |
                        XR_SWAPCHAIN_USAGE_MUTABLE_FORMAT_BIT | XR_SWAPCHAIN_USAGE_TRANSFER_SRC_BIT |
                        XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT;
        sc.format = int64_t(chosen);
        sc.sampleCount = 1;
        sc.width = uint32_t(eyeW);
        sc.height = uint32_t(eyeH);
        sc.faceCount = 1;
        sc.arraySize = 1;
        sc.mipCount = 1;
        XrResult r = xrCreateSwapchain(session, &sc, &e.swapchain);
        if (XR_FAILED(r)) {
            // 転送の用途を断るランタイムもある。
            sc.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT |
                            XR_SWAPCHAIN_USAGE_MUTABLE_FORMAT_BIT;
            r = xrCreateSwapchain(session, &sc, &e.swapchain);
        }
        if (XR_FAILED(r)) {
            error = "xrCreateSwapchain failed: " + xrResultText(instance, r);
            return false;
        }
        uint32_t in = 0;
        xrEnumerateSwapchainImages(e.swapchain, 0, &in, nullptr);
        std::vector<XrSwapchainImageVulkan2KHR> imgs(in, {XR_TYPE_SWAPCHAIN_IMAGE_VULKAN2_KHR});
        xrEnumerateSwapchainImages(e.swapchain, in, &in,
                                   reinterpret_cast<XrSwapchainImageBaseHeader*>(imgs.data()));
        e.images.clear();
        for (const auto& im : imgs) e.images.push_back(im.image);
        e.viewFormat = unormOf(chosen);
        e.extent = {uint32_t(eyeW), uint32_t(eyeH)};

        // 深度（Filament のスワップチェーンの深度。自前の 1 枚）。
        VkImageCreateInfo ic{};
        ic.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        ic.imageType = VK_IMAGE_TYPE_2D;
        ic.format = VK_FORMAT_D32_SFLOAT;
        ic.extent = {uint32_t(eyeW), uint32_t(eyeH), 1};
        ic.mipLevels = 1;
        ic.arrayLayers = 1;
        ic.samples = VK_SAMPLE_COUNT_1_BIT;
        ic.tiling = VK_IMAGE_TILING_OPTIMAL;
        ic.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                   VK_IMAGE_USAGE_SAMPLED_BIT;
        ic.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        ic.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        if (vkCreateImage(device, &ic, nullptr, &e.depth) != VK_SUCCESS) {
            error = "could not create the depth image for the headset";
            return false;
        }
        VkMemoryRequirements mr{};
        vkGetImageMemoryRequirements(device, e.depth, &mr);
        uint32_t type = UINT32_MAX;
        for (uint32_t t = 0; t < mem.memoryTypeCount; ++t) {
            if ((mr.memoryTypeBits & (1u << t)) &&
                (mem.memoryTypes[t].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) {
                type = t;
                break;
            }
        }
        VkMemoryAllocateInfo ma{};
        ma.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        ma.allocationSize = mr.size;
        ma.memoryTypeIndex = type;
        if (type == UINT32_MAX || vkAllocateMemory(device, &ma, nullptr, &e.depthMemory) != VK_SUCCESS ||
            vkBindImageMemory(device, e.depth, e.depthMemory, 0) != VK_SUCCESS) {
            error = "could not allocate the depth image for the headset";
            return false;
        }
    }
    LOGI("xr", "eye images: %d x %d, %zu per eye, format %d", eyeW, eyeH, eyes[0].images.size(),
         int(chosen));
    return true;
}

bool Session::Impl::createActions() {
    XrActionSetCreateInfo as{XR_TYPE_ACTION_SET_CREATE_INFO};
    std::snprintf(as.actionSetName, XR_MAX_ACTION_SET_NAME_SIZE, "locomotion");
    std::snprintf(as.localizedActionSetName, XR_MAX_LOCALIZED_ACTION_SET_NAME_SIZE, "Locomotion");
    if (XR_FAILED(xrCreateActionSet(instance, &as, &actionSet))) return false;
    xrStringToPath(instance, "/user/hand/left", &leftHand);
    xrStringToPath(instance, "/user/hand/right", &rightHand);

    auto make = [&](XrAction& a, const char* name, const char* label, XrActionType type) {
        XrActionCreateInfo ai{XR_TYPE_ACTION_CREATE_INFO};
        std::snprintf(ai.actionName, XR_MAX_ACTION_NAME_SIZE, "%s", name);
        std::snprintf(ai.localizedActionName, XR_MAX_LOCALIZED_ACTION_NAME_SIZE, "%s", label);
        ai.actionType = type;
        return XR_SUCCEEDED(xrCreateAction(actionSet, &ai, &a));
    };
    if (!make(moveAction, "move", "Move", XR_ACTION_TYPE_VECTOR2F_INPUT) ||
        !make(turnAction, "turn", "Turn / fly", XR_ACTION_TYPE_VECTOR2F_INPUT) ||
        !make(runAction, "run", "Run", XR_ACTION_TYPE_BOOLEAN_INPUT)) {
        return false;
    }
    // 手の操作は左右の subaction を持つ（同じ操作を手ごとに読む）。作れなくても
    // 歩く操作は残す（掴み・テレポートが無いだけ）。
    const XrPath hands[2] = {leftHand, rightHand};
    auto makeHand = [&](XrAction& a, const char* name, const char* label, XrActionType type) {
        XrActionCreateInfo ai{XR_TYPE_ACTION_CREATE_INFO};
        std::snprintf(ai.actionName, XR_MAX_ACTION_NAME_SIZE, "%s", name);
        std::snprintf(ai.localizedActionName, XR_MAX_LOCALIZED_ACTION_NAME_SIZE, "%s", label);
        ai.actionType = type;
        ai.countSubactionPaths = 2;
        ai.subactionPaths = hands;
        if (XR_SUCCEEDED(xrCreateAction(actionSet, &ai, &a))) return true;
        a = XR_NULL_HANDLE;
        return false;
    };
    makeHand(grabAction, "grab", "Grab", XR_ACTION_TYPE_BOOLEAN_INPUT);
    makeHand(teleportAction, "teleport", "Teleport", XR_ACTION_TYPE_BOOLEAN_INPUT);
    makeHand(gripPoseAction, "grip_pose", "Hand pose", XR_ACTION_TYPE_POSE_INPUT);
    makeHand(aimPoseAction, "aim_pose", "Pointer pose", XR_ACTION_TYPE_POSE_INPUT);
    for (std::size_t i = 0; i < handClicks.size(); ++i) {
        makeHand(handClicks[i], kHandClicks[i].name, kHandClicks[i].label, XR_ACTION_TYPE_BOOLEAN_INPUT);
    }
    makeHand(triggerValueAction, "input_trigger", "Trigger value", XR_ACTION_TYPE_FLOAT_INPUT);
#ifdef CHARON_STEAM_FRAME
    makeHand(triggerTravel, "trigger_travel", "Trigger travel", XR_ACTION_TYPE_FLOAT_INPUT);
    makeHand(squeezeTravel, "squeeze_travel", "Grip travel", XR_ACTION_TYPE_FLOAT_INPUT);
    for (std::size_t i = 0; i < frameClicks.size(); ++i) {
        const auto& c = kFrameClicks[i];
        if (!make(frameClicks[i], c.name, c.label, XR_ACTION_TYPE_BOOLEAN_INPUT)) {
            frameClicks[i] = XR_NULL_HANDLE;
        }
    }
#endif

    // 対応するコントローラごとの割り当ての提案（その機種に無い道は断られるだけ）。
    // 掴む = 握りボタン（squeeze。値の入力は真偽の操作に繋ぐとランタイムがしきい値で
    // 押した / 離したに直す）、テレポート = トリガー。
    struct Profile {
        const char* profile;
        const char* stick;     // 歩く・回る（左 / 右の thumbstick か trackpad）
        const char* run;       // 左の押し込み
        const char* squeeze;   // 握りボタン
        const char* trigger;   // トリガー
        const char* extension = nullptr;  // 要るインスタンスの拡張（null = コアの機種）
        std::vector<HandPath> clicks = {};  // シーンへ渡すボタン
    };
    const std::vector<HandPath> touchClicks = {
        {pad::A, "right/input/a"}, {pad::B, "right/input/b"}, {pad::X, "left/input/x"},
        {pad::Y, "left/input/y"}, {pad::Start, "left/input/menu"},
        {pad::Ls, "left/input/thumbstick"}, {pad::Ls, "right/input/thumbstick"}};
    const Profile profiles[] = {
        {"/interaction_profiles/oculus/touch_controller", "thumbstick", "thumbstick/click",
         "squeeze/value", "trigger/value", nullptr, touchClicks},
        {"/interaction_profiles/valve/index_controller", "thumbstick", "thumbstick/click",
         "squeeze/value", "trigger/value", nullptr,
         {{pad::A, "left/input/a"}, {pad::A, "right/input/a"}, {pad::B, "left/input/b"},
          {pad::B, "right/input/b"}, {pad::Ls, "left/input/thumbstick"},
          {pad::Ls, "right/input/thumbstick"}}},
        {"/interaction_profiles/valve/frame_controller_valve", "thumbstick", "thumbstick/click",
         "squeeze/click", "trigger/click", kFrameController,
         {{pad::A, "right/input/a"}, {pad::B, "right/input/b"}, {pad::X, "right/input/x"},
          {pad::Y, "right/input/y"}, {pad::Up, "left/input/dpad_up"}, {pad::Down, "left/input/dpad_down"},
          {pad::Left, "left/input/dpad_left"}, {pad::Right, "left/input/dpad_right"},
          {pad::Start, "left/input/view"}, {pad::Start, "right/input/menu"},
          {pad::Lb, "left/input/bumper"}, {pad::Lb, "right/input/bumper"},
          {pad::Ls, "left/input/thumbstick"}, {pad::Ls, "right/input/thumbstick"}}},
        {"/interaction_profiles/microsoft/motion_controller", "thumbstick", "thumbstick/click",
         "squeeze/click", "trigger/value", nullptr,
         {{pad::Start, "left/input/menu"}, {pad::Start, "right/input/menu"},
          {pad::Ls, "left/input/thumbstick"}, {pad::Ls, "right/input/thumbstick"}}},
        {"/interaction_profiles/htc/vive_controller", "trackpad", "trackpad/click",
         "squeeze/click", "trigger/click", nullptr,
         {{pad::Start, "left/input/menu"}, {pad::Start, "right/input/menu"},
          {pad::Ls, "left/input/trackpad"}, {pad::Ls, "right/input/trackpad"}}},
        // Pico 4（スタンドアロンの Pico の OpenXR ランタイム）。
        {"/interaction_profiles/bytedance/pico4_controller", "thumbstick", "thumbstick/click",
         "squeeze/value", "trigger/value", "XR_BD_controller_interaction", touchClicks},
    };
    auto path = [&](const std::string& text) {
        XrPath out = XR_NULL_PATH;
        xrStringToPath(instance, text.c_str(), &out);
        return out;
    };
    int accepted = 0;
    for (const Profile& p : profiles) {
        if (p.extension && !hasExtension(p.extension)) continue;
        const std::string L = "/user/hand/left/input/";
        const std::string R = "/user/hand/right/input/";
        std::vector<XrActionSuggestedBinding> b = {
            {moveAction, path(L + p.stick)},
            {turnAction, path(R + p.stick)},
            {runAction, path(L + p.run)},
        };
        for (const std::string& side : {L, R}) {
            if (grabAction != XR_NULL_HANDLE) b.push_back({grabAction, path(side + p.squeeze)});
            if (teleportAction != XR_NULL_HANDLE) {
                b.push_back({teleportAction, path(side + p.trigger)});
            }
            if (gripPoseAction != XR_NULL_HANDLE) {
                b.push_back({gripPoseAction, path(side + "grip/pose")});
            }
            if (aimPoseAction != XR_NULL_HANDLE) b.push_back({aimPoseAction, path(side + "aim/pose")});
        }
        // 断られたら後ろから落として提案し直す区切り（移動・掴み・手の姿勢は必ず残す）。
        std::vector<uint32_t> cuts = {uint32_t(b.size())};
        for (const HandPath& c : p.clicks) {
            for (std::size_t i = 0; i < handClicks.size(); ++i) {
                if (kHandClicks[i].button != c.button || handClicks[i] == XR_NULL_HANDLE) continue;
                b.push_back({handClicks[i], path(std::string("/user/hand/") + c.path + "/click")});
            }
        }
        cuts.push_back(uint32_t(b.size()));
        if (triggerValueAction != XR_NULL_HANDLE) {
            for (const auto& side : {L, R}) b.push_back({triggerValueAction, path(side + "trigger/value")});
        }
        cuts.push_back(uint32_t(b.size()));
        XrInteractionProfileSuggestedBinding sb{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
        sb.interactionProfile = path(p.profile);
        auto suggest = [&](uint32_t count) {
            sb.suggestedBindings = b.data();
            sb.countSuggestedBindings = count;
            return xrSuggestInteractionProfileBindings(instance, &sb);
        };
#ifdef CHARON_STEAM_FRAME
        const bool frame = p.extension == kFrameController;
        const bool touch = std::strcmp(p.profile, "/interaction_profiles/oculus/touch_controller") == 0;
        if (frame || touch) {
            for (std::size_t i = 0; i < frameClicks.size(); ++i) {
                const auto& c = kFrameClicks[i];
                const char* part = frame ? c.path : c.touchPath;
                if (!part || !frameClicks[i]) continue;
                const auto click = path(std::string("/user/hand/") + part + "/click");
                if (click != XR_NULL_PATH) b.push_back({frameClicks[i], click});
            }
        }
        cuts.push_back(uint32_t(b.size()));
        if (frame || touch) {
            for (const auto& side : {L, R}) {
                if (triggerTravel) b.push_back({triggerTravel, path(side + "trigger/value")});
                if (squeezeTravel) b.push_back({squeezeTravel, path(side + "squeeze/value")});
            }
        }
        cuts.push_back(uint32_t(b.size()));
#endif
        XrResult r = XR_SUCCESS;
        uint32_t last = 0;
        for (auto cut = cuts.rbegin(); cut != cuts.rend(); ++cut) {
            if (*cut == last) continue;
            last = *cut;
            r = suggest(*cut);
            if (XR_SUCCEEDED(r)) break;
            LOGW("xr", "%u controller inputs refused for %s: %s", *cut, p.profile,
                 xrResultText(instance, r).c_str());
        }
        if (XR_SUCCEEDED(r)) {
            LOGI("xr", "controller buttons: %u suggested for %s", sb.countSuggestedBindings - cuts.front(),
                 p.profile);
        }
        if (XR_SUCCEEDED(r)) {
            ++accepted;
        } else {
            LOGW("xr", "bindings for %s were refused: %s", p.profile,
                 xrResultText(instance, r).c_str());
        }
    }
    XrSessionActionSetsAttachInfo ai{XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO};
    ai.countActionSets = 1;
    ai.actionSets = &actionSet;
    if (XR_FAILED(xrAttachSessionActionSets(session, &ai))) return false;
    // 手の姿勢の空間（左右 × 握り / 指す向き）。
    for (int h = 0; h < 2; ++h) {
        auto makeSpace = [&](XrAction a, XrSpace& out) {
            if (a == XR_NULL_HANDLE) return;
            XrActionSpaceCreateInfo ci{XR_TYPE_ACTION_SPACE_CREATE_INFO};
            ci.action = a;
            ci.subactionPath = hands[h];
            ci.poseInActionSpace.orientation.w = 1.0f;
            if (XR_FAILED(xrCreateActionSpace(session, &ci, &out))) out = XR_NULL_HANDLE;
        };
        makeSpace(gripPoseAction, gripSpaces[std::size_t(h)]);
        makeSpace(aimPoseAction, aimSpaces[std::size_t(h)]);
    }
    LOGI("xr", "controller bindings suggested for %d profiles (hands: %s)", accepted,
         gripSpaces[0] != XR_NULL_HANDLE ? "grab + teleport" : "not available");
    return accepted > 0;
}

void Session::Impl::syncActions() {
    input = {};
    for (auto& hp : handPoses) {
        hp.grab = false;
        hp.teleport = false;
        hp.triggerValue = hp.squeezeValue = 0;
        hp.input = {};
    }
    if (actionSet == XR_NULL_HANDLE || !running) return;
    XrActiveActionSet active{actionSet, XR_NULL_PATH};
    XrActionsSyncInfo si{XR_TYPE_ACTIONS_SYNC_INFO};
    si.countActiveActionSets = 1;
    si.activeActionSets = &active;
    if (XR_FAILED(xrSyncActions(session, &si))) return;

    auto vec2 = [&](XrAction a, XrVector2f& out) {
        XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO};
        gi.action = a;
        XrActionStateVector2f st{XR_TYPE_ACTION_STATE_VECTOR2F};
        if (XR_FAILED(xrGetActionStateVector2f(session, &gi, &st)) || !st.isActive) return false;
        out = st.currentState;
        return true;
    };
    // 遊び（スティックの中立のふらつき）。
    auto dz = [](float v) {
        const float d = 0.15f;
        return std::fabs(v) < d ? 0.0 : double((std::fabs(v) - d) / (1.0f - d)) * (v < 0 ? -1 : 1);
    };
    XrVector2f mv{0, 0}, tn{0, 0};
    const bool hasMove = vec2(moveAction, mv);
    const bool hasTurn = vec2(turnAction, tn);
    XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO};
    gi.action = runAction;
    XrActionStateBoolean rb{XR_TYPE_ACTION_STATE_BOOLEAN};
    const bool hasRun = XR_SUCCEEDED(xrGetActionStateBoolean(session, &gi, &rb)) && rb.isActive;
    input.moveX = hasMove ? dz(mv.x) : 0.0;  // スティック右 = 右
    input.moveZ = hasMove ? dz(mv.y) : 0.0;  // スティック上 = 前
    input.turn = hasTurn ? dz(tn.x) : 0.0;   // スティック右 = 右回り
    input.moveY = hasTurn ? dz(tn.y) : 0.0;  // 右スティック上下 = 上下（fly）
    input.run = hasRun && rb.currentState;
    // 「触っている」= 遊びを超えて倒している・押している（isActive はコントローラが
    // つながっている間ずっと true なので使わない = 窓のキーの入力を 0 で潰さない）。
    input.active = input.moveX != 0.0 || input.moveZ != 0.0 || input.turn != 0.0 ||
                   input.moveY != 0.0 || input.run;

    // 手のボタン（左右の subaction ごと）。
    const XrPath hands[2] = {leftHand, rightHand};
    bool handActive = false;  // 直前に読んだボタンの手がつながっているか
    auto button = [&](XrAction a, XrPath hand) {
        handActive = false;
        if (a == XR_NULL_HANDLE) return false;
        XrActionStateGetInfo bi{XR_TYPE_ACTION_STATE_GET_INFO};
        bi.action = a;
        bi.subactionPath = hand;
        XrActionStateBoolean st{XR_TYPE_ACTION_STATE_BOOLEAN};
        if (XR_FAILED(xrGetActionStateBoolean(session, &bi, &st))) return false;
        handActive = st.isActive;
        return st.isActive && st.currentState;
    };
    for (int h = 0; h < 2; ++h) {
        HandPose& hp = handPoses[std::size_t(h)];
        hp.grab = button(grabAction, hands[h]);
        bool connected = handActive;
        hp.teleport = button(teleportAction, hands[h]);
        connected = connected || handActive;
        // シーンへ渡すぶん。スティックの遊びとトリガーの「押した」は pad::tidy が決める。
        for (std::size_t i = 0; i < handClicks.size(); ++i) {
            if (button(handClicks[i], hands[h])) hp.input.buttons |= 1u << kHandClicks[i].button;
            connected = connected || handActive;
        }
        const XrVector2f& stick = h == 0 ? mv : tn;
        hp.input.axis[pad::Lx] = stick.x;
        hp.input.axis[pad::Ly] = stick.y;
        float pull = 0.0f;
        if (triggerValueAction != XR_NULL_HANDLE) {
            XrActionStateGetInfo ti{XR_TYPE_ACTION_STATE_GET_INFO};
            ti.action = triggerValueAction;
            ti.subactionPath = hands[h];
            XrActionStateFloat ts{XR_TYPE_ACTION_STATE_FLOAT};
            if (XR_SUCCEEDED(xrGetActionStateFloat(session, &ti, &ts)) && ts.isActive) pull = ts.currentState;
        }
        // 押し込みを返さない機種は、押したら 1。
        hp.input.axis[pad::Lt] = hp.teleport && pull <= 0.0f ? 1.0 : double(pull);
        hp.input.axis[pad::Rt] = hp.grab ? 1.0 : 0.0;
        hp.input.connected = connected;
    }
#ifdef CHARON_STEAM_FRAME
    auto travel = [&](XrAction action, int h, const char* part, bool& reported) {
        if (!action) return 0.0f;
        XrActionStateGetInfo info{XR_TYPE_ACTION_STATE_GET_INFO};
        info.action = action;
        info.subactionPath = hands[h];
        XrActionStateFloat state{XR_TYPE_ACTION_STATE_FLOAT};
        if (XR_FAILED(xrGetActionStateFloat(session, &info, &state)) || !state.isActive ||
            !std::isfinite(state.currentState)) return 0.0f;
        const float value = std::clamp(state.currentState, 0.0f, 1.0f);
        if (!reported && value > 0.05f && value < 0.95f) {
            LOGI("xr", "controller analog (%s): %s %.3f", h ? "right" : "left", part, value);
            reported = true;
        }
        return value;
    };
    for (int h = 0; h < 2; ++h) {
        auto& hp = handPoses[std::size_t(h)];
        hp.triggerValue = travel(triggerTravel, h, "trigger", reportedTrigger[h]);
        hp.squeezeValue = travel(squeezeTravel, h, "squeeze", reportedSqueeze[h]);
    }
    for (std::size_t i = 0; i < frameClicks.size(); ++i) {
        input.buttons.*kFrameClicks[i].pressed = button(frameClicks[i], XR_NULL_PATH);
    }
#endif
}

void Session::Impl::locateHands(XrTime time) {
    for (int h = 0; h < 2; ++h) {
        HandPose& hp = handPoses[std::size_t(h)];
        hp.tracked = false;
        hp.aimTracked = false;
        hp.hasVelocity = false;
        if (!running || time == 0) continue;
        const XrSpace grip = gripSpaces[std::size_t(h)];
        if (grip != XR_NULL_HANDLE) {
            XrSpaceVelocity vel{XR_TYPE_SPACE_VELOCITY};
            XrSpaceLocation loc{XR_TYPE_SPACE_LOCATION};
            loc.next = &vel;
            if (XR_SUCCEEDED(xrLocateSpace(grip, space, time, &loc)) &&
                (loc.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) &&
                (loc.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT)) {
                hp.tracked = true;
                hp.gripPos[0] = loc.pose.position.x;
                hp.gripPos[1] = loc.pose.position.y;
                hp.gripPos[2] = loc.pose.position.z;
                hp.gripRot[0] = loc.pose.orientation.x;
                hp.gripRot[1] = loc.pose.orientation.y;
                hp.gripRot[2] = loc.pose.orientation.z;
                hp.gripRot[3] = loc.pose.orientation.w;
                if ((vel.velocityFlags & XR_SPACE_VELOCITY_LINEAR_VALID_BIT) &&
                    (vel.velocityFlags & XR_SPACE_VELOCITY_ANGULAR_VALID_BIT)) {
                    hp.hasVelocity = true;
                    hp.vel[0] = vel.linearVelocity.x;
                    hp.vel[1] = vel.linearVelocity.y;
                    hp.vel[2] = vel.linearVelocity.z;
                    hp.angVel[0] = vel.angularVelocity.x;
                    hp.angVel[1] = vel.angularVelocity.y;
                    hp.angVel[2] = vel.angularVelocity.z;
                }
            }
        }
        const XrSpace aim = aimSpaces[std::size_t(h)];
        if (aim != XR_NULL_HANDLE) {
            XrSpaceLocation loc{XR_TYPE_SPACE_LOCATION};
            if (XR_SUCCEEDED(xrLocateSpace(aim, space, time, &loc)) &&
                (loc.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) &&
                (loc.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT)) {
                hp.aimTracked = true;
                hp.aimPos[0] = loc.pose.position.x;
                hp.aimPos[1] = loc.pose.position.y;
                hp.aimPos[2] = loc.pose.position.z;
                hp.aimRot[0] = loc.pose.orientation.x;
                hp.aimRot[1] = loc.pose.orientation.y;
                hp.aimRot[2] = loc.pose.orientation.z;
                hp.aimRot[3] = loc.pose.orientation.w;
            }
        }
    }
}

void Session::Impl::pollEvents() {
    XrEventDataBuffer ev{XR_TYPE_EVENT_DATA_BUFFER};
    while (xrPollEvent(instance, &ev) == XR_SUCCESS) {
        renderModels.onEvent(ev);
        switch (ev.type) {
            case XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED: {
                const auto& sc = *reinterpret_cast<XrEventDataSessionStateChanged*>(&ev);
                state = sc.state;
                LOGI("xr", "session state: %d", int(state));
                if (state == XR_SESSION_STATE_READY) {
                    XrSessionBeginInfo bi{XR_TYPE_SESSION_BEGIN_INFO};
                    bi.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
                    const XrResult r = xrBeginSession(session, &bi);
                    if (XR_SUCCEEDED(r)) {
                        running = true;
                        LOGI("xr", "session running - put the headset on");
                    } else {
                        LOGE("xr", "xrBeginSession failed: %s", xrResultText(instance, r).c_str());
                    }
                } else if (state == XR_SESSION_STATE_STOPPING) {
                    xrEndSession(session);
                    running = false;
                } else if (state == XR_SESSION_STATE_EXITING ||
                           state == XR_SESSION_STATE_LOSS_PENDING) {
                    running = false;
                    quit = true;
                }
                break;
            }
            case XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING:
                quit = true;
                break;
            default:
                break;
        }
        ev = {XR_TYPE_EVENT_DATA_BUFFER};
    }
}

Session::Frame Session::beginFrame(EyeView out[2], bool& floorLevel) {
    Impl& s = *impl_;
    floorLevel = s.floorLevel;
    s.frameBegun = false;
    if (s.session == XR_NULL_HANDLE) return Frame::Quit;
    s.pollEvents();
    if (s.quit) return Frame::Quit;
    if (!s.running) return Frame::Idle;

    XrFrameWaitInfo wi{XR_TYPE_FRAME_WAIT_INFO};
    XrFrameState fs{XR_TYPE_FRAME_STATE};
    XrResult r = xrWaitFrame(s.session, &wi, &fs);
    if (XR_FAILED(r)) {
        LOGW("xr", "xrWaitFrame failed: %s", xrResultText(s.instance, r).c_str());
        return Frame::Idle;
    }
    XrFrameBeginInfo bi{XR_TYPE_FRAME_BEGIN_INFO};
    r = xrBeginFrame(s.session, &bi);
    if (XR_FAILED(r)) {
        LOGW("xr", "xrBeginFrame failed: %s", xrResultText(s.instance, r).c_str());
        return Frame::Idle;
    }
    s.frameBegun = true;
    s.displayTime = fs.predictedDisplayTime;
    s.syncActions();
    s.locateHands(fs.predictedDisplayTime);  // 目と同じ表示時刻の手
    s.renderModels.update(s.space, fs.predictedDisplayTime, s.handPoses);  // 手の後（握りの姿勢を使う）
    if (!fs.shouldRender) return Frame::Skip;

    XrViewLocateInfo li{XR_TYPE_VIEW_LOCATE_INFO};
    li.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
    li.displayTime = fs.predictedDisplayTime;
    li.space = s.space;
    XrViewState vs{XR_TYPE_VIEW_STATE};
    uint32_t n = 0;
    s.views = {XrView{XR_TYPE_VIEW}, XrView{XR_TYPE_VIEW}};
    r = xrLocateViews(s.session, &li, &vs, 2, &n, s.views.data());
    if (XR_FAILED(r) || n != 2 || !(vs.viewStateFlags & XR_VIEW_STATE_ORIENTATION_VALID_BIT)) {
        return Frame::Skip;  // 頭の向きが分からない（トラッキングを失った）
    }
    for (int i = 0; i < 2; ++i) {
        const XrView& v = s.views[std::size_t(i)];
        EyeView& e = out[i];
        e.pos[0] = v.pose.position.x;
        e.pos[1] = v.pose.position.y;
        e.pos[2] = v.pose.position.z;
        e.rot[0] = v.pose.orientation.x;
        e.rot[1] = v.pose.orientation.y;
        e.rot[2] = v.pose.orientation.z;
        e.rot[3] = v.pose.orientation.w;
        e.angleLeft = v.fov.angleLeft;
        e.angleRight = v.fov.angleRight;
        e.angleUp = v.fov.angleUp;
        e.angleDown = v.fov.angleDown;
    }
    return Frame::Render;
}

void Session::endFrame(bool rendered) {
    Impl& s = *impl_;
    if (!s.frameBegun) return;
    s.frameBegun = false;
    std::array<XrCompositionLayerProjectionView, 2> pv{};
    XrCompositionLayerProjection layer{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
    const XrCompositionLayerBaseHeader* layers[1] = {
        reinterpret_cast<const XrCompositionLayerBaseHeader*>(&layer)};
    if (rendered) {
        for (int i = 0; i < 2; ++i) {
            pv[std::size_t(i)] = {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW};
            pv[std::size_t(i)].pose = s.views[std::size_t(i)].pose;
            pv[std::size_t(i)].fov = s.views[std::size_t(i)].fov;
            pv[std::size_t(i)].subImage.swapchain = s.eyes[std::size_t(i)].swapchain;
            pv[std::size_t(i)].subImage.imageRect.offset = {0, 0};
            pv[std::size_t(i)].subImage.imageRect.extent = {s.eyeW, s.eyeH};
            pv[std::size_t(i)].subImage.imageArrayIndex = 0;
        }
        layer.space = s.space;
        layer.viewCount = 2;
        layer.views = pv.data();
    }
    XrFrameEndInfo ei{XR_TYPE_FRAME_END_INFO};
    ei.displayTime = s.displayTime;
    ei.environmentBlendMode = s.blendMode;
    ei.layerCount = rendered ? 1 : 0;
    ei.layers = rendered ? layers : nullptr;
    const XrResult r = xrEndFrame(s.session, &ei);
    if (XR_FAILED(r)) {
        LOGW("xr", "xrEndFrame failed: %s", xrResultText(s.instance, r).c_str());
    }
}

ControllerInput Session::controllers() const { return impl_->input; }

void Session::hands(HandPose out[2]) const {
    out[0] = impl_->handPoses[0];
    out[1] = impl_->handPoses[1];
}

void Session::controllerModels(ControllerModel out[2]) const {
    impl_->renderModels.models(out);
}

void Session::releaseEyes() {
    Impl& s = *impl_;
    s.destroySwapchains();
    // セッションもここで閉じる（Vulkan のデバイスがまだ生きているうちに。ランタイムは
    // セッションを壊すときにデバイスの上の自分の資源を片付けるため）。インスタンスは
    // shutdown（Engine を壊した後）まで残す。
    s.endSessionHandles();
}

void Session::Impl::endSessionHandles() {
    if (session == XR_NULL_HANDLE) return;
    renderModels.endSession();  // モデルと空間はセッションの子
    if (running) {
        xrEndSession(session);
        running = false;
    }
    for (auto* list : {&gripSpaces, &aimSpaces}) {
        for (XrSpace& sp : *list) {
            if (sp != XR_NULL_HANDLE) xrDestroySpace(sp);
            sp = XR_NULL_HANDLE;
        }
    }
    if (space != XR_NULL_HANDLE) {
        xrDestroySpace(space);
        space = XR_NULL_HANDLE;
    }
    xrDestroySession(session);  // アクションスペースなどの子も一緒に消える
    session = XR_NULL_HANDLE;
}

void Session::Impl::destroySwapchains() {
    const VkDevice device = platform ? platform->getDevice() : VK_NULL_HANDLE;
    for (auto& e : eyes) {
        if (e.swapchain != XR_NULL_HANDLE) {
            xrDestroySwapchain(e.swapchain);
            e.swapchain = XR_NULL_HANDLE;
        }
        if (device != VK_NULL_HANDLE) {
            if (e.depth != VK_NULL_HANDLE) vkDestroyImage(device, e.depth, nullptr);
            if (e.depthMemory != VK_NULL_HANDLE) vkFreeMemory(device, e.depthMemory, nullptr);
        }
        e.depth = VK_NULL_HANDLE;
        e.depthMemory = VK_NULL_HANDLE;
        e.images.clear();
    }
}

void Session::shutdown() {
    Impl& s = *impl_;
    if (s.instance == XR_NULL_HANDLE) return;
    // ここに来るのは Engine（= Vulkan のデバイス）を壊した後なので、Vulkan には触らない
    // （深度の画像は releaseEyes が先に返している）。OpenXR のハンドルだけを返す。
    if (s.session != XR_NULL_HANDLE) {
        for (auto& e : s.eyes) {
            if (e.swapchain != XR_NULL_HANDLE) xrDestroySwapchain(e.swapchain);
            e.swapchain = XR_NULL_HANDLE;
        }
        s.endSessionHandles();
    }
    xrDestroyInstance(s.instance);  // アクションセットも一緒に消える
    s.instance = XR_NULL_HANDLE;
}

}  // namespace wizengine::openxr

#endif  // WIZ_HAVE_OPENXR
