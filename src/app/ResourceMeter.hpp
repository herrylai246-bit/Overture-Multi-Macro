#pragma once

#include <cstdint>
#include <string>

struct ResourceSample {
    std::uint64_t macroWorkingSetBytes = 0;
    std::uint64_t helperWorkingSetBytes = 0;
    std::uint64_t robloxWorkingSetBytes = 0;
    int robloxCount = 0;
    double macroCpuPercent = 0;
    double helperCpuPercent = 0;
    double robloxCpuPercent = 0;
};

namespace resource_meter {

ResourceSample sample();
std::wstring formatLine(const ResourceSample& sample);

}  // namespace resource_meter
