#pragma once

#include <cstdint>
#include <cstdlib>
#include <vector>

namespace roblox_log {

struct Process {
    unsigned long processId = 0;
    std::int64_t creationFileTime = 0;
};

inline constexpr std::int64_t kMaxLogStartSkew = 15 * 10000000LL;

struct ProcessMatch {
    const Process* process = nullptr;
    std::int64_t skew = kMaxLogStartSkew + 1;
    bool ambiguous = false;
};

inline ProcessMatch closestProcess(std::int64_t logCreation,
                                   const std::vector<Process>& processes) {
    ProcessMatch match;
    if (logCreation <= 0) return match;
    for (const Process& process : processes) {
        if (process.creationFileTime <= 0) continue;
        const std::int64_t skew = std::llabs(process.creationFileTime - logCreation);
        if (skew < match.skew) {
            match = {&process, skew, false};
        } else if (match.process && skew == match.skew) {
            match.ambiguous = true;
        }
    }
    return match;
}

}  // namespace roblox_log
