#include "app/FileDialog.h"

#include <chrono>
#include <exception>
#include <utility>

#include "core/Log.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shobjidl.h>
#include <wrl/client.h>

namespace {

using Microsoft::WRL::ComPtr;

std::wstring widen(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
    std::wstring w(std::size_t(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), n);
    return w;
}

std::string narrow(const wchar_t* w) {
    const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return {};
    std::string s(std::size_t(n - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
    return s;
}

// 選んだフォルダを OS に覚えさせる鍵（このダイアログ専用）。
constexpr GUID kDialogId = {0x5e0c3f5a, 0x8a4b, 0x4a57, {0x9d, 0x1e, 0x21, 0x7b, 0x60, 0x4c, 0xe2, 0x93}};
constexpr DWORD kChoiceGroup = 100;
constexpr DWORD kChoiceBox = 101;

// 1 回開く。true = 選んだ（path と choice）、false = 取り消し・開けない。
bool showOnce(HWND owner, const FileDialog::Options& o, std::string& path, std::size_t& choice) {
    ComPtr<IFileOpenDialog> dlg;
    HRESULT hr = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(&dlg));
    if (FAILED(hr)) {
        LOGW("app", "file dialog: cannot create it (0x%08lx)", static_cast<unsigned long>(hr));
        return false;
    }
    dlg->SetClientGuid(kDialogId);
    DWORD flags = 0;
    dlg->GetOptions(&flags);
    // NOCHANGEDIR: カレントディレクトリを変えない（assets/ は相対パスで読む）。
    dlg->SetOptions(flags | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST | FOS_PATHMUSTEXIST |
                    FOS_NOCHANGEDIR);
    dlg->SetTitle(widen(o.title).c_str());
    const std::wstring label = widen(o.filterLabel), pattern = widen(o.filterPattern);
    const COMDLG_FILTERSPEC spec[] = {{label.c_str(), pattern.c_str()}};
    if (!pattern.empty()) dlg->SetFileTypes(1, spec);
    if (!o.folder.empty()) {
        wchar_t full[MAX_PATH * 4] = {};
        const DWORD n = GetFullPathNameW(widen(o.folder).c_str(), DWORD(std::size(full)), full, nullptr);
        ComPtr<IShellItem> item;
        if (n > 0 && n < std::size(full) &&
            SUCCEEDED(SHCreateItemFromParsingName(full, nullptr, IID_PPV_ARGS(&item)))) {
            dlg->SetDefaultFolder(item.Get());
        }
    }
    ComPtr<IFileDialogCustomize> custom;
    if (o.choices.size() > 1 && SUCCEEDED(dlg.As(&custom))) {
        custom->StartVisualGroup(kChoiceGroup, widen(o.choiceLabel).c_str());
        custom->AddComboBox(kChoiceBox);
        for (std::size_t i = 0; i < o.choices.size(); ++i) {
            custom->AddControlItem(kChoiceBox, DWORD(i), widen(o.choices[i]).c_str());
        }
        custom->SetSelectedControlItem(kChoiceBox, DWORD(choice));
        custom->EndVisualGroup();
    }
    hr = dlg->Show(owner);
    if (FAILED(hr)) {
        if (hr != HRESULT_FROM_WIN32(ERROR_CANCELLED)) {
            LOGW("app", "file dialog failed (0x%08lx)", static_cast<unsigned long>(hr));
        }
        return false;
    }
    if (custom) {
        DWORD id = 0;
        if (SUCCEEDED(custom->GetSelectedControlItem(kChoiceBox, &id))) choice = id;
    }
    ComPtr<IShellItem> item;
    PWSTR name = nullptr;
    if (FAILED(dlg->GetResult(&item)) || FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &name))) {
        return false;
    }
    path = narrow(name);
    CoTaskMemFree(name);
    return !path.empty();
}

// 全画面の映像の窓の上に出すための、見えない最前面の親（ダイアログは親の上に出る）。
// 今の前面の窓があるモニターの中央に置く。
HWND makeOwner(HWND front) {
    MONITORINFO mi{};
    mi.cbSize = sizeof mi;
    GetMonitorInfoW(MonitorFromWindow(front, MONITOR_DEFAULTTOPRIMARY), &mi);
    const int x = (mi.rcWork.left + mi.rcWork.right) / 2;
    const int y = (mi.rcWork.top + mi.rcWork.bottom) / 2;
    HWND h = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, L"STATIC", L"", WS_POPUP, x, y, 0, 0,
                             nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (h) {
        ShowWindow(h, SW_SHOW);
        SetForegroundWindow(h);
    }
    return h;
}

BOOL CALLBACK closeWindow(HWND h, LPARAM) {
    if (IsWindowVisible(h)) PostMessageW(h, WM_CLOSE, 0, 0);
    return TRUE;
}

}  // namespace

FileDialog::~FileDialog() {
    abort_.store(true);
    // ダイアログ（と理由の窓）は自分のスレッドのメッセージで動いているので、閉じる頼みを
    // 送り続けて終わりを待つ。
    while (busy_.load()) {
        if (const unsigned long id = threadId_.load()) EnumThreadWindows(id, closeWindow, 0);
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
    }
    if (thread_.joinable()) thread_.join();
}

bool FileDialog::open(Options options, PickedFn onPicked) {
    if (abort_.load() || busy_.exchange(true)) return false;
    if (thread_.joinable()) thread_.join();  // 前の回（もう終わっている）
    threadId_.store(0);
    thread_ = std::thread([this, o = std::move(options), picked = std::move(onPicked)] {
        wizengine::logging::setThreadName("dialog");
        threadId_.store(GetCurrentThreadId());
        const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        const HWND front = GetForegroundWindow();
        const HWND owner = makeOwner(front);
        std::size_t choice = 0;
        std::string path;
        while (!abort_.load() && showOnce(owner, o, path, choice)) {
            std::string why;
            try {
                why = picked(path, choice);
            } catch (const std::exception& e) {
                LOGW("app", "file dialog: %s", e.what());
                why = "読み込みの途中で失敗しました";
            }
            if (why.empty() || abort_.load()) break;
            MessageBoxW(owner, widen(path + "\n\n" + why).c_str(), widen(o.title).c_str(),
                        MB_OK | MB_ICONWARNING | MB_SETFOREGROUND);
        }
        // 元の窓（映像）へフォーカスを返す = そのままキーで操作を続けられる。
        if (front && IsWindow(front) && !abort_.load()) SetForegroundWindow(front);
        if (owner) DestroyWindow(owner);
        if (SUCCEEDED(com)) CoUninitialize();
        busy_.store(false);
    });
    return true;
}

#else

FileDialog::~FileDialog() = default;

bool FileDialog::open(Options, PickedFn) {
    LOGW("app", "no file dialog on this system - choose the file in the control panel (browser)");
    return false;
}

#endif
