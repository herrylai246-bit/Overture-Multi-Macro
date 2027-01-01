#include "AccountLauncher.hpp"
#include "LaunchPolicy.hpp"
#include <windows.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <tlhelp32.h>

#include "../roblox/RobloxClientPrefs.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <map>
#include <mutex>
#include <optional>
#include <regex>
#include <set>
#include <thread>
#include <utility>

#include "../automation/CursorClick.hpp"
#include "../detection/AccountAutomationGate.hpp"
#include "../automation/DailyClaim.hpp"
#include "../common/Http.hpp"
#include "../common/Json.hpp"
#include "../automation/PlayClick.hpp"
#include "../automation/RobloxInputGuard.hpp"
#include "../automation/RobloxInputCoordinator.hpp"
#include "../roblox/RobloxLogWatcher.hpp"
#include "../common/Util.hpp"
#include "../capture/WindowCapture.hpp"

namespace {

struct ServerTarget {
    std::string placeId;
    std::string linkCode;
    bool requiresUserAction = false;
};

std::vector<http::Header> authHeaders(const std::string& cookie,
                                      const std::string& csrf = {}) {
    std::vector<http::Header> headers = {
        {"Cookie", ".ROBLOSECURITY=" + cookie},
        {"Origin", "https://www.roblox.com"},
        {"Referer", "https://www.roblox.com/"},
        {"Accept", "application/json, text/plain, */*"},
        {"Accept-Language", "en-US,en;q=0.9"},
        {"User-Agent",
         "Mozilla/5.0 (Windows NT 10.0; Win64; x64) "
         "AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 "
         "Safari/537.36"}};
    if (!csrf.empty()) headers.push_back({"X-CSRF-TOKEN", csrf});
    return headers;
}

std::string normalizeCookie(std::string cookie) {
    cookie = util::trim(cookie);
    const std::string marker = ".ROBLOSECURITY=";
    const size_t markerPosition = cookie.find(marker);
    if (markerPosition != std::string::npos) {
        cookie.erase(0, markerPosition + marker.size());
    }
    const size_t attributes = cookie.find(';');
    if (attributes != std::string::npos) cookie.resize(attributes);
    cookie = util::trim(cookie);
    if (cookie.size() >= 2 && cookie.front() == '"' &&
        cookie.back() == '"') {
        cookie = cookie.substr(1, cookie.size() - 2);
    }
    return util::trim(cookie);
}

struct TicketResponse {
    std::string value;
    int status = 0;
};

struct RobloxProcessSnapshot {
    std::set<DWORD> players;
    std::set<DWORD> installers;
    bool complete = false;
};

bool terminateProcess(
    DWORD processId, int64_t expectedCreationFileTime = 0,
    const std::function<bool()>& shouldCancel = {});

int64_t processCreationFileTime(DWORD processId) {
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE,
                                 processId);
    if (!process) return 0;

    FILETIME created{};
    FILETIME exited{};
    FILETIME kernel{};
    FILETIME user{};
    const bool read =
        GetProcessTimes(process, &created, &exited, &kernel, &user) != FALSE;
    CloseHandle(process);
    if (!read) return 0;

    ULARGE_INTEGER value{};
    value.LowPart = created.dwLowDateTime;
    value.HighPart = created.dwHighDateTime;
    return static_cast<int64_t>(value.QuadPart);
}

struct RobloxLogSnapshot {
    std::map<std::filesystem::path, std::uintmax_t> sizes;
};

RobloxProcessSnapshot robloxProcesses() {
    RobloxProcessSnapshot result;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return result;

    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (Process32FirstW(snapshot, &entry)) {
        do {
            if (_wcsicmp(entry.szExeFile, L"RobloxPlayerBeta.exe") == 0) {
                result.players.insert(entry.th32ProcessID);
            } else if (_wcsicmp(entry.szExeFile,
                                L"RobloxPlayerInstaller.exe") == 0 ||
                       _wcsicmp(entry.szExeFile,
                                L"RobloxPlayerLauncher.exe") == 0) {
                // Launcher/installer both tear down other RobloxPlayerBeta
                // sessions during an update — treat them the same for multi.
                result.installers.insert(entry.th32ProcessID);
            }
        } while (Process32NextW(snapshot, &entry));
    }
    result.complete = GetLastError() == ERROR_NO_MORE_FILES;
    CloseHandle(snapshot);
    return result;
}

// Parallel Start All / mass rejoin used to race on "first new visible PID":
// two launches could both claim the same window and leave another account
// without Start. Claim PIDs atomically for the life of that process.
std::mutex g_claimedPlayerMutex;
std::set<DWORD> g_claimedPlayerPids;

// PIDs we are closing on purpose (mass AFK rejoin). Peer-wipe detection must
// ignore these — otherwise account B's intentional close aborts account A's
// in-flight launch and leaves A stuck on the Play button.
std::mutex g_intentionalCloseMutex;
std::set<DWORD> g_intentionalClosePids;

void markIntentionalPlayerClose(DWORD processId) {
    if (processId == 0) return;
    std::lock_guard<std::mutex> lock(g_intentionalCloseMutex);
    g_intentionalClosePids.insert(processId);
}

void clearIntentionalPlayerClose(DWORD processId) {
    if (processId == 0) return;
    std::lock_guard<std::mutex> lock(g_intentionalCloseMutex);
    g_intentionalClosePids.erase(processId);
}

bool isIntentionalPlayerClose(DWORD processId) {
    std::lock_guard<std::mutex> lock(g_intentionalCloseMutex);
    return g_intentionalClosePids.count(processId) != 0;
}

void pruneIntentionalPlayerCloses(const std::set<DWORD>& livePlayers) {
    std::lock_guard<std::mutex> lock(g_intentionalCloseMutex);
    for (auto it = g_intentionalClosePids.begin();
         it != g_intentionalClosePids.end();) {
        if (livePlayers.count(*it) == 0) {
            it = g_intentionalClosePids.erase(it);
        } else {
            ++it;
        }
    }
}

// One Roblox session per account. Retries / overlapping Start+rejoin used to
// open a second client with the same cookie ("account conflicting").
std::mutex g_userLaunchMutexGate;
std::map<std::string, std::shared_ptr<std::mutex>> g_userLaunchMutexes;
std::mutex g_trackedClientsMutex;
struct TrackedAccountClient {
    DWORD processId = 0;
    int64_t processCreationFileTime = 0;
};
std::map<std::string, std::vector<TrackedAccountClient>> g_trackedClientsByUserId;

std::shared_ptr<std::mutex> userLaunchMutexFor(const std::string& userId) {
    const std::string key = userId.empty() ? std::string("_anon") : userId;
    std::lock_guard<std::mutex> lock(g_userLaunchMutexGate);
    auto& slot = g_userLaunchMutexes[key];
    if (!slot) slot = std::make_shared<std::mutex>();
    return slot;
}

void unclaimPlayerPid(DWORD processId) {
    if (processId == 0) return;
    std::lock_guard<std::mutex> lock(g_claimedPlayerMutex);
    g_claimedPlayerPids.erase(processId);
}

void rememberLaunchedClientForUser(const std::string& userId, DWORD processId,
                                   int64_t created) {
    if (userId.empty() || processId == 0 || created <= 0 ||
        processCreationFileTime(processId) != created) {
        return;
    }
    // The launcher already knows the requested account before the watcher
    // sees its first join. Carry an existing account pause into this exact
    // replacement process before any Start / Daily Rewards task can run.
    account_automation::gate().updateClients({{processId, created, userId}});
    std::lock_guard<std::mutex> lock(g_trackedClientsMutex);
    auto& list = g_trackedClientsByUserId[userId];
    for (const TrackedAccountClient& existing : list) {
        if (existing.processId == processId &&
            existing.processCreationFileTime == created) {
            return;
        }
    }
    list.push_back({processId, created});
}

// Clients this process has either clicked past Start, or is still trying to
// click. Retries, conflict wipes, and other accounts must not close them.
struct ProtectedClient {
    DWORD processId = 0;
    int64_t processCreationFileTime = 0;
    bool waitForPlay = true;
};

std::mutex g_launchStateMutex;
std::map<std::string, int> g_launchInProgressCount;
std::map<std::string, ProtectedClient> g_titleClientByUserId;
std::map<std::string, ProtectedClient> g_playActivatedByUserId;
std::set<DWORD> g_playSequences;
std::multiset<int64_t> g_pendingPlayDispatches;

// Reserve Start before Roblox can create the new client. Process creation
// time keeps the reservation from blocking items in older, ready clients.
class PlayDispatchGuard {
public:
    explicit PlayDispatchGuard(bool clickPlay) {
        if (!clickPlay) return;
        FILETIME now{};
        GetSystemTimeAsFileTime(&now);
        ULARGE_INTEGER time{};
        time.LowPart = now.dwLowDateTime;
        time.HighPart = now.dwHighDateTime;
        std::lock_guard<std::mutex> lock(g_launchStateMutex);
        dispatch_ = g_pendingPlayDispatches.insert(
            static_cast<int64_t>(time.QuadPart));
    }

    ~PlayDispatchGuard() {
        if (!dispatch_) return;
        std::lock_guard<std::mutex> lock(g_launchStateMutex);
        g_pendingPlayDispatches.erase(*dispatch_);
    }

    PlayDispatchGuard(const PlayDispatchGuard&) = delete;
    PlayDispatchGuard& operator=(const PlayDispatchGuard&) = delete;

private:
    std::optional<std::multiset<int64_t>::iterator> dispatch_;
};

class PlaySequenceGuard {
public:
    explicit PlaySequenceGuard(DWORD processId) : processId_(processId) {
        std::lock_guard<std::mutex> lock(g_launchStateMutex);
        active_ = g_playSequences.insert(processId_).second;
    }
    ~PlaySequenceGuard() {
        if (!active_) return;
        std::lock_guard<std::mutex> lock(g_launchStateMutex);
        g_playSequences.erase(processId_);
    }
    bool active() const { return active_; }

private:
    DWORD processId_;
    bool active_ = false;
};

bool clientStillRunning(DWORD processId, int64_t created) {
    if (processId == 0 || created == 0) return false;
    if (robloxProcesses().players.count(processId) == 0) return false;
    const int64_t actual = processCreationFileTime(processId);
    if (actual == 0) return true;
    return actual == created;
}

void eraseExitedClients(std::map<std::string, ProtectedClient>& clients) {
    for (auto it = clients.begin(); it != clients.end();) {
        if (!clientStillRunning(it->second.processId,
                                it->second.processCreationFileTime)) {
            it = clients.erase(it);
        } else {
            ++it;
        }
    }
}

bool isProtectedClient(DWORD processId, int64_t created) {
    if (processId == 0 || created == 0) return false;
    std::lock_guard<std::mutex> lock(g_launchStateMutex);
    eraseExitedClients(g_titleClientByUserId);
    eraseExitedClients(g_playActivatedByUserId);
    for (const auto& entry : g_titleClientByUserId) {
        if (entry.second.processId == processId &&
            entry.second.processCreationFileTime == created) {
            return true;
        }
    }
    for (const auto& entry : g_playActivatedByUserId) {
        if (entry.second.processId == processId &&
            entry.second.processCreationFileTime == created) {
            return true;
        }
    }
    return false;
}

bool sameClient(const ProtectedClient& client, DWORD processId,
                int64_t created) {
    return client.processId == processId &&
           client.processCreationFileTime == created;
}

void rememberTitleClient(const std::string& userId, DWORD processId,
                         int64_t created, bool waitForPlay = true) {
    if (userId.empty() || processId == 0 || created == 0) return;
    std::lock_guard<std::mutex> lock(g_launchStateMutex);
    const auto activated = g_playActivatedByUserId.find(userId);
    if (activated != g_playActivatedByUserId.end() &&
        sameClient(activated->second, processId, created)) return;
    auto& title = g_titleClientByUserId[userId];
    title = {processId, created,
             waitForPlay || (sameClient(title, processId, created) &&
                             title.waitForPlay)};
}

