#include "RobloxLogWatcher.hpp"

#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <cctype>
#include <regex>

#include "../common/Http.hpp"
#include "../common/Json.hpp"
#include "../common/Util.hpp"

namespace {

constexpr int64_t kRescanIntervalMs = 3000;
constexpr size_t kSampleBytes = 1024;

bool readSample(HANDLE file, uint64_t offset, char* bytes, size_t length) {
    LARGE_INTEGER pos{};
    pos.QuadPart = static_cast<LONGLONG>(offset);
    DWORD read = 0;
    return SetFilePointerEx(file, pos, nullptr, FILE_BEGIN) &&
           ReadFile(file, bytes, static_cast<DWORD>(length), &read, nullptr) &&
           read == length;
}

// Roblox's PC log lines, confirmed against real logs on Windows:
//   ... [FLog::Output] ! Joining game '<jobId>' place <placeId> at <ip>
//   ... [FLog::GameJoinLoadTime] Report game_join_loadtime: placeid:<id>,
//       join_time:..., universeid:<id>, referral_page:<value>, sid:...,
//       clienttime:..., userid:<id>,
//
// As on Android, each field is matched independently rather than with one
// fixed-order pattern: the field order differs between platforms (and between
// Roblox versions), and referral_page can be empty.
const std::regex kJoiningGameRe(R"(! Joining game '([0-9a-fA-F-]+)' place (\d+))");
const std::regex kPlaceIdRe(R"(placeid:(\d+))");
const std::regex kReferralRe(R"(referral_page:([^,]*))");
const std::regex kUserIdRe(R"(userid:(\d+))");

constexpr const char* kJoinMarker = "GameJoinLoadTime";
constexpr const char* kRpcMarker = "[BloxstrapRPC]";
constexpr const char* kNetworkMarker = "[FLog::Network]";
constexpr int kDisconnectTimeout = 266;
constexpr int kDisconnectLuaKick = 267;
constexpr int kDisconnectEvicted = 273;
constexpr int kDisconnectConnectionLost = 277;

bool containsIgnoreCase(const std::string& haystack, const std::string& needle) {
    if (needle.empty()) return true;
    return std::search(
               haystack.begin(), haystack.end(), needle.begin(), needle.end(),
               [](unsigned char left, unsigned char right) {
                   return std::tolower(left) == std::tolower(right);
               }) != haystack.end();
}

int parseDisconnectReasonCode(const std::string& line) {
    const std::string marker = "Disconnect reason received: ";
    const size_t pos = line.find(marker);
    if (pos == std::string::npos) return 0;
    size_t index = pos + marker.size();
    if (index >= line.size() ||
        std::isdigit(static_cast<unsigned char>(line[index])) == 0) {
        return 0;
    }
    int code = 0;
    for (; index < line.size(); ++index) {
        const unsigned char character =
            static_cast<unsigned char>(line[index]);
        if (std::isdigit(character) == 0) break;
        code = code * 10 + (character - '0');
    }
    return code;
}

bool isSessionLossReasonCode(int reasonCode) {
    return reasonCode == kDisconnectLuaKick ||
           reasonCode == kDisconnectTimeout ||
           reasonCode == kDisconnectConnectionLost ||
           reasonCode == kDisconnectEvicted;
}

bool isTakeoverReasonText(const std::string& reasonText) {
    return containsIgnoreCase(reasonText, "different device") ||
           containsIgnoreCase(reasonText, "another device") ||
           containsIgnoreCase(reasonText, "Error Code: 273") ||
           containsIgnoreCase(reasonText, "Error Code:273");
}

std::string parseDisconnectReasonText(const std::string& line) {
    const char* markers[] = {
        "Client has been disconnected with reason: ",
        "Lost connection with reason : ",
        "Lost connection with reason: ",
    };
    for (const char* marker : markers) {
        const size_t pos = line.find(marker);
        if (pos == std::string::npos) continue;
        return line.substr(pos + std::char_traits<char>::length(marker));
    }
    return {};
}

std::wstring robloxLogDir() {
    // %LOCALAPPDATA% is always defined on Windows and avoids depending on the
    // KNOWNFOLDERID GUID symbols (which need extra linkage under MinGW).
    wchar_t buf[MAX_PATH * 2];
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, static_cast<DWORD>(std::size(buf)));
    if (n == 0 || n >= std::size(buf)) return {};
    return std::wstring(buf, n) + L"\\Roblox\\logs";
}

