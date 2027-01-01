#pragma once

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

// Ownership checks can wait behind other reconnects. A result for an old
// session must not close whichever client now happens to own that account.
struct RejoinSessionIdentity {
    unsigned long processId = 0;
    std::int64_t processCreationFileTime = 0;
    std::uint64_t sessionGeneration = 0;
    std::string jobId;

    bool operator==(const RejoinSessionIdentity& other) const {
        return processId == other.processId &&
               processCreationFileTime == other.processCreationFileTime &&
               sessionGeneration == other.sessionGeneration &&
               jobId == other.jobId;
    }
};

inline bool queuedRejoinSessionsStillCurrent(
    const std::vector<RejoinSessionIdentity>& expected,
    const std::vector<RejoinSessionIdentity>& current) {
    if (expected.empty() || expected.size() != current.size()) return false;
    return std::is_permutation(expected.begin(), expected.end(),
                               current.begin(), current.end());
}

struct RejoinAccountReadiness {
    bool enabled = false;
    bool hasCookie = false;
    bool hasPrivateServerLink = false;

    bool ready() const { return enabled && hasCookie && hasPrivateServerLink; }
};

inline bool canRecoverSameAccountConflict(bool privateServerRejoinEnabled,
                                           bool disconnectRejoinEnabled,
                                           const RejoinAccountReadiness& account) {
    return account.ready() &&
           (privateServerRejoinEnabled || disconnectRejoinEnabled);
}

// What to do when a Roblox log reports a session loss.
// Start closes that account and relaunches it. Retry keeps the event until
// the account is free to close. Drop forgets it.
enum class DisconnectRejoinAction {
    Start,
    Retry,
    Drop,
};

struct DisconnectRejoinInput {
    bool enabled = false;
    bool userIdKnown = false;
    bool accountReady = false;
    bool processIdentityKnown = false;
    bool launchInProgress = false;
    bool titleClientOpen = false;
    bool rejoinAlreadyRunning = false;
    bool cooldownActive = false;
    bool suppressed = false;
};

struct DisconnectRejoinDecision {
    DisconnectRejoinAction action = DisconnectRejoinAction::Drop;
    const char* reason = "";
};

inline DisconnectRejoinDecision decideDisconnectRejoin(
    const DisconnectRejoinInput& input) {
    if (!input.enabled || input.suppressed) {
        return {DisconnectRejoinAction::Drop, "reconnect is off or suppressed"};
    }
    if (!input.userIdKnown) {
        return {DisconnectRejoinAction::Retry,
                "user id is not on the log yet"};
    }
    if (!input.accountReady) {
        return {DisconnectRejoinAction::Drop,
                "no saved cookie and private-server link"};
    }
    if (!input.processIdentityKnown) {
        return {DisconnectRejoinAction::Retry,
                "process identity is not known yet"};
    }
    if (input.launchInProgress || input.rejoinAlreadyRunning ||
        input.cooldownActive) {
        return {DisconnectRejoinAction::Retry,
                "this account is already launching or cooling down"};
    }
    if (input.titleClientOpen) {
        return {DisconnectRejoinAction::Drop,
                "a title-screen Start is still in progress"};
    }
    return {DisconnectRejoinAction::Start, ""};
}
