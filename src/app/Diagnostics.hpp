#pragma once

#include <string>
#include <vector>
#include <cstddef>

#include "../accounts/AccountStore.hpp"
#include "../detection/DetectionEngine.hpp"

namespace diagnostics {

inline constexpr std::size_t kMaxRecentLogLines = 1000;
// Stamp when received, not when exported, so later exports retain event order.
std::string timestampLog(const std::string& message);

// Writes a cookie-free JSON diagnostic report. Secrets such as cookies,
// webhook URLs, and private-server link values are intentionally omitted.
bool exportSafeFile(const std::string& path, const Config& config,
                    const AccountStore& accounts,
                    const DetectionSnapshot& snapshot,
                    const std::vector<std::string>& recentLogs,
                    std::string& error, std::size_t discardedLogLines = 0);

}  // namespace diagnostics
