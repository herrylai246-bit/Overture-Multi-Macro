#pragma once

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdio>
#include <deque>
#include <exception>
#include <functional>
#include <mutex>
#include <thread>
#include <system_error>
#include <utility>

// start/join/destruction belong to the owner thread. Producers may enqueue
// concurrently. Tasks must bound their own I/O and honor cancellation between
// operations; stopping discards pending work instead of draining a backlog.
class BoundedAlertQueue {
public:
    using Task = std::function<void(const std::atomic<bool>&)>;
    using ErrorHandler = std::function<void()>;
    enum class EnqueueResult { Accepted, Full, Stopped };

    explicit BoundedAlertQueue(std::size_t capacity = 8)
        : capacity_(capacity) {}
    ~BoundedAlertQueue() {
        requestStop();
        join();
    }

    BoundedAlertQueue(const BoundedAlertQueue&) = delete;
    BoundedAlertQueue& operator=(const BoundedAlertQueue&) = delete;

    bool start(ErrorHandler onError = {}) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (worker_.joinable() || capacity_ == 0) return false;
        stopping_.store(false);
        try {
            worker_ = std::thread([this, onError = std::move(onError)] {
                run(onError);
            });
        } catch (const std::system_error&) {
            stopping_.store(true);
            return false;
        }
        return true;
    }

    EnqueueResult enqueue(Task task) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (stopping_.load()) return EnqueueResult::Stopped;
            if (tasks_.size() >= capacity_) return EnqueueResult::Full;
            tasks_.push_back(std::move(task));
        }
        wakeup_.notify_one();
        return EnqueueResult::Accepted;
    }

    std::size_t requestStop() {
        std::deque<Task> discarded;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stopping_.store(true);
            discarded.swap(tasks_);
        }
        wakeup_.notify_all();
        return discarded.size();
    }

    void join() {
        if (worker_.joinable()) worker_.join();
    }

private:
    void run(const ErrorHandler& onError) {
        for (;;) {
            Task task;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                wakeup_.wait(lock, [this] {
                    return stopping_.load() || !tasks_.empty();
                });
                if (stopping_.load()) return;
                task = std::move(tasks_.front());
                tasks_.pop_front();
            }
            try {
                task(stopping_);
            } catch (const std::exception& error) {
                // A failed screenshot/notification must not terminate either
                // the application or the delivery worker.
                std::fprintf(stderr, "Eden alert task failed: %s\n", error.what());
                if (onError) onError();
            }
        }
    }

    const std::size_t capacity_;
    std::mutex mutex_;
    std::condition_variable wakeup_;
    std::deque<Task> tasks_;
    std::atomic<bool> stopping_{true};
    std::thread worker_;
};