int64_t fileTimeToInt64(const FILETIME& ft) {
    ULARGE_INTEGER u;
    u.LowPart = ft.dwLowDateTime;
    u.HighPart = ft.dwHighDateTime;
    return static_cast<int64_t>(u.QuadPart);
}

int64_t nowAsFileTime() {
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    return fileTimeToInt64(ft);
}

int readDigits(const std::string& line, size_t index, int count, int& value) {
    value = 0;
    for (int i = 0; i < count; ++i) {
        if (index + static_cast<size_t>(i) >= line.size()) return -1;
        const unsigned char c =
            static_cast<unsigned char>(line[index + static_cast<size_t>(i)]);
        if (c < '0' || c > '9') return -1;
        value = value * 10 + (c - '0');
    }
    return count;
}

} // namespace

// Roblox Player lines start with "2026-11-01T17:33:26.745Z". That is when
// the client wrote the line. Stamping lastLineAtMs with the read time
// instead makes a shared poll of seven logs look stalled: the decision
// clock moves on while this client's write time does not.
// WndProcessCheck and SingleSurfaceApp noise uses this same prefix.
int64_t robloxLogLineEpochMs(const std::string& line) {
    if (line.size() < 20 || line[4] != '-' || line[7] != '-' ||
        line[10] != 'T' || line[13] != ':' || line[16] != ':') {
        return 0;
    }
    int year = 0, month = 0, day = 0, hour = 0, minute = 0, second = 0;
    if (readDigits(line, 0, 4, year) < 0 ||
        readDigits(line, 5, 2, month) < 0 ||
        readDigits(line, 8, 2, day) < 0 ||
        readDigits(line, 11, 2, hour) < 0 ||
        readDigits(line, 14, 2, minute) < 0 ||
        readDigits(line, 17, 2, second) < 0) {
        return 0;
    }
    int millisecond = 0;
    size_t cursor = 19;
    if (cursor < line.size() && line[cursor] == '.') {
        ++cursor;
        int digits = 0;
        int fraction = 0;
        while (cursor < line.size() && digits < 3) {
            const unsigned char c = static_cast<unsigned char>(line[cursor]);
            if (c < '0' || c > '9') break;
            fraction = fraction * 10 + (c - '0');
            ++cursor;
            ++digits;
        }
        while (digits < 3) {
            fraction *= 10;
            ++digits;
        }
        while (cursor < line.size()) {
            const unsigned char c = static_cast<unsigned char>(line[cursor]);
            if (c < '0' || c > '9') break;
            ++cursor;
        }
        millisecond = fraction;
    }
    if (cursor >= line.size() ||
        (line[cursor] != 'Z' && line[cursor] != 'z')) {
        return 0;
    }
    if (month < 1 || month > 12 || day < 1 || day > 31 || hour > 23 ||
        minute > 59 || second > 60) {
        return 0;
    }

    SYSTEMTIME utc{};
    utc.wYear = static_cast<WORD>(year);
    utc.wMonth = static_cast<WORD>(month);
    utc.wDay = static_cast<WORD>(day);
    utc.wHour = static_cast<WORD>(hour);
    utc.wMinute = static_cast<WORD>(minute);
    utc.wSecond = static_cast<WORD>(second);
    utc.wMilliseconds = static_cast<WORD>(millisecond);
    FILETIME ft{};
    if (!SystemTimeToFileTime(&utc, &ft)) return 0;
    ULARGE_INTEGER fileTime{};
    fileTime.LowPart = ft.dwLowDateTime;
    fileTime.HighPart = ft.dwHighDateTime;
    constexpr uint64_t kFileTimeToUnix = 116444736000000000ULL;
    if (fileTime.QuadPart < kFileTimeToUnix) return 0;
    return static_cast<int64_t>((fileTime.QuadPart - kFileTimeToUnix) / 10000ULL);
}