void markTitleClientObserved(DWORD processId, int64_t created) {
    std::lock_guard<std::mutex> lock(g_launchStateMutex);
    for (auto& entry : g_titleClientByUserId) {
        if (sameClient(entry.second, processId, created)) {
            entry.second.waitForPlay = true;
        }
    }
}

void markPlayActivatedClient(DWORD processId, int64_t created) {
    std::lock_guard<std::mutex> lock(g_launchStateMutex);
    for (auto title = g_titleClientByUserId.begin();
         title != g_titleClientByUserId.end();) {
        if (sameClient(title->second, processId, created)) {
            g_playActivatedByUserId[title->first] = title->second;
            title = g_titleClientByUserId.erase(title);
        } else {
            ++title;
        }
    }
}

bool runningTitleClient(const std::string& userId, DWORD& processId,
                        int64_t& created) {
    if (userId.empty()) return false;
    std::lock_guard<std::mutex> lock(g_launchStateMutex);
    eraseExitedClients(g_titleClientByUserId);
    const auto it = g_titleClientByUserId.find(userId);
    if (it == g_titleClientByUserId.end()) return false;
    processId = it->second.processId;
    created = it->second.processCreationFileTime;
    return true;
}

bool runningPlayActivatedClient(const std::string& userId, DWORD& processId,
                                int64_t& created) {
    if (userId.empty()) return false;
    std::lock_guard<std::mutex> lock(g_launchStateMutex);
    eraseExitedClients(g_playActivatedByUserId);
    const auto it = g_playActivatedByUserId.find(userId);
    if (it == g_playActivatedByUserId.end()) return false;
    processId = it->second.processId;
    created = it->second.processCreationFileTime;
    return true;
}

bool launchInProgressForUserId(const std::string& userId) {
    if (userId.empty()) return false;
    std::lock_guard<std::mutex> lock(g_launchStateMutex);
    const auto it = g_launchInProgressCount.find(userId);
    return it != g_launchInProgressCount.end() && it->second > 0;
}

bool playActivatedClientIs(DWORD processId, int64_t created) {
    if (processId == 0 || created == 0) return false;
    std::lock_guard<std::mutex> lock(g_launchStateMutex);
    eraseExitedClients(g_playActivatedByUserId);
    for (const auto& entry : g_playActivatedByUserId) {
        if (entry.second.processId == processId &&
            entry.second.processCreationFileTime == created) {
            return true;
        }
    }
    return false;
}

class LaunchInProgressGuard {
public:
    explicit LaunchInProgressGuard(const std::string& userId)
        : userId_(userId) {
        if (userId_.empty()) return;
        std::lock_guard<std::mutex> lock(g_launchStateMutex);
        ++g_launchInProgressCount[userId_];
    }

    ~LaunchInProgressGuard() {
        if (userId_.empty()) return;
        std::lock_guard<std::mutex> lock(g_launchStateMutex);
        const auto it = g_launchInProgressCount.find(userId_);
        if (it == g_launchInProgressCount.end()) return;
        if (--it->second <= 0) g_launchInProgressCount.erase(it);
    }

    LaunchInProgressGuard(const LaunchInProgressGuard&) = delete;
    LaunchInProgressGuard& operator=(const LaunchInProgressGuard&) = delete;

private:
    std::string userId_;
};

int closeTrackedClientsForUser(
    const std::string& userId, const std::function<bool()>& shouldCancel = {}) {
    if (userId.empty()) return 0;
    std::vector<TrackedAccountClient> toClose;
    {
        std::lock_guard<std::mutex> lock(g_trackedClientsMutex);
        auto it = g_trackedClientsByUserId.find(userId);
        if (it == g_trackedClientsByUserId.end()) return 0;
        toClose = std::move(it->second);
        it->second.clear();
    }
    std::vector<TrackedAccountClient> keep;
    int closed = 0;
    for (size_t index = 0; index < toClose.size(); ++index) {
        const TrackedAccountClient& client = toClose[index];
        if (shouldCancel && shouldCancel()) {
            keep.insert(keep.end(),
                        toClose.begin() + static_cast<std::ptrdiff_t>(index),
                        toClose.end());
            break;
        }
        if (isProtectedClient(client.processId,
                              client.processCreationFileTime)) {
            keep.push_back(client);
            continue;
        }
        if (AccountLauncher::closeRobloxClient(
                client.processId, client.processCreationFileTime,
                shouldCancel)) {
            ++closed;
        }
        unclaimPlayerPid(client.processId);
    }
    if (!keep.empty()) {
        std::lock_guard<std::mutex> lock(g_trackedClientsMutex);
        auto& list = g_trackedClientsByUserId[userId];
        list.insert(list.end(), keep.begin(), keep.end());
    }
    return closed;
}

void pruneClaimedPlayerPidsLocked(const std::set<DWORD>& livePlayers) {
    for (auto it = g_claimedPlayerPids.begin();
         it != g_claimedPlayerPids.end();) {
        if (livePlayers.count(*it) == 0) {
            it = g_claimedPlayerPids.erase(it);
        } else {
            ++it;
        }
    }
}

bool tryClaimNewPlayerPid(DWORD processId,
                          const std::set<DWORD>& existingPlayers) {
    if (processId == 0 || existingPlayers.count(processId) != 0) {
        return false;
    }
    const std::set<DWORD> livePlayers = robloxProcesses().players;
    std::lock_guard<std::mutex> lock(g_claimedPlayerMutex);
    pruneClaimedPlayerPidsLocked(livePlayers);
    if (g_claimedPlayerPids.count(processId) != 0) return false;
    if (livePlayers.count(processId) == 0) return false;
    g_claimedPlayerPids.insert(processId);
    return true;
}

std::set<DWORD> claimedPlayerPidsSnapshot() {
    const std::set<DWORD> livePlayers = robloxProcesses().players;
    std::lock_guard<std::mutex> lock(g_claimedPlayerMutex);
    pruneClaimedPlayerPidsLocked(livePlayers);
    return g_claimedPlayerPids;
}

HWND visibleWindowForProcess(DWORD processId);

struct VisibleWindowSearch {
    DWORD processId = 0;
    bool found = false;
    HWND window = nullptr;
};

std::filesystem::path robloxLogDirectory() {
    wchar_t localAppData[MAX_PATH]{};
    const DWORD length = GetEnvironmentVariableW(
        L"LOCALAPPDATA", localAppData, ARRAYSIZE(localAppData));
    if (length == 0 || length >= ARRAYSIZE(localAppData)) return {};
    return std::filesystem::path(std::wstring(localAppData, length)) /
           L"Roblox" / L"logs";
}

RobloxLogSnapshot robloxLogSnapshot() {
    RobloxLogSnapshot result;
    const std::filesystem::path directory = robloxLogDirectory();
    if (directory.empty() || !std::filesystem::is_directory(directory)) {
        return result;
    }

    std::error_code error;
    for (const auto& entry :
         std::filesystem::directory_iterator(directory, error)) {
        if (error || !entry.is_regular_file(error)) continue;
        const std::wstring name = entry.path().filename().wstring();
        if (name.size() < 9 ||
            name.find(L"_last.log") == std::wstring::npos) {
            continue;
        }
        const std::uintmax_t size = entry.file_size(error);
        if (!error) result.sizes[entry.path()] = size;
        error.clear();
    }
    return result;
}

bool newLogReportsZthreadUpdate(const RobloxLogSnapshot& before) {
    const RobloxLogSnapshot after = robloxLogSnapshot();
    for (const auto& [path, size] : after.sizes) {
        const auto previous = before.sizes.find(path);
        const std::uintmax_t offset =
            previous == before.sizes.end() ? 0 : previous->second;
        if (size <= offset) continue;

        std::ifstream log(path, std::ios::binary);
        if (!log) continue;
        log.seekg(static_cast<std::streamoff>(offset));
        const std::string content((std::istreambuf_iterator<char>(log)),
                                  std::istreambuf_iterator<char>());
        if (content.find("RobloxChannel has been set to zthreadconverton1") !=
                std::string::npos &&
            content.find("updateRequired TRUE") != std::string::npos) {
            return true;
        }
    }
    return false;
}

std::wstring registeredRobloxExecutable() {
    // ASSOCF_IS_PROTOCOL in the Windows SDK; older MinGW headers omit its name.
    constexpr auto protocolAssociation = static_cast<ASSOCF>(0x1000);
    DWORD size = 0;
    AssocQueryStringW(protocolAssociation, ASSOCSTR_EXECUTABLE, L"roblox-player", L"open", nullptr, &size);
    if (!size) return {};
    std::wstring path(size, L'\0');
    if (FAILED(AssocQueryStringW(protocolAssociation, ASSOCSTR_EXECUTABLE, L"roblox-player",
                                 L"open", path.data(), &size))) return {};
    path.resize(wcslen(path.c_str()));
    return path;
}

std::optional<std::filesystem::path> alternateRobloxExecutable() {
    wchar_t localAppData[MAX_PATH]{};
    const DWORD length = GetEnvironmentVariableW(
        L"LOCALAPPDATA", localAppData, ARRAYSIZE(localAppData));
    if (length == 0 || length >= ARRAYSIZE(localAppData)) return std::nullopt;

    const std::filesystem::path versions =
        std::filesystem::path(std::wstring(localAppData, length)) /
        L"Roblox" / L"Versions";
    const std::filesystem::path registered =
        std::filesystem::path(registeredRobloxExecutable());
    std::optional<std::filesystem::path> selected;
    std::error_code error;
    for (const auto& entry :
         std::filesystem::directory_iterator(versions, error)) {
        if (error || !entry.is_directory(error)) continue;
        const std::filesystem::path executable =
            entry.path() / L"RobloxPlayerBeta.exe";
        if (!std::filesystem::is_regular_file(executable, error)) {
            error.clear();
            continue;
        }
        if (!registered.empty() &&
            _wcsicmp(executable.c_str(), registered.c_str()) == 0) {
            continue;
        }
        if (!selected ||
            std::filesystem::last_write_time(executable, error) >
                std::filesystem::last_write_time(*selected, error)) {
            selected = executable;
        }
        error.clear();
    }
    return selected;
}

bool isRobloxPlayerBetaPath(const std::filesystem::path& path) {
    return _wcsicmp(path.filename().c_str(), L"RobloxPlayerBeta.exe") == 0;
}

bool isRobloxUpdaterPath(const std::filesystem::path& path) {
    const std::wstring name = path.filename().wstring();
    return _wcsicmp(name.c_str(), L"RobloxPlayerInstaller.exe") == 0 ||
           _wcsicmp(name.c_str(), L"RobloxPlayerLauncher.exe") == 0;
}

// Prefer the protocol-registered player binary so multi-launch skips the
// roblox-player:// bootstrapper (which starts the updater and kills peers).
// CRITICAL: the registry often points at RobloxPlayerLauncher.exe — never
// CreateProcess that while other accounts are open.
std::optional<std::filesystem::path> preferredRobloxPlayerExecutable() {
    std::error_code error;
    const std::filesystem::path registered(registeredRobloxExecutable());
    if (!registered.empty() && isRobloxPlayerBetaPath(registered) &&
        std::filesystem::is_regular_file(registered, error)) {
        return registered;
    }
    error.clear();

    // If registry points at Launcher, use RobloxPlayerBeta.exe beside it.
    if (!registered.empty() && isRobloxUpdaterPath(registered)) {
        const std::filesystem::path sibling =
            registered.parent_path() / L"RobloxPlayerBeta.exe";
        if (std::filesystem::is_regular_file(sibling, error)) return sibling;
        error.clear();
    }

    wchar_t localAppData[MAX_PATH]{};
    const DWORD length = GetEnvironmentVariableW(
        L"LOCALAPPDATA", localAppData, ARRAYSIZE(localAppData));
    if (length == 0 || length >= ARRAYSIZE(localAppData)) {
        return alternateRobloxExecutable();
    }

    const std::filesystem::path versions =
        std::filesystem::path(std::wstring(localAppData, length)) /
        L"Roblox" / L"Versions";
    std::optional<std::filesystem::path> newest;
    for (const auto& entry :
         std::filesystem::directory_iterator(versions, error)) {
        if (error || !entry.is_directory(error)) continue;
        const std::filesystem::path executable =
            entry.path() / L"RobloxPlayerBeta.exe";
        if (!std::filesystem::is_regular_file(executable, error)) {
            error.clear();
            continue;
        }
        if (!newest ||
            std::filesystem::last_write_time(executable, error) >
                std::filesystem::last_write_time(*newest, error)) {
            newest = executable;
        }
        error.clear();
    }
    return newest;
}

