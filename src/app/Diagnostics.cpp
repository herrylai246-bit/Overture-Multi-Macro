#include "Diagnostics.hpp"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <fstream>
#include <sstream>

#include "AppIdentity.hpp"
#include "../detection/BiomeStats.hpp"
#include "../common/Http.hpp"
#include "../common/Json.hpp"

namespace diagnostics {

namespace {

struct OsVersion {
    unsigned long major = 0;
    unsigned long minor = 0;
    unsigned long build = 0;
};

struct RtlOsVersionInfoW {
    ULONG size = sizeof(RtlOsVersionInfoW);
    ULONG major = 0;
    ULONG minor = 0;
    ULONG build = 0;
    ULONG platform = 0;
    WCHAR servicePack[128]{};
};

OsVersion windowsVersion() {
    OsVersion result;
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    if (ntdll) {
        using RtlGetVersion = LONG(WINAPI*)(RtlOsVersionInfoW*);
        auto getVersion = reinterpret_cast<RtlGetVersion>(
            GetProcAddress(ntdll, "RtlGetVersion"));
        if (getVersion) {
            RtlOsVersionInfoW info;
            if (getVersion(&info) == 0) {
                result.major = info.major;
                result.minor = info.minor;
                result.build = info.build;
                return result;
            }
        }
    }

    OSVERSIONINFOW info{};
    info.dwOSVersionInfoSize = sizeof(info);
    if (GetVersionExW(&info)) {
        result.major = info.dwMajorVersion;
        result.minor = info.dwMinorVersion;
        result.build = info.dwBuildNumber;
    }
    return result;
}

std::string architecture() {
    SYSTEM_INFO info{};
    GetNativeSystemInfo(&info);
    switch (info.wProcessorArchitecture) {
        case PROCESSOR_ARCHITECTURE_AMD64:
            return "x64";
        case PROCESSOR_ARCHITECTURE_ARM64:
            return "ARM64";
        case PROCESSOR_ARCHITECTURE_INTEL:
            return "x86";
        default:
            return "unknown";
    }
}

std::string timestampUtc() {
    SYSTEMTIME time{};
    GetSystemTime(&time);
    char value[32]{};
    sprintf_s(value, "%04u-%02u-%02uT%02u:%02u:%02uZ", time.wYear, time.wMonth,
              time.wDay, time.wHour, time.wMinute, time.wSecond);
    return value;
}

std::string redactLog(std::string line) {
    const std::string marker = ".ROBLOSECURITY=";
    size_t searchFrom = 0;
    for (size_t start; (start = line.find(marker, searchFrom)) != std::string::npos;) {
        const size_t valueStart = start + marker.size();
        const size_t valueEnd = line.find_first_of(" \t\r\n;)", valueStart);
        line.replace(valueStart, valueEnd == std::string::npos ? std::string::npos
                                                              : valueEnd - valueStart,
                     "<redacted>");
        searchFrom = valueStart + 10;
    }
    // URLs in free-form errors can contain webhook credentials or private
    // server codes even though the structured settings omit those values.
    std::string lowerLine = line;
    std::transform(lowerLine.begin(), lowerLine.end(), lowerLine.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    for (const char* scheme : {"https://", "http://"}) {
        searchFrom = 0;
        for (size_t start; (start = lowerLine.find(scheme, searchFrom)) != std::string::npos;) {
            const size_t end = line.find_first_of(" \t\r\n\"<>", start);
            const size_t count = end == std::string::npos ? std::string::npos : end - start;
            line.replace(start, count, "<redacted-url>");
            lowerLine.replace(start, count, "<redacted-url>");
            searchFrom = start + 14;
        }
    }
    return line;
}

json::Value makeAccountSummary(const RobloxAccount& account) {
    json::Value value;
    value.set("userId", account.userId);
    value.set("username", account.username);
    value.set("displayName", account.displayName);
    value.set("enabled", account.enabled);
    value.set("cookieStored", !account.protectedCookie.empty());
    value.set("webhookOverrideConfigured",
              !account.protectedWebhookUrl.empty());
    value.set("privateServerLinkConfigured",
              !account.privateServerLink.empty());
    return value;
}

json::Value makeClientSummary(const DetectionClientSnapshot& item) {
    json::Value value;
    value.set("logName", item.client.logName);
    value.set("processId", static_cast<long long>(item.client.processId));
    value.set("processCreationFileTime",
              std::to_string(item.client.processCreationFileTime));
    value.set("sessionGeneration",
              std::to_string(item.client.sessionGeneration));
    value.set("linesRead", std::to_string(item.client.linesRead));
    value.set("rpcLinesSeen", std::to_string(item.client.rpcLinesSeen));
    value.set("lastLineAtMs", std::to_string(item.client.lastLineAtMs));
    value.set("accountLabel", item.accountLabel);
    value.set("status", item.status);
    value.set("sinister", item.sinisterNpc != SinisterNpc::None);
    value.set("sinisterNpc", sinisterNpcName(item.sinisterNpc));
    value.set("automationPaused", item.automationPaused);
    value.set("lastError", redactLog(item.lastError));
    value.set("currentBiome", item.client.currentBiome);
    value.set("userId", item.client.join.userId);
    value.set("jobId", item.client.join.jobId);
    value.set("placeId", item.client.join.placeId);
    value.set("referralPage", item.client.join.referralPage);
    return value;
}

}  // namespace

std::string timestampLog(const std::string& message) {
    return "[" + timestampUtc() + "] " + message;
}

bool exportSafeFile(const std::string& path, const Config& config,
                    const AccountStore& accounts,
                    const DetectionSnapshot& snapshot,
                    const std::vector<std::string>& recentLogs,
                    std::string& error, std::size_t discardedLogLines) {
    const OsVersion version = windowsVersion();
    json::Value root;
    root.set("format", "OvertureMultiMacroDiagnostics");
    root.set("version", 1);
    root.set("generatedAtUtc", timestampUtc());

    json::Value application;
    application.set("name", AppIdentity::kName);
    application.set("version", AppIdentity::kVersion);
    application.set("displayVersion", AppIdentity::kDebugVersion);
    root.set("application", application);

    json::Value windows;
    windows.set("major", static_cast<int>(version.major));
    windows.set("minor", static_cast<int>(version.minor));
    windows.set("build", static_cast<int>(version.build));
    windows.set("architecture", architecture());
    root.set("windows", windows);

    json::Value settings;
    settings.set("webhookConfigured", !config.webhookUrl.empty());
    settings.set("serverLinkConfigured", !config.serverLink.empty());
    settings.set("legacyCookieStored", config.hasRobloxCookie());
    settings.set("rareBiomePingUserConfigured",
                 !config.rareBiomePingUserId.empty());
    settings.set("pingEveryoneOnRare", config.pingEveryoneOnRare);
    settings.set("serverOwnershipCheckEnabled",
                 config.serverOwnershipCheckEnabled);
    settings.set("autoRejoinPrivateServerEnabled",
                 config.autoRejoinPrivateServerEnabled);
    settings.set("autoReconnectOnDisconnectEnabled",
                 config.autoReconnectOnDisconnectEnabled);
    settings.set("lockUserInputDuringPlayNavigation",
                 config.lockUserInputDuringPlayNavigation);
    settings.set("antiAfkEnabled", config.antiAfkEnabled);
    settings.set("antiAfkAction", config.antiAfkAction);
    settings.set("antiAfkIntervalSeconds", config.antiAfkIntervalSeconds);
    settings.set("antiAfkStepDelaySeconds", config.antiAfkStepDelaySeconds);
    settings.set("antiAfkRoundIntervalSeconds",
                 config.antiAfkRoundIntervalSeconds);
    settings.set("edenScanIntervalMs", config.edenScanIntervalMs);
    settings.set("edenPingUserConfigured", !config.edenPingUserId.empty());
    settings.set("edenScreenshotEnabled", config.edenScreenshotEnabled);
    settings.set("rareBiomeScreenshotEnabled",
                 config.rareBiomeScreenshotEnabled);
    settings.set("sinisterDetectionEnabled",
                 config.sinisterSDetectionEnabled || config.sinisterPDetectionEnabled);
    settings.set("sinisterSDetectionEnabled", config.sinisterSDetectionEnabled);
    settings.set("sinisterPDetectionEnabled", config.sinisterPDetectionEnabled);
    settings.set("sinisterPingConfigured",
                 !config.sinisterPingRoleId.empty() ||
                     !config.sinisterPingUserId.empty());
    json::Value monitoredBiomes(json::Array{});
    for (const std::string& biome : config.monitoredBiomes) {
        monitoredBiomes.push_back(biome);
    }
    settings.set("monitoredBiomes", monitoredBiomes);
    root.set("settings", settings);
    root.set("settingsScope", "export_time_snapshot_not_historical_state");

    json::Value accountSummaries(json::Array{});
    for (const RobloxAccount& account : accounts.accounts()) {
        accountSummaries.push_back(makeAccountSummary(account));
    }
    root.set("accounts", accountSummaries);

    json::Value runtime;
    runtime.set("capturedAtMs", std::to_string(snapshot.capturedAtMs));
    runtime.set("monitoredClients",
                static_cast<int>(snapshot.monitoredClients));
    runtime.set("verifiedAccounts",
                static_cast<int>(snapshot.verifiedAccounts));
    runtime.set("pausedAccounts", static_cast<int>(snapshot.pausedAccounts));
    runtime.set("waitingVerificationAccounts",
                static_cast<int>(snapshot.waitingVerificationAccounts));
    runtime.set("latestBiome", snapshot.latestBiome);
    runtime.set("latestError", redactLog(snapshot.latestError));
    runtime.set("sinisterPresent", !snapshot.activeSinister.empty());
    runtime.set("activeSinister", snapshot.activeSinister);
    json::Value clients(json::Array{});
    for (const DetectionClientSnapshot& item : snapshot.clients) {
        clients.push_back(makeClientSummary(item));
    }
    runtime.set("clients", clients);
    root.set("runtime", runtime);

    json::Value allTime;
    for (const auto& entry : biome_stats::load()) {
        allTime.set(entry.first, entry.second);
    }
    root.set("allTimeBiomeCounts", allTime);

    json::Value logs(json::Array{});
    const size_t first =
        recentLogs.size() > kMaxRecentLogLines
            ? recentLogs.size() - kMaxRecentLogLines
            : 0;
    for (size_t i = first; i < recentLogs.size(); ++i) {
        logs.push_back(redactLog(recentLogs[i]));
    }
    root.set("recentLogs", logs);
    json::Value history;
    history.set("limit", static_cast<int>(kMaxRecentLogLines));
    history.set("discardedLines", std::to_string(discardedLogLines + first));
    history.set("timestampBasis", "UTC time received by Macro GUI; not the original Roblox event time");
    history.set("scope", "current_macro_process");
    root.set("logHistory", history);

    std::ofstream output(http::toWide(path).c_str(),
                         std::ios::binary | std::ios::trunc);
    if (!output) {
        error = "Could not open the diagnostic file for writing.";
        return false;
    }
    output << root.dump();
    if (!output) {
        error = "Could not write the diagnostic file.";
        return false;
    }
    return true;
}

}  // namespace diagnostics