namespace {

HANDLE openShared(const std::wstring& path) {
    // Roblox keeps the log open for writing, so all share flags are required.
    return CreateFileW(path.c_str(), GENERIC_READ,
                       FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                       nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
}

void fillFileIdentity(RobloxLogFile& file) {
    HANDLE handle = openShared(file.path);
    if (handle == INVALID_HANDLE_VALUE) return;

    BY_HANDLE_FILE_INFORMATION info{};
    if (GetFileInformationByHandle(handle, &info)) {
        file.createdFileTime = fileTimeToInt64(info.ftCreationTime);
        file.modifiedFileTime = fileTimeToInt64(info.ftLastWriteTime);
        file.volumeSerialNumber = info.dwVolumeSerialNumber;
        file.fileIndex =
            (static_cast<uint64_t>(info.nFileIndexHigh) << 32) |
            static_cast<uint64_t>(info.nFileIndexLow);
    }
    CloseHandle(handle);
}

// Returns Roblox player logs, newest first.
std::vector<RobloxLogFile> listPlayerLogs() {
    std::vector<RobloxLogFile> files;
    const std::wstring dir = robloxLogDir();
    if (dir.empty()) return files;

    WIN32_FIND_DATAW fd{};
    const std::wstring pattern = dir + L"\\*_last.log";
    HANDLE h = FindFirstFileW(pattern.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return files;

    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        // Skip installer logs; only Player session logs carry RPC/join lines.
        // Crashpad writes *_Player_*_CrashHandler_last.log a second after the
        // real client log. Treating that as the session steals the PID and
        // leaves detection stuck on "waiting for join info".
        const std::wstring fileName(fd.cFileName);
        if (fileName.find(L"Player") == std::wstring::npos) continue;
        if (fileName.find(L"CrashHandler") != std::wstring::npos) continue;
        RobloxLogFile f;
        f.path = dir + L"\\" + fd.cFileName;
        f.createdFileTime = fileTimeToInt64(fd.ftCreationTime);
        f.modifiedFileTime = fileTimeToInt64(fd.ftLastWriteTime);
        fillFileIdentity(f);
        files.push_back(std::move(f));
    } while (FindNextFileW(h, &fd));
    FindClose(h);

    std::sort(files.begin(), files.end(),
              [](const RobloxLogFile& a, const RobloxLogFile& b) {
        return a.modifiedFileTime > b.modifiedFileTime;
    });
    return files;
}

} // namespace

bool RobloxLogWatcher::start(BiomeCallback onBiome,
                             DisconnectCallback onDisconnect) {
    stop();
    onBiome_ = std::move(onBiome);
    onDisconnect_ = std::move(onDisconnect);
    running_ = true;
    fixedFile_ = false;
    previousBiome_.clear();
    join_ = JoinInfo{};
    lastDisconnect_ = {};
    sessionLossEmitted_ = false;
    totalLines_ = 0;
    rpcLines_ = 0;
    sessionGeneration_ = 1;
    currentVolumeSerialNumber_ = 0;
    currentFileIndex_ = 0;
    partial_.clear();
    lastLineAtMs_ = util::nowMs();
    sawTimestampedLine_ = false;
    startedAtFileTime_ = nowAsFileTime();
    nextRescanMs_ = util::nowMs() + kRescanIntervalMs;

    auto logs = listPlayerLogs();
    if (logs.empty()) {
        // Roblox may simply not be running yet; poll() keeps looking.
        return true;
    }

    const RobloxLogFile& newest = logs.front();
    HANDLE h = openShared(newest.path);
    if (h == INVALID_HANDLE_VALUE) return true;

    handle_ = h;
    currentPath_ = newest.path;
    currentFileTime_ = newest.createdFileTime;
    currentVolumeSerialNumber_ = newest.volumeSerialNumber;
    currentFileIndex_ = newest.fileIndex;

    // Seek to EOF: everything already in this file happened before the user
    // pressed start. (The Android build had a bug where pre-existing buffer
    // content was replayed, which made the server-ownership check fire against
    // a stale server — same class of bug avoided here.)
    LARGE_INTEGER size{};
    if (GetFileSizeEx(h, &size)) {
        offset_ = static_cast<uint64_t>(size.QuadPart);
        const auto count = static_cast<size_t>(std::min<uint64_t>(offset_, kSampleBytes));
        if (count) {
            firstBytes_.resize(count);
            if (!readSample(h, 0, firstBytes_.data(), count)) firstBytes_.clear();
            lastBytes_.resize(count);
            if (!readSample(h, offset_ - count, lastBytes_.data(), count)) lastBytes_.clear();
        }
    }
    return true;
}

bool RobloxLogWatcher::startFile(const std::wstring& path, bool readExisting,
                                 BiomeCallback onBiome,
                                 DisconnectCallback onDisconnect) {
    stop();
    onBiome_ = std::move(onBiome);
    onDisconnect_ = std::move(onDisconnect);
    running_ = true;
    fixedFile_ = true;
    previousBiome_.clear();
    join_ = JoinInfo{};
    lastDisconnect_ = {};
    sessionLossEmitted_ = false;
    totalLines_ = 0;
    rpcLines_ = 0;
    sessionGeneration_ = 1;
    currentVolumeSerialNumber_ = 0;
    currentFileIndex_ = 0;
    partial_.clear();
    lastLineAtMs_ = util::nowMs();
    sawTimestampedLine_ = false;
    startedAtFileTime_ = nowAsFileTime();

    HANDLE h = openShared(path);
    if (h == INVALID_HANDLE_VALUE) {
        running_ = false;
        return false;
    }

    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(h, &info)) {
        CloseHandle(h);
        running_ = false;
        return false;
    }
    handle_ = h;
    currentPath_ = path;
    currentFileTime_ = fileTimeToInt64(info.ftCreationTime);
    currentVolumeSerialNumber_ = info.dwVolumeSerialNumber;
    currentFileIndex_ =
        (static_cast<uint64_t>(info.nFileIndexHigh) << 32) |
        static_cast<uint64_t>(info.nFileIndexLow);
    offset_ = 0;

