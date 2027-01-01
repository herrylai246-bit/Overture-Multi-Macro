#pragma once

#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace account_automation {

struct ClientIdentity {
    std::uint32_t processId = 0;
    std::int64_t processCreationFileTime = 0;
    std::string userId;
};

// Pausing belongs to the account, while input validation belongs to an exact
// Windows process. Changing servers or replacing a window cannot clear a pause.
// Only a positive own-server result (or explicitly disabling protection) does.
class Gate {
public:
    void updateClients(const std::vector<ClientIdentity>& clients) {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const auto& client : clients) {
            if (client.processId == 0 || client.processCreationFileTime <= 0) continue;
            const auto previous = clients_.find(client.processId);
            if (previous != clients_.end() &&
                previous->second.processCreationFileTime == client.processCreationFileTime &&
                client.userId.empty()) {
                // A truncated/replaced log can temporarily lose its join data.
                // That is not evidence that the blocked account changed.
                continue;
            }
            clients_[client.processId] = client;
        }
        // An omitted client may still be alive while its log is unavailable.
        // Retain its identity; matching creation times prevent PID reuse from
        // applying this account's pause to another process.
    }

    void pauseAccount(const std::string& userId) {
        if (userId.empty()) return;
        std::lock_guard<std::mutex> lock(mutex_);
        if (paused_.insert(userId).second) {
            pauseRevisions_[userId] = ++nextPauseRevision_;
        }
    }

    void confirmOwnServer(const std::string& userId) {
        if (userId.empty()) return;
        std::lock_guard<std::mutex> lock(mutex_);
        paused_.erase(userId);
    }

    bool isBlocked(std::uint32_t processId,
                   std::int64_t processCreationFileTime) const {
        if (processId == 0 || processCreationFileTime <= 0) return false;
        std::lock_guard<std::mutex> lock(mutex_);
        const auto client = clients_.find(processId);
        return client != clients_.end() &&
               client->second.processCreationFileTime == processCreationFileTime &&
               paused_.count(client->second.userId) != 0;
    }

    bool isAccountPaused(const std::string& userId) const {
        std::lock_guard<std::mutex> lock(mutex_);
        return !userId.empty() && paused_.count(userId) != 0;
    }

    std::uint64_t pauseRevision(std::uint32_t processId,
                                std::int64_t processCreationFileTime) const {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto client = clients_.find(processId);
        if (client == clients_.end() ||
            client->second.processCreationFileTime != processCreationFileTime) {
            return resetRevision_;
        }
        const auto revision = pauseRevisions_.find(client->second.userId);
        return revision == pauseRevisions_.end() ? resetRevision_ : revision->second;
    }

    // Queue consumers must recheck at delivery time. Even if ownership has
    // since recovered, an alert queued before an intervening pause is stale.
    bool allowedSince(std::uint32_t processId,
                      std::int64_t processCreationFileTime,
                      std::uint64_t revision) const {
        if (processId == 0 || processCreationFileTime <= 0) return false;
        std::lock_guard<std::mutex> lock(mutex_);
        const auto client = clients_.find(processId);
        if (client == clients_.end()) return revision == resetRevision_;
        if (client->second.processCreationFileTime != processCreationFileTime ||
            paused_.count(client->second.userId) != 0) return false;
        const auto current = pauseRevisions_.find(client->second.userId);
        return revision == (current == pauseRevisions_.end()
                                ? resetRevision_ : current->second);
    }

    void reset() {
        std::lock_guard<std::mutex> lock(mutex_);
        paused_.clear();
        clients_.clear();
        pauseRevisions_.clear();
        resetRevision_ = ++nextPauseRevision_;
    }

private:
    mutable std::mutex mutex_;
    std::unordered_map<std::uint32_t, ClientIdentity> clients_;
    std::unordered_set<std::string> paused_;
    std::unordered_map<std::string, std::uint64_t> pauseRevisions_;
    // Do not reuse revisions after protection is disabled and re-enabled.
    std::uint64_t nextPauseRevision_ = 0;
    std::uint64_t resetRevision_ = 0;
};

inline Gate& gate() {
    static Gate instance;
    return instance;
}

} // namespace account_automation
