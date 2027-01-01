#include "MultiRobloxLogWatcher.hpp"

#include <windows.h>
#include <tlhelp32.h>

#include <cstdlib>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <regex>
#include <set>
#include <string>
#include <vector>

#include "RobloxLogProcessMatch.hpp"
#include "../common/Util.hpp"

namespace {

constexpr int64_t kDiscoveryIntervalMs = 2000;
constexpr int64_t kFileTimeTicksPerSecond = 10000000LL;
// Tray/systray logs on Roblox 0.742 are ~5–6 KB. The old 2 KB cap let those
// files through, so detection attached a log that never gets a join line.
constexpr std::uintmax_t kNonGameLogReadCap = 32 * 1024;
constexpr int64_t kUntimedProcessLogFreshnessSeconds = 60;

int64_t currentFileTime() {
    FILETIME fileTime{};
    GetSystemTimeAsFileTime(&fileTime);
    ULARGE_INTEGER value{};
    value.LowPart = fileTime.dwLowDateTime;
    value.HighPart = fileTime.dwHighDateTime;
    return static_cast<int64_t>(value.QuadPart);
}

int64_t processCreationFileTime(DWORD processId) {
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE,
                                 processId);
    if (!process) return 0;

    FILETIME created{};
    FILETIME exited{};
    FILETIME kernel{};
    FILETIME user{};
    const bool read = GetProcessTimes(process, &created, &exited, &kernel,
                                      &user) != FALSE;
    CloseHandle(process);
    if (!read) return 0;

    ULARGE_INTEGER value{};
    value.LowPart = created.dwLowDateTime;
    value.HighPart = created.dwHighDateTime;
    return static_cast<int64_t>(value.QuadPart);
}