    if (!readExisting) {
        LARGE_INTEGER size{};
        if (GetFileSizeEx(h, &size)) {
            const uint64_t bootstrapEnd =
                static_cast<uint64_t>(size.QuadPart);
            readExistingJoinInfo(bootstrapEnd);
            offset_ = bootstrapEnd;
        }
    }
    return true;
}

std::vector<RobloxLogFile> RobloxLogWatcher::discoverPlayerLogs() {
    return listPlayerLogs();
}

void RobloxLogWatcher::stop() {
    closeCurrent();
    running_ = false;
    onBiome_ = nullptr;
    onDisconnect_ = nullptr;
}

void RobloxLogWatcher::closeCurrent() {
    if (handle_) {
        CloseHandle(static_cast<HANDLE>(handle_));
        handle_ = nullptr;
    }
    currentPath_.clear();
    currentFileTime_ = 0;
    currentVolumeSerialNumber_ = 0;
    currentFileIndex_ = 0;
    offset_ = 0;
    partial_.clear();
    firstBytes_.clear();
    lastBytes_.clear();
    nextIdleCheck_ = 0;
    fixedFile_ = false;
}

bool RobloxLogWatcher::matchesFile(const RobloxLogFile& file) const {
    if (!handle_ || currentPath_ != file.path) return false;
    if (file.volumeSerialNumber != 0 && currentVolumeSerialNumber_ != 0 &&
        file.fileIndex != 0 && currentFileIndex_ != 0) {
        return file.volumeSerialNumber == currentVolumeSerialNumber_ &&
               file.fileIndex == currentFileIndex_;
    }
    // Discovery could not read NTFS identity (share violation, AV lock, or a
    // restamped FindFirstFile creation time). Keep the existing tail instead
    // of treating that as a new Roblox session every poll.
    return true;
}

