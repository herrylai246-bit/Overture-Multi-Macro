#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

struct AntiAfkSettings {
    std::string action = "F15";
    int stepDelaySeconds = 1;
    int roundIntervalSeconds = 600;
    std::function<void(const std::string&)> onDebug;
};

// Sends a configured tap to Roblox clients in round-robin order. F15 keeps
// the original foreground-only behavior; Space briefly targets each visible
// Roblox client and restores the user's original window afterwards.
class AntiAfk {
public:
    ~AntiAfk();

    bool start(const AntiAfkSettings& settings);
    void requestStop();
    void stop();
    bool running() const { return running_.load(); }

private:
    void run(AntiAfkSettings settings);
    static bool robloxWindowIsForeground();
    static bool sendKey(
        unsigned short virtualKey,
        const std::function<bool()>& canSendInput = {});
    void sendToRobloxClients(const AntiAfkSettings& settings);
    static void debug(const AntiAfkSettings& settings, const std::string& message);
    bool waitFor(std::chrono::seconds duration);
    std::uint64_t ownerId() const;

    std::atomic<bool> running_{false};
    std::mutex mutex_;
    std::condition_variable wakeup_;
    bool stopRequested_ = false;
    std::thread worker_;
};
