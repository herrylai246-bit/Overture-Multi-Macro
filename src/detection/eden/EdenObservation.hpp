#pragma once

#include <algorithm>
#include <cstdint>
#include <deque>
#include <utility>
#include <vector>

namespace eden {

constexpr unsigned long long kConfirmationDurationMs = 1500;
constexpr unsigned long long kMinimumTickMs = 50;

inline int scheduledScanIntervalMs(int baseIntervalMs, int clientCount,
                                   bool candidate = false) {
    const int base = std::clamp(baseIntervalMs, 300, 5000);
    const int desired = candidate ? std::min(base, 400) : base;
    // Bound total work rather than multiplying every client's interval by N.
    const int fairShare = std::clamp(clientCount, 1, 1000) *
                          static_cast<int>(kMinimumTickMs);
    return std::max(desired, fairShare);
}

inline int maxObservationGapMs(int scanIntervalMs, int clientCount) {
    return std::min(60000, std::max(1500,
        scheduledScanIntervalMs(scanIntervalMs, clientCount) * 3));
}

inline size_t nextDueSource(const std::vector<unsigned long long>& deadlines,
                            unsigned long long now) {
    const auto earliest = std::min_element(deadlines.begin(), deadlines.end());
    if (earliest == deadlines.end() || *earliest > now) return deadlines.size();
    return static_cast<size_t>(earliest - deadlines.begin());
}

inline unsigned long long nextScanDeadline(unsigned long long started,
                                           unsigned long long finished,
                                           int intervalMs) {
    return std::max(started + static_cast<unsigned long long>(std::max(1, intervalMs)),
                    finished + 1);
}

struct VisualEvidence {
    bool valid = false;
    bool matches = false;
    std::uint64_t hash = 0;
    std::uint64_t frameId = 0;
    std::uint64_t qpc = 0;
    int width = 0;
    int height = 0;

    bool canReuse(std::uint64_t nextHash, std::uint64_t nextFrameId,
                  std::uint64_t nextQpc, int nextWidth, int nextHeight) const {
        return valid && hash == nextHash && nextFrameId > frameId &&
               nextQpc > qpc && width == nextWidth && height == nextHeight;
    }
};

struct ObservationState {
    std::deque<std::pair<unsigned long long, bool>> recent;
    unsigned long long lastAt = 0;
};

inline std::pair<int, int> countObservations(const ObservationState& state) {
    int matchingFrames = 0;
    for (const auto& observation : state.recent) {
        if (observation.second) ++matchingFrames;
    }
    return {matchingFrames, static_cast<int>(state.recent.size())};
}

inline std::pair<int, int> recordObservation(
    ObservationState& state, bool matches, unsigned long long now,
    int maxGapMs, unsigned long long minSampleIntervalMs = 250) {
    if (!state.recent.empty() && now <= state.lastAt) {
        return countObservations(state);
    }
    if (!state.recent.empty() &&
        now - state.lastAt > static_cast<unsigned long long>(
                                 std::max(1, maxGapMs))) {
        state.recent.clear();
    }
    if (!state.recent.empty() && now - state.lastAt < minSampleIntervalMs) {
        return countObservations(state);
    }
    state.lastAt = now;
    state.recent.emplace_back(now, matches);
    // At 250-300ms cadence, a fixed five-frame window never spans 1.5s.
    // Keep enough recent evidence to satisfy both sample and duration gates.
    while (state.recent.size() > 5 &&
           now - state.recent[1].first >= kConfirmationDurationMs) {
        state.recent.pop_front();
    }
    return countObservations(state);
}

inline bool temporalConfirmationReached(const ObservationState& state,
                                        unsigned long long now,
                                        int matchingFrames, int sampledFrames) {
    return state.recent.size() >= 5 && state.recent.back().second &&
           now >= state.recent.front().first &&
           now - state.recent.front().first >= kConfirmationDurationMs &&
           sampledFrames >= 5 && matchingFrames * 5 >= sampledFrames * 4;
}

}  // namespace eden