std::string RobloxLogWatcher::currentLogName() const {
    if (currentPath_.empty()) return {};
    size_t pos = currentPath_.find_last_of(L'\\');
    std::wstring name = (pos == std::wstring::npos) ? currentPath_
                                                    : currentPath_.substr(pos + 1);
    return http::toUtf8(name);
}

void RobloxLogWatcher::rescanForNewerLog() {
    auto logs = listPlayerLogs();
    if (logs.empty()) return;

    for (const auto& f : logs) {
        // Only adopt logs created after we started: those belong to a Roblox
        // session the user launched during this detection run, so reading them
        // from the beginning is still "only what happened after start".
        if (f.createdFileTime <= startedAtFileTime_) continue;
        if (f.createdFileTime <= currentFileTime_) continue;
        if (matchesFile(f)) continue;

        HANDLE h = openShared(f.path);
        if (h == INVALID_HANDLE_VALUE) continue;

        closeCurrent();
        handle_ = h;
        currentPath_ = f.path;
        currentFileTime_ = f.createdFileTime;
        currentVolumeSerialNumber_ = f.volumeSerialNumber;
        currentFileIndex_ = f.fileIndex;
        offset_ = 0; // new session: read it in full
        // A fresh client means a fresh server; drop stale join state so the
        // ownership check can't act on the previous session's server.
        resetSessionState();
        return;
    }

    // No file open yet (e.g. Roblox started after we did): adopt the newest.
    if (!handle_) {
        const RobloxLogFile& newest = logs.front();
        if (newest.createdFileTime <= startedAtFileTime_) return;
        HANDLE h = openShared(newest.path);
        if (h == INVALID_HANDLE_VALUE) return;
        handle_ = h;
        currentPath_ = newest.path;
        currentFileTime_ = newest.createdFileTime;
        currentVolumeSerialNumber_ = newest.volumeSerialNumber;
        currentFileIndex_ = newest.fileIndex;
        offset_ = 0;
        resetSessionState();
    }
}

void RobloxLogWatcher::rememberBytes(uint64_t start, const char* bytes, size_t count) {
    if (start == firstBytes_.size() && start < kSampleBytes) {
        firstBytes_.append(bytes, std::min(count, kSampleBytes - firstBytes_.size()));
    }
    if (count >= kSampleBytes) {
        lastBytes_.assign(bytes + count - kSampleBytes, kSampleBytes);
    } else {
        if (lastBytes_.size() + count > kSampleBytes)
            lastBytes_.erase(0, lastBytes_.size() + count - kSampleBytes);
        lastBytes_.append(bytes, count);
    }
}

