#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <chrono>
#include <string>
#include <vector>

#include "AntiAfk.hpp"
#include "../accounts/AccountLauncher.hpp"
#include "../detection/AccountAutomationGate.hpp"
#include "RobloxInputCoordinator.hpp"

namespace {

constexpr int kMinStepDelaySeconds = 1;
constexpr int kMaxStepDelaySeconds = 60;
constexpr int kMinRoundIntervalSeconds = 60;
constexpr int kMaxRoundIntervalSeconds = 86400;

bool isRobloxProcess(DWORD processId) {
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, processId);
    if (!process) return false;

    wchar_t path[MAX_PATH]{};
    DWORD pathLength = static_cast<DWORD>(std::size(path));
    const bool readPath = QueryFullProcessImageNameW(process, 0, path, &pathLength);
    CloseHandle(process);
    if (!readPath) return false;

    std::wstring executable(path, pathLength);
    const size_t slash = executable.find_last_of(L"\\/");
    if (slash != std::wstring::npos) executable.erase(0, slash + 1);
    return executable == L"RobloxPlayerBeta.exe";
}

BOOL CALLBACK collectRobloxWindow(HWND window, LPARAM parameter) {
    if (!IsWindowVisible(window) || !IsWindowEnabled(window)) return TRUE;
    DWORD processId = 0;
    GetWindowThreadProcessId(window, &processId);
    if (processId == 0 || !isRobloxProcess(processId)) return TRUE;
    auto* windows = reinterpret_cast<std::vector<HWND>*>(parameter);
    windows->push_back(window);
    return TRUE;
}

std::vector<HWND> robloxWindows() {
    std::vector<HWND> windows;
    EnumWindows(collectRobloxWindow, reinterpret_cast<LPARAM>(&windows));
    std::sort(windows.begin(), windows.end(),
              [](HWND left, HWND right) {
                  DWORD leftId = 0;
                  DWORD rightId = 0;
                  GetWindowThreadProcessId(left, &leftId);
                  GetWindowThreadProcessId(right, &rightId);
                  return leftId < rightId;
              });
    windows.erase(std::unique(windows.begin(), windows.end()), windows.end());
    return windows;
}

unsigned short keyForAction(const std::string& action) {
    if (action == "Space") return VK_SPACE;
    return VK_F15;
}

}  // namespace

AntiAfk::~AntiAfk() {
    stop();
}

bool AntiAfk::start(const AntiAfkSettings& input) {
    AntiAfkSettings settings = input;
    settings.stepDelaySeconds =
        std::clamp(settings.stepDelaySeconds, kMinStepDelaySeconds,
                   kMaxStepDelaySeconds);
    settings.roundIntervalSeconds =
        std::clamp(settings.roundIntervalSeconds, kMinRoundIntervalSeconds,
                   kMaxRoundIntervalSeconds);
    if (settings.action != "F15" && settings.action != "Space") {
        settings.action = "F15";
    }

    if (running_.load()) return false;
    if (worker_.joinable()) worker_.join();
    std::lock_guard<std::mutex> lock(mutex_);
    stopRequested_ = false;
    running_.store(true);
    worker_ = std::thread(&AntiAfk::run, this, settings);
    return true;
}

void AntiAfk::requestStop() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopRequested_ = true;
    }
    robloxInputCoordinator().cancelForOwner(ownerId());
    wakeup_.notify_all();
}

void AntiAfk::stop() {
    requestStop();
    if (worker_.joinable()) worker_.join();
    running_.store(false);
}

void AntiAfk::run(AntiAfkSettings settings) {
    debug(settings, "worker started; action=" + settings.action +
                       ", stepDelaySeconds=" +
                       std::to_string(settings.stepDelaySeconds) +
                       ", roundIntervalSeconds=" +
                       std::to_string(settings.roundIntervalSeconds));
    for (;;) {
        sendToRobloxClients(settings);
        debug(settings, "round complete; waiting " +
                           std::to_string(settings.roundIntervalSeconds) +
                           " seconds");
        if (waitFor(std::chrono::seconds(settings.roundIntervalSeconds))) break;
    }
    debug(settings, "worker stopped");
    running_.store(false);
}

bool AntiAfk::robloxWindowIsForeground() {
    HWND foreground = GetForegroundWindow();
    if (!foreground) return false;
    DWORD processId = 0;
    GetWindowThreadProcessId(foreground, &processId);
    return processId != 0 && isRobloxProcess(processId);
}