constexpr wchar_t kInstallerQuarantineSuffix[] = L".overture_blocked";

std::vector<std::filesystem::path> findRobloxUpdaterBinaries() {
    std::vector<std::filesystem::path> found;
    wchar_t localAppData[MAX_PATH]{};
    const DWORD length = GetEnvironmentVariableW(
        L"LOCALAPPDATA", localAppData, ARRAYSIZE(localAppData));
    if (length == 0 || length >= ARRAYSIZE(localAppData)) return found;

    const std::filesystem::path robloxRoot =
        std::filesystem::path(std::wstring(localAppData, length)) / L"Roblox";
    std::error_code error;
    if (!std::filesystem::exists(robloxRoot, error)) return found;

    // Versions\<hash>\RobloxPlayerLauncher.exe / Installer.exe, and any
    // copies sitting directly under Roblox\.
    for (const auto& entry :
         std::filesystem::recursive_directory_iterator(
             robloxRoot,
             std::filesystem::directory_options::skip_permission_denied,
             error)) {
        if (error) {
            error.clear();
            continue;
        }
        if (!entry.is_regular_file(error)) {
            error.clear();
            continue;
        }
        if (isRobloxUpdaterPath(entry.path())) found.push_back(entry.path());
        error.clear();
    }
    return found;
}

// While peers are open, rename Installer/Launcher so RobloxPlayerBeta cannot
// spawn them. Killing the updater AFTER it starts is too late — peers are
// already dead. Restore on last release.
std::mutex g_installerQuarantineMutex;
int g_installerQuarantineDepth = 0;
std::vector<std::pair<std::filesystem::path, std::filesystem::path>>
    g_installerQuarantineMoves;

void applyInstallerQuarantineLocked() {
    if (!g_installerQuarantineMoves.empty()) return;
    for (const std::filesystem::path& path : findRobloxUpdaterBinaries()) {
        const std::filesystem::path blocked =
            path.wstring() + kInstallerQuarantineSuffix;
        std::error_code error;
        std::filesystem::rename(path, blocked, error);
        if (!error) {
            g_installerQuarantineMoves.push_back({path, blocked});
        }
    }
}

void restoreInstallerQuarantineLocked() {
    for (auto it = g_installerQuarantineMoves.rbegin();
         it != g_installerQuarantineMoves.rend(); ++it) {
        std::error_code error;
        if (std::filesystem::exists(it->second, error)) {
            std::filesystem::rename(it->second, it->first, error);
        }
    }
    g_installerQuarantineMoves.clear();
}

struct InstallerQuarantineGuard {
    explicit InstallerQuarantineGuard(bool enable) {
        if (!enable) return;
        active_ = true;
        std::lock_guard<std::mutex> lock(g_installerQuarantineMutex);
        if (g_installerQuarantineDepth++ == 0) {
            applyInstallerQuarantineLocked();
        }
    }
    ~InstallerQuarantineGuard() {
        if (!active_) return;
        std::lock_guard<std::mutex> lock(g_installerQuarantineMutex);
        if (--g_installerQuarantineDepth == 0) {
            restoreInstallerQuarantineLocked();
        }
    }
    InstallerQuarantineGuard(const InstallerQuarantineGuard&) = delete;
    InstallerQuarantineGuard& operator=(const InstallerQuarantineGuard&) =
        delete;
    bool active_ = false;
};

void terminateNewInstallers(const std::set<DWORD>& existingInstallers) {
    const RobloxProcessSnapshot snapshot = robloxProcesses();
    for (const DWORD processId : snapshot.installers) {
        if (existingInstallers.count(processId) == 0) {
            terminateProcess(processId);
        }
    }
}

// While peers are open, RobloxPlayerBeta can spawn Installer/Launcher in
// under a frame and wipe every other client. A dedicated sweeper is faster
// than the 50ms launch wait loop alone.
std::mutex g_peerProtectMutex;
std::atomic<int> g_peerProtectDepth{0};
std::set<DWORD> g_peerProtectInstallerBaseline;
std::thread g_peerProtectThread;
std::atomic<bool> g_peerProtectStop{false};

