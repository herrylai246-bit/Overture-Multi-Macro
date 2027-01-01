#define NOMINMAX

#include "RobloxInputCoordinator.hpp"

#include "InputTurn.hpp"
#include "../detection/AccountAutomationGate.hpp"

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <string>

namespace {

std::int64_t processCreationFileTime(DWORD processId) {
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE,
                                 processId);
    if (!process) return 0;

    FILETIME created{};
    FILETIME exited{};
    FILETIME kernel{};
    FILETIME user{};
    const bool read =
        GetProcessTimes(process, &created, &exited, &kernel, &user) != FALSE;
    CloseHandle(process);
    if (!read) return 0;

    ULARGE_INTEGER value{};
    value.LowPart = created.dwLowDateTime;
    value.HighPart = created.dwHighDateTime;
    return static_cast<std::int64_t>(value.QuadPart);
}

bool protectionBlocked(const InputTask& task) {
    const auto birth = task.processCreationFileTime != 0
        ? task.processCreationFileTime : processCreationFileTime(task.processId);
    if (task.processId != 0 && birth <= 0) return true;
    return account_automation::gate().isBlocked(task.processId, birth);
}

bool isRobloxProcess(DWORD processId) {
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE,
                                 processId);
    if (!process) return false;

    wchar_t path[MAX_PATH]{};
    DWORD pathLength = ARRAYSIZE(path);
    const bool readPath =
        QueryFullProcessImageNameW(process, 0, path, &pathLength) != FALSE;
    CloseHandle(process);
    if (!readPath) return false;

    std::wstring executable(path, pathLength);
    const size_t slash = executable.find_last_of(L"\\/");
    if (slash != std::wstring::npos) executable.erase(0, slash + 1);
    return _wcsicmp(executable.c_str(), L"RobloxPlayerBeta.exe") == 0;
}

bool windowBelongsToProcess(HWND window, DWORD processId) {
    if (!window || !IsWindow(window)) return false;
    DWORD owner = 0;
    GetWindowThreadProcessId(window, &owner);
    return owner == processId;
}

InputOwner ownerFor(InputTaskKind kind) {
    switch (kind) {
        case InputTaskKind::AutoRejoinPlay:
            return InputOwner::Rejoin;
        case InputTaskKind::CaptureFallback:
            return InputOwner::Capture;
        case InputTaskKind::ManualActivation:
            return InputOwner::Manual;
        case InputTaskKind::AntiAfkSpace:
        case InputTaskKind::AntiAfkF15:
            return InputOwner::AntiAfk;
        case InputTaskKind::AutoItem:
            return InputOwner::AutoItems;
    }
    const InputTaskKind unhandled = kind;
    (void)unhandled;
    return InputOwner::Manual;
}

}  // namespace

RobloxInputCoordinator::RobloxInputCoordinator() {
    // Construct the shared gate before the process-wide coordinator so the
    // coordinator joins its worker before the gate is destroyed at exit.
    (void)account_automation::gate();
    worker_ = std::thread(&RobloxInputCoordinator::workerLoop, this);
}

RobloxInputCoordinator::~RobloxInputCoordinator() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true;
        for (auto& entry : states_) entry.second->cancelled = true;
    }
    condition_.notify_all();
    if (worker_.joinable()) worker_.join();
}

bool RobloxInputCoordinator::TaskPriority::operator()(
    const std::shared_ptr<TaskState>& left,
    const std::shared_ptr<TaskState>& right) const {
    const int leftPriority = RobloxInputCoordinator::priority(left->task.kind);
    const int rightPriority =
        RobloxInputCoordinator::priority(right->task.kind);
    if (leftPriority != rightPriority) return leftPriority > rightPriority;
    return left->sequence > right->sequence;
}

int RobloxInputCoordinator::priority(InputTaskKind kind) {
    return inputOwnerRank(ownerFor(kind));
}

bool RobloxInputCoordinator::urgentWorkWaiting(const TaskState& self) {
    std::lock_guard<std::mutex> lock(mutex_);
    const int selfRank = priority(self.task.kind);
    for (const auto& entry : states_) {
        const TaskState& other = *entry.second;
        if (other.id == self.id || other.cancelled.load()) continue;
        if (priority(other.task.kind) < selfRank) return true;
    }
    return false;
}

bool RobloxInputCoordinator::validateProcess(
    DWORD processId, std::int64_t expectedCreationFileTime) {
    if (processId == 0 || !isRobloxProcess(processId)) return false;
    if (expectedCreationFileTime == 0) return true;
    return processCreationFileTime(processId) == expectedCreationFileTime;
}

bool RobloxInputCoordinator::validateTask(const InputTask& task,
                                          bool requireForeground) {
    if (task.externalCancel && task.externalCancel()) return false;
    if (protectionBlocked(task)) return false;
    if (task.processId != 0 &&
        !validateProcess(task.processId, task.processCreationFileTime)) {
        return false;
    }
    if (task.window) {
        if (!windowBelongsToProcess(task.window, task.processId)) {
            return false;
        }
        if (task.requireVisibleWindow &&
            (!IsWindowVisible(task.window) || !IsWindowEnabled(task.window))) {
            return false;
        }
        if (requireForeground && GetForegroundWindow() != task.window) {
            return false;
        }
    } else if (task.processId == 0) {
        return false;
    }
    if (task.expectedUi && !task.expectedUi()) return false;
    return true;
}

InputTaskId RobloxInputCoordinator::submit(InputTask task) {
    if (!task.action) return 0;

    auto state = std::make_shared<TaskState>();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_) return 0;
        state->id = nextId_++;
        state->sequence = nextSequence_++;
        state->task = std::move(task);
        states_.emplace(state->id, state);
        queue_.push(state);
        if (active_ &&
            priority(state->task.kind) < priority(active_->task.kind)) {
            active_->preempted.store(true);
        }
    }
    condition_.notify_all();
    return state->id;
}