void RobloxLogWatcher::readAvailable(bool firstChunk) {
    if (!handle_) return;
    HANDLE h = static_cast<HANDLE>(handle_);

    LARGE_INTEGER size{};
    if (!GetFileSizeEx(h, &size)) return;
    const uint64_t fileSize = static_cast<uint64_t>(size.QuadPart);

    // A client can truncate and fill the same file between polls. The file
    // index and even the length may stay the same. Check a bounded prefix and
    // the bytes before our cursor. Idle logs need at most one check a second.
    bool rewritten = fileSize < offset_;
    if (!rewritten && offset_ && firstChunk &&
        (fileSize > offset_ || GetTickCount64() >= nextIdleCheck_)) {
        char sample[kSampleBytes];
        if (!firstBytes_.empty()) {
            if (!readSample(h, 0, sample, firstBytes_.size())) return;
            rewritten = !std::equal(firstBytes_.begin(), firstBytes_.end(), sample);
        }
        if (!rewritten && !lastBytes_.empty() && offset_ > firstBytes_.size()) {
            if (!readSample(h, offset_ - lastBytes_.size(), sample, lastBytes_.size())) return;
            rewritten = !std::equal(lastBytes_.begin(), lastBytes_.end(), sample);
        }
        // Long identical startup banners and diagnostics can surround a new
        // join. Verify the two IDs we actually use for attribution, skipping
        // fields already covered by the prefix or tail. Check one byte beyond
        // each ID so a longer ID with the same prefix also counts as a change.
        const auto checkIdentity = [&](uint64_t at, const std::string& id, bool isJob) {
            const auto length = id.size() + 1;
            if (rewritten || id.empty() || length > sizeof(sample) ||
                at + length <= firstBytes_.size() || at >= offset_ - lastBytes_.size()) return true;
            if (!readSample(h, at, sample, length)) return false;
            const char next = sample[id.size()];
            rewritten = !std::equal(id.begin(), id.end(), sample) ||
                        (isJob ? next != '\'' : (next >= '0' && next <= '9'));
            return true;
        };
        if (!checkIdentity(jobOffset_, join_.jobId, true) ||
            !checkIdentity(userOffset_, join_.userId, false)) return;
        nextIdleCheck_ = GetTickCount64() + 1000;
    }
    if (rewritten) {
        offset_ = 0;
        partial_.clear();
        firstBytes_.clear();
        lastBytes_.clear();
        lastDisconnect_ = {};
        sawTimestampedLine_ = false;
        lastLineAtMs_ = util::nowMs();
        resetSessionState();
    }
    if (fileSize == offset_) return;

    LARGE_INTEGER pos{};
    pos.QuadPart = static_cast<LONGLONG>(offset_);
    if (!SetFilePointerEx(h, pos, nullptr, FILE_BEGIN)) return;

    // Cap per-poll reads so a huge backlog can't stall the loop.
    const uint64_t remaining = fileSize - offset_;
    const DWORD toRead = static_cast<DWORD>(
        remaining > (1u << 20) ? (1u << 20) : remaining);

    std::string buffer(toRead, '\0');
    DWORD read = 0;
    if (!ReadFile(h, buffer.data(), toRead, &read, nullptr) || read == 0) return;
    buffer.resize(read);
    rememberBytes(offset_, buffer.data(), read);
    offset_ += read;

    partial_ += buffer;
    size_t start = 0;
    for (;;) {
        size_t nl = partial_.find('\n', start);
        if (nl == std::string::npos) break;
        std::string line = partial_.substr(start, nl - start);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty()) handleLine(line, offset_ - partial_.size() + start);
        start = nl + 1;
    }
    partial_.erase(0, start);

    // Guard against a pathological line with no newline growing without bound.
    if (partial_.size() > (1u << 20)) partial_.clear();
}

void RobloxLogWatcher::handleLine(const std::string& line, uint64_t lineOffset) {
    ++totalLines_;
    const int64_t wroteAt = robloxLogLineEpochMs(line);
    const int64_t lineAt = wroteAt > 0 ? wroteAt : util::nowMs();
    if (wroteAt > 0) {
        // The start() stamp is only "no line yet". The first prefixed line
        // replaces it, even when that write is older than the open. Later
        // lines only move forward. Noise counts: a live Graveyard often has
        // no game-content line after the presence RPC.
        if (!sawTimestampedLine_ || wroteAt >= lastLineAtMs_) {
            lastLineAtMs_ = wroteAt;
        }
        sawTimestampedLine_ = true;
    } else if (!sawTimestampedLine_ && lineAt >= lastLineAtMs_) {
        lastLineAtMs_ = lineAt;
    }

    if (line.find("leaveUGC") != std::string::npos) {
        noteLeftGame(lineAt);
    }
    if (line.find(kJoinMarker) != std::string::npos ||
        line.find("Joining game") != std::string::npos) {
        parseJoinLine(line, lineOffset);
    }
    if (line.find(kRpcMarker) != std::string::npos) {
        parseRpcLine(line, lineAt);
    }
    if (line.find(kNetworkMarker) != std::string::npos) {
        parseDisconnectLine(line);
    }
}

