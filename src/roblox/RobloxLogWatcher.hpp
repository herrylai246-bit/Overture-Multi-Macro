#pragma once
//
// Watches Roblox's PC log files and extracts:
//   1. [BloxstrapRPC] rich-presence payloads -> current Sol's RNG biome
//   2. game-join telemetry -> jobId / placeId / referral_page / userId,
//      used by RobloxServerDetector to decide whose server this is.
//   3. [FLog::Network] kick/disconnect markers so disconnect reconnect can
//      force-close a still-open client before Sol's RNG Auto Rejoin teleports
//      into a ghost server.
//
// Roblox writes these to %LOCALAPPDATA%\Roblox\logs\*_last.log, which removes
// the entire Shizuku/READ_LOGS problem the Android build had to solve.
//
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

struct BiomeEvent {
    std::string biome;
    std::string assetId;
    std::string state;
    std::string userId;
    // Unix epoch milliseconds when Roblox wrote the log line. Embeds and the
    // Sinister clock use this instead of the later read or Discord send time.
    int64_t detectedAtEpochMs = 0;
};

// Unix milliseconds of a Roblox Player log prefix
// ("2026-11-01T17:33:26.745Z"). Zero when the line has none.
// WndProcessCheck and SingleSurfaceApp noise uses the same prefix and counts
// as the file still being written.
int64_t robloxLogLineEpochMs(const std::string& line);

struct JoinInfo {
    std::string jobId;
    std::string placeId;
    std::string referralPage;
    std::string userId;
    bool complete() const { return !jobId.empty() && !placeId.empty(); }
};

struct DisconnectEvent {
    int reasonCode = 0;
    std::string reasonText;
    int64_t atMs = 0;
};

struct RobloxLogFile {
    std::wstring path;
    int64_t createdFileTime = 0;
    int64_t modifiedFileTime = 0;
    uint32_t volumeSerialNumber = 0;
    uint64_t fileIndex = 0;
};

class RobloxLogWatcher {
public:
    using BiomeCallback = std::function<void(const BiomeEvent&)>;
    using DisconnectCallback = std::function<void(const DisconnectEvent&)>;

    // Begins watching. Like the Android build (after the stale-buffer fix),
    // only log content produced *after* this call is ever acted on: the
    // current log is seeked to EOF, and any log file created later is read
    // from its start.
    bool start(BiomeCallback onBiome, DisconnectCallback onDisconnect = {});

    // Watches one specific Roblox client log. Used by MultiRobloxLogWatcher to
    // give every concurrently running client isolated parser/join/biome state.
    // `readExisting=false` bootstraps only join metadata from existing content
    // and seeks biome processing to EOF, so stale biome events are never
    // replayed while ownership checks can still identify an already-running
    // client. `true` reads a newly created client log from its start.
    bool startFile(const std::wstring& path, bool readExisting,
                   BiomeCallback onBiome, DisconnectCallback onDisconnect = {});

    void stop();

    // Pumps the watcher. Call regularly from the main loop; does file I/O but
    // never blocks for long.
    void poll();

    const JoinInfo& joinInfo() const { return join_; }
    const DisconnectEvent& lastDisconnect() const { return lastDisconnect_; }

    // Diagnostics mirrored from the Android reader.
    uint64_t totalLinesRead() const { return totalLines_; }
    uint64_t rpcLinesSeen() const { return rpcLines_; }
    int64_t lastLineAtMs() const { return lastLineAtMs_; }
    // When this file was last polled, including a poll that found no new
    // bytes. Silence is lastPolledAtMs - lastLineAtMs, not decision time
    // minus lastLineAtMs, so the other sessions on the shared thread do
    // not age this tail.
    int64_t lastPolledAtMs() const { return lastPolledAtMs_; }
    uint64_t sessionGeneration() const { return sessionGeneration_; }
    int64_t currentFileTime() const { return currentFileTime_; }
    std::string currentLogName() const;
    const std::string& currentBiome() const { return previousBiome_; }
    const std::wstring& currentPath() const { return currentPath_; }
    bool hasLogFile() const { return handle_ != nullptr; }
    bool matchesFile(const RobloxLogFile& file) const;

    static std::vector<RobloxLogFile> discoverPlayerLogs();

private:
    void closeCurrent();
    // Picks up a newly created log file (a fresh Roblox launch) if one appears.
    void rescanForNewerLog();
    void readAvailable(bool firstChunk);
    void rememberBytes(uint64_t start, const char* bytes, size_t count);
    void handleLine(const std::string& line, uint64_t lineOffset);
    void parseRpcLine(const std::string& line, int64_t lineAtMs);
    void parseJoinLine(const std::string& line, uint64_t lineOffset);
    void parseDisconnectLine(const std::string& line);
    void noteLeftGame(int64_t atMs);
    void emitSessionLoss(int reasonCode, const std::string& reasonText);
    void readExistingJoinInfo(uint64_t endOffset);
    void resetSessionState();

    BiomeCallback onBiome_;
    DisconnectCallback onDisconnect_;
    void* handle_ = nullptr;      // HANDLE to the log file being tailed
    std::wstring currentPath_;
    int64_t currentFileTime_ = 0; // creation time of the tailed log
    uint32_t currentVolumeSerialNumber_ = 0;
    uint64_t currentFileIndex_ = 0;
    int64_t startedAtFileTime_ = 0;
    int64_t nextRescanMs_ = 0;
    uint64_t offset_ = 0;
    std::string partial_;         // trailing partial line between reads
    std::string firstBytes_, lastBytes_;
    uint64_t nextIdleCheck_ = 0;

    std::string previousBiome_;
    JoinInfo join_;
    uint64_t jobOffset_ = 0, userOffset_ = 0;
    DisconnectEvent lastDisconnect_;
    bool sessionLossEmitted_ = false;

    uint64_t totalLines_ = 0;
    uint64_t rpcLines_ = 0;
    int64_t lastLineAtMs_ = 0;
    // False until a prefixed Player line replaces the start() "now" seed.
    // That seed must not outlive the first real write time: a catch-up read
    // of a file that stopped minutes ago would look freshly written.
    bool sawTimestampedLine_ = false;
    int64_t lastPolledAtMs_ = 0;
    uint64_t sessionGeneration_ = 0;
    bool running_ = false;
    bool fixedFile_ = false;
};
