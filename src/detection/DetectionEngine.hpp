#pragma once
//
// Runs a detection session on a background thread.
//
// Shared by both front-ends (console main.cpp and the Win32 GUI) so the
// detection behaviour has exactly one implementation.
//
#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <cstddef>
#include <vector>

#include "../app/Config.hpp"
#include "../roblox/MultiRobloxLogWatcher.hpp"
#include "ProtectionPolicy.hpp"
#include "sinister/SinisterNpc.hpp"

struct DetectionClientSnapshot {
    RobloxClientInfo client;
    std::string accountLabel;
    std::string status;
    std::string lastError;
    SinisterNpc sinisterNpc = SinisterNpc::None;
    // A confirmed wrong server pauses this account until its own server is verified.
    bool automationPaused = false;
    bool ownsServer = false;
};

struct DetectionSnapshot {
    int64_t capturedAtMs = 0;
    size_t monitoredClients = 0;
    size_t verifiedAccounts = 0;
    size_t waitingVerificationAccounts = 0;
    size_t pausedAccounts = 0;
    std::string latestBiome;
    std::string latestError;
    std::string activeSinister;
    std::vector<DetectionClientSnapshot> clients;
};

class DetectionEngine {
public:
    // All callbacks are invoked from the engine's worker thread. The GUI
    // marshals them onto the UI thread; the console front-end prints directly.
    struct Callbacks {
        std::function<void(const std::string& line)> onLog;
        std::function<void(const std::string& status)> onStatus;
        std::function<void(const std::string& biome, bool rare)> onBiome;
        std::function<void(size_t count)> onClientCount;
        // Fired once when the session ends, whether stopped by the user or by
        // the server-ownership check.
        std::function<void()> onStopped;
    };

    ~DetectionEngine();

    // Takes a snapshot of `config`, so later edits don't affect a live session.
    bool start(const Config& config, Callbacks callbacks);

    // Asks the worker to wind down and returns immediately. The session ends
    // asynchronously and fires Callbacks::onStopped when it does. Kept
    // non-blocking so a UI thread never stalls behind an in-flight webhook
    // request (which can take up to the HTTP timeout).
    void requestStop();

    // True from the moment a session thread is started until that thread has
    // left run(), including the unwind after onStopped. start() will not join
    // it on the caller, so a UI thread is not stuck behind that unwind.
    bool workerIsActive() const { return !workerExited_.load(); }

    // Requests a stop and waits for the worker thread to finish.
    void stop();

    // Explicitly disabling protection while idle clears account pauses.
    // Stop alone keeps those pauses for restart.
    void resetProtectionState();

    // Suppresses disconnect-triggered reconnects briefly for an intentional
    // shutdown action such as the GUI's "close all Roblox" command.
    void suppressAutoReconnectFor(unsigned long milliseconds);

    bool isRunning() const { return running_.load(); }
    bool hasPendingSessionSummary() const { return pendingSessionSummaries_->load() != 0; }

    // Live update for the Halloween tab. Safe to call while a session runs.
    void setSinisterNotify(bool sEnabled, bool pEnabled, std::string roleId,
                           std::string userId);

    // Per-biome counts for the current/last session.
    std::map<std::string, int> biomeCounts() const;

    // Thread-safe runtime state used by the GUI and safe diagnostics export.
    DetectionSnapshot snapshot() const;

private:
    void run();

    Config config_;
    Callbacks callbacks_;
    std::thread worker_;
    std::atomic<bool> running_{false};
    std::shared_ptr<std::atomic<unsigned>> pendingSessionSummaries_ =
        std::make_shared<std::atomic<unsigned>>(0);
    std::atomic<bool> stopRequested_{false};
    // Set false just before the session thread starts and true when run()
    // returns, including when cleanup throws.
    std::atomic<bool> workerExited_{true};
    std::atomic<std::int64_t> suppressDisconnectReconnectUntilMs_{0};

    mutable std::mutex countsMutex_;
    std::map<std::string, int> biomeCounts_;
    mutable std::mutex snapshotMutex_;
    DetectionSnapshot snapshot_;

    mutable std::mutex sinisterMutex_;
    protection::NotificationPermits sinisterPermits_;
    std::string sinisterRoleId_;
    std::string sinisterUserId_;
};