std::vector<roblox_log::Process> runningRobloxProcesses() {
    std::vector<roblox_log::Process> processes;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return processes;

    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (Process32FirstW(snapshot, &entry)) {
        do {
            if (_wcsicmp(entry.szExeFile, L"RobloxPlayerBeta.exe") != 0) {
                continue;
            }
            const int64_t processTime =
                processCreationFileTime(entry.th32ProcessID);
            // Keep the process even when OpenProcess/GetProcessTimes is
            // denied (anti-cheat, handle pressure): a live client whose log
            // never attaches is worse than a conservative time-less match.
            processes.push_back({entry.th32ProcessID, processTime});
        } while (Process32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
    return processes;
}

const roblox_log::Process* soleUntimedProcess(
    const std::vector<roblox_log::Process>& processes,
    const std::set<DWORD>& excludedProcessIds) {
    const roblox_log::Process* match = nullptr;
    for (const auto& process : processes) {
        if (process.creationFileTime != 0 || excludedProcessIds.count(process.processId)) {
            continue;
        }
        if (match) return nullptr;
        match = &process;
    }
    return match;
}

bool isNonGameLog(const RobloxLogFile& file) {
    const std::wstring name = std::filesystem::path(file.path).filename().wstring();
    if (name.find(L"CrashHandler") != std::wstring::npos) return true;

    std::error_code error;
    const std::uintmax_t size = std::filesystem::file_size(file.path, error);
    if (error) return false;
    // A joined client log is much larger than a tray or crashpad file. Do not
    // reread those on every discovery pass.
    if (size > kNonGameLogReadCap) return false;

    std::ifstream input(file.path.c_str(), std::ios::binary);
    if (!input) return false;
    std::string contents;
    contents.resize(static_cast<size_t>(size));
    input.read(contents.data(), static_cast<std::streamsize>(size));
    contents.resize(static_cast<size_t>(input.gcount()));
    if (contents.find("GameJoinLoadTime") != std::string::npos ||
        contents.find("Joining game") != std::string::npos ||
        contents.find("[BloxstrapRPC]") != std::string::npos) {
        return false;
    }
    return contents.find("[FLog::RobloxStarter]") != std::string::npos ||
           contents.find("[FLog::Systray]") != std::string::npos ||
           contents.find("[FLog::CrashpadHandlerLog]") != std::string::npos;
}

bool isTestLog(const std::wstring& path) {
    return path.find(L"ZZTEST_") != std::wstring::npos;
}

std::string userIdNearEndOfLog(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) return {};
    input.seekg(0, std::ios::end);
    const std::streamoff size = input.tellg();
    if (size <= 0) return {};
    const std::streamoff readFrom =
        size > (512 * 1024) ? size - (512 * 1024) : 0;
    input.seekg(readFrom, std::ios::beg);
    const std::string contents((std::istreambuf_iterator<char>(input)),
                               std::istreambuf_iterator<char>());
    static const std::regex pattern(R"(userid:(\d+))", std::regex::icase);
    std::string latest;
    for (std::sregex_iterator it(contents.begin(), contents.end(), pattern),
         end;
         it != end; ++it) {
        latest = (*it)[1].str();
    }
    return latest;
}

enum class SnapshotPidStatus {
    Failed,
    Missing,
    Present,
};

SnapshotPidStatus robloxPlayerPidStatus(DWORD processId) {
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return SnapshotPidStatus::Failed;

    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (!Process32FirstW(snapshot, &entry)) {
        CloseHandle(snapshot);
        return SnapshotPidStatus::Failed;
    }
    SnapshotPidStatus status = SnapshotPidStatus::Missing;
    do {
        if (entry.th32ProcessID == processId &&
            _wcsicmp(entry.szExeFile, L"RobloxPlayerBeta.exe") == 0) {
            status = SnapshotPidStatus::Present;
            break;
        }
    } while (Process32NextW(snapshot, &entry));
    CloseHandle(snapshot);
    return status;
}

bool processIsRunning(DWORD processId, int64_t expectedCreationFileTime) {
    if (processId == 0) return false;
    HANDLE process =
        OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, processId);
    if (!process) {
        // Anti-cheat / handle pressure can deny OpenProcess on a live player.
        // Toolhelp still listing RobloxPlayerBeta.exe means it is running;
        // a failed snapshot must not detach, or discovery will flap every 2s.
        const SnapshotPidStatus status = robloxPlayerPidStatus(processId);
        if (status == SnapshotPidStatus::Failed) return true;
        return status == SnapshotPidStatus::Present;
    }
    DWORD exitCode = 0;
    if (!GetExitCodeProcess(process, &exitCode)) {
        CloseHandle(process);
        return robloxPlayerPidStatus(processId) != SnapshotPidStatus::Missing;
    }
    if (exitCode != STILL_ACTIVE) {
        CloseHandle(process);
        return false;
    }
    if (expectedCreationFileTime == 0) {
        CloseHandle(process);
        return true;
    }
    FILETIME created{};
    FILETIME exited{};
    FILETIME kernel{};
    FILETIME user{};
    if (!GetProcessTimes(process, &created, &exited, &kernel, &user)) {
        CloseHandle(process);
        return true;
    }
    ULARGE_INTEGER value{};
    value.LowPart = created.dwLowDateTime;
    value.HighPart = created.dwHighDateTime;
    CloseHandle(process);
    return static_cast<int64_t>(value.QuadPart) == expectedCreationFileTime;
}

} // namespace

bool MultiRobloxLogWatcher::start(BiomeCallback onBiome,
                                  ClientCallback onClientAdded,
                                  ClientCallback onClientRemoved,
                                  DisconnectCallback onDisconnect) {
    stop();
    onBiome_ = std::move(onBiome);
    onClientAdded_ = std::move(onClientAdded);
    onClientRemoved_ = std::move(onClientRemoved);
    onDisconnect_ = std::move(onDisconnect);
    startedFileTime_ = currentFileTime();
    nextDiscoveryMs_ = 0;
    running_ = true;
    discover();
    // Live clients are already bound. Skip the first poll's rediscover so a
    // restamped log or OpenProcess blip cannot immediately detach+reattach.
    // Empty start keeps nextDiscoveryMs_ at 0 so tests that write logs after
    // start() still attach on the first poll.
    if (!clients_.empty()) {
        nextDiscoveryMs_ = util::nowMs() + kDiscoveryIntervalMs;
    }
    return true;
}

void MultiRobloxLogWatcher::stop() {
    for (auto& [path, client] : clients_) {
        client->watcher.stop();
    }
    clients_.clear();
    onBiome_ = nullptr;
    onClientAdded_ = nullptr;
    onClientRemoved_ = nullptr;
    onDisconnect_ = nullptr;
    running_ = false;
}