void RobloxLogWatcher::parseJoinLine(const std::string& line, uint64_t lineOffset) {
    std::smatch m;
    const bool hasJoiningGame = std::regex_search(line, m, kJoiningGameRe);
    const std::string nextJobId = hasJoiningGame ? m[1].str() : std::string();
    const std::string nextPlaceId = hasJoiningGame ? m[2].str() : std::string();

    if (hasJoiningGame &&
        ((!join_.jobId.empty() && join_.jobId != nextJobId) ||
         (join_.jobId.empty() && !join_.placeId.empty() &&
          join_.placeId != nextPlaceId))) {
        resetSessionState();
    }
    if (hasJoiningGame) {
        join_.jobId = nextJobId;
        jobOffset_ = lineOffset + m.position(1);
        join_.placeId = nextPlaceId;
    }

    if (line.find(kJoinMarker) != std::string::npos) {
        std::string telemetryPlaceId;
        if (std::regex_search(line, m, kPlaceIdRe)) {
            telemetryPlaceId = m[1].str();
        }
        if (!telemetryPlaceId.empty() && !join_.placeId.empty() &&
            telemetryPlaceId != join_.placeId && !join_.jobId.empty()) {
            resetSessionState();
        }
        if (!telemetryPlaceId.empty()) join_.placeId = telemetryPlaceId;
        if (std::regex_search(line, m, kReferralRe)) join_.referralPage = m[1].str();
        if (std::regex_search(line, m, kUserIdRe)) {
            join_.userId = m[1].str();
            userOffset_ = lineOffset + m.position(1);
        }
    }
}

void RobloxLogWatcher::readExistingJoinInfo(uint64_t endOffset) {
    if (!handle_) return;

    HANDLE h = static_cast<HANDLE>(handle_);
    LARGE_INTEGER start{};
    if (!SetFilePointerEx(h, start, nullptr, FILE_BEGIN)) return;

    std::string partial;
    uint64_t offset = 0;
    std::vector<char> buffer(64 * 1024);
    while (offset < endOffset) {
        const uint64_t remaining = endOffset - offset;
        const DWORD requested = static_cast<DWORD>(
            std::min<uint64_t>(remaining, buffer.size()));
        DWORD read = 0;
        if (!ReadFile(h, buffer.data(), requested, &read, nullptr) ||
            read == 0) {
            break;
        }
        rememberBytes(offset, buffer.data(), read);
        offset += read;

        partial.append(buffer.data(), read);
        size_t lineStart = 0;
        for (;;) {
            const size_t newline = partial.find('\n', lineStart);
            if (newline == std::string::npos) break;

            std::string line = partial.substr(lineStart, newline - lineStart);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.find(kJoinMarker) != std::string::npos ||
                line.find("Joining game") != std::string::npos) {
                parseJoinLine(line, offset - partial.size() + lineStart);
            }
            lineStart = newline + 1;
        }
        partial.erase(0, lineStart);
    }
    if (offset != endOffset) {
        lastBytes_.clear();
        return;
    }
    // Roblox may have been mid-write when detection started. Keep the
    // unterminated tail so the live reader completes that line instead of
    // treating the remaining fragment as a whole line.
    if (partial.size() <= (1u << 20)) {
        partial_ = std::move(partial);
    }
}

void RobloxLogWatcher::resetSessionState() {
    join_ = JoinInfo{};
    previousBiome_.clear();
    sessionLossEmitted_ = false;
    ++sessionGeneration_;
}

