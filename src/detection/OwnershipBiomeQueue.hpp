#pragma once

#include <cstdint>
#include <deque>
#include <string>
#include <utility>
#include <vector>

#include "../roblox/RobloxLogWatcher.hpp"

// Biomes held until a private-server ownership check finishes.
// Empty job ids stay held and bind to the first real job only when the
// queue has no different job. Releasing one job leaves the others in order.
struct OwnershipBiomeQueue {
    static constexpr int64_t kMaxAgeMs = 30000;
    static constexpr std::size_t kMaxEvents = 32;

    struct Held {
        std::string jobId;
        BiomeEvent event;
    };
    using Removed = std::vector<Held>;

    std::deque<Held> events;

    int size() const { return static_cast<int>(events.size()); }

    int64_t oldestWaitMs(int64_t nowMs) const {
        int64_t oldest = 0;
        for (const Held& held : events) {
            if (held.event.detectedAtEpochMs <= 0) continue;
            const int64_t age = nowMs - held.event.detectedAtEpochMs;
            if (age > oldest) oldest = age;
        }
        return oldest;
    }

    bool hasOtherJob(const std::string& jobId) const {
        for (const Held& held : events) {
            if (!held.jobId.empty() && held.jobId != jobId) return true;
        }
        return false;
    }

    // Bind held events that have no job yet. Refuses when another job is
    // already queued, so those events are not attached to the wrong server.
    bool bindEmpty(const std::string& jobId) {
        if (jobId.empty() || hasOtherJob(jobId)) return false;
        for (Held& held : events) {
            if (held.jobId.empty()) held.jobId = jobId;
        }
        return true;
    }

    int enqueue(std::string jobId, BiomeEvent event, Removed* removed = nullptr) {
        if (!events.empty() && events.back().jobId == jobId &&
            events.back().event.biome == event.biome) {
            return 0;
        }
        events.push_back(Held{std::move(jobId), std::move(event)});
        int evicted = 0;
        while (events.size() > kMaxEvents) {
            if (removed) removed->push_back(std::move(events.front()));
            events.pop_front();
            ++evicted;
        }
        return evicted;
    }

    std::vector<BiomeEvent> release(const std::string& jobId) {
        std::vector<BiomeEvent> released;
        std::deque<Held> kept;
        for (Held& held : events) {
            if (!jobId.empty() && held.jobId == jobId) {
                released.push_back(std::move(held.event));
            } else {
                kept.push_back(std::move(held));
            }
        }
        events = std::move(kept);
        return released;
    }

    std::vector<BiomeEvent> releaseAll() {
        std::vector<BiomeEvent> released;
        released.reserve(events.size());
        for (Held& held : events) released.push_back(std::move(held.event));
        events.clear();
        return released;
    }

    int discard(const std::string& jobId, Removed* removed = nullptr) {
        if (jobId.empty()) return 0;
        auto discarded = release(jobId);
        if (removed) {
            for (auto& event : discarded) removed->push_back({jobId, std::move(event)});
        }
        return static_cast<int>(discarded.size());
    }

    int expire(int64_t nowMs, Removed* removed = nullptr) {
        int dropped = 0;
        std::deque<Held> kept;
        for (Held& held : events) {
            const int64_t at = held.event.detectedAtEpochMs;
            if (at > 0 && nowMs - at >= kMaxAgeMs) {
                if (removed) removed->push_back(std::move(held));
                ++dropped;
            } else {
                kept.push_back(std::move(held));
            }
        }
        events = std::move(kept);
        return dropped;
    }
};

// Timing for the private-server lookup. Tests check these choices directly.
struct OwnershipLookupPolicy {
    static constexpr int64_t kPageRetryMs = 2000;
    static constexpr int64_t kPropagationGraceMs = 30000;
    static constexpr int64_t kUnconfirmedRetryMs = 30000;
    static constexpr int64_t kAuthBackoffMs = 30000;
    static constexpr int64_t kDeepRetryMs = 60000;
    static constexpr int64_t kDeepRefreshMs = 300000;
    static constexpr int kPage1 = 1;
    static constexpr int kFullPages = 15;

    static int64_t checkFailedBackoffMs(int consecutiveFailures) {
        if (consecutiveFailures <= 1) return 2000;
        if (consecutiveFailures == 2) return 4000;
        return 8000;
    }

    static int pageLimit(bool deepScan) {
        return deepScan ? kFullPages : kPage1;
    }

    static bool shouldDeepScan(int64_t pendingSinceMs, int64_t nowMs,
                               bool deepScanDone, int64_t nextDeepScanMs = 0,
                               bool firstLookup = false) {
        if (firstLookup && pendingSinceMs > 0) return true;
        if (pendingSinceMs <= 0 || nowMs - pendingSinceMs < kPropagationGraceMs) {
            return false;
        }
        if (nextDeepScanMs != 0) return nowMs >= nextDeepScanMs;
        return !deepScanDone;
    }
};