RobloxClientInfo MultiRobloxLogWatcher::infoFor(const Client& client) const {
    RobloxClientInfo info;
    info.logPath = client.path;
    info.logName = client.watcher.currentLogName();
    info.processId = client.processId;
    info.processCreationFileTime = client.processCreationFileTime;
    info.logCreatedFileTime = client.watcher.currentFileTime();
    info.sessionGeneration = client.watcher.sessionGeneration();
    info.join = client.watcher.joinInfo();
    info.lastDisconnect = client.watcher.lastDisconnect();
    info.currentBiome = client.watcher.currentBiome();
    info.linesRead = client.watcher.totalLinesRead();
    info.rpcLinesSeen = client.watcher.rpcLinesSeen();
    info.lastLineAtMs = client.watcher.lastLineAtMs();
    info.lastPolledAtMs = client.watcher.lastPolledAtMs();
    return info;
}

void MultiRobloxLogWatcher::discover() {
    const auto processes = runningRobloxProcesses();
    std::set<DWORD> claimedProcessIds;
    for (const auto& [path, client] : clients_) {
        if (client->processId != 0 && !isTestLog(path)) {
            claimedProcessIds.insert(client->processId);
        }
    }

    const auto initiallyClaimed = claimedProcessIds;
    struct Candidate {
        RobloxLogFile file;
        roblox_log::ProcessMatch match;
    };
    std::vector<Candidate> candidates;
    for (RobloxLogFile& file : RobloxLogWatcher::discoverPlayerLogs()) {
        const auto existing = clients_.find(file.path);
        if (existing != clients_.end() && existing->second->watcher.matchesFile(file)) {
            continue;
        }
        const auto match = roblox_log::closestProcess(file.createdFileTime, processes);
        if (!match.process && existing == clients_.end() && !isTestLog(file.path) &&
            currentFileTime() - file.modifiedFileTime >
                kUntimedProcessLogFreshnessSeconds * kFileTimeTicksPerSecond) {
            continue;
        }
        candidates.push_back({std::move(file), match});
    }
    // Log discovery orders files by last write. Use the closest startup times
    // first so a noisy old log cannot take the PID of a better-matched log.
    std::stable_sort(candidates.begin(), candidates.end(),
        [](const Candidate& left, const Candidate& right) {
            return left.match.skew < right.match.skew;
        });

    for (const Candidate& candidate : candidates) {
        const RobloxLogFile& file = candidate.file;
        auto existing = clients_.find(file.path);
        if (existing != clients_.end()) {
            Client* liveClient = existing->second.get();
            const bool silentRebind =
                !isTestLog(file.path) && liveClient->processId != 0 &&
                processIsRunning(liveClient->processId,
                                 liveClient->processCreationFileTime);
            if (silentRebind) {
                // Same live PID, new NTFS identity or restamped FindFirstFile
                // time. Rebind the tail without firing add/remove, and without
                // replaying biomes. ZZTEST_ replacement tests still remove+add.
                if (liveClient->watcher.startFile(
                        file.path, false,
                        [this, liveClient](const BiomeEvent& event) {
                            if (onBiome_) onBiome_(infoFor(*liveClient), event);
                        },
                        [this, liveClient](const DisconnectEvent& event) {
                            if (onDisconnect_) {
                                onDisconnect_(infoFor(*liveClient), event);
                            }
                        })) {
                    continue;
                }
            }

            // The path was reused for a different file. Retire the old
            // watcher before attaching the replacement so stale join/biome
            // state cannot leak into the new Roblox session.
            RobloxClientInfo removed = infoFor(*existing->second);
            const DWORD oldProcessId = existing->second->processId;
            existing->second->watcher.stop();
            clients_.erase(existing);
            claimedProcessIds.erase(oldProcessId);
            if (onClientRemoved_) onClientRemoved_(removed);
        }

        const bool createdAfterStart = file.createdFileTime >= startedFileTime_;
        // Tray and crashpad logs never grow a join line. Attaching them leaves
        // the client stuck on "waiting for join info" and can claim the PID
        // that belongs to the real Player log. Re-check next discovery so a
        // tray log that later joins is picked up once "Joining game" appears.
        if (isNonGameLog(file)) continue;

        DWORD processId = 1;
        int64_t processCreationFileTime = 0;
        if (!isTestLog(file.path)) {
            if (candidate.match.ambiguous) continue;
            const auto* match = candidate.match.process;
            if (!match && currentFileTime() - file.modifiedFileTime <=
                    kUntimedProcessLogFreshnessSeconds * kFileTimeTicksPerSecond) {
                match = soleUntimedProcess(processes, claimedProcessIds);
            }
            if (!match) continue;

            processId = match->processId;
            processCreationFileTime = match->creationFileTime;
            if (claimedProcessIds.count(processId)) {
                // Never fall back to a different PID just because the nearest
                // one is taken. Do not replace a binding made in this pass.
                if (!initiallyClaimed.count(processId)) continue;
                auto claimed = std::find_if(
                    clients_.begin(), clients_.end(),
                    [processId, processCreationFileTime](const auto& entry) {
                        return entry.second->processId == processId &&
                               entry.second->processCreationFileTime == processCreationFileTime;
                    });
                if (claimed == clients_.end() ||
                    file.createdFileTime <=
                        claimed->second->watcher.currentFileTime()) {
                    continue;
                }
                // A newer log from a different account must not inherit this
                // live PID. That rematch closed the wrong Roblox during
                // 8-account launch.
                const std::string oldUserId =
                    claimed->second->watcher.joinInfo().userId;
                const std::string newUserId = userIdNearEndOfLog(file.path);
                if (!oldUserId.empty() && newUserId != oldUserId) continue;
                const int64_t oldDifference = std::llabs(
                    processCreationFileTime -
                    claimed->second->watcher.currentFileTime());
                const int64_t newDifference = std::llabs(
                    processCreationFileTime - file.createdFileTime);
                if (oldUserId.empty() && oldDifference <= newDifference) {
                    continue;
                }
                // A single Roblox process may create a newer Player log after
                // reconnecting. Replace the old path instead of silently
                // dropping the new session.
                RobloxClientInfo removed = infoFor(*claimed->second);
                claimed->second->watcher.stop();
                clients_.erase(claimed);
                claimedProcessIds.erase(processId);
                if (onClientRemoved_) onClientRemoved_(removed);
            }
        }

        auto client = std::make_unique<Client>();
        client->path = file.path;
        client->processId = processId;
        client->processCreationFileTime = processCreationFileTime;
        Client* raw = client.get();

        // Existing files bootstrap join metadata but seek biome processing to
        // EOF; fresh client logs are read from their beginning because every
        // line in them happened after detection began.
        if (!client->watcher.startFile(
                file.path, createdAfterStart,
                [this, raw](const BiomeEvent& event) {
                    if (onBiome_) onBiome_(infoFor(*raw), event);
                },
                [this, raw](const DisconnectEvent& event) {
                    if (onDisconnect_) onDisconnect_(infoFor(*raw), event);
                })) {
            continue;
        }

        auto [it, inserted] =
            clients_.emplace(file.path, std::move(client));
        if (inserted && onClientAdded_) {
            onClientAdded_(infoFor(*it->second));
        }
        if (inserted && !isTestLog(file.path)) {
            claimedProcessIds.insert(processId);
        }
    }
}

void MultiRobloxLogWatcher::poll() {
    if (!running_) return;

    for (auto it = clients_.begin(); it != clients_.end();) {
        if (!isTestLog(it->first) &&
            !processIsRunning(it->second->processId,
                              it->second->processCreationFileTime)) {
            RobloxClientInfo removed = infoFor(*it->second);
            it->second->watcher.stop();
            it = clients_.erase(it);
            if (onClientRemoved_) onClientRemoved_(removed);
            continue;
        }
        ++it;
    }

    const int64_t now = util::nowMs();
    if (now >= nextDiscoveryMs_) {
        nextDiscoveryMs_ = now + kDiscoveryIntervalMs;
        discover();
    }

    for (auto& [path, client] : clients_) {
        client->watcher.poll();
    }
}

std::vector<RobloxClientInfo> MultiRobloxLogWatcher::clients() const {
    std::vector<RobloxClientInfo> result;
    result.reserve(clients_.size());
    for (const auto& [path, client] : clients_) {
        result.push_back(infoFor(*client));
    }
    return result;
}
