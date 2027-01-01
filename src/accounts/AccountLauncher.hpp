#pragma once

#include <cstdint>
#include <functional>
#include <set>
#include <string>

#include "AccountStore.hpp"

struct LaunchResult {
    bool success = false;
    bool cancelled = false;
    // True when a launch was aborted because Roblox's updater would have (or
    // already did) wipe other open accounts.
    bool abortedToProtectPeers = false;
    // True when Roblox showed the "Verifying you're not a bot" challenge.
    // Callers must not auto-retry — that makes the challenge worse.
    bool botChallengeBlocked = false;
    // The Roblox client is still open. Callers must not start another one.
    bool clientLeftOpen = false;
    bool requiresUserAction = false;
    unsigned long processId = 0;
    int64_t processCreationFileTime = 0;
    std::string error;
    std::string resolvedPrivateServerLink;

    bool canRetry() const {
        return !success && !cancelled && !requiresUserAction && !botChallengeBlocked &&
               !abortedToProtectPeers && !clientLeftOpen;
    }
};

class AccountLauncher {
public:
    // Uses the account cookie to obtain a one-time Roblox authentication ticket,
    // resolves its private-server link, and opens the roblox-player protocol.
    // Auto-rejoin can additionally wait for Sol's RNG's Play button and
    // click it at the measured full-client fraction. Start and its Daily
    // Rewards checks share one turn on the input worker.
    // lockUserInputDuringPlayNavigation controls the physical-input guard for
    // both Start and Daily Rewards, including retries of an existing client.
    // A replacement process inherits any account protection pause before
    // navigation. Start waits for confirmed own-server recovery.
    static LaunchResult launch(
        const RobloxAccount& account,
        const std::function<bool()>& shouldCancel = {},
        bool clickExperiencePlay = false,
        const std::set<unsigned long>* knownPlayerPidsBefore = nullptr,
        bool exactDisconnectRecovery = false,
        bool lockUserInputDuringPlayNavigation = true);

    static std::set<unsigned long> runningPlayerPids();
    static int64_t robloxProcessCreationFileTime(unsigned long processId);

    // Closes every live RobloxPlayerBeta whose player log reports this userId,
    // plus any client previously launched by AccountLauncher for the same
    // account. Used before relaunch so Roblox cannot show "account conflicting".
    // A client that already reached Start, or the title-screen client this
    // launch is still trying to click, is left open.
    static int closeRunningClientsForUserId(
        const std::string& userId,
        const std::function<bool()>& shouldCancel = {});

    // True while launch() is in progress for this account. Disconnect recovery
    // must not close that client or start a second one.
    static bool launchInProgressForUser(const std::string& userId);

    // True when Start was confirmed for this exact process and it is still
    // that process. Later timeouts and other accounts must not close it.
    static bool playActivatedForClient(unsigned long processId,
                                       int64_t expectedCreationFileTime);

    // True when a failed or in-progress Start click left this account's
    // client on the title screen. Callers must not close it and relaunch.
    static bool titleLaunchClientOpen(const std::string& userId);
    // Auto Items waits while a launch is assigning this client, the client
    // is still on its title screen, or Start and Daily Rewards own its turn.
    static bool playSequencePending(unsigned long processId,
                                    int64_t processCreationFileTime = 0);

    // Activates Sol's RNG's rendered Play button for an auto-rejoin replacement
    // process through the shared input coordinator. Normal monitored clients
    // are never scanned by this path.
    static bool activateExperiencePlayForProcess(
        unsigned long processId,
        int64_t expectedCreationFileTime = 0,
        const std::function<bool()>& shouldCancel = {},
        bool lockUserInput = true, std::string* failureReason = nullptr);

    // Puts a live Roblox client into a normal windowed frame (title bar /
    // borders). Used after Start All and when recovering title-screen orphans.
    static bool forceWindowedForProcess(
        unsigned long processId, int64_t expectedCreationFileTime = 0);

    // True when that Roblox client is showing the bot / Start Puzzle check.
    // Callers must not auto-press Start or relaunch — retrying makes it worse.
    static bool looksLikeRobloxBotChallengeForProcess(unsigned long processId);

    static bool parseDirectPrivateServerLink(const std::string& link,
                                             std::string& placeId,
                                             std::string& linkCode);
    static bool parseSharePrivateServerLink(const std::string& link,
                                            std::string& shareCode);
    static bool looksLikePrivateServerLink(const std::string& link,
                                           std::string* error = nullptr);
    static std::string canonicalPrivateServerUrl(const std::string& placeId,
                                                 const std::string& linkCode);

    // Terminates Roblox player and installer processes. Returns the number
    // closed.
    static int closeAllRobloxClients();

    // Closes one verified RobloxPlayerBeta process without affecting any other
    // account, and returns only after that exact process has exited. An already
    // exited PID is treated as success so disconnect reconnect can continue.
    // shouldCancel interrupts the wait and skips any pending force-close.
    static bool closeRobloxClient(
        unsigned long processId, int64_t expectedCreationFileTime = 0,
        const std::function<bool()>& shouldCancel = {});

    // Returns true only when the PID still identifies a live Roblox client.
    static bool isRobloxClientRunning(
        unsigned long processId, int64_t expectedCreationFileTime = 0);

    // Roblox user id for a live client, using the same log-to-process
    // assignment as close and relaunch. Empty when that log has no userid yet.
    static std::string userIdForRunningProcess(unsigned long processId);
};
