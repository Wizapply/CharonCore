#include "app/EventCommands.h"

#include "core/Log.h"
#include "scene/Scene.h"

#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <functional>
#include <mutex>
#include <thread>
#include <utility>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace wizengine {
namespace {
#ifdef _WIN32
// Windows の引数の規則。引用符の前と閉じ引用符の直前だけ、\ を二重にする。
std::wstring quotedArg(const std::wstring& arg) {
    std::wstring out = L"\"";
    std::size_t slashes = 0;
    for (wchar_t c : arg) {
        if (c == L'\\') {
            ++slashes;
            continue;
        }
        out.append(c == L'"' ? 2 * slashes + 1 : slashes, L'\\');
        slashes = 0;
        out += c;
    }
    out.append(2 * slashes, L'\\');
    return out + L'"';
}

// 子を停止状態で作り、ジョブに所属してから実行する。親が異常終了したときも子を残さない。
struct Child {
    HANDLE job = nullptr;
    HANDLE process = nullptr;
    ~Child() { stop(); }

    void stop() {
        if (job) CloseHandle(job);
        if (process) {
            WaitForSingleObject(process, INFINITE);
            CloseHandle(process);
        }
        job = process = nullptr;
    }

    DWORD start(const std::vector<std::string>& args, const std::function<bool()>& cancelled) {
        const auto exe = std::filesystem::u8path(args.front());
        if (!exe.is_absolute() || _wcsicmp(exe.extension().c_str(), L".exe") != 0)
            return ERROR_BAD_PATHNAME;
        std::wstring line;
        for (const auto& arg : args) {
            if (!line.empty()) line += L' ';
            line += quotedArg(std::filesystem::u8path(arg).wstring());
        }
        job = CreateJobObjectW(nullptr, nullptr);
        if (!job) return GetLastError();
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits)))
            return GetLastError();
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(exe.c_str(), line.data(), nullptr, nullptr, FALSE,
                            CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, nullptr, &si, &pi))
            return GetLastError();
        process = pi.hProcess;
        DWORD error = ERROR_SUCCESS;
        // CreateProcess 中に停止やシーン切り替えが来たら、旧シーンのコードを走らせない。
        if (cancelled()) error = ERROR_CANCELLED;
        else if (!AssignProcessToJobObject(job, process) || ResumeThread(pi.hThread) == DWORD(-1))
            error = GetLastError();
        if (error) TerminateProcess(process, 1);
        CloseHandle(pi.hThread);
        return error;
    }
};

class CommandRunner final : public SceneComponent {
    using Clock = std::chrono::steady_clock;
    const EventCommands commands_;
    const std::string shmName_;
    std::mutex mutex_;
    std::condition_variable wake_;
    // 物理スレッドは最新の依頼を 1 件だけ渡す。設定表は不変でワーカーの終了まで生きる。
    using Command = EventCommands::mapped_type::value_type;
    const Command* pending_ = nullptr;
    bool reset_ = false;
    bool quitting_ = false;
    Clock::time_point nextWarning_{};
    std::thread worker_;

public:
    CommandRunner(const EventCommands& commands, const std::string& shmName)
        : commands_(commands), shmName_(shmName), worker_([this] { run(); }) {}

    ~CommandRunner() override {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            quitting_ = true;
        }
        wake_.notify_one();
        worker_.join();
    }

    void onEventReset() override {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            pending_ = nullptr;
            reset_ = true;
        }
        wake_.notify_one();
    }

    void onEventCommand(Scene& scene, const std::string& name) override {
        const auto table = commands_.find(scene.editor().sceneFile());
        if (table != commands_.end()) {
            const auto cmd = table->second.find(name);
            if (cmd != table->second.end()) {
                std::lock_guard<std::mutex> lock(mutex_);
                pending_ = &*cmd;
                wake_.notify_one();
                return;
            }
        }
        if (Clock::now() >= nextWarning_) {
            LOGW("command", "'%s' is not registered for this scene", name.c_str());
            nextWarning_ = Clock::now() + std::chrono::seconds(1);
        }
    }

private:
    void run() {
        logging::setThreadName("command");
        Child child;
        const Command* active = nullptr;
        auto nextStart = Clock::now();
        for (;;) {
            std::unique_lock<std::mutex> lock(mutex_);
            // 毎ステップ発火する配線でも起動は最大 2 回/秒。取り消しは待たせない。
            const auto ready = [&] { return quitting_ || reset_ || pending_; };
            if (active) wake_.wait_for(lock, std::chrono::milliseconds(50), ready);
            else wake_.wait(lock, ready);
            if (pending_ && !reset_ && pending_ == active &&
                WaitForSingleObject(child.process, 0) == WAIT_TIMEOUT) {
                pending_ = nullptr;  // 実行中の同じコマンドを重ねない
                continue;
            }
            if (pending_ && Clock::now() < nextStart) {
                wake_.wait_until(lock, nextStart, [&] { return quitting_ || reset_; });
            }
            if (quitting_) return;
            const bool cancel = reset_;
            reset_ = false;
            const auto* cmd = Clock::now() >= nextStart ? std::exchange(pending_, nullptr) : nullptr;
            lock.unlock();

            if (active && WaitForSingleObject(child.process, 0) == WAIT_OBJECT_0) {
                DWORD code = 0;
                GetExitCodeProcess(child.process, &code);
                LOGI("command", "'%s' exited with code %lu", active->first.c_str(), code);
                child.stop();
                active = nullptr;
            }
            if (active && (cancel || (cmd && cmd != active))) {
                child.stop();
                LOGI("command", "'%s' stopped", active->first.c_str());
                active = nullptr;
            }
            if (!cmd || cmd == active) continue;
            nextStart = Clock::now() + std::chrono::milliseconds(500);
            auto args = cmd->second;
            bool missing = false;
            for (std::size_t i = 1; i < args.size(); ++i) {
                if (args[i] != "{shm}") continue;
                missing = shmName_.empty();
                args[i] = shmName_;
            }
            if (missing) {
                LOGW("command", "'%s' requires shared memory - skipped", cmd->first.c_str());
                continue;
            }
            const DWORD error = child.start(args, [&] {
                std::lock_guard<std::mutex> guard(mutex_);
                return quitting_ || reset_ || (pending_ && pending_ != cmd);
            });
            if (error) {
                child.stop();
                if (error != ERROR_CANCELLED)
                    LOGW("command", "could not start '%s' (Windows error %lu)", cmd->first.c_str(), error);
                continue;
            }
            active = cmd;
            LOGI("command", "started '%s' (pid %lu)", cmd->first.c_str(), GetProcessId(child.process));
        }
    }
};
#endif
}  // namespace

void installEventCommands(Scene& scene, const EventCommands& commands, const std::string& shmName) {
    if (commands.empty()) return;
#ifdef _WIN32
    scene.addComponent(std::make_unique<CommandRunner>(commands, shmName));
#else
    (void)scene;
    (void)shmName;
    LOGW("command", "eventCommands requires Windows - disabled");
#endif
}

std::vector<std::string> eventCommandNames(const EventCommands& commands, const std::string& scene) {
    std::vector<std::string> names;
    const auto table = commands.find(scene);
    if (table != commands.end()) {
        for (const auto& cmd : table->second) names.push_back(cmd.first);
    }
    return names;
}
}  // namespace wizengine