void RobloxLogWatcher::noteLeftGame(int64_t atMs) {
    // leaveUGCGameInternal is the player leaving the experience. It ends
    // the Graveyard watch. It does not call onDisconnect_, because that
    // starts disconnect-reconnect; a process exit still rejoins on its own.
    const int64_t when = atMs > 0 ? atMs : util::nowMs();
    if (lastDisconnect_.atMs > 0 && when <= lastDisconnect_.atMs) return;
    lastDisconnect_.atMs = when;
    if (lastDisconnect_.reasonText.empty()) {
        lastDisconnect_.reasonText = "leaveUGC";
    }
}

void RobloxLogWatcher::emitSessionLoss(int reasonCode,
                                       const std::string& reasonText) {
    if (sessionLossEmitted_) return;
    sessionLossEmitted_ = true;
    lastDisconnect_.reasonCode = reasonCode;
    lastDisconnect_.reasonText = reasonText;
    lastDisconnect_.atMs = util::nowMs();
    if (onDisconnect_) onDisconnect_(lastDisconnect_);
}

void RobloxLogWatcher::parseDisconnectLine(const std::string& line) {
    if (line.find("Disconnect ASAP") != std::string::npos) return;

    const int reasonCode = parseDisconnectReasonCode(line);
    if (reasonCode != 0) {
        if (isSessionLossReasonCode(reasonCode)) {
            emitSessionLoss(reasonCode, {});
        }
        return;
    }

    const std::string reasonText = parseDisconnectReasonText(line);
    if (reasonText.empty()) return;
    if (containsIgnoreCase(reasonText, "Auto Rejoin")) {
        emitSessionLoss(lastDisconnect_.reasonCode != 0
                            ? lastDisconnect_.reasonCode
                            : kDisconnectLuaKick,
                        reasonText);
        return;
    }
    if (isTakeoverReasonText(reasonText)) {
        emitSessionLoss(kDisconnectEvicted, reasonText);
    }
}

void RobloxLogWatcher::parseRpcLine(const std::string& line, int64_t lineAtMs) {
    ++rpcLines_;

    const size_t tag = line.find(kRpcMarker);
    if (tag == std::string::npos) return;
    const size_t brace = line.find('{', tag);
    if (brace == std::string::npos) return;

    json::Value root;
    if (!json::parse(line.substr(brace), root)) return;

    const json::Value& data = root["data"];
    if (!data.is_object()) return;

    // Only react to Sol's RNG, exactly as the Android reader does; other games
    // also emit BloxstrapRPC presence payloads.
    if (data["smallImage"]["hoverText"].as_string() != "Sol's RNG") return;

    const json::Value& large = data["largeImage"];
    std::string biome = large["hoverText"].as_string();
    if (biome.empty()) return;

    std::string assetId;
    const json::Value& asset = large["assetId"];
    if (asset.is_number()) {
        assetId = std::to_string(asset.as_int());
    } else if (asset.is_string()) {
        assetId = asset.as_string();
    }

    if (biome == previousBiome_) return;
    previousBiome_ = biome;

    if (onBiome_) {
        BiomeEvent ev;
        ev.biome = biome;
        ev.assetId = assetId;
        ev.state = data["state"].as_string();
        ev.userId = join_.userId;
        ev.detectedAtEpochMs = lineAtMs > 0 ? lineAtMs : util::nowMs();
        onBiome_(ev);
    }
}

void RobloxLogWatcher::poll() {
    if (!running_) return;

    const int64_t now = util::nowMs();
    if (!fixedFile_ && now >= nextRescanMs_) {
        nextRescanMs_ = now + kRescanIntervalMs;
        rescanForNewerLog();
    }
    // readAvailable caps one read at 1MB so a backlog cannot sit inside a
    // single call. Drain a few chunks, then return. Seven sessions share
    // this thread; one fat log must not postpone the other six.
    for (int chunk = 0; chunk < 4; ++chunk) {
        const uint64_t before = offset_;
        readAvailable(chunk == 0);
        if (offset_ == before) break;
    }
    lastPolledAtMs_ = util::nowMs();
}