void peerProtectWorker() {
    while (!g_peerProtectStop.load()) {
        std::set<DWORD> baseline;
        {
            std::lock_guard<std::mutex> lock(g_peerProtectMutex);
            baseline = g_peerProtectInstallerBaseline;
        }
        terminateNewInstallers(baseline);
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
}

struct PeerProtectGuard {
    explicit PeerProtectGuard(bool enable, const std::set<DWORD>& baseline) {
        if (!enable) return;
        active_ = true;
        std::lock_guard<std::mutex> lock(g_peerProtectMutex);
        if (g_peerProtectDepth.fetch_add(1) == 0) {
            g_peerProtectInstallerBaseline = baseline;
            g_peerProtectStop.store(false);
            if (g_peerProtectThread.joinable()) {
                g_peerProtectStop.store(true);
                g_peerProtectThread.join();
                g_peerProtectStop.store(false);
            }
            g_peerProtectThread = std::thread(peerProtectWorker);
        } else {
            for (DWORD processId : baseline) {
                g_peerProtectInstallerBaseline.insert(processId);
            }
        }
    }
    ~PeerProtectGuard() {
        if (!active_) return;
        if (g_peerProtectDepth.fetch_sub(1) == 1) {
            g_peerProtectStop.store(true);
            if (g_peerProtectThread.joinable()) g_peerProtectThread.join();
            std::lock_guard<std::mutex> lock(g_peerProtectMutex);
            g_peerProtectInstallerBaseline.clear();
        }
    }
    PeerProtectGuard(const PeerProtectGuard&) = delete;
    PeerProtectGuard& operator=(const PeerProtectGuard&) = delete;
    bool active_ = false;
};

std::string latestUserIdInLog(const std::filesystem::path& path) {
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
    static const std::regex kUserIdRe(R"(userid:(\d+))",
                                      std::regex::icase);
    std::string latest;
    for (std::sregex_iterator it(contents.begin(), contents.end(), kUserIdRe),
         end;
         it != end; ++it) {
        latest = (*it)[1].str();
    }
    return latest;
}

struct LogAssignment {
    DWORD processId = 0;
    int64_t created = 0;
    int64_t difference = 0;
    std::string userId;
};

// One log per process and one process per log, closest creation times first.
// Independent "closest log within 30s" matching crossed accounts during an
// 8-wide launch and then closed the wrong client.
std::vector<LogAssignment> assignLogsToProcesses() {
    constexpr int64_t kMaxSkew = 20LL * 10000000LL;
    struct Candidate {
        std::filesystem::path path;
        DWORD processId = 0;
        int64_t created = 0;
        int64_t difference = 0;
        std::string userId;
    };
    std::vector<Candidate> candidates;
    const std::set<DWORD> players = robloxProcesses().players;
    for (const RobloxLogFile& file : RobloxLogWatcher::discoverPlayerLogs()) {
        if (file.createdFileTime == 0) continue;
        const std::string userId = latestUserIdInLog(file.path);
        if (userId.empty()) continue;
        for (const DWORD processId : players) {
            const int64_t created = processCreationFileTime(processId);
            if (created == 0) continue;
            const int64_t difference =
                created > file.createdFileTime ? created - file.createdFileTime
                                               : file.createdFileTime - created;
            if (difference > kMaxSkew) continue;
            candidates.push_back(
                {file.path, processId, created, difference, userId});
        }
    }
    std::sort(candidates.begin(), candidates.end(),
              [](const Candidate& left, const Candidate& right) {
                  if (left.difference != right.difference) {
                      return left.difference < right.difference;
                  }
                  return left.processId < right.processId;
              });
    std::set<DWORD> usedProcesses;
    std::set<std::filesystem::path> usedLogs;
    std::vector<LogAssignment> assigned;
    for (const Candidate& candidate : candidates) {
        if (usedProcesses.count(candidate.processId) != 0) continue;
        if (usedLogs.count(candidate.path) != 0) continue;
        usedProcesses.insert(candidate.processId);
        usedLogs.insert(candidate.path);
        assigned.push_back({candidate.processId, candidate.created,
                            candidate.difference, candidate.userId});
    }
    return assigned;
}

std::mutex g_assignmentMutex;
std::chrono::steady_clock::time_point g_assignmentAt{};
std::vector<LogAssignment> g_assignmentCache;

std::vector<LogAssignment> cachedLogAssignments(bool refresh) {
    std::lock_guard<std::mutex> lock(g_assignmentMutex);
    const auto now = std::chrono::steady_clock::now();
    if (refresh || g_assignmentAt.time_since_epoch().count() == 0 ||
        now - g_assignmentAt > std::chrono::milliseconds(400)) {
        g_assignmentCache = assignLogsToProcesses();
        g_assignmentAt = now;
    }
    return g_assignmentCache;
}

std::string latestUserIdForProcess(DWORD processId) {
    if (processId == 0) return {};
    for (const LogAssignment& assignment : cachedLogAssignments(false)) {
        if (assignment.processId == processId) return assignment.userId;
    }
    return {};
}

void rememberNewProcessForUser(const std::string& userId,
                               const std::set<DWORD>& existingPlayers,
                               bool waitForPlay) {
    if (userId.empty()) return;
    DWORD bestPid = 0;
    int64_t bestCreated = 0;
    int64_t bestDifference = 0;
    bool found = false;
    for (const LogAssignment& assignment : cachedLogAssignments(true)) {
        if (assignment.userId != userId) continue;
        if (existingPlayers.count(assignment.processId) != 0) continue;
        if (!clientStillRunning(assignment.processId, assignment.created)) {
            continue;
        }
        if (found && assignment.difference >= bestDifference) continue;
        bestPid = assignment.processId;
        bestCreated = assignment.created;
        bestDifference = assignment.difference;
        found = true;
    }
    if (!found) return;
    rememberLaunchedClientForUser(userId, bestPid, bestCreated);
    rememberTitleClient(userId, bestPid, bestCreated, waitForPlay);
}

bool findLiveClientForUser(const std::string& userId, DWORD& processId,
                           int64_t& created) {
    if (userId.empty()) return false;
    DWORD bestPid = 0;
    int64_t bestCreated = 0;
    int64_t bestDifference = 0;
    bool found = false;
    for (const LogAssignment& assignment : cachedLogAssignments(true)) {
        if (assignment.userId != userId) continue;
        if (!clientStillRunning(assignment.processId, assignment.created)) {
            continue;
        }
        if (found && assignment.difference >= bestDifference) continue;
        bestPid = assignment.processId;
        bestCreated = assignment.created;
        bestDifference = assignment.difference;
        found = true;
    }
    if (!found) return false;
    processId = bestPid;
    created = bestCreated;
    return true;
}

int closeLogMatchedClientsForUserId(
    const std::string& userId,
    const std::function<bool()>& shouldCancel = {}) {
    if (userId.empty()) return 0;
    int closed = 0;
    std::set<DWORD> closedPids;
    for (const LogAssignment& assignment : cachedLogAssignments(true)) {
        if (shouldCancel && shouldCancel()) break;
        if (assignment.userId != userId) continue;
        if (closedPids.count(assignment.processId) != 0) continue;
        if (isProtectedClient(assignment.processId, assignment.created)) {
            continue;
        }
        if (AccountLauncher::closeRobloxClient(
                assignment.processId, assignment.created, shouldCancel)) {
            ++closed;
            closedPids.insert(assignment.processId);
            unclaimPlayerPid(assignment.processId);
        }
    }
    return closed;
}

bool launchRobloxExecutable(const std::filesystem::path& executable,
                            const std::string& protocol) {
    std::wstring command = L"\"" + executable.wstring() + L"\" " +
                           http::toWide(protocol);
    std::vector<wchar_t> commandLine(command.begin(), command.end());
    commandLine.push_back(L'\0');

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    const BOOL started = CreateProcessW(
        executable.c_str(), commandLine.data(), nullptr, nullptr, FALSE, 0,
        nullptr, executable.parent_path().c_str(), &startup, &process);
    if (!started) return false;
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return true;
}

bool openRegisteredPlayProtocol(const std::string& protocol) {
    HINSTANCE opened = ShellExecuteW(nullptr, L"open", http::toWide(protocol).c_str(),
                                     nullptr, nullptr, SW_SHOWNORMAL);
    return reinterpret_cast<INT_PTR>(opened) > 32;
}

bool openRobloxPlayProtocol(const std::string& protocol, bool preferDirectExe, bool useBloxstrap) {
    if (useBloxstrap) return openRegisteredPlayProtocol(protocol);
    // Always try RobloxPlayerBeta.exe first. Never CreateProcess the registry
    // Launcher/Installer — that bootstrapper updates by killing every peer.
    if (const auto executable = preferredRobloxPlayerExecutable()) {
        if (isRobloxPlayerBetaPath(*executable) &&
            launchRobloxExecutable(*executable, protocol)) {
            return true;
        }
    }
    if (const auto alternate = alternateRobloxExecutable()) {
        if (isRobloxPlayerBetaPath(*alternate) &&
            launchRobloxExecutable(*alternate, protocol)) {
            return true;
        }
    }
    if (preferDirectExe) return false;

    return openRegisteredPlayProtocol(protocol);
}

BOOL CALLBACK findVisibleRobloxWindow(HWND window, LPARAM parameter) {
    auto* search = reinterpret_cast<VisibleWindowSearch*>(parameter);
    DWORD processId = 0;
    GetWindowThreadProcessId(window, &processId);
    if (processId == search->processId && IsWindowVisible(window) &&
        IsWindowEnabled(window)) {
        search->found = true;
        search->window = window;
        return FALSE;
    }
    return TRUE;
}

HWND anyWindowForProcess(DWORD processId) {
    VisibleWindowSearch search{processId};
    EnumWindows(
        [](HWND window, LPARAM parameter) -> BOOL {
            auto* search = reinterpret_cast<VisibleWindowSearch*>(parameter);
            DWORD processId = 0;
            GetWindowThreadProcessId(window, &processId);
            if (processId == search->processId && IsWindow(window)) {
                search->found = true;
                search->window = window;
                return FALSE;
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&search));
    return search.window;
}

bool isRobloxPlayerProcess(DWORD processId,
                           int64_t expectedCreationFileTime = 0) {
    if (processId == 0) return false;
    if (robloxProcesses().players.count(processId) == 0) return false;
    if (expectedCreationFileTime == 0) return true;
    const int64_t actual = processCreationFileTime(processId);
    // OpenProcess/GetProcessTimes can fail on a still-running Roblox player
    // (anti-cheat, handle pressure). The PID is in the snapshot, so this is
    // not an exit — only a successful different creation time is PID reuse.
    if (actual == 0) return true;
    return actual == expectedCreationFileTime;
}

bool windowIsCloaked(HWND window) {
    if (!window) return false;
    using DwmGetWindowAttributeFn =
        HRESULT(WINAPI*)(HWND, DWORD, PVOID, DWORD);
    static const DwmGetWindowAttributeFn query = [] {
        HMODULE module = GetModuleHandleW(L"dwmapi.dll");
        if (!module) module = LoadLibraryW(L"dwmapi.dll");
        if (!module) return static_cast<DwmGetWindowAttributeFn>(nullptr);
        return reinterpret_cast<DwmGetWindowAttributeFn>(
            GetProcAddress(module, "DwmGetWindowAttribute"));
    }();
    if (!query) return false;
    BOOL cloaked = FALSE;
    constexpr DWORD kDwmCloaked = 14;
    if (FAILED(query(window, kDwmCloaked, &cloaked, sizeof(cloaked)))) {
        return false;
    }
    return cloaked != FALSE;
}

// The largest visible window for this process. The first Z-order HWND is
// often a small helper, so Play search and the yellow border missed the
// real Roblox client whenever another window was enumerated first.
HWND bestGameWindowForProcess(DWORD processId) {
    if (processId == 0) return nullptr;
    struct Search {
        DWORD processId = 0;
        HWND window = nullptr;
        int bestArea = 0;
    } search{processId};
    EnumWindows(
        [](HWND window, LPARAM parameter) -> BOOL {
            auto* search = reinterpret_cast<Search*>(parameter);
            DWORD owner = 0;
            GetWindowThreadProcessId(window, &owner);
            if (owner != search->processId) return TRUE;
            if (!IsWindowVisible(window) || IsIconic(window)) return TRUE;
            if (windowIsCloaked(window)) return TRUE;
            RECT rect{};
            if (!GetWindowRect(window, &rect)) return TRUE;
            const int width = rect.right - rect.left;
            const int height = rect.bottom - rect.top;
            if (width < 160 || height < 160) return TRUE;
            const int area = width * height;
            if (area > search->bestArea) {
                search->bestArea = area;
                search->window = window;
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&search));
    return search.window;
}

HWND visibleWindowForProcess(DWORD processId) {
    if (HWND game = bestGameWindowForProcess(processId)) return game;
    VisibleWindowSearch search{processId};
    EnumWindows(findVisibleRobloxWindow, reinterpret_cast<LPARAM>(&search));
    return search.window;
}

bool windowTextContains(HWND window, const wchar_t* needle) {
    if (!window || !needle || !*needle) return false;
    wchar_t text[512]{};
    const int length =
        GetWindowTextW(window, text, static_cast<int>(ARRAYSIZE(text)));
    if (length <= 0) return false;
    return wcsstr(text, needle) != nullptr;
}

struct BotChallengeSearch {
    bool found = false;
};

BOOL CALLBACK findBotChallengeText(HWND window, LPARAM param) {
    auto* search = reinterpret_cast<BotChallengeSearch*>(param);
    if (windowTextContains(window, L"Verifying you're not a bot") ||
        windowTextContains(window, L"Start Puzzle") ||
        windowTextContains(window, L"You're not a robot")) {
        search->found = true;
        return FALSE;
    }
    return TRUE;
}

bool looksLikeRobloxBotChallenge(HWND window) {
    if (!window || !IsWindow(window)) return false;
    if (windowTextContains(window, L"Verifying you're not a bot") ||
        windowTextContains(window, L"Start Puzzle") ||
        windowTextContains(window, L"You're not a robot")) {
        return true;
    }
    wchar_t title[256]{};
    if (GetWindowTextW(window, title, 256) > 0) {
        const std::wstring t(title);
        if (t.find(L"Security") != std::wstring::npos &&
            t.find(L"Roblox") != std::wstring::npos) {
            return true;
        }
        if (t == L"Security") return true;
    }
    BotChallengeSearch search;
    EnumChildWindows(window, findBotChallengeText,
                     reinterpret_cast<LPARAM>(&search));
    return search.found;
}

bool processLooksLikeRobloxBotChallenge(DWORD processId) {
    const HWND window = visibleWindowForProcess(processId);
    return looksLikeRobloxBotChallenge(window);
}

constexpr char kBotChallengeError[] =
    "Roblox opened a bot security check (Verifying you're not a bot / Start "
    "Puzzle). Complete it manually — auto-retry is disabled because retrying "
    "makes the challenge worse.";

bool wideEqualsIgnoreCase(const std::wstring& left, const std::wstring& right) {
    if (left.size() != right.size()) return false;
    for (size_t i = 0; i < left.size(); ++i) {
        if (towlower(left[i]) != towlower(right[i])) return false;
    }
    return true;
}

struct SecurityAccountSearch {
    std::wstring username;
};

BOOL CALLBACK findSecurityAccountLabel(HWND window, LPARAM param) {
    auto* search = reinterpret_cast<SecurityAccountSearch*>(param);
    wchar_t text[512]{};
    const int length =
        GetWindowTextW(window, text, static_cast<int>(ARRAYSIZE(text)));
    if (length <= 0) return TRUE;
    // The Roblox Security header can contain the username followed by ": 13+".
    static const std::wregex kAgeLabel(
        L"^\\s*([A-Za-z0-9_]+)\\s*:\\s*\\d+\\+?\\s*$");
    std::wcmatch match;
    if (std::regex_match(text, match, kAgeLabel) && match[1].matched) {
        search->username = match[1].str();
        return FALSE;
    }
    return TRUE;
}

// Reads the account name Roblox paints on the Security / captcha header.
bool securityWindowUsername(HWND window, std::wstring* usernameOut) {
    if (!window || !IsWindow(window) || !usernameOut) return false;
    SecurityAccountSearch search;
    findSecurityAccountLabel(window, reinterpret_cast<LPARAM>(&search));
    if (search.username.empty()) {
        EnumChildWindows(window, findSecurityAccountLabel,
                         reinterpret_cast<LPARAM>(&search));
    }
    if (search.username.empty()) return false;
    *usernameOut = search.username;
    return true;
}

bool windowBelongsToDifferentAccount(HWND window,
                                     const std::string& expectedUsername) {
    if (expectedUsername.empty() || !window) return false;
    std::wstring seen;
    if (!securityWindowUsername(window, &seen)) return false;
    return !wideEqualsIgnoreCase(seen, http::toWide(expectedUsername));
}

bool processBelongsToDifferentAccount(DWORD processId,
                                      const std::string& expectedUserId) {
    if (expectedUserId.empty() || processId == 0) return false;
    const std::string logUserId = latestUserIdForProcess(processId);
    return !logUserId.empty() && logUserId != expectedUserId;
}

void markBotChallengeIfNeeded(LaunchResult& result, HWND hintWindow = nullptr) {
    if (result.botChallengeBlocked) return;
    const bool byError =
        result.error.find("Verifying you're not a bot") != std::string::npos ||
        result.error.find("Start Puzzle") != std::string::npos ||
        result.error.find("bot security check") != std::string::npos;
    const bool byWindow =
        hintWindow && looksLikeRobloxBotChallenge(hintWindow);
    if (byError || byWindow) {
        result.botChallengeBlocked = true;
        result.error = kBotChallengeError;
    }
}

enum class PlayFrame { None, Play, Closed, Bad };

PlayFrame inspectPlayPixels(const window_capture::Frame& frame,
                            std::optional<POINT>* clientPoint = nullptr) {
    const auto center = window_capture::playButtonCenter(frame);
    if (clientPoint) *clientPoint = center;
    if (center) return PlayFrame::Play;
    if (frame.width < 64 || frame.height < 64 || frame.pixels.size() <
            static_cast<size_t>(frame.width) * frame.height * 4) {
        return PlayFrame::Bad;
    }

    // GPU-backed clients may give PrintWindow an all-white placeholder.
    // A blank loading frame must not confirm that the title screen closed.
    int samples = 0;
    int black = 0;
    int white = 0;
    for (int y = 0; y < frame.height; y += 16) {
        for (int x = 0; x < frame.width; x += 16) {
            const auto* pixel = frame.pixels.data() +
                (static_cast<size_t>(y) * frame.width + x) * 4;
            ++samples;
            if (pixel[0] <= 4 && pixel[1] <= 4 && pixel[2] <= 4) ++black;
            if (pixel[0] >= 250 && pixel[1] >= 250 && pixel[2] >= 250) ++white;
        }
    }
    return black * 100 >= samples * 98 || white * 100 >= samples * 92
               ? PlayFrame::Bad : PlayFrame::None;
}

PlayFrame inspectPlayFrame(DWORD processId, HWND window,
                           std::optional<POINT>* clientPoint = nullptr) {
    window_capture::Frame frame;
    if (window_capture::captureVisibleClientFrame(window, frame)) {
        const PlayFrame visible = inspectPlayPixels(frame, clientPoint);
        if (visible != PlayFrame::Bad) return visible;
    }

    if (window_capture::backgroundCaptureAvailable()) {
        window_capture::ProcessCaptureResult capture;
        window_capture::captureProcessFrame(processId, window, capture, 750);
        if (capture.state == window_capture::CaptureState::Closed) {
            return PlayFrame::Closed;
        }
        if (capture.state == window_capture::CaptureState::Live &&
            capture.fresh && capture.blackPermille < 900 &&
            capture.window == reinterpret_cast<std::uintptr_t>(window)) {
            // The helper can include non-client borders. Its pixels confirm
            // Play, while a client-space capture supplies the click point.
            const PlayFrame captured = inspectPlayPixels(capture.frame);
            if (captured != PlayFrame::Bad) return captured;
        }
    }

    if (!window_capture::captureWindowFrame(window, frame, false, false)) {
        return PlayFrame::Bad;
    }
    return inspectPlayPixels(frame, clientPoint);
}

// Background capture only. Does not focus the window, so another account that
// is already in game keeps the foreground while this client is searched.
bool waitForPlayButton(DWORD processId, int64_t created, HWND& window,
                       const std::function<bool()>& shouldCancel,
                       std::string* failureReason) {
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(90);
    auto nextResize = std::chrono::steady_clock::now();
    int consecutiveMatches = 0;
    while (std::chrono::steady_clock::now() < deadline) {
        if (shouldCancel && shouldCancel()) {
            if (failureReason) *failureReason = "the input task was cancelled";
            return false;
        }
        if (created != 0 && !clientStillRunning(processId, created)) {
            if (failureReason) {
                *failureReason = "the Roblox window closed while waiting";
            }
            return false;
        }
        if (account_automation::gate().isBlocked(processId, created)) {
            // A recovery launch may reach the title screen before ownership
            // is verified. Wait without changing its window or taking input;
            // the watcher can confirm its join independently of Start.
            consecutiveMatches = 0;
            Sleep(200);
            continue;
        }
        window = bestGameWindowForProcess(processId);
        if (!window) {
            consecutiveMatches = 0;
            Sleep(200);
            continue;
        }
        DWORD owner = 0;
        GetWindowThreadProcessId(window, &owner);
        if (owner != processId) {
            consecutiveMatches = 0;
            Sleep(200);
            continue;
        }
        if (std::chrono::steady_clock::now() >= nextResize) {
            roblox_client_prefs::forceWindowed(window);
            nextResize = std::chrono::steady_clock::now() +
                         std::chrono::seconds(2);
        }
        if (looksLikeRobloxBotChallenge(window)) {
            if (failureReason) *failureReason = kBotChallengeError;
            return false;
        }
        const PlayFrame frame = inspectPlayFrame(processId, window);
        if (frame == PlayFrame::Closed &&
            (created == 0 || !clientStillRunning(processId, created))) {
            if (failureReason) {
                *failureReason = "the Roblox window closed while waiting";
            }
            return false;
        }
        if (frame == PlayFrame::Play) {
            ++consecutiveMatches;
            if (consecutiveMatches >= 2) return true;
        } else {
            consecutiveMatches = 0;
        }
        Sleep(200);
    }
    if (failureReason) {
        *failureReason = account_automation::gate().isBlocked(processId, created)
            ? "防誤報仍暫停此帳戶；確認返回本人的私人伺服器後再繼續 Start。"
            : "Play was not confirmed in two consecutive fresh frames";
    }
    return false;
}

bool clickPlayOnce(HWND window, DWORD processId,
                   const std::function<bool()>& shouldCancel,
                   bool lockUserInput,
                   const std::function<bool()>& canSendInput,
                   std::string* failureReason) {
    if (!window || !IsWindow(window)) {
        window = bestGameWindowForProcess(processId);
    }
    DWORD owner = 0;
    GetWindowThreadProcessId(window, &owner);
    if (owner != processId) window = bestGameWindowForProcess(processId);
    if (!window) {
        if (failureReason) *failureReason = "the Roblox window disappeared";
        return false;
    }
    GetWindowThreadProcessId(window, &owner);
    if (owner != processId) {
        if (failureReason) *failureReason = "the Roblox window disappeared";
        return false;
    }
    bool focused = false;
    for (int attempt = 0; attempt < 5; ++attempt) {
        if (shouldCancel && shouldCancel()) return false;
        if (RobloxInputCoordinator::focusWindow(window)) {
            focused = true;
            break;
        }
        Sleep(100);
    }
    if (!focused) {
        if (failureReason) {
            *failureReason = "Roblox could not become the foreground window";
        }
        return false;
    }
    Sleep(200);
    const auto canClick = [&] {
        return GetForegroundWindow() == window &&
               (!canSendInput || canSendInput());
    };
    if (!canClick()) {
        if (failureReason) {
            *failureReason =
                "input validation failed before the first input event";
        }
        return false;
    }
    std::optional<POINT> play;
    if (inspectPlayFrame(processId, window, &play) != PlayFrame::Play) {
        if (failureReason) {
            *failureReason = "Play was not visible after focusing Roblox";
        }
        return false;
    }
    if (!play) {
        RECT client{};
        if (!GetClientRect(window, &client)) return false;
        const auto point = playClientClick(client.right - client.left,
                                           client.bottom - client.top);
        if (!point.valid) return false;
        play = POINT{point.x, point.y};
    }
    std::unique_ptr<ScopedUserInputBlock> userInputBlock;
    if (lockUserInput) {
        userInputBlock = std::make_unique<ScopedUserInputBlock>();
        if (!userInputBlock->active()) {
            if (failureReason) {
                *failureReason =
                    "Windows could not install the physical-input guard";
            }
            return false;
        }
    }
    if (!cursor_click::clickClient(window, play->x, play->y, canClick)) {
        if (failureReason && failureReason->empty()) {
            *failureReason = "the Play click could not be sent";
        }
        return false;
    }
    return true;
}

bool confirmPlayStarted(DWORD processId, int64_t created,
                        const std::function<bool()>& shouldCancel) {
    int cleanFrames = 0;
    for (int check = 0; check < 12; ++check) {
        Sleep(400);
        if (shouldCancel && shouldCancel()) return false;
        if (created != 0 && !clientStillRunning(processId, created)) {
            return false;
        }
        HWND current = bestGameWindowForProcess(processId);
        if (!current || inspectPlayFrame(processId, current) != PlayFrame::None) {
            cleanFrames = 0;
            continue;
        }
        ++cleanFrames;
        if (cleanFrames >= 3) return true;
    }
    return false;
}

bool completeLaunchAfterWindow(
    LaunchResult& result, const std::string& userId, HWND window,
    bool clickExperiencePlay, const std::function<bool()>& shouldCancel,
    const std::string& placeId, const std::string& linkCode,
    bool lockUserInput,
    bool launchedByMacro = true) {
    const auto actualCreated = processCreationFileTime(result.processId);
    if (actualCreated <= 0 ||
        (result.processCreationFileTime != 0 &&
         actualCreated != result.processCreationFileTime)) {
        result.error = "無法確認 Roblox 程序身分，已略過 Start 操作。";
        result.clientLeftOpen = true;
        return false;
    }
    result.processCreationFileTime = actualCreated;
    rememberLaunchedClientForUser(userId, result.processId,
                                  result.processCreationFileTime);
    if (clickExperiencePlay) {
        rememberTitleClient(userId, result.processId,
                            result.processCreationFileTime, launchedByMacro);
    }
    if (shouldCancel && shouldCancel()) {
        result.cancelled = true;
        result.error = "Launch cancelled.";
        return false;
    }
    if (window && !account_automation::gate().isBlocked(
            result.processId, result.processCreationFileTime)) {
        roblox_client_prefs::forceWindowed(window);
    }
    if (clickExperiencePlay &&
        !AccountLauncher::activateExperiencePlayForProcess(
            result.processId, result.processCreationFileTime, shouldCancel,
            lockUserInput, &result.error)) {
        if (shouldCancel && shouldCancel()) {
            result.cancelled = true;
            result.error = "Launch cancelled.";
            return false;
        }
        if (result.error.empty()) {
            result.error = "Roblox 已啟動，但無法點擊 Sol's RNG 的 Start。";
        }
        markBotChallengeIfNeeded(result, window);
        result.clientLeftOpen =
            clientStillRunning(result.processId, result.processCreationFileTime);
        return false;
    }
    if (clickExperiencePlay &&
        !clientStillRunning(result.processId, result.processCreationFileTime)) {
        result.success = false;
        result.error = "點擊 Start 後，Roblox 視窗已關閉。";
        return false;
    }
    result.success = true;
    result.resolvedPrivateServerLink =
        AccountLauncher::canonicalPrivateServerUrl(placeId, linkCode);
    return true;
}

bool processCreationMatches(HANDLE process, int64_t expectedFileTime) {
    if (expectedFileTime == 0) return true;

    FILETIME created{};
    FILETIME exited{};
    FILETIME kernel{};
    FILETIME user{};
    if (!GetProcessTimes(process, &created, &exited, &kernel, &user)) {
        return false;
    }

    ULARGE_INTEGER value{};
    value.LowPart = created.dwLowDateTime;
    value.HighPart = created.dwHighDateTime;
    return static_cast<int64_t>(value.QuadPart) == expectedFileTime;
}

DWORD waitForProcessExit(HANDLE process, DWORD timeoutMs,
                         const std::function<bool()>& shouldCancel) {
    DWORD waited = 0;
    while (waited < timeoutMs) {
        if (shouldCancel && shouldCancel()) return WAIT_TIMEOUT;
        const DWORD slice = std::min<DWORD>(100, timeoutMs - waited);
        const DWORD result = WaitForSingleObject(process, slice);
        if (result != WAIT_TIMEOUT) return result;
        waited += slice;
    }
    return WAIT_TIMEOUT;
}

bool terminateProcess(DWORD processId, int64_t expectedCreationFileTime,
                      const std::function<bool()>& shouldCancel) {
    DWORD access = PROCESS_TERMINATE | SYNCHRONIZE;
    if (expectedCreationFileTime != 0) {
        access |= PROCESS_QUERY_LIMITED_INFORMATION;
    }
    HANDLE process = OpenProcess(access, FALSE, processId);
    if (!process) return false;
    if (!processCreationMatches(process, expectedCreationFileTime)) {
        CloseHandle(process);
        return false;
    }

    // Ask the exact client window to close first so Roblox can release its
    // authenticated session cleanly. Cancellation skips the force-close step.
    if (shouldCancel && shouldCancel()) {
        CloseHandle(process);
        return false;
    }
    const HWND window = anyWindowForProcess(processId);
    if (window) PostMessageW(window, WM_CLOSE, 0, 0);
    DWORD waitResult = waitForProcessExit(process, 3000, shouldCancel);
    if (waitResult != WAIT_OBJECT_0 && !(shouldCancel && shouldCancel())) {
        // The client may have exited between the wait and TerminateProcess.
        waitResult = TerminateProcess(process, 0)
                         ? waitForProcessExit(process, 10000, shouldCancel)
                         : WaitForSingleObject(process, 0);
    }
    CloseHandle(process);
    return waitResult == WAIT_OBJECT_0;
}

bool installerReportsThreadModeFailure() {
    wchar_t localAppData[MAX_PATH]{};
    const DWORD length = GetEnvironmentVariableW(
        L"LOCALAPPDATA", localAppData, ARRAYSIZE(localAppData));
    if (length == 0 || length >= ARRAYSIZE(localAppData)) return false;

    const std::filesystem::path path =
        std::filesystem::path(std::wstring(localAppData, length)) /
        L"Roblox" / L"RobloxPlayerInstaller" / L"InstallerInfo.log";
    std::ifstream log(path, std::ios::binary);
    if (!log) return false;

    const std::string contents((std::istreambuf_iterator<char>(log)),
                               std::istreambuf_iterator<char>());
    return contents.find("80010106") != std::string::npos;
}

struct LaunchWaitResult {
    bool visibleClient = false;
    bool updaterStarted = false;
    bool installerThreadModeFailure = false;
    bool channelUpdateRequired = false;
    bool cancelled = false;
    bool peersWiped = false;
    HWND visibleWindow = nullptr;
};

LaunchWaitResult waitForVisibleClient(
    const std::set<DWORD>& existingPlayers,
    const std::set<DWORD>& existingInstallers,
    const RobloxLogSnapshot& existingLogs,
    const std::function<bool()>& shouldCancel,
    const std::string& expectedUserId = {},
    const std::string& expectedUsername = {},
    bool useBloxstrap = false) {
    constexpr int kTimeoutSeconds = 30;
    const auto startedAt = std::chrono::steady_clock::now();
    const auto deadline = startedAt + std::chrono::seconds(kTimeoutSeconds);
    // Protect any peer PID that existed before this launch — not only ones
    // with a visible window yet (minimized / still loading still count).
    const bool protectPeers = !useBloxstrap && !existingPlayers.empty();
    PeerProtectGuard peerGuard(protectPeers, existingInstallers);
    bool updaterStarted = false;
    // Ignore clients already claimed by another in-flight parallel launch.
    std::set<DWORD> ignorePlayers = existingPlayers;
    for (DWORD processId : claimedPlayerPidsSnapshot()) {
        ignorePlayers.insert(processId);
    }

    while (std::chrono::steady_clock::now() < deadline) {
        if (shouldCancel && shouldCancel()) {
            if (!useBloxstrap) terminateNewInstallers(existingInstallers);
            return {false, updaterStarted, false, false, true, false};
        }
        const RobloxProcessSnapshot snapshot = robloxProcesses();
        pruneIntentionalPlayerCloses(snapshot.players);
        if (protectPeers) {
            terminateNewInstallers(existingInstallers);
        }
        // Only an installer this launch spawned counts; a pre-existing
        // background updater must not be diagnosed as our launch failing.
        updaterStarted =
            updaterStarted ||
            std::any_of(snapshot.installers.begin(), snapshot.installers.end(),
                        [&existingInstallers](DWORD processId) {
                            return existingInstallers.count(processId) == 0;
                        });
        // Abort only when a NEW installer/launcher actually appeared. Peer
        // deaths alone are normal during mass AFK rejoin (other accounts
        // close themselves) — treating that as an updater wipe left windows
        // stuck on Play with no Start click.
        if (protectPeers && updaterStarted) {
            terminateNewInstallers(existingInstallers);
            return {false, true, false, false, false, true};
        }
        if (!useBloxstrap && newLogReportsZthreadUpdate(existingLogs)) {
            return {false, updaterStarted, false, true, false, false};
        }
        // For the first 12s only accept a client whose log already shows this
        // account. Otherwise a leftover Security window (other account) gets
        // claimed and forceWindowed — looking like "wrong account started".
        const bool allowUnverifiedIdentity =
            expectedUserId.empty() ||
            (std::chrono::steady_clock::now() - startedAt) >=
                std::chrono::seconds(12);

        std::vector<std::pair<DWORD, HWND>> matchedIdentity;
        std::vector<std::pair<DWORD, HWND>> unverified;
        for (const DWORD processId : snapshot.players) {
            if (ignorePlayers.count(processId) != 0) continue;
            if (isIntentionalPlayerClose(processId)) continue;
            const HWND window = visibleWindowForProcess(processId);
            if (window == nullptr) continue;
            if (windowBelongsToDifferentAccount(window, expectedUsername) ||
                processBelongsToDifferentAccount(processId, expectedUserId)) {
                ignorePlayers.insert(processId);
                continue;
            }
            const std::string logUserId = latestUserIdForProcess(processId);
            if (!expectedUserId.empty() && !logUserId.empty()) {
                if (logUserId == expectedUserId) {
                    matchedIdentity.push_back({processId, window});
                } else {
                    ignorePlayers.insert(processId);
                }
                continue;
            }
            if (allowUnverifiedIdentity) {
                unverified.push_back({processId, window});
            }
        }
        auto tryClaim = [&](const std::vector<std::pair<DWORD, HWND>>& candidates)
            -> LaunchWaitResult {
            for (const auto& [processId, window] : candidates) {
                const auto created = processCreationFileTime(processId);
                if (created <= 0) continue;
                if (!tryClaimNewPlayerPid(processId, ignorePlayers)) {
                    ignorePlayers.insert(processId);
                    continue;
                }
                rememberLaunchedClientForUser(expectedUserId, processId, created);
                return {true, updaterStarted, false, false, false, false,
                        window};
            }
            return {};
        };
        if (LaunchWaitResult claimed = tryClaim(matchedIdentity);
            claimed.visibleClient) {
            return claimed;
        }
        // An unidentified window is only safe when it is the only new client.
        // Otherwise two overlapping launches claim each other's Roblox.
        if (matchedIdentity.empty() && unverified.size() == 1) {
            if (LaunchWaitResult claimed = tryClaim(unverified);
                claimed.visibleClient) {
                return claimed;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }

    // When peers already exist, a newly spawned updater without a second
    // client is the current Roblox multi-instance failure mode. Stop only
    // that updater process; never remove version files or the install.
    if (protectPeers && updaterStarted) {
        terminateNewInstallers(existingInstallers);
    }
    return {false, updaterStarted, updaterStarted &&
                                     installerReportsThreadModeFailure(), false,
            false, false};
}

bool isRobloxClientExecutable(const wchar_t* executable) {
    return _wcsicmp(executable, L"RobloxPlayerBeta.exe") == 0 ||
           _wcsicmp(executable, L"RobloxPlayerInstaller.exe") == 0 ||
           _wcsicmp(executable, L"RobloxPlayerLauncher.exe") == 0;
}

http::Response csrfPost(const std::string& url, const std::string& body,
                       const std::string& cookie, bool jsonBody) {
    http::Response response =
        jsonBody ? http::postJson(url, body, authHeaders(cookie))
                : http::post(url, body, authHeaders(cookie));
    if (response.status != 403) return response;
    const std::string csrf = response.header("x-csrf-token");
    if (csrf.empty()) return response;
    return jsonBody ? http::postJson(url, body, authHeaders(cookie, csrf))
                    : http::post(url, body, authHeaders(cookie, csrf));
}

TicketResponse authenticationTicket(const std::string& cookie) {
    http::Response response = csrfPost(
        "https://auth.roblox.com/v1/authentication-ticket", "{}", cookie, true);
    return {response.header("rbx-authentication-ticket"), response.status};
}

ServerTarget resolveTarget(
    const std::string& link, const std::string& cookie,
    std::string* error = nullptr,
    const std::function<bool()>& shouldCancel = {}) {
    std::string normalizedLink = util::trim(link);
    if (normalizedLink.size() >= 2 && normalizedLink.front() == '"' &&
        normalizedLink.back() == '"') {
        normalizedLink =
            normalizedLink.substr(1, normalizedLink.size() - 2);
    }
    size_t ampersand = normalizedLink.find("&amp;");
    while (ampersand != std::string::npos) {
        normalizedLink.replace(ampersand, 5, "&");
        ampersand = normalizedLink.find("&amp;", ampersand + 1);
    }

    ServerTarget directTarget;
    if (AccountLauncher::parseDirectPrivateServerLink(
            normalizedLink, directTarget.placeId, directTarget.linkCode)) {
        return directTarget;
    }

    // Roblox share link:
    // https://www.roblox.com/share?code=<id>&type=Server
    std::smatch match;
    static const std::regex share(
        R"(roblox\.com/share\?[^#\s]*code=([A-Za-z0-9_-]+)[^#\s]*)",
        std::regex::icase);
    if (!std::regex_search(normalizedLink, match, share)) {
        if (error) {
            *error =
                "private-server link format was not recognized; expected a "
                "Roblox direct private-server URL or share URL";
        }
        return {};
    }

    json::Value payload;
    payload.set("linkId", match[1].str());
    payload.set("linkType", "Server");
    const std::string payloadBody = payload.dump();
    auto postResolve = [&] {
        return csrfPost(
            "https://apis.roblox.com/sharelinks/v1/resolve-link", payloadBody,
            cookie, true);
    };
    http::Response response = postResolve();
    for (int attempt = 0;
         attempt < 3 && (response.status == 0 || response.status == 429);
         ++attempt) {
        if (shouldCancel && shouldCancel()) {
            if (error) *error = "Launch cancelled.";
            return {};
        }
        const int waitMs =
            response.status == 429
                ? std::clamp(response.retryAfterSeconds, 1, 10) * 1000
                : (attempt + 1) * 1000;
        for (int slept = 0; slept < waitMs;) {
            if (shouldCancel && shouldCancel()) {
                if (error) *error = "Launch cancelled.";
                return {};
            }
            const int slice = std::min(100, waitMs - slept);
            Sleep(static_cast<DWORD>(slice));
            slept += slice;
        }
        response = postResolve();
    }
    if (shouldCancel && shouldCancel()) {
        if (error) *error = "Launch cancelled.";
        return {};
    }
    if (!response.ok()) {
        if (error) *error = launch_policy::requestError(launch_policy::Request::shareLink, response.status);
        return {{}, {}, launch_policy::accessDenied(response.status)};
    }

    json::Value root;
    if (!json::parse(response.body, root)) {
        if (error) {
            *error = "Roblox share-link resolve returned invalid JSON";
        }
        return {};
    }
    const json::Value& invite = root["privateServerInviteData"];
    std::string placeId;
    if (invite["placeId"].is_number()) {
        placeId = std::to_string(invite["placeId"].as_int());
    } else {
        placeId = invite["placeId"].as_string();
    }
    const std::string linkCode = invite["linkCode"].as_string();
    if (placeId.empty() || linkCode.empty()) {
        if (error) {
            *error =
                "Roblox share-link resolve response did not contain a "
                "placeId and linkCode";
        }
        return {};
    }
    return {placeId, linkCode};
}

} // namespace

bool AccountLauncher::forceWindowedForProcess(
    unsigned long processId, int64_t expectedCreationFileTime) {
    if (processId == 0) return false;
    if (!isRobloxPlayerProcess(static_cast<DWORD>(processId),
                               expectedCreationFileTime)) {
        return false;
    }
    const auto created = expectedCreationFileTime != 0
        ? expectedCreationFileTime : processCreationFileTime(processId);
    if (created <= 0 || account_automation::gate().isBlocked(processId, created)) {
        return false;
    }
    const HWND window = visibleWindowForProcess(static_cast<DWORD>(processId));
    if (!window) return false;
    return roblox_client_prefs::forceWindowed(window);
}

bool AccountLauncher::looksLikeRobloxBotChallengeForProcess(
    unsigned long processId) {
    return processLooksLikeRobloxBotChallenge(static_cast<DWORD>(processId));
}

bool AccountLauncher::activateExperiencePlayForProcess(
    unsigned long processId, int64_t expectedCreationFileTime,
    const std::function<bool()>& shouldCancel, bool lockUserInput,
    std::string* failureReason) {
    if (processId == 0) {
        if (failureReason) *failureReason = "replacement PID was zero";
        return false;
    }
    if (!isRobloxPlayerProcess(static_cast<DWORD>(processId),
                               expectedCreationFileTime)) {
        if (failureReason) {
            *failureReason =
                "replacement PID no longer matches its creation identity";
        }
        return false;
    }

    const DWORD pid = static_cast<DWORD>(processId);
    if (expectedCreationFileTime == 0) {
        expectedCreationFileTime = processCreationFileTime(pid);
    }
    if (expectedCreationFileTime <= 0) {
        if (failureReason) *failureReason = "無法確認 Roblox 程序身分。";
        return false;
    }
    PlaySequenceGuard sequence(pid);
    if (!sequence.active()) {
        if (failureReason) *failureReason = "Start is already in progress";
        return false;
    }

    // Search without owning the input worker. A confirmed title button
    // interrupts items only when its Start and Daily Rewards turn is ready.
    HWND window = nullptr;
    if (!waitForPlayButton(pid, expectedCreationFileTime, window, shouldCancel,
                           failureReason)) {
        return false;
    }
    markTitleClientObserved(pid, expectedCreationFileTime);

    InputTask task;
    task.kind = InputTaskKind::AutoRejoinPlay;
    task.processId = pid;
    task.processCreationFileTime = expectedCreationFileTime;
    task.externalCancel = shouldCancel;
    task.action = [window, pid, expectedCreationFileTime, lockUserInput,
                   failureReason](const InputTaskContext& context) {
        const HWND original = GetForegroundWindow();
        const auto cancelled = [&] { return context.cancelled(); };
        const bool started = [&] {
            HWND titleWindow = window;
            bool entered = false;
            for (int attempt = 0; attempt < 2 && !cancelled(); ++attempt) {
                if (attempt > 0) {
                    titleWindow = bestGameWindowForProcess(pid);
                    if (!titleWindow || inspectPlayFrame(pid, titleWindow) !=
                                            PlayFrame::Play) break;
                }
                if (clickPlayOnce(titleWindow, pid, cancelled, lockUserInput,
                                  context.canSendInput, failureReason) &&
                    confirmPlayStarted(pid, expectedCreationFileTime, cancelled)) {
                    entered = true;
                    break;
                }
            }
            if (!entered) {
                if (failureReason && failureReason->empty()) {
                    *failureReason = "the game did not confirm Start";
                }
                return false;
            }

            HWND current = bestGameWindowForProcess(pid);
            if (cancelled() || !current ||
                !RobloxInputCoordinator::focusWindow(current)) return true;
            std::unique_ptr<ScopedUserInputBlock> inputBlock;
            if (lockUserInput) {
                inputBlock = std::make_unique<ScopedUserInputBlock>();
                if (!inputBlock->active()) return true;
            }
            const auto canSend = [&] {
                return GetForegroundWindow() == current && context.canInput();
            };
            daily_claim::claimThenClose(current, canSend, cancelled);
            return true;
        }();
        HWND foreground = GetForegroundWindow();
        DWORD foregroundPid = 0;
        GetWindowThreadProcessId(foreground, &foregroundPid);
        if (foregroundPid == pid && foreground != original &&
            original && IsWindow(original)) {
            SetForegroundWindow(original);
        }
        return started;
    };
    const bool started = robloxInputCoordinator().run(std::move(task));
    if (started) markPlayActivatedClient(pid, expectedCreationFileTime);
    if (failureReason) {
        if (started) failureReason->clear();
        else if (failureReason->empty()) {
            *failureReason = "input coordinator validation or cancellation";
        }
    }
    return started;
}

bool AccountLauncher::parseDirectPrivateServerLink(
    const std::string& link, std::string& placeId, std::string& linkCode) {
    static const std::regex direct(
        R"(roblox\.com/games/(\d+)(?:/[^?\s]*)?\?[^#\s]*privateServerLinkCode=([A-Za-z0-9_-]+))",
        std::regex::icase);
    std::smatch match;
    if (!std::regex_search(link, match, direct)) return false;
    placeId = match[1].str();
    linkCode = match[2].str();
    return true;
}

bool AccountLauncher::parseSharePrivateServerLink(const std::string& link,
                                                  std::string& shareCode) {
    static const std::regex share(
        R"(roblox\.com/share\?[^#\s]*code=([A-Za-z0-9_-]+)[^#\s]*)",
        std::regex::icase);
    std::smatch match;
    if (!std::regex_search(link, match, share)) return false;
    shareCode = match[1].str();
    return true;
}

bool AccountLauncher::looksLikePrivateServerLink(const std::string& link,
                                                 std::string* error) {
    std::string placeId;
    std::string linkCode;
    std::string shareCode;
    if (parseDirectPrivateServerLink(link, placeId, linkCode) ||
        parseSharePrivateServerLink(link, shareCode)) {
        return true;
    }
    if (error) {
        *error =
            "連結格式錯誤。請輸入 Roblox 私人伺服器網址（包含 "
            "privateServerLinkCode）或分享連結（share?code=）。";
    }
    return false;
}

std::string AccountLauncher::canonicalPrivateServerUrl(
    const std::string& placeId, const std::string& linkCode) {
    if (placeId.empty() || linkCode.empty()) return {};
    return "https://www.roblox.com/games/" + placeId +
           "/game?privateServerLinkCode=" + linkCode;
}

LaunchResult AccountLauncher::launch(
    const RobloxAccount& account,
    const std::function<bool()>& shouldCancel,
    bool clickExperiencePlay,
    const std::set<unsigned long>* knownPlayerPidsBefore,
    bool exactDisconnectRecovery,
    bool lockUserInputDuringPlayNavigation) {
    // Do not serialize the whole launch across accounts — batch open and mass
    // rejoin need to overlap CreateProcess. Same-account launches stay
    // serialized so retries cannot open a second conflicting client.
    // Start clicks stay serialized via the input coordinator. Only the
    // updater-failure cooldown needs a separate lock.
    static std::mutex updaterCooldownMutex;
    static auto updaterFailureCooldownUntil =
        std::chrono::steady_clock::time_point::min();
    const std::shared_ptr<std::mutex> userLaunchMutex =
        userLaunchMutexFor(account.userId);
    std::lock_guard<std::mutex> userLaunchLock(*userLaunchMutex);
    LaunchInProgressGuard launchGuard(account.userId);

    LaunchResult result;
    if (shouldCancel && shouldCancel()) {
        result.cancelled = true;
        result.error = "Launch cancelled.";
        return result;
    }
    {
        std::lock_guard<std::mutex> lock(updaterCooldownMutex);
        const auto now = std::chrono::steady_clock::now();
        if (now < updaterFailureCooldownUntil) {
            result.error =
                "Roblox 更新失敗（80010106）。已暫停重試 60 秒。"
                "請關閉所有 Roblox 與安裝程式，確認 Roblox 官方"
                "用戶端能正常啟動後再試。";
            return result;
        }
    }

    DWORD existingPid = 0;
    int64_t existingCreated = 0;
    if (runningPlayActivatedClient(account.userId, existingPid,
                                   existingCreated)) {
        // Already past Start in this session. Do not close it or open another.
        rememberLaunchedClientForUser(account.userId, existingPid, existingCreated);
        result.processId = existingPid;
        result.processCreationFileTime = existingCreated;
        result.success = true;
        const std::string cookie = normalizeCookie(account.cookie());
        if (!cookie.empty() && !account.privateServerLink.empty()) {
            std::string targetError;
            const ServerTarget target = resolveTarget(
                account.privateServerLink, cookie, &targetError, shouldCancel);
            if (!target.placeId.empty() && !target.linkCode.empty()) {
                result.resolvedPrivateServerLink =
                    AccountLauncher::canonicalPrivateServerUrl(
                        target.placeId, target.linkCode);
            }
        }
        return result;
    }
    const bool trackedTitle = clickExperiencePlay &&
        runningTitleClient(account.userId, existingPid, existingCreated);
    if (clickExperiencePlay && !trackedTitle && !exactDisconnectRecovery) {
        findLiveClientForUser(account.userId, existingPid, existingCreated);
    }
    if (clickExperiencePlay && existingPid != 0 &&
        clientStillRunning(existingPid, existingCreated)) {
        // A previous attempt left this account on the title screen. Click
        // Start again. Do not close the client and do not open a second one.
        const std::string cookie = normalizeCookie(account.cookie());
        if (cookie.empty() ||
            std::any_of(cookie.begin(), cookie.end(),
                        [](unsigned char character) {
                            return std::isspace(character) != 0;
                        })) {
            result.error =
                "儲存的 Roblox cookie 為空或格式錯誤。請重新登入此帳戶。";
            return result;
        }
        if (account.privateServerLink.empty()) {
            result.error = "請先為此帳戶設定私人伺服器連結。";
            return result;
        }
        std::string targetError;
        const ServerTarget target = resolveTarget(
            account.privateServerLink, cookie, &targetError, shouldCancel);
        if (shouldCancel && shouldCancel()) {
            result.cancelled = true;
            result.error = "Launch cancelled.";
            return result;
        }
        if (target.placeId.empty() || target.linkCode.empty()) {
            result.requiresUserAction = target.requiresUserAction;
            result.error =
                targetError.empty()
                    ? "無法解析連結。請使用 Roblox 私人伺服器網址或"
                      "伺服器分享連結。"
                    : targetError;
            return result;
        }
        result.processId = existingPid;
        result.processCreationFileTime = existingCreated;
        const HWND window = bestGameWindowForProcess(existingPid);
        if (!completeLaunchAfterWindow(result, account.userId, window, true,
                                       shouldCancel, target.placeId,
                                       target.linkCode,
                                       lockUserInputDuringPlayNavigation, false)) {
            return result;
        }
        return result;
    }

    // Drop a stale client from before this launch. A title-screen client this
    // session is still trying to start is protected and is not closed here.
    if (shouldCancel && shouldCancel()) {
        result.cancelled = true;
        result.error = "Launch cancelled.";
        return result;
    }
    // Disconnect recovery has already closed the verified PID. A log-time
    // match here could close a different client or reuse it as a title window.
    if (!exactDisconnectRecovery) {
        closeRunningClientsForUserId(account.userId, shouldCancel);
    }
    if (shouldCancel && shouldCancel()) {
        result.cancelled = true;
        result.error = "Launch cancelled.";
        return result;
    }

    const std::string cookie = normalizeCookie(account.cookie());
    if (cookie.empty() ||
        std::any_of(cookie.begin(), cookie.end(), [](unsigned char character) {
            return std::isspace(character) != 0;
        })) {
        result.error = "儲存的 Roblox cookie 為空或格式錯誤。請重新登入此帳戶。";
        return result;
    }
    if (account.privateServerLink.empty()) {
        result.error = "請先為此帳戶設定私人伺服器連結。";
        return result;
    }

    std::string targetError;
    const ServerTarget target = resolveTarget(
        account.privateServerLink, cookie, &targetError, shouldCancel);
    if (shouldCancel && shouldCancel()) {
        result.cancelled = true;
        result.error = "Launch cancelled.";
        return result;
    }
    if (target.placeId.empty() || target.linkCode.empty()) {
        result.requiresUserAction = target.requiresUserAction;
        result.error = targetError.empty()
                           ? "無法解析連結。請使用 Roblox 私人伺服器網址或"
                             "伺服器分享連結。"
                           : targetError;
        return result;
    }

    const TicketResponse ticket = authenticationTicket(cookie);
    if (shouldCancel && shouldCancel()) {
        result.cancelled = true;
        result.error = "Launch cancelled.";
        return result;
    }
    if (ticket.value.empty()) {
        result.requiresUserAction = launch_policy::accessDenied(ticket.status);
        result.error = launch_policy::requestError(launch_policy::Request::loginTicket, ticket.status);
        return result;
    }

    const long long launchTime =
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch())
            .count();
    const std::string launcherUrl =
        "https://assetgame.roblox.com/game/PlaceLauncher.ashx"
        "?request=RequestPrivateGame&placeId=" +
        target.placeId + "&linkCode=" + target.linkCode;
    const auto makeProtocol = [&](const std::string& ticketValue,
                                  long long timestamp) {
        const long long browserId =
            100000000000LL + (timestamp % 899999999999LL);
        return "roblox-player://1/1+launchmode:play+gameinfo:" + ticketValue +
               "+launchtime:" + std::to_string(timestamp) +
               "+browsertrackerid:" + std::to_string(browserId) +
               "+placelauncherurl:" + launcherUrl +
               "+robloxLocale:en_us+gameLocale:en_us";
    };
    const std::string protocol = makeProtocol(ticket.value, launchTime);

    const RobloxProcessSnapshot live = robloxProcesses();
    // Only protect peers that are still alive after same-account cleanup.
    // Including already-closed PIDs made peer-wipe detection false-fire on
    // every intentional rejoin close.
    std::set<DWORD> existingPlayers = live.players;
    if (knownPlayerPidsBefore) {
        for (unsigned long pid : *knownPlayerPidsBefore) {
            const DWORD processId = static_cast<DWORD>(pid);
            if (live.players.count(processId) != 0) {
                existingPlayers.insert(processId);
            }
        }
    }
    const RobloxLogSnapshot logsBeforeLaunch = robloxLogSnapshot();
    if (shouldCancel && shouldCancel()) {
        result.cancelled = true;
        result.error = "Launch cancelled.";
        return result;
    }

    // Shared Windows Roblox prefs: force windowed + low graphics before the
    // protocol client reads GlobalBasicSettings_13.xml.
    roblox_client_prefs::applyLaunchPreferences();

    // The configured Bloxstrap handler owns its install, including updates.
    // A stock Versions directory may contain only older clients.
    const bool useBloxstrap = launch_policy::isBloxstrap(registeredRobloxExecutable());
    const bool peersAlreadyRunning = !existingPlayers.empty();
    const bool protectStockPeers = !useBloxstrap && peersAlreadyRunning;
    // Rename Installer/Launcher BEFORE CreateProcess so Beta cannot spawn the
    // peer-killing updater. Killing it after start is too late.
    InstallerQuarantineGuard quarantine(protectStockPeers);
    PeerProtectGuard launchPeerGuard(protectStockPeers, live.installers);
    if (shouldCancel && shouldCancel()) {
        result.cancelled = true;
        result.error = "Launch cancelled.";
        return result;
    }
    const PlayDispatchGuard playDispatch(clickExperiencePlay);
    if (!openRobloxPlayProtocol(protocol, peersAlreadyRunning, useBloxstrap)) {
        if (useBloxstrap) {
            result.requiresUserAction = true;
            result.error = "無法開啟已註冊的 Bloxstrap。請從 Roblox 官網啟動一次，確認 Bloxstrap 可正常運作。";
            return result;
        }
        result.error =
            "無法啟動 Roblox。請重新安裝 Roblox Player，或確認 "
            "%LOCALAPPDATA%\\Roblox\\Versions 內有 RobloxPlayerBeta.exe。";
        return result;
    }
    // Sweep installers for the whole wait window when peers must stay alive.
    if (protectStockPeers) {
        terminateNewInstallers(live.installers);
    }
    const LaunchWaitResult waitResult =
        waitForVisibleClient(existingPlayers, live.installers,
                             logsBeforeLaunch, shouldCancel, account.userId,
                             account.username, useBloxstrap);
    if (waitResult.cancelled) {
        result.cancelled = true;
        result.error = "Launch cancelled.";
        return result;
    }
    if (!waitResult.visibleClient) {
        if (useBloxstrap && waitResult.updaterStarted) {
            result.requiresUserAction = true;
            result.abortedToProtectPeers = peersAlreadyRunning;
            result.error = "等候 Bloxstrap 啟動遊戲時偵測到 Roblox 更新。請讓更新完成再啟動帳戶。";
            return result;
        }
        if (!useBloxstrap && (waitResult.peersWiped ||
            (peersAlreadyRunning && waitResult.updaterStarted))) {
            result.abortedToProtectPeers = true;
            terminateNewInstallers(live.installers);
            result.error =
                waitResult.peersWiped
                    ? "Roblox 更新程式正在關閉其他帳戶的視窗。已中止本次"
                      "啟動與更新，以保留仍在執行的視窗。"
                      "請先使用官方用戶端更新 Roblox，再到帳戶頁面確認"
                      "已取得 Roblox 多開鎖。"
                    : "Roblox 嘗試更新，可能關閉現有視窗。"
                      "已中止本次啟動與更新，以保留現有視窗。"
                      "請先關閉所有 Roblox 視窗，並在帳戶頁面啟用「Roblox 多開」。"
                      "取得多開鎖後，請使用官方用戶端更新 Roblox，再啟動多個帳戶。";
            return result;
        }
        if (waitResult.channelUpdateRequired) {
            result.requiresUserAction = true;
            result.error = "Roblox 表示此帳戶的用戶端需要更新。請從 Roblox 官網開啟遊戲，完成更新後再啟動帳戶。";
            return result;
        }
        if (waitResult.installerThreadModeFailure) {
            {
                std::lock_guard<std::mutex> lock(updaterCooldownMutex);
                updaterFailureCooldownUntil =
                    std::chrono::steady_clock::now() + std::chrono::seconds(60);
            }
            result.error =
                "Roblox 更新程式啟動失敗（80010106：Cannot change thread mode "
                "after it is set）。此錯誤來自 Roblox 安裝程式，"
                "已暫停重試 60 秒。請關閉所有 Roblox 視窗，"
                "確認 Roblox 官方用戶端可以正常啟動後再試。";
        } else {
            rememberNewProcessForUser(account.userId, existingPlayers,
                                      clickExperiencePlay);
            DWORD keptPid = 0;
            int64_t keptCreated = 0;
            const bool trackedKeptTitle =
                runningTitleClient(account.userId, keptPid, keptCreated);
            if (!trackedKeptTitle) {
                findLiveClientForUser(account.userId, keptPid, keptCreated);
            }
            if (clickExperiencePlay && keptPid != 0 &&
                clientStillRunning(keptPid, keptCreated)) {
                result.processId = keptPid;
                result.processCreationFileTime = keptCreated;
                const HWND keptWindow = bestGameWindowForProcess(keptPid);
                if (!completeLaunchAfterWindow(
                        result, account.userId, keptWindow, true, shouldCancel,
                        target.placeId, target.linkCode,
                        lockUserInputDuringPlayNavigation, false)) {
                    result.clientLeftOpen =
                        clientStillRunning(keptPid, keptCreated);
                    return result;
                }
                return result;
            }
            result.error =
                "30 秒內未偵測到新的 Roblox 視窗。Roblox 可能仍在更新，或"
                "安裝失敗。已停止批次啟動，請確認 Roblox 能正常啟動後再試。";
        }
        return result;
    }
    GetWindowThreadProcessId(waitResult.visibleWindow, &result.processId);
    result.processCreationFileTime =
        processCreationFileTime(result.processId);
    if (windowBelongsToDifferentAccount(waitResult.visibleWindow,
                                        account.username) ||
        processBelongsToDifferentAccount(result.processId, account.userId)) {
        unclaimPlayerPid(result.processId);
        result.processId = 0;
        result.processCreationFileTime = 0;
        result.error =
            "Roblox 啟動了其他帳戶，與所選帳戶不符（" + account.label() +
            "）。請重新啟動所選帳戶。";
        return result;
    }
    if (!completeLaunchAfterWindow(
            result, account.userId, waitResult.visibleWindow,
            clickExperiencePlay, shouldCancel, target.placeId,
            target.linkCode, lockUserInputDuringPlayNavigation)) {
        return result;
    }
    return result;
}

bool AccountLauncher::launchInProgressForUser(const std::string& userId) {
    return launchInProgressForUserId(userId);
}

bool AccountLauncher::playActivatedForClient(
    unsigned long processId, int64_t expectedCreationFileTime) {
    return playActivatedClientIs(static_cast<DWORD>(processId),
                                 expectedCreationFileTime);
}

bool AccountLauncher::titleLaunchClientOpen(const std::string& userId) {
    DWORD processId = 0;
    int64_t created = 0;
    return runningTitleClient(userId, processId, created);
}

bool AccountLauncher::playSequencePending(unsigned long processId,
                                          int64_t created) {
    if (processId == 0) return false;
    if (created == 0) created = processCreationFileTime(processId);
    std::lock_guard<std::mutex> lock(g_launchStateMutex);
    if (g_playSequences.count(processId) != 0) return true;
    if (created == 0) return false;
    for (const auto& entry : g_titleClientByUserId) {
        if (entry.second.waitForPlay &&
            sameClient(entry.second, processId, created)) return true;
    }
    if (g_pendingPlayDispatches.empty() ||
        created < *g_pendingPlayDispatches.begin()) return false;
    return std::none_of(g_playActivatedByUserId.begin(),
                        g_playActivatedByUserId.end(), [&](const auto& entry) {
                            return sameClient(entry.second, processId, created);
                        });
}

std::set<unsigned long> AccountLauncher::runningPlayerPids() {
    std::set<unsigned long> pids;
    for (const DWORD processId : robloxProcesses().players) {
        pids.insert(processId);
    }
    return pids;
}

int AccountLauncher::closeRunningClientsForUserId(
    const std::string& userId, const std::function<bool()>& shouldCancel) {
    int closed = closeTrackedClientsForUser(userId, shouldCancel);
    if (shouldCancel && shouldCancel()) return closed;
    closed += closeLogMatchedClientsForUserId(userId, shouldCancel);
    return closed;
}

int64_t AccountLauncher::robloxProcessCreationFileTime(
    unsigned long processId) {
    if (processId == 0) return 0;
    return processCreationFileTime(static_cast<DWORD>(processId));
}

std::string AccountLauncher::userIdForRunningProcess(unsigned long processId) {
    return latestUserIdForProcess(static_cast<DWORD>(processId));
}

bool AccountLauncher::closeRobloxClient(
    unsigned long processId, int64_t expectedCreationFileTime,
    const std::function<bool()>& shouldCancel) {
    if (processId == 0) return false;
    if (expectedCreationFileTime == 0) return false;
    if (shouldCancel && shouldCancel()) return false;
    const DWORD pid = static_cast<DWORD>(processId);
    markIntentionalPlayerClose(pid);
    const RobloxProcessSnapshot snapshot = robloxProcesses();
    if (snapshot.players.count(pid) == 0) {
        clearIntentionalPlayerClose(pid);
        return snapshot.complete;
    }
    if (!terminateProcess(pid, expectedCreationFileTime, shouldCancel)) {
        clearIntentionalPlayerClose(pid);
        if (shouldCancel && shouldCancel()) return false;
        // The client may have exited before its process handle was opened.
        const RobloxProcessSnapshot after = robloxProcesses();
        return after.complete && after.players.count(pid) == 0;
    }

    // Short pause so the window tears down before a replacement launches.
    for (int slice = 0; slice < 2; ++slice) {
        if (shouldCancel && shouldCancel()) break;
        Sleep(100);
    }
    clearIntentionalPlayerClose(pid);
    return true;
}

bool AccountLauncher::isRobloxClientRunning(
    unsigned long processId, int64_t expectedCreationFileTime) {
    if (processId == 0) return false;
    return isRobloxPlayerProcess(static_cast<DWORD>(processId),
                                 expectedCreationFileTime);
}

int AccountLauncher::closeAllRobloxClients() {
    int closed = 0;
    // Roblox's protocol launcher can remain as RobloxPlayerInstaller.exe
    // instead of becoming a RobloxPlayerBeta.exe process, especially after a
    // failed multi-account launch. Repeat briefly so a launcher spawned during
    // cleanup is not left behind.
    for (int pass = 0; pass < 3; ++pass) {
        HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snapshot == INVALID_HANDLE_VALUE) break;

        PROCESSENTRY32W entry{};
        entry.dwSize = sizeof(entry);
        if (Process32FirstW(snapshot, &entry)) {
            do {
                if (!isRobloxClientExecutable(entry.szExeFile)) continue;
                HANDLE process =
                    OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE,
                                entry.th32ProcessID);
                if (!process) continue;
                if (TerminateProcess(process, 0)) {
                    WaitForSingleObject(process, 1000);
                    ++closed;
                }
                CloseHandle(process);
            } while (Process32NextW(snapshot, &entry));
        }
        CloseHandle(snapshot);
        Sleep(100);
    }
    return closed;
}
