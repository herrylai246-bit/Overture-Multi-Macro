#include "DetectionEngine.hpp"
#include "../app/RepeatedLogThrottle.hpp"

#include <chrono>
#include <cstdint>
#include <algorithm>
#include <utility>
#include <condition_variable>
#include <deque>
#include <future>
#include <functional>
#include <memory>
#include <set>
#include <vector>

#include "../app/AppIdentity.hpp"
#include "../accounts/AccountLauncher.hpp"
#include "../accounts/AccountStore.hpp"
#include "AccountAutomationGate.hpp"
#include "BiomeCatalog.hpp"
#include "BiomeStats.hpp"
#include "DisconnectRejoin.hpp"
#include "../discord/DiscordWebhook.hpp"
#include "../roblox/MultiRobloxLogWatcher.hpp"
#include "OwnershipBiomeQueue.hpp"
#include "../discord/OwnershipDropAlert.hpp"
#include "ProtectionPolicy.hpp"
#include "../roblox/RobloxServerDetector.hpp"
#include "../automation/RobloxInputCoordinator.hpp"
#include "sinister/SinisterBiomeClock.hpp"
#include "sinister/SinisterHistory.hpp"
#include "../common/Util.hpp"
#include "../capture/WindowCapture.hpp"

namespace {

// A client may report its first job before Roblox has finished publishing the
// private server in the account's server list. Do not rejoin during that
// post-Play stabilization window.
constexpr int64_t kPostPlayOwnershipGraceMs = 60000;
// Roblox's backend may need a short moment to release an authenticated
// session after the local player process exits.
constexpr int64_t kRobloxSessionReleaseGraceMs = 2000;
// Min gap between rejoin attempts for the same account.
constexpr int64_t kRejoinCooldownMs = 8000;
// After an account-conflict wipe, block reconnect storms so we relaunch once.
constexpr int64_t kConflictCooldownMs = 20000;
// How many private-server rejoins may run at once (ghost-server mass kicks).
constexpr size_t kMaxConcurrentRejoins = 2;
// If no game-join line ever appears, say so rather than staying silent (the
// same "is this feature even running?" gap the Android build hit).
constexpr int64_t kNoJoinInfoWarningMs = 60000;

} // namespace

DetectionEngine::~DetectionEngine() { stop(); }

bool DetectionEngine::start(const Config& config, Callbacks callbacks) {
    if (running_.load()) return false;

    // requestStop() is asynchronous. Joining a worker that is still unwinding
    // HTTP or a Play click would freeze the UI thread. Refuse until it exits;
    // the next start() reaps it.
    if (!workerExited_.load()) return false;
    if (worker_.joinable()) worker_.join();

    config_ = config;
    callbacks_ = std::move(callbacks);
    setSinisterNotify(config.sinisterSDetectionEnabled, config.sinisterPDetectionEnabled,
                      config.sinisterPingRoleId, config.sinisterPingUserId);
    stopRequested_ = false;
    suppressDisconnectReconnectUntilMs_ = 0;
    running_ = true;
    {
        std::lock_guard<std::mutex> lock(countsMutex_);
        biomeCounts_.clear();
    }
    {
        std::lock_guard<std::mutex> lock(snapshotMutex_);
        snapshot_ = DetectionSnapshot{};
    }

    workerExited_ = false;
    try {
        worker_ = std::thread([this] { run(); });
    } catch (...) {
        workerExited_ = true;
        running_ = false;
        return false;
    }
    return true;
}

void DetectionEngine::setSinisterNotify(bool sEnabled, bool pEnabled, std::string roleId,
                                       std::string userId) {
    std::lock_guard<std::mutex> lock(sinisterMutex_);
    const auto setEnabled = [&](SinisterNpc npc, bool enabled) {
        if (enabled) sinisterPermits_.resume(sinisterNpcName(npc));
        else sinisterPermits_.revoke(sinisterNpcName(npc));
    };
    setEnabled(SinisterNpc::S, sEnabled);
    setEnabled(SinisterNpc::P, pEnabled);
    sinisterRoleId_ = discordSnowflake(roleId);
    sinisterUserId_ = discordSnowflake(userId);
}

void DetectionEngine::requestStop() { stopRequested_ = true; }

void DetectionEngine::resetProtectionState() {
    if (workerIsActive()) return;
    account_automation::gate().reset();
}

void DetectionEngine::suppressAutoReconnectFor(unsigned long milliseconds) {
    suppressDisconnectReconnectUntilMs_ =
        util::nowMs() + static_cast<std::int64_t>(milliseconds);
}

void DetectionEngine::stop() {
    stopRequested_ = true;
    if (worker_.joinable()) worker_.join();
    running_ = false;
}

std::map<std::string, int> DetectionEngine::biomeCounts() const {
    std::lock_guard<std::mutex> lock(countsMutex_);
    return biomeCounts_;
}

DetectionSnapshot DetectionEngine::snapshot() const {
    std::lock_guard<std::mutex> lock(snapshotMutex_);
    return snapshot_;
}

