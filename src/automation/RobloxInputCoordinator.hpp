#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <queue>
#include <thread>
#include <unordered_map>
#include <vector>

#include <windows.h>

using InputTaskId = std::uint64_t;

enum class InputTaskKind {
    AutoRejoinPlay,
    CaptureFallback,
    ManualActivation,
    AntiAfkSpace,
    AntiAfkF15,
    AutoItem,
};

struct InputTaskContext {
    InputTaskId id = 0;
    std::function<bool()> isCancelled;
    std::function<bool()> canSendInput;
    // True when a strictly more urgent job is queued. The active step
    // should stop and return false so the same step is queued again.
    std::function<bool()> isPreempted;

    bool cancelled() const {
        return isCancelled && isCancelled();
    }

    bool preempted() const {
        return isPreempted && isPreempted();
    }

    bool canInput() const {
        return !cancelled() && !preempted() && canSendInput && canSendInput();
    }
};

struct InputTask {
    InputTaskKind kind = InputTaskKind::ManualActivation;
    DWORD processId = 0;
    std::int64_t processCreationFileTime = 0;
    HWND window = nullptr;
    bool requireForeground = false;
    bool requireVisibleWindow = true;
    std::uint64_t ownerId = 0;
    std::function<bool()> externalCancel;
    std::function<bool()> expectedUi;
    std::function<bool(const InputTaskContext&)> action;
    std::function<void(bool)> onComplete;
};

class RobloxInputCoordinator {
public:
    RobloxInputCoordinator();
    ~RobloxInputCoordinator();

    RobloxInputCoordinator(const RobloxInputCoordinator&) = delete;
    RobloxInputCoordinator& operator=(const RobloxInputCoordinator&) = delete;

    InputTaskId submit(InputTask task);
    bool run(InputTask task);
    void cancel(InputTaskId id);
    void cancelForProcess(DWORD processId);
    void cancelForOwner(std::uint64_t ownerId);
    void cancelAll();

    // Used only at the start of a task. Once a task has started sending input,
    // its context must use canInput() instead of reclaiming focus.
    static bool focusWindow(HWND window);

private:
    struct TaskState {
        InputTask task;
        InputTaskId id = 0;
        std::uint64_t sequence = 0;
        std::atomic<bool> cancelled{false};
        // Set when a strictly more urgent job is submitted while this one
        // is active. The action reads it between steps and returns.
        std::atomic<bool> preempted{false};
    };

    struct TaskPriority {
        bool operator()(const std::shared_ptr<TaskState>& left,
                        const std::shared_ptr<TaskState>& right) const;
    };

    static int priority(InputTaskKind kind);
    // True when states_ holds a non-cancelled job that outranks `self`.
    // Caller must not already hold mutex_.
    bool urgentWorkWaiting(const TaskState& self);
    static bool validateProcess(DWORD processId,
                                std::int64_t expectedCreationFileTime);
    static bool validateTask(const InputTask& task,
                             bool requireForeground);

    void workerLoop();

    std::mutex mutex_;
    std::condition_variable condition_;
    std::priority_queue<std::shared_ptr<TaskState>,
                        std::vector<std::shared_ptr<TaskState>>,
                        TaskPriority>
        queue_;
    std::unordered_map<InputTaskId, std::shared_ptr<TaskState>> states_;
    std::shared_ptr<TaskState> active_;
    InputTaskId nextId_ = 1;
    std::uint64_t nextSequence_ = 1;
    bool stopping_ = false;
    std::thread worker_;
};

RobloxInputCoordinator& robloxInputCoordinator();