bool RobloxInputCoordinator::run(InputTask task) {
    auto result = std::make_shared<std::promise<bool>>();
    std::future<bool> completed = result->get_future();
    const auto previousCompletion = task.onComplete;
    task.onComplete = [result, previousCompletion](bool success) {
        if (previousCompletion) previousCompletion(success);
        result->set_value(success);
    };
    if (submit(std::move(task)) == 0) return false;
    return completed.get();
}

void RobloxInputCoordinator::cancel(InputTaskId id) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = states_.find(id);
    if (found != states_.end()) found->second->cancelled = true;
    condition_.notify_all();
}

void RobloxInputCoordinator::cancelForProcess(DWORD processId) {
    if (processId == 0) return;
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& entry : states_) {
        if (entry.second->task.processId == processId) {
            entry.second->cancelled = true;
        }
    }
    condition_.notify_all();
}

void RobloxInputCoordinator::cancelForOwner(std::uint64_t ownerId) {
    if (ownerId == 0) return;
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& entry : states_) {
        if (entry.second->task.ownerId == ownerId) {
            entry.second->cancelled = true;
        }
    }
    condition_.notify_all();
}

void RobloxInputCoordinator::cancelAll() {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& entry : states_) entry.second->cancelled = true;
    condition_.notify_all();
}

bool RobloxInputCoordinator::focusWindow(HWND window) {
    if (!window || !IsWindow(window) || !IsWindowVisible(window)) {
        return false;
    }
    if (IsIconic(window)) ShowWindow(window, SW_RESTORE);

    const HWND foreground = GetForegroundWindow();
    const DWORD currentThread = GetCurrentThreadId();
    const DWORD targetThread = GetWindowThreadProcessId(window, nullptr);
    const DWORD foregroundThread =
        foreground ? GetWindowThreadProcessId(foreground, nullptr) : 0;
    bool attachedToForeground = false;
    bool attachedTargetToForeground = false;

    if (foregroundThread != 0 && foregroundThread != currentThread &&
        foregroundThread != targetThread) {
        attachedToForeground =
            AttachThreadInput(currentThread, foregroundThread, TRUE) != FALSE;
    }
    if (targetThread != 0 && foregroundThread != 0 &&
        targetThread != foregroundThread) {
        attachedTargetToForeground =
            AttachThreadInput(targetThread, foregroundThread, TRUE) != FALSE;
    }

    LockSetForegroundWindow(LSFW_UNLOCK);
    AllowSetForegroundWindow(ASFW_ANY);
    SetWindowPos(window, HWND_TOP, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
    BringWindowToTop(window);
    using SwitchToThisWindowFunction = void(WINAPI*)(HWND, BOOL);
    auto switchToThisWindow = reinterpret_cast<SwitchToThisWindowFunction>(
        GetProcAddress(GetModuleHandleW(L"user32.dll"),
                       "SwitchToThisWindow"));
    if (switchToThisWindow) switchToThisWindow(window, TRUE);
    SetForegroundWindow(window);
    SetActiveWindow(window);
    SetFocus(window);

    if (attachedTargetToForeground) {
        AttachThreadInput(targetThread, foregroundThread, FALSE);
    }
    if (attachedToForeground) {
        AttachThreadInput(currentThread, foregroundThread, FALSE);
    }
    return GetForegroundWindow() == window;
}

void RobloxInputCoordinator::workerLoop() {
    for (;;) {
        std::shared_ptr<TaskState> state;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            condition_.wait(lock, [this] {
                return stopping_ || !queue_.empty();
            });
            if (stopping_ && queue_.empty()) return;
            state = queue_.top();
            queue_.pop();
            active_ = state;
        }

        bool success = false;
        bool ran = false;
        if (!state->cancelled.load() &&
            validateTask(state->task, state->task.requireForeground)) {
            InputTaskContext context;
            context.id = state->id;
            const auto isCancelled = [this, state] {
                return state->cancelled.load() || protectionBlocked(state->task) ||
                       (state->task.externalCancel &&
                        state->task.externalCancel());
            };
            context.isCancelled = isCancelled;
            context.isPreempted = [this, state] {
                if (state->preempted.load()) return true;
                if (!urgentWorkWaiting(*state)) return false;
                state->preempted.store(true);
                return true;
            };
            context.canSendInput = [this, state, isCancelled] {
                return !isCancelled() &&
                       validateTask(state->task, true);
            };
            ran = true;
            success = state->task.action(context);
        }

        const bool cancelRequested =
            state->cancelled.load() || protectionBlocked(state->task) ||
            (state->task.externalCancel && state->task.externalCancel());
        if (ran && shouldRequeueInputStep(state->preempted.load(),
                                          cancelRequested, success)) {
            std::lock_guard<std::mutex> lock(mutex_);
            const bool cancelNow =
                state->cancelled.load() || protectionBlocked(state->task) ||
                (state->task.externalCancel && state->task.externalCancel());
            if (!stopping_ && !cancelNow) {
                // The step did not finish. Clear the flag and put the same
                // step back so the higher-priority job runs first.
                state->preempted.store(false);
                if (active_ == state) active_.reset();
                queue_.push(state);
                condition_.notify_all();
                continue;
            }
        }

        const auto completion = state->task.onComplete;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            states_.erase(state->id);
            if (active_ == state) active_.reset();
        }
        condition_.notify_all();
        if (completion) completion(success);
    }
}

RobloxInputCoordinator& robloxInputCoordinator() {
    static RobloxInputCoordinator coordinator;
    return coordinator;
}
