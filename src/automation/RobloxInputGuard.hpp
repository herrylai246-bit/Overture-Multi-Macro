#pragma once

#include <condition_variable>
#include <mutex>
#include <thread>

#include <windows.h>

#include "../app/HotkeySettings.hpp"

// Keeps the registered Stop shortcut available while the guard blocks input.
void setGuardStopHotkey(HotkeyBinding binding);

class ScopedUserInputBlock {
public:
    ScopedUserInputBlock();
    ~ScopedUserInputBlock();

    ScopedUserInputBlock(const ScopedUserInputBlock&) = delete;
    ScopedUserInputBlock& operator=(const ScopedUserInputBlock&) = delete;

    bool active() const { return active_; }

private:
    void runHookThread();

    std::thread worker_;
    std::mutex mutex_;
    std::condition_variable readyCondition_;
    DWORD hookThreadId_ = 0;
    bool ready_ = false;
    bool active_ = false;
};
