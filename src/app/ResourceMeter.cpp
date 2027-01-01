#define NOMINMAX
#include "ResourceMeter.hpp"

#include <windows.h>
#include <psapi.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cwctype>
#include <map>
#include <string>
#include <vector>

namespace resource_meter {
namespace {

std::uint64_t fileTimeToU64(FILETIME time) {
    ULARGE_INTEGER value{};
    value.LowPart = time.dwLowDateTime;
    value.HighPart = time.dwHighDateTime;
    return value.QuadPart;
}

std::wstring fileNameOf(DWORD processId) {
    HANDLE process =
        OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, processId);
    if (!process) return {};
    wchar_t path[MAX_PATH]{};
    DWORD pathLength = MAX_PATH;
    const bool ok = QueryFullProcessImageNameW(process, 0, path, &pathLength);
    CloseHandle(process);
    if (!ok) return {};
    std::wstring name(path, pathLength);
    const size_t slash = name.find_last_of(L"\\/");
    if (slash != std::wstring::npos) name.erase(0, slash + 1);
    std::transform(name.begin(), name.end(), name.begin(),
                   [](wchar_t character) {
                       return static_cast<wchar_t>(std::towlower(character));
                   });
    return name;
}

std::uint64_t workingSetBytes(HANDLE process) {
    PROCESS_MEMORY_COUNTERS counters{};
    counters.cb = sizeof(counters);
    if (!GetProcessMemoryInfo(process, &counters, sizeof(counters))) return 0;
    return static_cast<std::uint64_t>(counters.WorkingSetSize);
}

double cpuPercentFor(HANDLE process, DWORD processId) {
    static std::map<DWORD, std::pair<std::uint64_t, std::uint64_t>> lastTimes;
    FILETIME created{};
    FILETIME exited{};
    FILETIME kernel{};
    FILETIME user{};
    if (!GetProcessTimes(process, &created, &exited, &kernel, &user)) {
        return 0;
    }
    FILETIME now{};
    GetSystemTimeAsFileTime(&now);
    const std::uint64_t procNow = fileTimeToU64(kernel) + fileTimeToU64(user);
    const std::uint64_t wallNow = fileTimeToU64(now);
    auto& previous = lastTimes[processId];
    double percent = 0;
    if (previous.second != 0 && wallNow > previous.second) {
        SYSTEM_INFO info{};
        GetSystemInfo(&info);
        const int processors = std::max(1, static_cast<int>(info.dwNumberOfProcessors));
        percent = 100.0 * static_cast<double>(procNow - previous.first) /
                  static_cast<double>(wallNow - previous.second) /
                  static_cast<double>(processors);
        percent = std::clamp(percent, 0.0, 100.0);
    }
    previous.first = procNow;
    previous.second = wallNow;
    return percent;
}

std::wstring formatBytes(std::uint64_t bytes) {
    wchar_t text[32]{};
    if (bytes >= 1024ull * 1024ull * 1024ull) {
        swprintf_s(text, L"%.1f GB",
                   static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0));
    } else {
        swprintf_s(text, L"%.0f MB",
                   static_cast<double>(bytes) / (1024.0 * 1024.0));
    }
    return text;
}

}  // namespace

ResourceSample sample() {
    static ResourceSample cached;
    static ULONGLONG lastSampleAt = 0;
    const ULONGLONG now = GetTickCount64();
    if (lastSampleAt != 0 && now - lastSampleAt < 2500) return cached;

    ResourceSample result;
    result.macroWorkingSetBytes = workingSetBytes(GetCurrentProcess());
    result.macroCpuPercent = cpuPercentFor(GetCurrentProcess(), GetCurrentProcessId());

    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) {
        cached = result;
        lastSampleAt = now;
        return result;
    }

    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (Process32FirstW(snapshot, &entry)) {
        do {
            const std::wstring name = fileNameOf(entry.th32ProcessID);
            const bool roblox = name == L"robloxplayerbeta.exe";
            const bool helper = name == L"overturecapturehelper.exe";
            if (!roblox && !helper) continue;
            HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION |
                                             PROCESS_QUERY_INFORMATION,
                                         FALSE, entry.th32ProcessID);
            if (!process) {
                process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE,
                                      entry.th32ProcessID);
            }
            if (!process) continue;
            const std::uint64_t working = workingSetBytes(process);
            const double cpu = cpuPercentFor(process, entry.th32ProcessID);
            CloseHandle(process);
            if (roblox) {
                result.robloxWorkingSetBytes += working;
                result.robloxCpuPercent += cpu;
                ++result.robloxCount;
            } else {
                result.helperWorkingSetBytes += working;
                result.helperCpuPercent += cpu;
            }
        } while (Process32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);

    result.robloxCpuPercent = std::clamp(result.robloxCpuPercent, 0.0, 100.0);
    cached = result;
    lastSampleAt = now;
    return result;
}

std::wstring formatLine(const ResourceSample& sample) {
    wchar_t line[256]{};
    swprintf_s(line,
               L"本程式 %s（%.0f%%）　擷取助手 %s　Roblox %s ／ %d 個視窗（%.0f%%）",
               formatBytes(sample.macroWorkingSetBytes).c_str(),
               sample.macroCpuPercent,
               formatBytes(sample.helperWorkingSetBytes).c_str(),
               formatBytes(sample.robloxWorkingSetBytes).c_str(),
               sample.robloxCount, sample.robloxCpuPercent);
    return line;
}

}  // namespace resource_meter
