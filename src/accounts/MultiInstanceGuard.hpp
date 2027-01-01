#pragma once

#include <atomic>
#include <string>
#include <thread>

// Keeps a private manager-only mutex so two macro processes cannot run at once.
// Current Roblox builds create ROBLOX_singletonEvent themselves and treat an
// existing object as another client, so the macro must never reserve that
// object. The separate ROBLOX_singletonMutex mode is opt-in and reversible.
//
// The guard must be created before Roblox starts. If a Roblox process already
// owns the named object, Windows returns ERROR_ALREADY_EXISTS; the caller should
// ask the user to close all Roblox clients and restart them while this app stays
// open.
class MultiInstanceGuard {
public:
    MultiInstanceGuard() = default;
    ~MultiInstanceGuard();

    MultiInstanceGuard(const MultiInstanceGuard&) = delete;
    MultiInstanceGuard& operator=(const MultiInstanceGuard&) = delete;

    bool enable();
    void disable();

    bool active() const { return handle_ != nullptr && !alreadyExisted_; }
    bool alreadyExisted() const { return alreadyExisted_; }
    unsigned long lastError() const { return lastError_; }

    std::string statusText() const;

    // Experimental compatibility mode based on the current Roblox mutex
    // launch path. It never creates or reserves ROBLOX_singletonEvent.
    bool enableRobloxMultiInstance();
    void disableRobloxMultiInstance();
    bool robloxMultiInstanceEnabled() const;
    bool robloxMultiInstanceHeld() const;
    std::string robloxMultiInstanceStatusText() const;

private:
    void* handle_ = nullptr;
    bool alreadyExisted_ = false;
    unsigned long lastError_ = 0;
    void* robloxStopEvent_ = nullptr;
    bool robloxMultiInstanceEnabled_ = false;
    std::atomic<bool> robloxMultiInstanceHeld_{false};
    unsigned long robloxMultiInstanceError_ = 0;
    std::thread robloxWorker_;
};
