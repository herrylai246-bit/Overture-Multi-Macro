#pragma once

#include <algorithm>
#include <cstdint>
#include <map>
#include <string>

namespace diagnostics {

// Each status category has its own interval. Interleaved status messages must
// not reset another category's timer. A client's session owns this object, so
// replacing the session also allows the first message for the new connection.
class RepeatedLogThrottle {
public:
    bool allow(const std::string& key, std::int64_t nowMs,
               std::int64_t intervalMs) {
        const auto found = lastLoggedAt_.find(key);
        if (found != lastLoggedAt_.end()) {
            const auto previous = found->second;
            if (nowMs >= previous && nowMs - previous < intervalMs) return false;
            found->second = nowMs;
            return true;
        }
        // Keep storage bounded even if a caller accidentally uses changing
        // details (such as a job ID) as part of its category.
        if (lastLoggedAt_.size() >= kMaxKeys) {
            const auto oldest = std::min_element(
                lastLoggedAt_.begin(), lastLoggedAt_.end(),
                [](const auto& left, const auto& right) {
                    return left.second < right.second;
                });
            lastLoggedAt_.erase(oldest);
        }
        lastLoggedAt_.emplace(key, nowMs);
        return true;
    }

private:
    static constexpr std::size_t kMaxKeys = 32;
    std::map<std::string, std::int64_t> lastLoggedAt_;
};

} // namespace diagnostics
