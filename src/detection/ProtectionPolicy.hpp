#pragma once

#include <cstdint>
#include <atomic>
#include <map>
#include <memory>
#include <string>
#include <tuple>

namespace protection {

struct Session {
    unsigned long processId = 0;
    std::int64_t processCreationFileTime = 0;
    std::uint64_t generation = 0;
    std::string userId;
    std::string jobId;

    auto key() const {
        return std::tie(processId, processCreationFileTime, generation, userId, jobId);
    }
    bool operator==(const Session& other) const { return key() == other.key(); }
    bool operator!=(const Session& other) const { return !(*this == other); }
    bool operator<(const Session& other) const { return key() < other.key(); }
    bool complete() const { return !userId.empty() && !jobId.empty(); }
};

enum class NotificationAction { Send, Hold, Drop };

struct Observation {
    Session session;
    std::int64_t logCreatedFileTime = 0;
};

inline bool sameOrNewerSession(const Observation& candidate, const Observation& baseline) {
    if (candidate.session.userId != baseline.session.userId) return false;
    if (candidate.session == baseline.session &&
        candidate.logCreatedFileTime == baseline.logCreatedFileTime) return true;
    const auto& next = candidate.session;
    const auto& previous = baseline.session;
    if (next.processCreationFileTime != previous.processCreationFileTime) {
        return next.processCreationFileTime > 0 && previous.processCreationFileTime > 0 &&
               next.processCreationFileTime > previous.processCreationFileTime;
    }
    if (next.processId != previous.processId) return false;
    if (candidate.logCreatedFileTime != baseline.logCreatedFileTime) {
        return candidate.logCreatedFileTime > 0 && baseline.logCreatedFileTime > 0 &&
               candidate.logCreatedFileTime > baseline.logCreatedFileTime;
    }
    return next.generation > previous.generation;
}

// Multiple logs can briefly survive for one account. A late result from the
// old window must neither resume a newer paused window nor pause its recovery.
class OwnershipResultFence {
public:
    void reset() { latest_.clear(); }
    bool accept(const Observation& result) {
        if (!result.session.complete()) return false;
        const auto previous = latest_.find(result.session.userId);
        if (previous != latest_.end() && !sameOrNewerSession(result, previous->second)) {
            return false;
        }
        latest_[result.session.userId] = result;
        return true;
    }
private:
    std::map<std::string, Observation> latest_;
};

inline NotificationAction notificationAction(bool enabled,
                                               const Session& current,
                                               const Session& verified,
                                               bool accountPaused,
                                               bool knownWrongSession) {
    if (knownWrongSession && enabled) return NotificationAction::Drop;
    if (accountPaused) return NotificationAction::Hold;
    if (!enabled) return NotificationAction::Send;
    return current.complete() && current == verified
               ? NotificationAction::Send : NotificationAction::Hold;
}

inline bool canAutomaticallyRejoin(bool accountExists, bool enabled,
                                   bool hasCookie, bool hasPrivateLink,
                                   bool accountPaused) {
    return accountExists && enabled && hasCookie && hasPrivateLink && !accountPaused;
}

// The detection thread owns this registry. Webhook workers only read the
// captured atomic permit, so revocation also reaches a task already dequeued.
class NotificationPermits {
public:
    using Permit = std::shared_ptr<std::atomic<bool>>;
    Permit get(const std::string& userId, bool initiallyAllowed = true) {
        auto& permit = permits_[userId];
        if (!permit) permit = std::make_shared<std::atomic<bool>>(initiallyAllowed);
        return permit;
    }
    void revoke(const std::string& userId) { get(userId)->store(false); }
    void resume(const std::string& userId) {
        if (!get(userId)->load()) permits_[userId] = std::make_shared<std::atomic<bool>>(true);
    }
private:
    std::map<std::string, Permit> permits_;
};

} // namespace protection