void DetectionEngine::run() {
    struct MarkExited {
        std::atomic<bool>& flag;
        ~MarkExited() { flag.store(true); }
    } markExited{workerExited_};

    auto log = [this](const std::string& line) {
        if (callbacks_.onLog) callbacks_.onLog(line);
    };
    auto status = [this](const std::string& text) {
        if (callbacks_.onStatus) callbacks_.onStatus(text);
    };

    struct WebhookQueue {
        struct Task {
            std::function<void(DiscordWebhook&)> action;
            bool preserve = true;
            std::string webhookUrl;
            int paceBeforeMs = 0;
            std::function<bool()> authorized;
            bool sendOnStop = false;
        };

        std::mutex mutex;
        std::condition_variable condition;
        std::deque<Task> tasks;
        bool stopping = false;
    };
    auto webhookQueue = std::make_shared<WebhookQueue>();
    const std::string defaultWebhookUrl = config_.webhookUrl;
    auto webhookClient =
        std::make_shared<DiscordWebhook>(defaultWebhookUrl);
    webhookClient->setAbandonCheck([webhookQueue] {
        std::lock_guard<std::mutex> lock(webhookQueue->mutex);
        return webhookQueue->stopping;
    });
    std::thread webhookWorker([webhookQueue, webhookClient] {
        while (true) {
            WebhookQueue::Task task;
            {
                std::unique_lock<std::mutex> lock(webhookQueue->mutex);
                webhookQueue->condition.wait(lock, [&] {
                    return webhookQueue->stopping ||
                           !webhookQueue->tasks.empty();
                });
                if (webhookQueue->stopping &&
                    webhookQueue->tasks.empty()) {
                    return;
                }
                task = std::move(webhookQueue->tasks.front());
                webhookQueue->tasks.pop_front();
                if (task.paceBeforeMs > 0) {
                    webhookQueue->condition.wait_for(
                        lock, std::chrono::milliseconds(task.paceBeforeMs),
                        [&] { return webhookQueue->stopping; });
                }
            }
            if (task.authorized && !task.authorized()) continue;
            if (task.sendOnStop) {
                webhookClient->setAbandonCheck({});
            } else {
                webhookClient->setAbandonCheck([webhookQueue, authorized = task.authorized] {
                    {
                        std::lock_guard<std::mutex> lock(webhookQueue->mutex);
                        if (webhookQueue->stopping) return true;
                    }
                    return authorized && !authorized();
                });
            }
            webhookClient->setUrl(task.webhookUrl);
            task.action(*webhookClient);
        }
    });
    size_t droppedNonCriticalWebhookTasks = 0;
    int64_t lastWebhookQueueWarningMs = 0;
    auto enqueueWebhook =
        [webhookQueue, &log, &droppedNonCriticalWebhookTasks,
         &lastWebhookQueueWarningMs,
         defaultWebhookUrl](std::function<void(DiscordWebhook&)> task,
                            bool preserve = true,
                            std::string webhookUrl = std::string(),
                            int paceBeforeMs = 0,
                            std::function<bool()> authorized = {}) {
            {
                std::lock_guard<std::mutex> lock(webhookQueue->mutex);
                if (webhookQueue->stopping) {
                    log("[Webhook] Notification queue is stopping; task not "
                        "accepted.");
                    return;
                }
                constexpr size_t kMaxQueuedWebhookTasks = 128;
                if (webhookQueue->tasks.size() >= kMaxQueuedWebhookTasks &&
                    !preserve) {
                    ++droppedNonCriticalWebhookTasks;
                    const int64_t now = util::nowMs();
                    if (now - lastWebhookQueueWarningMs >= 30000) {
                        lastWebhookQueueWarningMs = now;
                        log("[Webhook] Queue is full; dropped non-critical "
                            "status notifications while preserving Biome "
                            "transitions.");
                    }
                    return;
                }
                if (webhookQueue->tasks.size() >= kMaxQueuedWebhookTasks) {
                    auto removable = std::find_if(
                        webhookQueue->tasks.begin(), webhookQueue->tasks.end(),
                        [](const WebhookQueue::Task& queued) {
                            return !queued.preserve;
                        });
                    if (removable != webhookQueue->tasks.end()) {
                        webhookQueue->tasks.erase(removable);
                    } else {
                        // Every queued task is a Biome transition (Discord has
                        // been unreachable for a long time). Drop the oldest so
                        // the backlog stays bounded and stop() cannot hang on
                        // an ever-growing drain.
                        webhookQueue->tasks.pop_front();
                        const int64_t now = util::nowMs();
                        if (now - lastWebhookQueueWarningMs >= 30000) {
                            lastWebhookQueueWarningMs = now;
                            log("[Webhook] Queue is full of pending Biome "
                                "transitions; dropped the oldest one.");
                        }
                    }
                }
                if (webhookUrl.empty()) webhookUrl = defaultWebhookUrl;
                webhookQueue->tasks.push_back(
                    {std::move(task), preserve, std::move(webhookUrl),
                     paceBeforeMs, std::move(authorized)});
            }
            webhookQueue->condition.notify_one();
        };
    MultiRobloxLogWatcher watcher;
    AccountStore accountStore;
    accountStore.load();
    const bool ownershipEnabled =
        config_.serverOwnershipCheckEnabled ||
        config_.autoRejoinPrivateServerEnabled;
    if (!ownershipEnabled) {
        account_automation::gate().reset();
    }
    // Parser generations belong to this watcher run. A restarted watcher
    // can bootstrap the current Roblox session with a lower generation.
    protection::OwnershipResultFence ownershipResultFence;
    auto publicDirectory = std::make_shared<RobloxServerDetector::PublicDirectory>();
    const auto sessionFor = [](const RobloxClientInfo& client) {
        return protection::Session{client.processId, client.processCreationFileTime,
                                   client.sessionGeneration, client.join.userId,
                                   client.join.jobId};
    };
    const auto accountPaused = [](const RobloxClientInfo& client) {
        return account_automation::gate().isAccountPaused(client.join.userId) ||
               account_automation::gate().isBlocked(client.processId,
                                                    client.processCreationFileTime);
    };
    const auto publishClientIdentities = [&] {
        std::vector<account_automation::ClientIdentity> identities;
        for (const auto& client : watcher.clients()) {
            identities.push_back({client.processId, client.processCreationFileTime,
                                  client.join.userId});
        }
        account_automation::gate().updateClients(identities);
    };
    // A pause permanently revokes already queued notifications. Resuming gets
    // a new permit; stale tasks cannot become sendable again after recovery.
    protection::NotificationPermits notificationPermits;
    auto notificationPermit = [&](const std::string& userId) {
        return notificationPermits.get(userId,
            !account_automation::gate().isAccountPaused(userId));
    };

    const int64_t startedAtMs = util::nowMs();
    struct ClientState {
        uint64_t sessionGeneration = 0;
        protection::Session observedSession;
        std::shared_ptr<std::atomic<bool>> notificationPermit =
            std::make_shared<std::atomic<bool>>(true);
        std::string previousBiome;
        std::string previousAccountLabel;
        protection::Session ownershipVerifiedSession;
        protection::Session knownWrongSession;
        OwnershipBiomeQueue biomeQueue;
        int64_t ownershipPendingSinceMs = 0;
        int64_t nextOwnershipAttemptMs = 0;
        int lookupAttempts = 0;
        int64_t firstLookupAtMs = 0;
        int64_t lastLookupAtMs = 0;
        std::string firstLookupSummary;
        std::string lastLookupSummary;
        int checkFailedStreak = 0;
        bool deepScanDone = false;
        bool inFlightDeep = false;
        int64_t nextDeepScanMs = 0;
        protection::Session trackedLookupSession;
        std::string ownershipSkipLoggedJobId;
        int64_t lastRejoinAtMs = 0;
        std::string rejoinJobId;
        int rejoinAttempts = 0;
        int64_t playActivatedAtMs = 0;
        int64_t attachedAtMs = 0;
        bool titlePlayAttempted = false;
        std::string lifecycleStatus;
        std::string lastError;
        std::string previousUserId;
        diagnostics::RepeatedLogThrottle repeatedLogs;
        SinisterBiomeClock sinister;
    };
    std::map<std::wstring, ClientState> clientStates;
    std::map<std::string, std::wstring> confirmedLogPathByUserId;
    std::map<std::string, int64_t> rejoinPendingUntilByUserId;
    std::map<std::string, int64_t> playGraceUntilByUserId;
    std::string latestBiome;
    std::string latestError;
    using OwnershipKey = std::pair<std::wstring, protection::Session>;
    std::map<OwnershipKey, std::future<RobloxServerDetector::Result>>
        ownershipFutures;
    struct RejoinWorkerResult {
        std::string userId;
        std::string accountLabel;
        std::string trigger;
        LaunchResult launch;
        int64_t processCreationFileTime = 0;
    };
    struct RejoinRequest {
        RobloxAccount account;
        std::string userId;
        std::string accountLabel;
        std::string trigger;
        bool validateSessions = false;
        std::vector<RejoinSessionIdentity> sessions;
    };
    struct PendingDisconnect {
        RobloxClientInfo client;
        std::string detail;
    };
    std::vector<PendingDisconnect> pendingDisconnects;
    std::vector<std::future<RejoinWorkerResult>> activeRejoins;
    std::set<std::string> activeRejoinUserIds;
    std::atomic<bool> rejoinWorkerCancel{false};
    // Title-screen Play search blocks for up to 90s. It must not run on this
    // thread: one stuck client froze log reads for every other session, and
    // the Graveyard clock then treated that unread tail as a stall.
    struct TitlePlayResult {
        std::wstring logPath;
        std::string logName;
        bool success = false;
        std::string error;
    };
    // Declared before titlePlays so a still-running search cannot touch it
    // after the future destructor joins that search.
    std::atomic<bool> titlePlayCancel{false};
    std::vector<std::future<TitlePlayResult>> titlePlays;
    std::deque<RejoinRequest> queuedRejoins;
    std::set<std::string> queuedRejoinUserIds;
    std::set<std::string> rejoinNeedsUserAction;
    std::map<std::string, int64_t> disconnectReconnectLastAttemptAtMs;
    std::map<std::string, int64_t> conflictCooldownUntilByUserId;

    struct SinisterCopy {
        protection::NotificationPermits::Permit sPermit;
        protection::NotificationPermits::Permit pPermit;
        std::string roleId;
        std::string userId;

        const protection::NotificationPermits::Permit& permitFor(SinisterNpc npc) const {
            return npc == SinisterNpc::S ? sPermit : pPermit;
        }
    };
    const auto copySinister = [this] {
        std::lock_guard<std::mutex> lock(sinisterMutex_);
        return SinisterCopy{sinisterPermits_.get(sinisterNpcName(SinisterNpc::S)),
                           sinisterPermits_.get(sinisterNpcName(SinisterNpc::P)),
                           sinisterRoleId_, sinisterUserId_};
    };

    // Assigned after the webhook queue exists. Empty until then.
    // inferred, sessionLost. sessionLost is only meaningful when inferred is false.
    std::function<void(const RobloxClientInfo&, ClientState&, SinisterNpc, bool, bool)>
        announceSinister;

    auto stateFor = [&](const RobloxClientInfo& client) -> ClientState& {
        ClientState& state = clientStates[client.logPath];
        const auto currentSession = sessionFor(client);
        const auto& observed = state.observedSession;
        const bool replacedIdentity =
            (observed.processId != 0 && observed.processId != currentSession.processId) ||
            (observed.processCreationFileTime != 0 &&
             observed.processCreationFileTime != currentSession.processCreationFileTime) ||
            (!observed.userId.empty() && observed.userId != currentSession.userId) ||
            (!observed.jobId.empty() && observed.jobId != currentSession.jobId);
        // A new Player log is a different path: the old path's state is
        // removed with that client, so its 3-minute timer does not carry
        // over. A job change or a truncated log bumps the generation on
        // this same path and drops the stretch the same way. Duplicate
        // Graveyard lines stay in one generation and do not reach this reset.
        if (replacedIdentity || (state.sessionGeneration != 0 &&
            client.sessionGeneration != 0 &&
            state.sessionGeneration != client.sessionGeneration)) {
            if (state.sinister.active && announceSinister) {
                state.sinister.active = false;
                announceSinister(client, state, state.sinister.npc, false, true);
            }
            state.notificationPermit->store(false);
            state = ClientState{};
        }
        if (state.sessionGeneration == 0) {
            state.sessionGeneration = client.sessionGeneration;
        }
        state.observedSession = currentSession;
        if (state.lifecycleStatus.empty()) {
            state.lifecycleStatus = "Waiting for join";
        }
        if (state.attachedAtMs == 0) state.attachedAtMs = util::nowMs();
        return state;
    };

    auto setClientStatus = [](ClientState& state, const std::string& status,
                              const std::string& error = std::string()) {
        state.lifecycleStatus = status;
        if (!error.empty()) {
            state.lastError = error;
        } else if (status != "Error") {
            state.lastError.clear();
        }
    };

    auto logRepeatedStatus = [&](ClientState& state, const std::string& key,
                                 const std::string& message,
                                 int64_t intervalMs = 30000) {
        const int64_t now = util::nowMs();
        if (!state.repeatedLogs.allow(key, now, intervalMs)) return;
        log(message);
    };

    auto publishSnapshot = [&] {
        DetectionSnapshot next;
        const SinisterCopy sinister = copySinister();
        next.capturedAtMs = util::nowMs();
        next.latestBiome = latestBiome;
        next.latestError = latestError;
        std::set<std::string> verifiedAccounts;
        std::set<std::string> waitingVerificationAccounts;
        std::set<std::string> pausedAccounts;
        bool sinisterSActive = false;
        bool sinisterPActive = false;

        for (const RobloxClientInfo& client : watcher.clients()) {
            ClientState& state = stateFor(client);
            DetectionClientSnapshot item;
            item.client = client;
            const RobloxAccount* account =
                accountStore.findByUserId(client.join.userId);
            item.accountLabel =
                account ? account->label()
                        : (client.join.userId.empty()
                               ? client.logName
                               : "userId " + client.join.userId);
            if (client.join.complete() &&
                state.lifecycleStatus == "Waiting for join") {
                state.lifecycleStatus =
                    ownershipEnabled ? "Verifying server" : "Monitoring";
            }
            item.status = state.lifecycleStatus;
            item.automationPaused = accountPaused(client);
            item.ownsServer = state.ownershipVerifiedSession.complete() &&
                              state.ownershipVerifiedSession == sessionFor(client) &&
                              !item.automationPaused;
            if (item.automationPaused && item.status != "Rejoining") {
                item.status = "Paused: wrong server";
            }
            item.lastError = state.lastError;
            if (item.status.empty()) {
                item.status = client.join.complete()
                                  ? (ownershipEnabled ? "Verifying server"
                                                       : "Monitoring")
                                  : "Waiting for join";
            }

            ++next.monitoredClients;
            const std::string accountKey =
                client.join.userId.empty()
                    ? "log:" + client.logName
                    : "user:" + client.join.userId;
            if (item.status == "Verified") {
                verifiedAccounts.insert(accountKey);
            }
            if (item.status == "Verifying server" ||
                item.status == "Biome held" || item.status == "Rejoining" ||
                item.status == "Waiting for account" || item.status == "Needs login" ||
                item.status == "Unconfirmed server" || item.status == "Verification error") {
                waitingVerificationAccounts.insert(accountKey);
            }
            if (item.automationPaused) pausedAccounts.insert(accountKey);
            if (state.sinister.active && sinister.permitFor(state.sinister.npc)->load()) {
                item.sinisterNpc = state.sinister.npc;
            }
            sinisterSActive |= item.sinisterNpc == SinisterNpc::S;
            sinisterPActive |= item.sinisterNpc == SinisterNpc::P;
            next.clients.push_back(std::move(item));
        }
        if (sinisterSActive) next.activeSinister = sinisterNpcName(SinisterNpc::S);
        if (sinisterPActive) {
            if (sinisterSActive) next.activeSinister += " / ";
            next.activeSinister += sinisterNpcName(SinisterNpc::P);
        }
        next.verifiedAccounts = verifiedAccounts.size();
        next.waitingVerificationAccounts = waitingVerificationAccounts.size();
        next.pausedAccounts = pausedAccounts.size();

        std::lock_guard<std::mutex> lock(snapshotMutex_);
        snapshot_ = std::move(next);
    };

    auto notifyBiome = [&](const RobloxClientInfo& client,
                           const BiomeEvent& ev,
                           int* paceBudget) -> int {
        if (stopRequested_.load()) return 0;

        ClientState& state = stateFor(client);
        if (!state.notificationPermit->load()) return 0;
        if (protection::notificationAction(
                ownershipEnabled, sessionFor(client), state.ownershipVerifiedSession,
                accountPaused(client), state.knownWrongSession.complete() &&
                    state.knownWrongSession == sessionFor(client)) !=
            protection::NotificationAction::Send) return 0;
        if (!ev.userId.empty() && !client.join.userId.empty() &&
            ev.userId != client.join.userId) return 0;
        const BiomeProfile profile = BiomeCatalog::forName(ev.biome);
        latestBiome = profile.name;
        if (profile.name == state.previousBiome) return 0;

        const int64_t detectedAt =
            ev.detectedAtEpochMs > 0 ? ev.detectedAtEpochMs : util::nowMs();
        const int64_t uptime =
            std::max<int64_t>(0, (detectedAt - startedAtMs) / 1000);
        const std::string userId =
            !ev.userId.empty() ? ev.userId : client.join.userId;
        const auto permit = notificationPermit(userId);
        const auto sessionPermit = state.notificationPermit;
        auto paceFor = [&]() {
            if (!paceBudget) return 0;
            const int pace = *paceBudget >= 2 ? 400 : 0;
            ++(*paceBudget);
            return pace;
        };
        const RobloxAccount* storedAccount =
            accountStore.findByUserId(userId);
        std::string account =
            storedAccount ? storedAccount->label() : std::string();
        if (account.empty() && !userId.empty()) account = "userId " + userId;

        // Close out the previous biome first, mirroring the Android ordering.
        if (!state.previousBiome.empty() &&
            config_.isBiomeMonitored(state.previousBiome)) {
            if (stopRequested_.load()) return 0;
            const BiomeProfile prev =
                BiomeCatalog::forName(state.previousBiome);
            const std::string previousAccount =
                state.previousAccountLabel;
            const RobloxAccount* previousStoredAccount =
                accountStore.findByUserId(state.previousUserId);
            std::string previousWebhookUrl = defaultWebhookUrl;
            if (previousStoredAccount) {
                const std::string overrideUrl =
                    previousStoredAccount->webhookUrl();
                if (!overrideUrl.empty()) previousWebhookUrl = overrideUrl;
            }
            enqueueWebhook(
                [prev, uptime, previousAccount, detectedAt, permit, sessionPermit, userId](DiscordWebhook& webhook) {
                    if (!permit->load() || !sessionPermit->load() || account_automation::gate().isAccountPaused(userId)) return;
                    webhook.sendBiomeEnded(prev.name, prev.discordColor,
                                           uptime, previousAccount, detectedAt);
                },
                true, previousWebhookUrl, paceFor(), [permit, sessionPermit, userId] {
                    return permit->load() && sessionPermit->load() && !account_automation::gate().isAccountPaused(userId);
                });
        }

        const SinisterNpc cleared = state.sinister.observeBiome(
            sinisterNpcForBiome(profile.name), detectedAt);
        if (cleared != SinisterNpc::None && announceSinister) {
            announceSinister(client, state, cleared, false, false);
        }
        state.previousBiome = profile.name;
        state.previousAccountLabel = account;
        state.previousUserId = userId;
        {
            std::lock_guard<std::mutex> lock(countsMutex_);
            biomeCounts_[profile.name]++;
        }
        biome_stats::add(profile.name);

        log("[" + (account.empty() ? client.logName : account) + "] Biome: " +
            profile.name + (profile.rare ? "   (RARE)" : ""));
        if (stopRequested_.load()) return 0;
        if (callbacks_.onBiome) callbacks_.onBiome(profile.name, profile.rare);

        if (!config_.isBiomeMonitored(profile.name)) return 0;

        const std::string serverLink =
            storedAccount && !storedAccount->privateServerLink.empty()
                ? storedAccount->privateServerLink
                : config_.serverLink;
        std::string webhookUrl = defaultWebhookUrl;
        if (storedAccount) {
            const std::string overrideUrl = storedAccount->webhookUrl();
            if (!overrideUrl.empty()) webhookUrl = overrideUrl;
        }
        if (stopRequested_.load()) return 0;
        std::vector<std::uint8_t> screenshot;
        if (profile.rare && config_.rareBiomeScreenshotEnabled) {
            const HWND window = window_capture::robloxWindowForProcess(
                client.processId, client.processCreationFileTime);
            // Do not maximize. The client rect grows immediately, but Roblox's
            // frame stays the old size in the top-left and the rest is white.
            if (window_capture::captureWindowPng(window, screenshot, false)) {
                log("Rare biome screenshot captured from the likely Roblox "
                    "client.");
            } else {
                log("Rare biome screenshot capture failed; sending the embed "
                    "without an attachment.");
            }
        }
        enqueueWebhook(
            [profile, event = ev, serverLink, uptime, account,
             detectedAt, permit, sessionPermit, userId, screenshot = std::move(screenshot)](
                DiscordWebhook& webhook) mutable {
                if (!permit->load() || !sessionPermit->load() || account_automation::gate().isAccountPaused(userId)) return;
                webhook.sendBiomeStarted(
                    profile.name, profile.discordColor, event.assetId,
                    serverLink, uptime, account, "", detectedAt,
                    screenshot);
            },
            true, webhookUrl, paceFor(), [permit, sessionPermit, userId] {
                return permit->load() && sessionPermit->load() && !account_automation::gate().isAccountPaused(userId);
            });
        return 0;
    };

    auto cookieForJoin = [&](const JoinInfo& join) {
        std::string cookie;
        if (!join.userId.empty()) {
            const RobloxAccount* stored = accountStore.findByUserId(join.userId);
            if (stored) cookie = stored->cookie();
        }
        if (cookie.empty() && config_.hasRobloxCookie()) {
            cookie = config_.robloxCookie();
        }
        return cookie;
    };

    auto reportDrops = [&](const RobloxClientInfo& client, OwnershipBiomeQueue::Removed removed,
                           int64_t now, size_t evicted = 0,
                           ownership_drop::Server server = ownership_drop::Server::unconfirmed) {
        if (removed.empty() || stopRequested_.load()) return;
        const auto& join = client.join;
        const auto* account = accountStore.findByUserId(join.userId);
        const auto& state = stateFor(client);
        ownership_drop::Alert alert;
        alert.events = std::move(removed);
        alert.account = account ? account->label() : client.logName;
        alert.userId = join.userId;
        alert.placeId = join.placeId;
        alert.jobId = join.jobId;
        alert.reportedAtMs = now;
        alert.remaining = state.biomeQueue.size();
        alert.nextAttemptMs = state.nextOwnershipAttemptMs;
        alert.evicted = evicted;
        alert.server = server;
        alert.lookup += "已發出 " + std::to_string(state.lookupAttempts) + " 次查詢";
        if (state.firstLookupAtMs) {
            alert.lookup += " · 首次 <t:" + std::to_string(state.firstLookupAtMs / 1000) + ":T>";
        }
        if (!state.firstLookupSummary.empty() && state.firstLookupSummary != state.lastLookupSummary)
            alert.lookup += "\n首次結果 · " + state.firstLookupSummary;
        if (state.lastLookupAtMs) {
            alert.lookup += "\n最近完成 <t:" + std::to_string(state.lastLookupAtMs / 1000) +
                     ":T> · " + state.lastLookupSummary;
        } else if (state.lookupAttempts) {
            alert.lookup += " · 等待 Roblox 回應";
        } else if (join.userId.empty() || !join.complete()) {
            alert.lookup += " · 等待完整連線資料";
        } else {
            alert.lookup += cookieForJoin(join).empty() ? " · 帳戶需要登入" : " · 等待查詢或登入重試";
        }
        log("[" + alert.account + "] Dropped " + std::to_string(alert.events.size()) +
            (server == ownership_drop::Server::unconfirmed
                ? " biome notification(s) while ownership was still unconfirmed."
                : " biome notification(s) after another server was confirmed."));
        enqueueWebhook([alert = std::move(alert)](DiscordWebhook& webhook) {
            webhook.sendOwnershipDrop(alert);
        }, false);
    };
    auto expireAndReport = [&](const RobloxClientInfo& client, ClientState& state, int64_t now) {
        OwnershipBiomeQueue::Removed removed;
        state.biomeQueue.expire(now, &removed);
        reportDrops(client, std::move(removed), now);
    };

    auto noteHeld = [&](ClientState& state, const std::string& logName) {
        const int64_t now = util::nowMs();
        const int queued = state.biomeQueue.size();
        const int64_t waitSeconds = state.biomeQueue.oldestWaitMs(now) / 1000;
        logRepeatedStatus(
            state,
            "biome-held",
            "[" + logName + "] Biome held: queued " + std::to_string(queued) +
                ", oldest waiting " + std::to_string(waitSeconds) + " seconds.",
            5000);
    };

    auto onBiome = [&](const RobloxClientInfo& client, const BiomeEvent& ev) {
        if (stopRequested_.load()) return;

        ClientState& state = stateFor(client);
        account_automation::gate().updateClients({{client.processId,
            client.processCreationFileTime, client.join.userId}});
        const auto action = protection::notificationAction(
            ownershipEnabled, sessionFor(client), state.ownershipVerifiedSession,
            accountPaused(client), state.knownWrongSession.complete() &&
                state.knownWrongSession == sessionFor(client));
        if (action == protection::NotificationAction::Drop) return;
        if (action == protection::NotificationAction::Hold) {
            if (accountPaused(client)) setClientStatus(state, "Paused: wrong server");
            else if (client.join.userId.empty()) setClientStatus(state, "Waiting for account");
            else if (cookieForJoin(client.join).empty()) setClientStatus(state, "Needs login");
            else if (state.lifecycleStatus != "Verification error" && state.lifecycleStatus != "Needs login")
                setClientStatus(state, "Unconfirmed server");
            BiomeEvent stored = ev;
            if (stored.detectedAtEpochMs <= 0) {
                stored.detectedAtEpochMs = util::nowMs();
            }
            if (client.join.complete()) {
                state.biomeQueue.bindEmpty(client.join.jobId);
            }
            OwnershipBiomeQueue::Removed removed;
            const int evicted = state.biomeQueue.enqueue(
                client.join.complete() ? client.join.jobId : std::string(),
                std::move(stored), &removed);
            const auto now = util::nowMs();
            state.biomeQueue.expire(now, &removed);
            reportDrops(client, std::move(removed), now, evicted);
            noteHeld(state, client.logName);
            return;
        }
        if (!state.notificationPermit->load()) return;
        setClientStatus(state, ownershipEnabled ? "Verified" : "Monitoring");
        notifyBiome(client, ev, nullptr);
    };

    struct TrackedRobloxProcess {
        unsigned long processId = 0;
        int64_t processCreationFileTime = 0;
    };

    auto collectSameAccountClients =
        [&](const std::string& userId,
            const RobloxClientInfo* fallbackClient) {
            std::vector<TrackedRobloxProcess> sameAccountClients;
            std::set<std::pair<DWORD, int64_t>> seenProcessIdentities;
            bool unknownIdentity = false;
            for (const RobloxClientInfo& candidate : watcher.clients()) {
                if (candidate.join.userId != userId) continue;
                if (candidate.processId == 0 ||
                    candidate.processCreationFileTime == 0) {
                    unknownIdentity = true;
                    continue;
                }
                if (seenProcessIdentities
                        .insert({candidate.processId,
                                 candidate.processCreationFileTime})
                        .second) {
                    sameAccountClients.push_back(
                        {candidate.processId,
                         candidate.processCreationFileTime});
                }
            }
            if (sameAccountClients.empty() && fallbackClient &&
                fallbackClient->processId != 0 &&
                fallbackClient->processCreationFileTime != 0) {
                sameAccountClients.push_back(
                    {fallbackClient->processId,
                     fallbackClient->processCreationFileTime});
            }
            return std::pair<std::vector<TrackedRobloxProcess>, bool>{
                std::move(sameAccountClients), unknownIdentity};
        };

    auto collectClientsToCloseForRejoin =
        [&](const std::string& userId,
            const RobloxClientInfo* fallbackClient) {
            // Only close clients known to be THIS account. Previously we also
            // killed every untracked RobloxPlayerBeta as a "title-screen
            // leftover"; while AFK, peers that briefly lost log attachment
            // looked untracked and got wiped, so instance count drifted down.
            return collectSameAccountClients(userId, fallbackClient);
        };

    auto rejoinSessionsForUser = [&](const std::string& userId) {
        std::vector<RejoinSessionIdentity> sessions;
        for (const auto& client : watcher.clients()) {
            if (client.join.userId != userId) continue;
            sessions.push_back({client.processId,
                                client.processCreationFileTime,
                                client.sessionGeneration,
                                client.join.jobId});
        }
        return sessions;
    };

    auto startRejoinLaunch =
        [&](const RobloxAccount& account, const std::string& userId,
            const std::string& accountLabel, const std::string& trigger,
            std::vector<TrackedRobloxProcess> clientsToClose,
            bool exactDisconnectRecovery = false,
            bool validateQueuedSessions = false) {
            if (stopRequested_.load()) return false;
            const bool pausedStopMode = !config_.autoRejoinPrivateServerEnabled &&
                account_automation::gate().isAccountPaused(userId);
            if (rejoinNeedsUserAction.count(userId)) return false;
            if (!protection::canAutomaticallyRejoin(true, account.enabled,
                    !account.cookie().empty(), !account.privateServerLink.empty(),
                    pausedStopMode)) return false;
            if (!userId.empty() && activeRejoinUserIds.count(userId) > 0) {
                return false;
            }
            if (activeRejoins.size() >= kMaxConcurrentRejoins) {
                if (exactDisconnectRecovery) return false;
                if (!userId.empty() &&
                    queuedRejoinUserIds.insert(userId).second) {
                    queuedRejoins.push_back(
                        {account, userId, accountLabel, trigger,
                         validateQueuedSessions,
                         validateQueuedSessions ? rejoinSessionsForUser(userId)
                                                : std::vector<RejoinSessionIdentity>{}});
                    rejoinPendingUntilByUserId[userId] =
                        util::nowMs() + kPostPlayOwnershipGraceMs;
                    log("[" + accountLabel + "] " + trigger +
                        " queued (rejoin slots full).");
                }
                return false;
            }

            if (!userId.empty()) {
                rejoinPendingUntilByUserId[userId] =
                    util::nowMs() + kPostPlayOwnershipGraceMs;
                activeRejoinUserIds.insert(userId);
            }
            log("[" + accountLabel + "] " + trigger +
                (exactDisconnectRecovery ? ": closing the disconnected client"
                                         : ": closing same-account clients") +
                ", then opening the saved private server and activating Start.");
            const RobloxAccount accountCopy = account;
            activeRejoins.push_back(std::async(
                std::launch::async,
                [this, accountCopy, userId, accountLabel, trigger, log,
                 clientsToClose = std::move(clientsToClose),
                 exactDisconnectRecovery, &rejoinWorkerCancel] {
                    const auto cancelled = [this, &rejoinWorkerCancel, userId] {
                        return stopRequested_.load() ||
                               rejoinWorkerCancel.load() ||
                               (!config_.autoRejoinPrivateServerEnabled &&
                                account_automation::gate().isAccountPaused(userId));
                    };
                    auto cancelledResult = [&] {
                        LaunchResult result;
                        result.cancelled = true;
                        result.error = "Launch cancelled.";
                        return RejoinWorkerResult{userId, accountLabel, trigger,
                                                  std::move(result), 0};
                    };
                    for (const TrackedRobloxProcess& candidate : clientsToClose) {
                        if (cancelled()) return cancelledResult();
                        // closeRobloxClient also accepts a confirmed exit. A
                        // failed process query is not proof the old client is
                        // gone, so do not bypass its exit/identity checks.
                        log("[" + accountLabel +
                            "] Closing same-account Roblox client PID " +
                            std::to_string(candidate.processId) +
                            " before rejoin.");
                        if (!AccountLauncher::closeRobloxClient(
                                candidate.processId,
                                candidate.processCreationFileTime, cancelled)) {
                            if (cancelled()) return cancelledResult();
                            LaunchResult failed;
                            failed.error =
                                "every existing Roblox client for this "
                                "account could not be closed safely and "
                                "confirmed exited.";
                            return RejoinWorkerResult{
                                userId, accountLabel, trigger,
                                std::move(failed), 0};
                        }
                    }
                    for (int64_t elapsed = 0;
                         elapsed < kRobloxSessionReleaseGraceMs &&
                         !cancelled();
                         elapsed += 100) {
                        std::this_thread::sleep_for(
                            std::chrono::milliseconds(100));
                    }
                    if (cancelled()) return cancelledResult();
                    // Snapshot AFTER closes so peer-wipe protection does not
                    // treat intentional same-account kills as an updater wipe.
                    const std::set<unsigned long> knownPlayersAfterClose =
                        AccountLauncher::runningPlayerPids();
                    LaunchResult launch = AccountLauncher::launch(
                        accountCopy, cancelled, true, &knownPlayersAfterClose,
                        exactDisconnectRecovery, config_.lockUserInputDuringPlayNavigation);
                    const int64_t creationFileTime =
                        launch.processCreationFileTime;
                    return RejoinWorkerResult{
                        userId, accountLabel, trigger, std::move(launch),
                        creationFileTime};
                }));
            return true;
        };

    auto tryAutoRejoin = [&](const RobloxClientInfo& client,
                             ClientState& state,
                             const RobloxAccount* account) {
        if (rejoinNeedsUserAction.count(client.join.userId)) return;
        const int64_t now = util::nowMs();
        if (account && !account->enabled) {
            logRepeatedStatus(state, "rejoin-disabled", "[" + account->label() +
                "] Auto-rejoin skipped: this account is disabled.");
            return;
        }
        if (now - state.lastRejoinAtMs < kRejoinCooldownMs) return;
        if (!client.join.userId.empty()) {
            if (activeRejoinUserIds.count(client.join.userId) > 0) return;
            const auto conflictUntil =
                conflictCooldownUntilByUserId.find(client.join.userId);
            if (conflictUntil != conflictCooldownUntilByUserId.end() &&
                now < conflictUntil->second) {
                return;
            }
        }

        if (!account || account->privateServerLink.empty() ||
            account->cookie().empty()) {
            const std::string message =
                "Auto-rejoin unavailable: this account needs a saved cookie "
                "and private-server link.";
            setClientStatus(state, "Error", message);
            latestError = message;
            log("[" + client.logName +
                "] " + message);
            return;
        }

        if (state.rejoinJobId != client.join.jobId) {
            state.rejoinJobId = client.join.jobId;
            state.rejoinAttempts = 0;
        }
        ++state.rejoinAttempts;
        state.lastRejoinAtMs = now;

        const auto collected =
            collectClientsToCloseForRejoin(client.join.userId, &client);
        if (collected.second) {
            if (!client.join.userId.empty()) {
                rejoinPendingUntilByUserId.erase(client.join.userId);
            }
            const std::string message =
                "Auto-rejoin cancelled: every existing Roblox client for this "
                "account could not be closed safely and confirmed exited.";
            setClientStatus(state, "Error", message);
            latestError = message;
            log("[" + account->label() + "] " + message);
            return;
        }
        setClientStatus(state, "Rejoining");
        confirmedLogPathByUserId.erase(client.join.userId);
        startRejoinLaunch(*account, client.join.userId, account->label(),
                          "Auto-rejoin attempt " +
                              std::to_string(state.rejoinAttempts),
                          std::move(collected.first), false, true);
    };

    auto userIdForDisconnect = [&](const RobloxClientInfo& client) {
        if (!client.join.userId.empty()) return client.join.userId;
        const auto stateIt = clientStates.find(client.logPath);
        if (stateIt != clientStates.end() &&
            !stateIt->second.previousUserId.empty()) {
            return stateIt->second.previousUserId;
        }
        for (const auto& entry : confirmedLogPathByUserId) {
            if (entry.second == client.logPath) return entry.first;
        }
        return std::string{};
    };

    auto tryDisconnectReconnect =
        [&](const RobloxClientInfo& incoming, const std::string& detail) {
            RobloxClientInfo client = incoming;
            if (client.join.userId.empty()) {
                client.join.userId = userIdForDisconnect(incoming);
            }
            const int64_t now = util::nowMs();
            const RobloxAccount* account =
                client.join.userId.empty()
                    ? nullptr
                    : accountStore.findByUserId(client.join.userId);
            const auto pending =
                rejoinPendingUntilByUserId.find(client.join.userId);
            const auto lastAttempt =
                disconnectReconnectLastAttemptAtMs.find(client.join.userId);
            DisconnectRejoinInput input;
            input.enabled = config_.autoReconnectOnDisconnectEnabled &&
                (config_.autoRejoinPrivateServerEnabled || !accountPaused(client));
            input.userIdKnown = !client.join.userId.empty();
            input.accountReady = account && account->enabled &&
                                 !account->privateServerLink.empty() &&
                                 !account->cookie().empty();
            input.processIdentityKnown =
                client.processId != 0 && client.processCreationFileTime != 0;
            input.launchInProgress =
                input.userIdKnown &&
                AccountLauncher::launchInProgressForUser(client.join.userId);
            input.titleClientOpen =
                input.userIdKnown && !client.join.complete() &&
                AccountLauncher::titleLaunchClientOpen(client.join.userId);
            input.rejoinAlreadyRunning =
                input.userIdKnown &&
                (activeRejoinUserIds.count(client.join.userId) > 0 ||
                 queuedRejoinUserIds.count(client.join.userId) > 0);
            input.cooldownActive =
                (pending != rejoinPendingUntilByUserId.end() &&
                 now < pending->second) ||
                (lastAttempt != disconnectReconnectLastAttemptAtMs.end() &&
                 now - lastAttempt->second < kRejoinCooldownMs);
            input.suppressed = now < suppressDisconnectReconnectUntilMs_.load() ||
                rejoinNeedsUserAction.count(client.join.userId) != 0;
            const auto conflictUntil =
                conflictCooldownUntilByUserId.find(client.join.userId);
            if (conflictUntil != conflictCooldownUntilByUserId.end() &&
                now < conflictUntil->second) {
                input.cooldownActive = true;
            }
            const DisconnectRejoinDecision decision =
                decideDisconnectRejoin(input);
            if (decision.action != DisconnectRejoinAction::Start) {
                if (decision.action == DisconnectRejoinAction::Drop &&
                    !input.accountReady && input.enabled && input.userIdKnown) {
                    log("[" + client.logName +
                        "] Disconnect reconnect skipped: no saved account "
                        "cookie and private-server link.");
                } else if (decision.action == DisconnectRejoinAction::Drop &&
                           input.titleClientOpen) {
                    log("[" + client.logName +
                        "] Disconnect reconnect skipped: Start is still in "
                        "progress for this account.");
                }
                return decision.action;
            }

            if (activeRejoins.size() >= kMaxConcurrentRejoins) {
                return DisconnectRejoinAction::Retry;
            }
            if (!detail.empty()) {
                log("[" + account->label() +
                    "] Kick/disconnect detected (" + detail +
                    "); closing this account and launching the private "
                    "server.");
            }
            if (!startRejoinLaunch(*account, client.join.userId, account->label(),
                                   "Disconnect reconnect",
                                   {{client.processId,
                                     client.processCreationFileTime}}, true)) {
                return DisconnectRejoinAction::Retry;
            }
            disconnectReconnectLastAttemptAtMs[client.join.userId] = now;
            return DisconnectRejoinAction::Start;
        };

    auto attemptPendingDisconnects = [&] {
        if (pendingDisconnects.empty()) return;
        const auto liveClients = watcher.clients();
        for (auto it = pendingDisconnects.begin();
             it != pendingDisconnects.end();) {
            const RobloxClientInfo& disconnected = it->client;
            const bool knownProcess = disconnected.processId != 0 &&
                                      disconnected.processCreationFileTime != 0;
            const auto current = std::find_if(
                liveClients.begin(), liveClients.end(), [&](const auto& live) {
                    if (knownProcess) {
                        return live.processId == disconnected.processId &&
                               live.processCreationFileTime ==
                                   disconnected.processCreationFileTime;
                    }
                    return live.logPath == disconnected.logPath &&
                           live.logCreatedFileTime ==
                               disconnected.logCreatedFileTime;
                });
            RobloxClientInfo client = disconnected;
            if (current != liveClients.end()) {
                const bool differentAccount = !client.join.userId.empty() &&
                    !current->join.userId.empty() &&
                    current->join.userId != client.join.userId;
                const bool newerSession = current->join.complete() &&
                    (current->logPath != client.logPath ||
                     current->logCreatedFileTime != client.logCreatedFileTime ||
                     current->sessionGeneration != client.sessionGeneration);
                if (differentAccount || newerSession) {
                    it = pendingDisconnects.erase(it);
                    continue;
                }
                client = *current;
                if (client.join.userId.empty()) {
                    client.join.userId = disconnected.join.userId;
                }
            } else if (!knownProcess || disconnected.join.userId.empty()) {
                it = pendingDisconnects.erase(it);
                continue;
            }

            // Another joined client for the same account means it has
            // recovered already. Keep the replacement and drop the stale event.
            const bool replaced = std::any_of(
                liveClients.begin(), liveClients.end(), [&](const auto& live) {
                    return live.join.complete() &&
                           live.join.userId == client.join.userId &&
                           live.processCreationFileTime >
                               client.processCreationFileTime;
                });
            if (!replaced &&
                tryDisconnectReconnect(client, it->detail) ==
                    DisconnectRejoinAction::Retry) {
                ++it;
            } else {
                it = pendingDisconnects.erase(it);
            }
        }
    };

    auto rememberDisconnect = [&](const RobloxClientInfo& client,
                                  const std::string& detail) {
        if (!config_.autoReconnectOnDisconnectEnabled ||
            util::nowMs() < suppressDisconnectReconnectUntilMs_.load()) return;
        PendingDisconnect pending{client, detail};
        pending.client.join.userId = userIdForDisconnect(client);
        for (PendingDisconnect& existing : pendingDisconnects) {
            if (existing.client.logPath == client.logPath &&
                existing.client.logCreatedFileTime == client.logCreatedFileTime &&
                existing.client.processId == client.processId &&
                existing.client.processCreationFileTime ==
                    client.processCreationFileTime) {
                existing = std::move(pending);
                return;
            }
        }
        pendingDisconnects.push_back(std::move(pending));
    };

    announceSinister = [&](const RobloxClientInfo& client, ClientState& state,
                           SinisterNpc npc, bool inferred, bool sessionLost) {
        if (npc == SinisterNpc::None) return;
        const SinisterCopy notify = copySinister();
        const auto npcPermit = notify.permitFor(npc);
        if (!npcPermit->load()) return;
        if (!state.notificationPermit->load()) return;
        if (protection::notificationAction(
                ownershipEnabled, sessionFor(client), state.ownershipVerifiedSession,
                accountPaused(client), state.knownWrongSession.complete() &&
                    state.knownWrongSession == sessionFor(client)) !=
            protection::NotificationAction::Send) return;
        const std::string who =
            !state.previousAccountLabel.empty()
                ? state.previousAccountLabel
                : (client.join.userId.empty() ? client.logName
                                              : "userId " + client.join.userId);
        const std::string userId = !state.previousUserId.empty()
                                       ? state.previousUserId
                                       : client.join.userId;
        const auto permit = notificationPermit(userId);
        const auto sessionPermit = state.notificationPermit;
        const RobloxAccount* stored = accountStore.findByUserId(userId);
        std::string webhookUrl = defaultWebhookUrl;
        if (stored) {
            const std::string overrideUrl = stored->webhookUrl();
            if (!overrideUrl.empty()) webhookUrl = overrideUrl;
        }
        const std::string serverLink =
            stored && !stored->privateServerLink.empty()
                ? stored->privateServerLink
                : config_.serverLink;
        const int64_t startedAt = state.sinister.startedAtMs;
        const std::string npcName = sinisterNpcName(npc);
        const std::string biome = sinisterNpcBiome(npc);
        if (inferred) {
            log("[" + who + "] " + npcName + " inferred: " + biome +
                " still active after 3 minutes.");
            SinisterSighting sighting;
            sighting.atEpochMs = util::nowMs();
            sighting.account = who;
            sighting.userId = userId;
            sighting.jobId = client.join.jobId;
            sighting.placeId = client.join.placeId;
            sighting.npc = npc;
            sinister_history::append(sighting);
        } else if (sessionLost) {
            log("[" + who + "] " + npcName +
                " cleared: Roblox left or the log stopped.");
        } else {
            log("[" + who + "] " + npcName + " cleared: " + biome + " ended.");
        }
        const std::string pingRole = notify.roleId;
        const std::string pingUser = notify.userId;
        const auto authorized = [permit, sessionPermit, npcPermit, userId] {
            return permit->load() && sessionPermit->load() && npcPermit->load() &&
                   !account_automation::gate().isAccountPaused(userId);
        };
        enqueueWebhook(
            [npc, inferred, sessionLost, who, serverLink, startedAt, pingRole,
             pingUser](DiscordWebhook& webhook) {
                if (inferred) {
                    webhook.sendSinisterInferred(npc, who, serverLink, startedAt,
                                                 pingRole, pingUser);
                } else {
                    webhook.sendSinisterCleared(npc, who, serverLink, sessionLost);
                }
            },
            true, webhookUrl, 0, authorized);
        if (callbacks_.onBiome) {
            callbacks_.onBiome(inferred ? npcName : biome, inferred);
        }
    };

    watcher.start(
        onBiome,
        [&](const RobloxClientInfo& client) {
            ClientState& state = stateFor(client);
            setClientStatus(state, "Waiting for join");
            log("Roblox client attached: " + client.logName + " (PID " +
                std::to_string(client.processId) + ").");
            if (callbacks_.onClientCount) {
                callbacks_.onClientCount(watcher.clientCount());
            }
            if (ownershipEnabled) {
                log("[" + client.logName +
                    "] Waiting for server join metadata.");
            }
        },
        [&](const RobloxClientInfo& client) {
            robloxInputCoordinator().cancelForProcess(client.processId);
            const bool identityKnown =
                client.processId != 0 &&
                client.processCreationFileTime != 0;
            const bool processStillRunning =
                identityKnown &&
                AccountLauncher::isRobloxClientRunning(
                    client.processId, client.processCreationFileTime);
            if (identityKnown && !processStillRunning) {
                const auto userId = userIdForDisconnect(client);
                // The worker closing the old client is part of this recovery.
                // Its detach must not enqueue a second recovery for the account.
                if (!userId.empty() && activeRejoinUserIds.count(userId) == 0 &&
                    queuedRejoinUserIds.count(userId) == 0) {
                    rememberDisconnect(client, "client exited");
                }
            }
            log("Roblox client detached: " + client.logName + " (PID " +
                std::to_string(client.processId) + ").");
            // This Player log's Graveyard timer ends with the file. A new
            // log is a new stretch and has to observe Graveyard again.
            const auto sinisterState = clientStates.find(client.logPath);
            if (sinisterState != clientStates.end() &&
                sinisterState->second.sinister.active && announceSinister) {
                sinisterState->second.sinister.active = false;
                announceSinister(client, sinisterState->second,
                                 sinisterState->second.sinister.npc, false, true);
            }
            if (sinisterState != clientStates.end()) sinisterState->second.notificationPermit->store(false);
            clientStates.erase(client.logPath);
            for (auto it = confirmedLogPathByUserId.begin();
                 it != confirmedLogPathByUserId.end();) {
                if (it->second == client.logPath) {
                    it = confirmedLogPathByUserId.erase(it);
                } else {
                    ++it;
                }
            }
            if (callbacks_.onClientCount) {
                callbacks_.onClientCount(watcher.clientCount());
            }
        },
        [&](const RobloxClientInfo& client, const DisconnectEvent& event) {
            std::string detail;
            if (event.reasonCode != 0) {
                detail = "reason " + std::to_string(event.reasonCode);
            }
            if (!event.reasonText.empty()) {
                if (!detail.empty()) detail += ": ";
                detail += event.reasonText;
            }
            rememberDisconnect(client, detail);
        });
    if (callbacks_.onClientCount) {
        callbacks_.onClientCount(watcher.clientCount());
    }

    status("Running");
    log("Detection started (" + AppIdentity::displayName() + ").");
    if (watcher.clientCount() == 0) {
        log("No active Roblox clients yet - waiting for accounts to launch...");
    }
    if (!stopRequested_.load()) {
        const std::string message =
            "\xF0\x9F\x9F\xA2 **" + AppIdentity::displayName() + " started**";
        enqueueWebhook([message](DiscordWebhook& webhook) {
            webhook.sendStatus(message, 0x28a745);
        }, false);
    }

    if (ownershipEnabled) {
        log("Server-ownership check ON.");
    }

    int64_t noJoinInfoSinceMs = util::nowMs();
    std::map<std::string, long long> userIdByCookie;
    std::map<std::string, int64_t> authBackoffUntilByCookie;
    bool warnedNoJoinInfo = false;

    auto reapStaleOwnershipFutures = [&] {
        std::map<std::wstring, protection::Session> activeJobs;
        for (const RobloxClientInfo& client : watcher.clients()) {
            if (!client.join.jobId.empty()) {
                activeJobs[client.logPath] = sessionFor(client);
            }
        }

        for (auto it = ownershipFutures.begin();
             it != ownershipFutures.end();) {
            const auto active = activeJobs.find(it->first.first);
            const bool stale =
                active == activeJobs.end() || active->second != it->first.second;
            if (stale &&
                it->second.wait_for(std::chrono::milliseconds(0)) ==
                    std::future_status::ready) {
                it->second.get();
                it = ownershipFutures.erase(it);
            } else {
                ++it;
            }
        }
    };

    auto reapTitlePlays = [&](bool wait) {
        for (auto it = titlePlays.begin(); it != titlePlays.end();) {
            if (!it->valid()) {
                it = titlePlays.erase(it);
                continue;
            }
            if (!wait &&
                it->wait_for(std::chrono::milliseconds(0)) !=
                    std::future_status::ready) {
                ++it;
                continue;
            }
            TitlePlayResult result = it->get();
            it = titlePlays.erase(it);
            if (result.success) {
                const auto stateIt = clientStates.find(result.logPath);
                if (stateIt != clientStates.end()) {
                    stateIt->second.playActivatedAtMs = util::nowMs();
                    setClientStatus(stateIt->second, "Rejoining");
                }
            } else if (!result.error.empty()) {
                log("[" + result.logName +
                    "] Title Start failed: " + result.error);
            }
        }
    };

    while (!stopRequested_.load()) {
        watcher.poll();
        publishClientIdentities();
        // Stop during the tail read must not start another close or ownership
        // pass. Those are what left the window on 正在停止 with many accounts.
        if (stopRequested_.load()) break;
        // Mass AFK rejoin can abort before Start — leave clients on the title
        // Play button. If join metadata never arrives, press Start once.
        // The search runs off this thread. waitForPlayButton blocks for up
        // to 90s, and this loop is also the log tail and the Sinister clock.
        {
        reapTitlePlays(false);
        attemptPendingDisconnects();
        const int64_t now = util::nowMs();
            for (const RobloxClientInfo& client : watcher.clients()) {
                if (stopRequested_.load()) break;
                if (client.processId == 0 ||
                    client.processCreationFileTime == 0) {
                    continue;
                }
                if (client.join.complete()) continue;
                if (accountPaused(client)) continue;
                const auto* saved = accountStore.findByUserId(client.join.userId);
                if (saved && !saved->enabled) continue;
                ClientState& state = stateFor(client);
                if (state.titlePlayAttempted) continue;
                if (state.attachedAtMs == 0 ||
                    now - state.attachedAtMs < 25000) {
                    continue;
                }
                if (!client.join.userId.empty() &&
                    AccountLauncher::launchInProgressForUser(
                        client.join.userId)) {
                    continue;
                }
                state.titlePlayAttempted = true;
                if (AccountLauncher::looksLikeRobloxBotChallengeForProcess(
                        client.processId)) {
                    log("[" + client.logName +
                        "] Roblox bot check / Start Puzzle is open — not "
                        "pressing Start. Complete it manually.");
                    continue;
                }
                log("[" + client.logName +
                    "] Still on title screen after rejoin — pressing Start.");
                const unsigned long processId = client.processId;
                const int64_t created = client.processCreationFileTime;
                const std::wstring logPath = client.logPath;
                const std::string logName = client.logName;
                titlePlays.push_back(std::async(
                    std::launch::async,
                    [this, &titlePlayCancel, processId, created, logPath,
                     logName] {
                        TitlePlayResult result;
                        result.logPath = logPath;
                        result.logName = logName;
                        const std::function<bool()> cancelled =
                            [this, &titlePlayCancel, processId, created] {
                                return stopRequested_.load() ||
                                       titlePlayCancel.load() ||
                                       account_automation::gate().isBlocked(processId, created);
                            };
                        if (cancelled()) return result;
                        AccountLauncher::forceWindowedForProcess(processId,
                                                                 created);
                        result.success =
                            AccountLauncher::activateExperiencePlayForProcess(
                                processId, created, cancelled, config_.lockUserInputDuringPlayNavigation,
                                &result.error);
                        return result;
                    }));
            }
        }
        // Same cookie in two windows → Roblox "account conflicting" loop if we
        // keep one and disconnect-reconnect opens another. Close ALL for that
        // user, cool down, then relaunch once.
        {
            const int64_t now = util::nowMs();
            for (auto it = conflictCooldownUntilByUserId.begin();
                 it != conflictCooldownUntilByUserId.end();) {
                if (now >= it->second) {
                    it = conflictCooldownUntilByUserId.erase(it);
                } else {
                    ++it;
                }
            }

            std::map<std::string, std::vector<RobloxClientInfo>> byUserId;
            for (const RobloxClientInfo& client : watcher.clients()) {
                if (client.join.userId.empty() || client.processId == 0 ||
                    client.processCreationFileTime == 0) {
                    continue;
                }
                byUserId[client.join.userId].push_back(client);
            }
            for (auto& [userId, clients] : byUserId) {
                if (stopRequested_.load()) break;
                if (!config_.autoRejoinPrivateServerEnabled &&
                    account_automation::gate().isAccountPaused(userId)) continue;
                if (clients.size() < 2) continue;
                const RobloxAccount* stored = accountStore.findByUserId(userId);
                // Monitoring by itself must not close Roblox. Check recovery
                // permission and credentials before closing any duplicate;
                // otherwise the account can be left with no usable client.
                if (!canRecoverSameAccountConflict(
                        config_.autoRejoinPrivateServerEnabled,
                        config_.autoReconnectOnDisconnectEnabled,
                        {stored && stored->enabled,
                         stored && !stored->cookie().empty(),
                         stored && !stored->privateServerLink.empty()})) {
                    continue;
                }
                // Never interrupt an in-flight rejoin — closing here killed the
                // replacement client every poll and caused open/close loops.
                if (activeRejoinUserIds.count(userId) > 0) continue;
                if (queuedRejoinUserIds.count(userId) > 0) continue;
                if (rejoinNeedsUserAction.count(userId)) continue;
                if (AccountLauncher::launchInProgressForUser(userId) ||
                    AccountLauncher::titleLaunchClientOpen(userId)) {
                    continue;
                }
                bool keepStartedClient = false;
                for (const RobloxClientInfo& candidate : clients) {
                    if (AccountLauncher::playActivatedForClient(
                            candidate.processId,
                            candidate.processCreationFileTime)) {
                        keepStartedClient = true;
                        break;
                    }
                }
                if (keepStartedClient) {
                    for (const RobloxClientInfo& extra : clients) {
                        if (stopRequested_.load()) break;
                        if (AccountLauncher::playActivatedForClient(
                                extra.processId,
                                extra.processCreationFileTime)) {
                            continue;
                        }
                        AccountLauncher::closeRobloxClient(
                            extra.processId, extra.processCreationFileTime,
                            [this] { return stopRequested_.load(); });
                    }
                    continue;
                }

                const auto conflictUntil =
                    conflictCooldownUntilByUserId.find(userId);
                if (conflictUntil != conflictCooldownUntilByUserId.end() &&
                    now < conflictUntil->second) {
                    std::sort(clients.begin(), clients.end(),
                              [](const RobloxClientInfo& left,
                                 const RobloxClientInfo& right) {
                                  return left.processCreationFileTime >
                                         right.processCreationFileTime;
                              });
                    bool keptStarted = false;
                    for (const RobloxClientInfo& candidate : clients) {
                        if (AccountLauncher::playActivatedForClient(
                                candidate.processId,
                                candidate.processCreationFileTime)) {
                            keptStarted = true;
                            break;
                        }
                    }
                    for (size_t i = 0; i < clients.size(); ++i) {
                        if (stopRequested_.load()) break;
                        if (keptStarted) {
                            if (AccountLauncher::playActivatedForClient(
                                    clients[i].processId,
                                    clients[i].processCreationFileTime)) {
                                continue;
                            }
                        } else if (i == 0) {
                            continue;
                        }
                        AccountLauncher::closeRobloxClient(
                            clients[i].processId,
                            clients[i].processCreationFileTime,
                            [this] { return stopRequested_.load(); });
                    }
                    continue;
                }

                const std::string label =
                    stored ? stored->label() : ("userId " + userId);

                conflictCooldownUntilByUserId[userId] = now + kConflictCooldownMs;
                rejoinPendingUntilByUserId[userId] = now + kConflictCooldownMs;
                disconnectReconnectLastAttemptAtMs[userId] = now;

                log("[" + label +
                    "] Same-account conflict (" +
                    std::to_string(clients.size()) +
                    " clients) — closing all, then one clean rejoin.");

                for (const RobloxClientInfo& extra : clients) {
                    if (stopRequested_.load()) break;
                    if (AccountLauncher::playActivatedForClient(
                            extra.processId, extra.processCreationFileTime)) {
                        continue;
                    }
                    AccountLauncher::closeRobloxClient(
                        extra.processId, extra.processCreationFileTime,
                        [this] { return stopRequested_.load(); });
                }
                if (stopRequested_.load()) break;

                startRejoinLaunch(*stored, userId, label,
                                  "Same-account conflict recovery", {}, false);
            }
        }
        reapStaleOwnershipFutures();
        for (auto it = activeRejoins.begin(); it != activeRejoins.end();) {
            if (it->wait_for(std::chrono::milliseconds(0)) !=
                std::future_status::ready) {
                ++it;
                continue;
            }
            RejoinWorkerResult result = it->get();
            it = activeRejoins.erase(it);
            if (!result.userId.empty()) {
                activeRejoinUserIds.erase(result.userId);
            }
            if (result.launch.success) {
                log("[" + result.accountLabel +
                    "] " + result.trigger +
                    " and Start activation completed.");
                const int64_t playActivatedAtMs = util::nowMs();
                playGraceUntilByUserId[result.userId] =
                    playActivatedAtMs + kPostPlayOwnershipGraceMs;
                for (const RobloxClientInfo& client : watcher.clients()) {
                    if (client.join.userId == result.userId) {
                        ClientState& state = stateFor(client);
                        state.playActivatedAtMs = playActivatedAtMs;
                        setClientStatus(state, "Rejoining");
                    }
                }
            } else {
                if (result.launch.requiresUserAction && !result.userId.empty()) {
                    rejoinNeedsUserAction.insert(result.userId);
                    rejoinPendingUntilByUserId.erase(result.userId);
                    latestError = result.launch.error;
                    for (const auto& client : watcher.clients()) {
                        if (client.join.userId == result.userId)
                            setClientStatus(stateFor(client), "Error", result.launch.error);
                    }
                    log("[" + result.accountLabel + "] " + result.launch.error +
                        " 本次偵測已暫停此帳戶的自動重連，處理後請重新開始偵測。");
                } else if (result.launch.botChallengeBlocked) {
                    if (!result.userId.empty()) {
                        // Do not auto-relaunch while captcha is up — retries
                        // make Roblox challenge more accounts.
                        rejoinPendingUntilByUserId[result.userId] =
                            util::nowMs() + 60LL * 60LL * 1000LL;
                    }
                    const std::string message =
                        result.trigger +
                        " blocked: Roblox bot check / Start Puzzle — complete "
                        "it manually (auto-retry disabled).";
                    latestError = message;
                    for (const RobloxClientInfo& client : watcher.clients()) {
                        if (client.join.userId == result.userId) {
                            ClientState& state = stateFor(client);
                            state.titlePlayAttempted = true;
                            setClientStatus(state, "Error", message);
                        }
                    }
                    log("[" + result.accountLabel + "] " + message);
                } else {
                    if (!result.userId.empty()) {
                        rejoinPendingUntilByUserId.erase(result.userId);
                    }
                    if (!result.launch.cancelled) {
                        const std::string message =
                            result.trigger + " failed: " + result.launch.error;
                        latestError = message;
                        for (const RobloxClientInfo& client :
                             watcher.clients()) {
                            if (client.join.userId == result.userId) {
                                setClientStatus(stateFor(client), "Error",
                                                message);
                            }
                        }
                        log("[" + result.accountLabel + "] " + message);
                    }
                }
            }
        }
        while (activeRejoins.size() < kMaxConcurrentRejoins &&
               !queuedRejoins.empty()) {
            RejoinRequest request = std::move(queuedRejoins.front());
            queuedRejoins.pop_front();
            queuedRejoinUserIds.erase(request.userId);
            if (!request.userId.empty() &&
                activeRejoinUserIds.count(request.userId) > 0) {
                continue;
            }
            if (request.validateSessions &&
                (!queuedRejoinSessionsStillCurrent(
                     request.sessions, rejoinSessionsForUser(request.userId)) ||
                 AccountLauncher::launchInProgressForUser(request.userId) ||
                 AccountLauncher::titleLaunchClientOpen(request.userId))) {
                rejoinPendingUntilByUserId.erase(request.userId);
                log("[" + request.accountLabel + "] " + request.trigger +
                    " cancelled: the account session changed while queued.");
                continue;
            }
            const auto collected =
                collectClientsToCloseForRejoin(request.userId, nullptr);
            if (collected.second) {
                log("[" + request.accountLabel +
                    "] " + request.trigger +
                    " cancelled: a same-account Roblox client could not be "
                    "identified safely before launch.");
            } else {
                startRejoinLaunch(request.account, request.userId,
                                  request.accountLabel, request.trigger,
                                  std::move(collected.first));
            }
        }

        const int64_t now = util::nowMs();
        for (auto it = rejoinPendingUntilByUserId.begin();
             it != rejoinPendingUntilByUserId.end();) {
            if (now >= it->second) {
                it = rejoinPendingUntilByUserId.erase(it);
            } else {
                ++it;
            }
        }
        for (auto it = playGraceUntilByUserId.begin();
             it != playGraceUntilByUserId.end();) {
            if (now >= it->second) {
                it = playGraceUntilByUserId.erase(it);
            } else {
                ++it;
            }
        }
        if (ownershipEnabled) {
            bool anyCompleteJoin = false;
            std::vector<RobloxClientInfo> clients = watcher.clients();
            std::sort(clients.begin(), clients.end(),
                      [](const RobloxClientInfo& left,
                         const RobloxClientInfo& right) {
                          return left.logPath > right.logPath;
                      });
            for (const RobloxClientInfo& client : clients) {
                if (stopRequested_.load()) break;
                const JoinInfo& join = client.join;
                ClientState& state = stateFor(client);
                expireAndReport(client, state, now);
                if (join.userId.empty()) {
                    setClientStatus(state, accountPaused(client)
                        ? "Paused: wrong server" : "Waiting for account");
                    continue;
                }
                if (!join.complete()) continue;
                anyCompleteJoin = true;
                const auto currentSession = sessionFor(client);
                if (state.ownershipVerifiedSession == currentSession &&
                    !accountPaused(client)) continue;
                if (state.trackedLookupSession != currentSession) {
                    state.trackedLookupSession = currentSession;
                    state.deepScanDone = false;
                    state.inFlightDeep = false;
                    state.nextDeepScanMs = 0;
                    state.checkFailedStreak = 0;
                    state.nextOwnershipAttemptMs = 0;
                    state.ownershipPendingSinceMs = now;
                    state.lookupAttempts = 0;
                    state.firstLookupAtMs = state.lastLookupAtMs = 0;
                    state.firstLookupSummary.clear();
                    state.lastLookupSummary.clear();
                }
                if (state.nextOwnershipAttemptMs != 0 &&
                    now < state.nextOwnershipAttemptMs) {
                    continue;
                }
                noJoinInfoSinceMs = now;
                warnedNoJoinInfo = false;

                const std::string userId = join.userId;
                if (!userId.empty() && state.playActivatedAtMs != 0) {
                    const int64_t clientGraceUntil =
                        state.playActivatedAtMs + kPostPlayOwnershipGraceMs;
                    auto& accountGraceUntil = playGraceUntilByUserId[userId];
                    accountGraceUntil =
                        std::max(accountGraceUntil, clientGraceUntil);
                }
                const auto accountGrace = playGraceUntilByUserId.find(userId);
                const bool postPlayHold =
                    (config_.autoRejoinPrivateServerEnabled &&
                     accountGrace != playGraceUntilByUserId.end() &&
                     now < accountGrace->second) ||
                    (state.playActivatedAtMs != 0 &&
                     now - state.playActivatedAtMs < kPostPlayOwnershipGraceMs);

                const RobloxAccount* storedAccount =
                    accountStore.findByUserId(join.userId);
                std::string ownershipCookie = cookieForJoin(join);
                if (ownershipCookie.empty()) {
                    if (state.ownershipSkipLoggedJobId != join.jobId) {
                        state.ownershipSkipLoggedJobId = join.jobId;
                        const std::string message =
                            "Ownership verification requires login for this "
                            "account. Biome notifications stay held and expire "
                            "after 30 seconds.";
                        log("[" +
                            (join.userId.empty() ? client.logName
                                                 : join.userId) +
                            "] " + message);
                    }
                    setClientStatus(state, accountPaused(client)
                        ? "Paused: wrong server" : "Needs login");
                    continue;
                }

                const std::string ownershipAccount =
                    storedAccount ? storedAccount->label()
                                  : (join.userId.empty() ? client.logName
                                                         : "userId " + join.userId);
                const auto authBackoff = authBackoffUntilByCookie.find(ownershipCookie);
                if (authBackoff != authBackoffUntilByCookie.end() &&
                    now < authBackoff->second) {
                    state.nextOwnershipAttemptMs = authBackoff->second;
                    setClientStatus(state, accountPaused(client)
                        ? "Paused: wrong server" : "Needs login");
                    continue;
                }
                const OwnershipKey ownershipKey{
                    client.logPath, currentSession};
                auto future = ownershipFutures.find(ownershipKey);
                if (future == ownershipFutures.end()) {
                    const bool deep = OwnershipLookupPolicy::shouldDeepScan(
                        state.ownershipPendingSinceMs, now, state.deepScanDone,
                        state.nextDeepScanMs, state.lookupAttempts == 0);
                    const int maxPages = OwnershipLookupPolicy::pageLimit(deep);
                    // Describe a new request, not every poll of an existing
                    // future or a cookie waiting for its authentication backoff.
                    logRepeatedStatus(
                        state, deep ? "ownership-check-deep" : "ownership-check-page1",
                        "Ownership check: account=" + ownershipAccount +
                            ", userId=" + join.userId +
                            ", placeId=" + join.placeId + ", jobId=" + join.jobId +
                            ", scan=" + (deep ? "deep" : "page1") +
                            ", maxPages=" + std::to_string(maxPages),
                        15000);
                    setClientStatus(state, accountPaused(client)
                        ? "Paused: wrong server" : "Unconfirmed server");
                    state.inFlightDeep = deep;
                    if (deep) state.nextDeepScanMs = now + OwnershipLookupPolicy::kDeepRetryMs;
                    RobloxServerDetector::Query query;
                    query.placeId = join.placeId;
                    query.jobId = join.jobId;
                    query.cookie = ownershipCookie;
                    query.expectedUserId = join.userId;
                    query.checkPublicServer = deep || state.deepScanDone;
                    query.publicDirectory = publicDirectory;
                    const auto cachedUser = userIdByCookie.find(ownershipCookie);
                    if (cachedUser != userIdByCookie.end()) {
                        query.cachedUserId = cachedUser->second;
                    }
                    query.maxPages = maxPages;
                    if (state.lookupAttempts++ == 0) state.firstLookupAtMs = now;
                    ownershipFutures.emplace(
                        ownershipKey,
                        std::async(std::launch::async, [query] {
                            return RobloxServerDetector::classify(query);
                        }));
                    continue;
                }
                if (future->second.wait_for(std::chrono::milliseconds(0)) !=
                    std::future_status::ready) {
                    continue;
                }
                RobloxServerDetector::Result res = future->second.get();
                ownershipFutures.erase(future);
                const bool completedDeep = state.inFlightDeep;
                state.lastLookupAtMs = now;
                std::string verdict = res.detail;
                if (res.type == RobloxServerDetector::Type::PublicServer) verdict = "JobId 符合公開伺服器。";
                if (res.type == RobloxServerDetector::Type::OthersPrivateServer) verdict = "JobId 符合其他帳戶的私服。";
                if (res.type == RobloxServerDetector::Type::MyPrivateServer) verdict = "JobId 符合本人私服。";
                state.lastLookupSummary = std::string(completedDeep ? "深入查詢" : "快速查詢") +
                    " · 已讀私服清單 " + std::to_string(res.privatePagesRead) + " 頁 · " + verdict;
                if (state.lookupAttempts == 1) {
                    state.firstLookupSummary = state.lastLookupSummary;
                    log("[" + ownershipAccount + "] JobId=" + join.jobId + " · 首次驗證 · " + state.firstLookupSummary);
                }
                if (completedDeep) {
                    // A failed full scan is not evidence that all pages were
                    // searched. Retry later, without hammering 15 pages on
                    // every 2-second shallow retry.
                    if (res.type != RobloxServerDetector::Type::CheckFailed) {
                        state.deepScanDone = true;
                        state.nextDeepScanMs = state.lookupAttempts == 1
                            ? state.ownershipPendingSinceMs + OwnershipLookupPolicy::kPropagationGraceMs
                            : now + OwnershipLookupPolicy::kDeepRefreshMs;
                    } else {
                        state.nextDeepScanMs = now + OwnershipLookupPolicy::kDeepRetryMs;
                    }
                    state.inFlightDeep = false;
                }
                if (res.userId > 0) userIdByCookie[ownershipCookie] = res.userId;
                if ((res.type == RobloxServerDetector::Type::MyPrivateServer ||
                     res.type == RobloxServerDetector::Type::OthersPrivateServer ||
                     res.type == RobloxServerDetector::Type::PublicServer) &&
                    !ownershipResultFence.accept({currentSession, client.logCreatedFileTime})) {
                    state.nextOwnershipAttemptMs = now + OwnershipLookupPolicy::kUnconfirmedRetryMs;
                    state.notificationPermit->store(false);
                    state.biomeQueue.events.clear();
                    setClientStatus(state, "Superseded session");
                    logRepeatedStatus(state, "stale-ownership-result",
                        "[" + ownershipAccount + "] 已忽略此帳戶舊連線的驗證結果。");
                    continue;
                }
                switch (res.type) {
                    case RobloxServerDetector::Type::MyPrivateServer:
                        log("[" + (join.userId.empty() ? client.logName
                                                       : join.userId) +
                            "] Server confirmed as your own private server.");
                        setClientStatus(state, "Verified");
                        state.ownershipVerifiedSession = currentSession;
                        state.knownWrongSession = {};
                        account_automation::gate().confirmOwnServer(join.userId);
                        notificationPermits.resume(join.userId);
                        if (!state.notificationPermit->load()) {
                            state.notificationPermit = std::make_shared<std::atomic<bool>>(true);
                        }
                        state.ownershipPendingSinceMs = 0;
                        state.nextOwnershipAttemptMs = 0;
                        state.checkFailedStreak = 0;
                        if (config_.autoRejoinPrivateServerEnabled &&
                            !join.userId.empty()) {
                            confirmedLogPathByUserId[join.userId] =
                                client.logPath;
                            rejoinPendingUntilByUserId.erase(join.userId);
                        }
                        state.biomeQueue.bindEmpty(join.jobId);
                        {
                            const std::vector<BiomeEvent> released =
                                state.biomeQueue.release(join.jobId);
                            int paceBudget = 0;
                            for (const BiomeEvent& heldEvent : released) {
                                if (stopRequested_.load()) break;
                                notifyBiome(client, heldEvent, &paceBudget);
                            }
                        }
                        break;

                    case RobloxServerDetector::Type::OthersPrivateServer:
                    case RobloxServerDetector::Type::PublicServer: {
                        const bool firstWrongResult = state.knownWrongSession != currentSession;
                        state.knownWrongSession = currentSession;
                        state.ownershipVerifiedSession = {};
                        state.nextOwnershipAttemptMs = now + OwnershipLookupPolicy::kUnconfirmedRetryMs;
                        notificationPermits.revoke(join.userId);
                        state.notificationPermit->store(false);
                        // Cancel only this account's queued/input work. Even a
                        // new job/PID stays paused until an OWN result arrives.
                        account_automation::gate().pauseAccount(join.userId);
                        state.sinister = {};
                        OwnershipBiomeQueue::Removed removed;
                        state.biomeQueue.discard(join.jobId, &removed);
                        reportDrops(client, std::move(removed), now, 0,
                            res.type == RobloxServerDetector::Type::PublicServer
                                ? ownership_drop::Server::publicServer : ownership_drop::Server::otherPrivate);
                        if (config_.autoRejoinPrivateServerEnabled) {
                            state.nextOwnershipAttemptMs =
                                now + OwnershipLookupPolicy::kUnconfirmedRetryMs;
                            if (postPlayHold) {
                                setClientStatus(state, "Rejoining");
                                break;
                            }
                            setClientStatus(state, "Rejoining");
                            const auto pending =
                                rejoinPendingUntilByUserId.find(join.userId);
                            if (pending != rejoinPendingUntilByUserId.end() &&
                                now < pending->second) {
                                logRepeatedStatus(
                                    state, "rejoin-older-job",
                                    "[" + ownershipAccount +
                                        "] A private-server rejoin is already "
                                        "in progress; ignoring this older job.");
                            } else {
                                logRepeatedStatus(
                                    state, "confirmed-wrong-server",
                                    "[" + ownershipAccount +
                                        (res.type == RobloxServerDetector::Type::PublicServer
                                             ? "] Confirmed a public server."
                                             : "] Confirmed another account's private server."));
                                tryAutoRejoin(client, state, storedAccount);
                            }
                            break;
                        }
                        const std::string server =
                            res.type == RobloxServerDetector::Type::PublicServer
                                ? "公開伺服器"
                                : "其他人的私人伺服器（擁有者：" +
                                      res.ownerLabel + "）";
                        const std::string msg =
                            "[" + ownershipAccount + "] 確認進入" + server +
                            "。已暫停此帳戶的通知與自動操作，確認回到本人私服後才恢復；其他帳戶繼續執行。";
                        setClientStatus(state, "Paused: wrong server", msg);
                        if (firstWrongResult) {
                            log(msg);
                            enqueueWebhook([msg](DiscordWebhook& webhook) {
                                webhook.sendStatus(
                                    "\xF0\x9F\x9A\xA8 " + msg, 0xf85149);
                            }, false);
                        }
                        break;
                    }

                    case RobloxServerDetector::Type::Unconfirmed: {
                        if (state.ownershipPendingSinceMs == 0) {
                            state.ownershipPendingSinceMs = now;
                        }
                        state.checkFailedStreak = 0;
                        // A progressing public scan can make another page available
                        // before the regular private-list retry. A public rate limit
                        // does not prevent a fresh private match at that retry.
                        const bool early = now - state.ownershipPendingSinceMs < OwnershipLookupPolicy::kPropagationGraceMs;
                        int64_t retryMs = early || !state.deepScanDone ? OwnershipLookupPolicy::kPageRetryMs
                                                                       : OwnershipLookupPolicy::kUnconfirmedRetryMs;
                        if (res.retryAfterSeconds > 0) {
                            retryMs = std::min<int64_t>(retryMs, int64_t(res.retryAfterSeconds) * 1000);
                        }
                        state.nextOwnershipAttemptMs = now + retryMs;
                        expireAndReport(client, state, now);
                        setClientStatus(state, accountPaused(client)
                            ? "Paused: wrong server" : "Unconfirmed server", res.detail);
                        // A missing API entry may be a valid private server.
                        // Keep the client alive and continue checking.
                        if (completedDeep) {
                            log("[" + ownershipAccount +
                                "] " + res.detail);
                        }
                        break;
                    }

                    case RobloxServerDetector::Type::CheckFailed:
                        // A network blip or expired cookie must not stop the
                        // session. Drop biomes that have already waited 30s
                        // and retry with backoff instead of flushing them later.
                        setClientStatus(state, accountPaused(client)
                            ? "Paused: wrong server"
                            : (res.authFailure ? "Needs login" : "Verification error"), res.detail);
                        latestError = res.detail;
                        log("Server-ownership check failed (" + res.detail +
                            ") - detection continues.");
                        if (res.authFailure) {
                            userIdByCookie.erase(ownershipCookie);
                            authBackoffUntilByCookie[ownershipCookie] =
                                now + OwnershipLookupPolicy::kAuthBackoffMs;
                            state.nextOwnershipAttemptMs =
                                authBackoffUntilByCookie[ownershipCookie];
                            state.checkFailedStreak = 0;
                        } else if (res.retryAfterSeconds > 0) {
                            state.nextOwnershipAttemptMs =
                                now + static_cast<int64_t>(res.retryAfterSeconds) *
                                          1000;
                        } else {
                            ++state.checkFailedStreak;
                            state.nextOwnershipAttemptMs =
                                now + OwnershipLookupPolicy::checkFailedBackoffMs(
                                          state.checkFailedStreak);
                        }
                        expireAndReport(client, state, now);
                        if (state.biomeQueue.size() > 0) {
                            noteHeld(state, client.logName);
                        }
                        break;
                }
            }

            if (!anyCompleteJoin && !warnedNoJoinInfo &&
                now - noJoinInfoSinceMs >= kNoJoinInfoWarningMs) {
                warnedNoJoinInfo = true;
                log("No server join detected yet - ownership checks will run "
                    "as each account joins a server.");
            }
        }

        {
            // Read every tail immediately before the live check. A Play hunt
            // or any other pause above this point must not be scored as a
            // stalled log, and a Graveyard that already ended in the unread
            // bytes must end the clock before it can be suppressed.
            watcher.poll();
            publishClientIdentities();
            const int64_t now = util::nowMs();
            const SinisterCopy sinister = copySinister();
            std::map<std::string, int64_t> newestLogFileTimeByUser;
            for (const RobloxClientInfo& client : watcher.clients()) {
                if (client.join.userId.empty() || client.logCreatedFileTime <= 0) {
                    continue;
                }
                int64_t& newest = newestLogFileTimeByUser[client.join.userId];
                if (client.logCreatedFileTime > newest) {
                    newest = client.logCreatedFileTime;
                }
            }
            for (const RobloxClientInfo& client : watcher.clients()) {
                if (stopRequested_.load()) break;
                ClientState& state = stateFor(client);
                const SinisterNpc npc = state.sinister.npc;
                if (npc == SinisterNpc::None || state.sinister.startedAtMs <= 0) continue;
                const int64_t newestForAccount =
                    client.join.userId.empty()
                        ? 0
                        : newestLogFileTimeByUser[client.join.userId];
                const bool replacedByNewLog =
                    SinisterBiomeClock::newerPlayerLogEndsStretch(
                        client.logCreatedFileTime, newestForAccount);
                SinisterWatchProof proof;
                // This client survived poll(), which already drops a process
                // it can prove has exited and treats a failed toolhelp
                // snapshot as still alive. A second snapshot per watched
                // client fails closed: with 7 sessions one empty snapshot
                // marked every live process dead and suppressed the stretch.
                proof.processAlive = client.processId != 0;
                proof.inGame = client.join.complete();
                // Any prefixed line, including WndProcessCheck and
                // SingleSurfaceApp noise. The clock does not need a later
                // game-content line. leaveUGC is stored on lastDisconnect
                // and does not start a reconnect.
                proof.lastLineAtMs = client.lastLineAtMs;
                proof.tailReadAtMs = client.lastPolledAtMs;
                proof.disconnectAtMs = client.lastDisconnect.atMs;
                const auto block = SinisterBiomeClock::sessionBlock(
                    now, state.sinister.startedAtMs, proof);
                const bool live =
                    block == SinisterBiomeClock::LiveBlock::None;
                // A soft gap keeps the timer. leave, disconnect, and a newer
                // Player log end it now, so the old 3 minutes cannot finish
                // on the fresh file's noise. The new file observes the biome
                // on its own presence line.
                const bool hardEnd =
                    replacedByNewLog ||
                    block == SinisterBiomeClock::LiveBlock::Disconnect;
                // Keep processing session loss even with inference disabled.
                if (!sinister.permitFor(npc)->load() && live && !hardEnd) continue;
                const auto decision =
                    hardEnd ? state.sinister.endStretch()
                            : state.sinister.tick(now, live);
                const bool sessionLost = !live || replacedByNewLog;
                const char* skippedReason =
                    replacedByNewLog
                        ? "a new Player log ended this biome"
                        : SinisterBiomeClock::sessionBlockReason(block);
                switch (decision) {
                    case SinisterBiomeClock::Decision::Infer:
                        if (announceSinister) {
                            announceSinister(client, state, npc, true, false);
                        }
                        break;
                    case SinisterBiomeClock::Decision::Clear:
                        if (announceSinister) {
                            announceSinister(client, state, npc, false, sessionLost);
                        }
                        break;
                    case SinisterBiomeClock::Decision::Suppressed:
                        if (skippedReason != nullptr && skippedReason[0] != '\0') {
                            log("[" + client.logName +
                                "] Sinister check skipped: " + skippedReason +
                                ".");
                        }
                        break;
                    case SinisterBiomeClock::Decision::None:
                        break;
                }
            }
        }

        publishSnapshot();
        for (int slice = 0; slice < 5 && !stopRequested_.load(); ++slice) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    }

    // Leave the poll loop first, then tell the UI. Webhook backlog, ownership
    // HTTP, and Play clicks unwind after that so the window is not stuck on
    // "正在停止" and the UI thread never joins this thread.
    watcher.stop();
    publishSnapshot();
    titlePlayCancel = true;
    rejoinWorkerCancel = true;

    const int64_t uptime = (util::nowMs() - startedAtMs) / 1000;
    const std::map<std::string, int> sessionCounts = biomeCounts();
    {
        std::lock_guard<std::mutex> lock(webhookQueue->mutex);
        webhookQueue->tasks.clear();
        if (!defaultWebhookUrl.empty()) {
            const auto pending = pendingSessionSummaries_;
            webhookQueue->tasks.push_back({
                [uptime, sessionCounts, pending](DiscordWebhook& webhook) {
                    webhook.sendSessionSummary(uptime, sessionCounts);
                    --*pending;
                },
                true, defaultWebhookUrl, 0, {}, true});
            ++*pending;
        }
        webhookQueue->stopping = true;
    }
    if (!defaultWebhookUrl.empty()) log("Session summary queued.");
    webhookQueue->condition.notify_all();

    log("Detection stopped. Session uptime: " + util::formatUptime(uptime));
    status("Idle");
    running_ = false;
    if (callbacks_.onStopped) callbacks_.onStopped();

    reapTitlePlays(true);
    // Ownership HTTP does not touch this engine. Waiting for every in-flight
    // page scan here kept the session thread alive long after the UI was told
    // to go idle, so the next Start was refused with many accounts.
    {
        auto leftover = std::make_shared<decltype(ownershipFutures)>(
            std::move(ownershipFutures));
        std::thread([leftover] {
            for (auto& entry : *leftover) {
                if (entry.second.valid()) entry.second.wait();
            }
        }).detach();
    }
    for (auto& future : activeRejoins) {
        if (future.valid()) future.wait();
    }
    activeRejoins.clear();
    activeRejoinUserIds.clear();
    // The webhook thread only owns its queue and client. Joining it here
    // waited out Retry-After sleeps after the UI had already reset.
    if (webhookWorker.joinable()) webhookWorker.detach();
}