bool AntiAfk::sendKey(
    unsigned short virtualKey,
    const std::function<bool()>& canSendInput) {
    if (canSendInput && !canSendInput()) return false;

    INPUT down{};
    down.type = INPUT_KEYBOARD;
    const UINT scanCode = MapVirtualKeyW(virtualKey, MAPVK_VK_TO_VSC);
    if (scanCode != 0) {
        down.ki.wScan = static_cast<WORD>(scanCode);
        down.ki.dwFlags = KEYEVENTF_SCANCODE;
    } else {
        down.ki.wVk = virtualKey;
    }
    if (SendInput(1, &down, sizeof(INPUT)) != 1) return false;

    // Roblox can miss an injected tap that is pressed and released in the
    // same SendInput batch, especially when the client was just restored.
    // Poll so a title Play click does not wait out the whole hold.
    for (int slept = 0; slept < 120;) {
        if (canSendInput && !canSendInput()) {
            INPUT up{};
            up.type = INPUT_KEYBOARD;
            up.ki = down.ki;
            up.ki.dwFlags |= KEYEVENTF_KEYUP;
            SendInput(1, &up, sizeof(INPUT));
            return false;
        }
        const int slice = 120 - slept < 16 ? 120 - slept : 16;
        Sleep(static_cast<DWORD>(slice));
        slept += slice;
    }

    INPUT up{};
    up.type = INPUT_KEYBOARD;
    if (scanCode != 0) {
        up.ki.wScan = static_cast<WORD>(scanCode);
        up.ki.dwFlags = KEYEVENTF_SCANCODE | KEYEVENTF_KEYUP;
    } else {
        up.ki.wVk = virtualKey;
        up.ki.dwFlags = KEYEVENTF_KEYUP;
    }
    if (canSendInput && !canSendInput()) {
        // Release a key that was already pressed, but do not emit another
        // action after the target loses focus or the task is cancelled.
        SendInput(1, &up, sizeof(INPUT));
        return false;
    }
    return SendInput(1, &up, sizeof(INPUT)) == 1;
}

bool AntiAfk::waitFor(std::chrono::seconds duration) {
    std::unique_lock<std::mutex> lock(mutex_);
    return wakeup_.wait_for(lock, duration,
                            [this] { return stopRequested_; });
}

void AntiAfk::sendToRobloxClients(const AntiAfkSettings& settings) {
    const unsigned short virtualKey = keyForAction(settings.action);
    const auto stopping = [this] {
        std::lock_guard<std::mutex> lock(mutex_);
        return stopRequested_;
    };
    if (settings.action == "F15") {
        const HWND foreground = GetForegroundWindow();
        if (!robloxWindowIsForeground() || !foreground) {
            debug(settings, "skipped F15; Roblox is not foreground");
            return;
        }
        DWORD processId = 0;
        GetWindowThreadProcessId(foreground, &processId);
        const auto birth = AccountLauncher::robloxProcessCreationFileTime(processId);
        if (account_automation::gate().isBlocked(processId, birth)) {
            debug(settings, "防誤報已暫停此帳戶，略過防掛機操作。");
            return;
        }
        InputTask task;
        task.kind = InputTaskKind::AntiAfkF15;
        task.processId = processId;
        task.processCreationFileTime = birth;
        task.window = foreground;
        task.requireForeground = true;
        task.ownerId = ownerId();
        task.externalCancel = stopping;
        task.action = [virtualKey](const InputTaskContext& context) {
            const auto canSendInput = [&context] {
                return context.canInput();
            };
            return sendKey(virtualKey, canSendInput);
        };
        debug(settings,
              robloxInputCoordinator().run(std::move(task))
                  ? "F15 sent to foreground Roblox window"
                  : "F15 task cancelled or SendInput failed");
        return;
    }

    const std::vector<HWND> windows = robloxWindows();
    debug(settings, "found " + std::to_string(windows.size()) +
                       " visible Roblox windows");
    size_t actionIndex = 0;
    for (HWND window : windows) {
        if (stopping()) return;
        if (!IsWindow(window)) continue;
        ++actionIndex;
        InputTask task;
        task.kind = InputTaskKind::AntiAfkSpace;
        task.processId = 0;
        GetWindowThreadProcessId(window, &task.processId);
        task.processCreationFileTime =
            AccountLauncher::robloxProcessCreationFileTime(task.processId);
        if (account_automation::gate().isBlocked(
                task.processId, task.processCreationFileTime)) {
            debug(settings, "防誤報已暫停此帳戶，略過防掛機操作。");
            continue;
        }
        task.window = window;
        task.requireForeground = false;
        task.ownerId = ownerId();
        task.externalCancel = stopping;
        task.action = [window, virtualKey](
                          const InputTaskContext& context) {
            if (context.cancelled()) {
                return false;
            }
            // Wait for the shared input turn before restoring a minimized
            // window. Restoring while queued can steal focus from an active
            // Start/Claim/item action. Restore the foreground from this turn,
            // not an outdated window captured at the start of the round.
            const HWND original = GetForegroundWindow();
            if (!RobloxInputCoordinator::focusWindow(window)) return false;
            if (!context.canInput()) {
                if (GetForegroundWindow() == window && original &&
                    IsWindow(original)) {
                    SetForegroundWindow(original);
                }
                return false;
            }
            const auto canSendInput = [&context] {
                return context.canInput();
            };
            const bool sent = sendKey(virtualKey, canSendInput);
            if (GetForegroundWindow() == window && original &&
                IsWindow(original)) {
                SetForegroundWindow(original);
            }
            return sent;
        };
        const bool sent = robloxInputCoordinator().run(std::move(task));
        debug(settings,
              sent ? "sent Space to account " + std::to_string(actionIndex)
                   : "Space task cancelled or SendInput failed for account " +
                         std::to_string(actionIndex));
        if (waitFor(std::chrono::seconds(settings.stepDelaySeconds))) break;
    }
}

std::uint64_t AntiAfk::ownerId() const {
    return static_cast<std::uint64_t>(
        reinterpret_cast<std::uintptr_t>(this));
}

void AntiAfk::debug(const AntiAfkSettings& settings,
                    const std::string& message) {
    if (settings.onDebug) settings.onDebug(message);
}
