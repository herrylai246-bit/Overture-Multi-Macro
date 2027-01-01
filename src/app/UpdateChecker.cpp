#ifdef OVERTURE_SINGLE_FILE
#include "../common/RuntimeFiles.hpp"
#endif
#include "UpdateChecker.hpp"

#include <windows.h>
#include <bcrypt.h>

#include <fstream>
#include <filesystem>
#include <climits>
#include <vector>

#include "AppIdentity.hpp"
#include "../common/Http.hpp"

namespace updater {

namespace {

constexpr long long kMaxUpdateBytes = 200LL * 1024LL * 1024LL;
constexpr char kTrustedUpdatePrefix[] =
    "https://macro.114514.hk/";

bool isHexDigest(const std::string& value) {
    if (value.size() != 64) return false;
    for (char c : value) {
        const bool digit = c >= '0' && c <= '9';
        const bool lower = c >= 'a' && c <= 'f';
        const bool upper = c >= 'A' && c <= 'F';
        if (!digit && !lower && !upper) return false;
    }
    return true;
}

std::string lower(std::string value) {
    for (char& c : value) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return value;
}

bool sha256(const std::string& data, std::string& digest, std::string& error) {
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    DWORD objectLength = 0;
    DWORD resultLength = 0;
    DWORD hashLength = 0;
    std::vector<unsigned char> object;
    std::vector<unsigned char> bytes;

    NTSTATUS status = BCryptOpenAlgorithmProvider(
        &algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0);
    if (status < 0) {
        error = "Could not initialize SHA-256.";
        return false;
    }
    status = BCryptGetProperty(algorithm, BCRYPT_OBJECT_LENGTH,
                               reinterpret_cast<PUCHAR>(&objectLength),
                               sizeof(objectLength), &resultLength, 0);
    if (status >= 0) {
        status = BCryptGetProperty(algorithm, BCRYPT_HASH_LENGTH,
                                   reinterpret_cast<PUCHAR>(&hashLength),
                                   sizeof(hashLength), &resultLength, 0);
    }
    if (status >= 0) {
        object.resize(objectLength);
        bytes.resize(hashLength);
        status = BCryptCreateHash(algorithm, &hash, object.data(), objectLength,
                                  nullptr, 0, 0);
    }
    if (status >= 0) {
        status = BCryptHashData(
            hash, reinterpret_cast<PUCHAR>(const_cast<char*>(data.data())),
            static_cast<ULONG>(data.size()), 0);
    }
    if (status >= 0) {
        status = BCryptFinishHash(hash, bytes.data(), hashLength, 0);
    }

    if (hash) BCryptDestroyHash(hash);
    BCryptCloseAlgorithmProvider(algorithm, 0);
    if (status < 0) {
        error = "Could not calculate SHA-256.";
        return false;
    }

    static const char* hex = "0123456789abcdef";
    digest.clear();
    digest.reserve(bytes.size() * 2);
    for (unsigned char byte : bytes) {
        digest.push_back(hex[(byte >> 4) & 0x0F]);
        digest.push_back(hex[byte & 0x0F]);
    }
    return true;
}

bool writeTemporaryArchive(const std::string& bytes, std::wstring& path,
                           std::string& error) {
    wchar_t directory[MAX_PATH]{};
    const DWORD length =
        GetTempPathW(static_cast<DWORD>(std::size(directory)), directory);
    if (length == 0 || length >= std::size(directory)) {
        error = "Could not locate the Windows temporary directory.";
        return false;
    }

    wchar_t temporary[MAX_PATH]{};
    if (GetTempFileNameW(directory, L"OMM", 0, temporary) == 0) {
        error = "Could not create a temporary update file.";
        return false;
    }
    // Write only the reserved file. The GUI cleans up the returned path on
    // failure, so expose it only after a successful, non-replacing rename.
    const auto destination = std::wstring(temporary) + L".zip";
    std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
    output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    output.close();
    if (!output || !MoveFileExW(temporary, destination.c_str(), MOVEFILE_WRITE_THROUGH)) {
        error = "Could not write the downloaded update.";
        DeleteFileW(temporary);
        return false;
    }
    path = destination;
    return true;
}

std::wstring quoteArgument(const std::wstring& value) {
    std::wstring escaped(1, L'"');
    size_t slashes = 0;
    for (wchar_t c : value) {
        if (c == L'\\') {
            ++slashes;
            continue;
        }
        escaped.append(c == L'"' ? 2 * slashes + 1 : slashes, L'\\');
        escaped.push_back(c);
        slashes = 0;
    }
    // Backslashes before the closing quote must be doubled. Removing
    // the slash of a drive root would make it relative to that drive's CWD.
    escaped.append(2 * slashes, L'\\');
    return escaped + L'"';
}

std::wstring powershellExecutable() {
    wchar_t windowsDirectory[MAX_PATH]{};
    const UINT length =
        GetWindowsDirectoryW(windowsDirectory, std::size(windowsDirectory));
    if (length == 0 || length >= std::size(windowsDirectory)) {
        return L"powershell.exe";
    }
    return std::wstring(windowsDirectory, length) +
           L"\\System32\\WindowsPowerShell\\v1.0\\powershell.exe";
}

std::wstring copyScriptToTemp(const std::wstring& scriptPath) {
    wchar_t directory[MAX_PATH]{};
    const DWORD length =
        GetTempPathW(static_cast<DWORD>(std::size(directory)), directory);
    if (length == 0 || length >= std::size(directory)) return {};

    wchar_t temporary[MAX_PATH]{};
    if (GetTempFileNameW(directory, L"OMM", 0, temporary) == 0) return {};
    const std::wstring destination = std::wstring(temporary) + L".ps1";
    DeleteFileW(temporary);
    // GetTempFileName reserves the .tmp path, not its .ps1 sibling.
    // Do not truncate or remove another updater's existing script.
    if (!CopyFileW(scriptPath.c_str(), destination.c_str(), TRUE)) return {};
    return destination;
}

}  // namespace

bool parseManifest(const json::Value& root, UpdateInfo& update,
                   std::string& error) {
    if (!root.is_object()) {
        error = "The update server returned an invalid manifest.";
        return false;
    }
    const std::string platform = root["platform"].as_string();
    if (platform.empty()) {
        error =
            "The update server is outdated and does not support Windows "
            "releases yet.";
        return false;
    }
    if (platform != "windows") {
        error = "The update server returned a non-Windows release.";
        return false;
    }

    const long long code = root["build_number"].as_int(0);
    const std::string version = root["version_name"].as_string();
    const std::string url = root["download_url"].as_string();
    const std::string hash = root["sha256"].as_string();
    const long long size = root["size"].as_int(0);
    if (code <= 0 || code > INT_MAX || root["build_number"].as_number()!=code ||
        root["size"].as_number()!=size || version.empty() || url.empty() || !isHexDigest(hash) ||
        size <= 0 || size > kMaxUpdateBytes) {
        error = "The update server returned an incomplete Windows manifest.";
        return false;
    }
    if (url.rfind(kTrustedUpdatePrefix, 0) != 0) {
        error = "The update download URL is not trusted.";
        return false;
    }

    update.updateCode = static_cast<int>(code);
    update.versionName = version;
    update.downloadUrl = url;
    update.sha256 = lower(hash);
    update.size = size;
    update.prerelease = root["prerelease"].as_bool(false);
    return true;
}

CheckResult checkForUpdate(UpdateInfo& update, std::string& error,
                           bool includeBeta) {
    const std::string url =
        std::string(AppIdentity::kUpdateApiUrl) +
        "?platform=windows&include_beta=" + (includeBeta ? "true" : "false");
    http::Timeouts limits;
    limits.maxResponseBytes = 256u * 1024u;
    const http::Response response = http::get(url, {}, limits);
    if (response.status == 404) return CheckResult::UpToDate;
    if (!response.ok()) {
        error = response.status == 0
                    ? "Could not connect to the update server."
                    : "Update server returned HTTP " +
                          std::to_string(response.status) + ".";
        return CheckResult::Failed;
    }

    json::Value root;
    if (!json::parse(response.body, root) ||
        !parseManifest(root, update, error)) {
        if (error.empty()) error = "Could not parse the update manifest.";
        return CheckResult::Failed;
    }
    return update.updateCode > AppIdentity::kUpdateCode
               ? CheckResult::Available
               : CheckResult::UpToDate;
}

bool downloadUpdate(const UpdateInfo& update, std::wstring& archivePath,
                    std::string& error) {
    archivePath.clear();
    if (update.updateCode <= AppIdentity::kUpdateCode || update.size<=0 || update.size>kMaxUpdateBytes ||
        !isHexDigest(update.sha256) ||
        update.downloadUrl.rfind(kTrustedUpdatePrefix, 0) != 0) {
        error = "The update manifest is not valid for this application.";
        return false;
    }

    http::Timeouts limits;
    limits.maxResponseBytes = static_cast<std::size_t>(update.size);
    const http::Response response = http::get(update.downloadUrl, {}, limits);
    if (!response.ok()) {
        error = response.status == 0
                    ? "Could not download the update."
                    : "Update download returned HTTP " +
                          std::to_string(response.status) + ".";
        return false;
    }
    if (static_cast<long long>(response.body.size()) != update.size) {
        error = "The downloaded update size does not match the manifest.";
        return false;
    }

    std::string digest;
    if (!sha256(response.body, digest, error) ||
        lower(digest) != lower(update.sha256)) {
        error = "The downloaded update failed SHA-256 verification.";
        return false;
    }
    return writeTemporaryArchive(response.body, archivePath, error);
}

unsigned long updaterProcessCreationFlags() {
    // CREATE_NO_WINDOW hides the console. CREATE_NEW_PROCESS_GROUP plus
    // CREATE_BREAKAWAY_FROM_JOB keep the helper alive after this process
    // exits. DETACHED_PROCESS is intentionally omitted: PowerShell 5.1 then
    // returns 0 without executing -File, so the macro closes and nothing
    // else happens.
    return CREATE_NO_WINDOW | CREATE_NEW_PROCESS_GROUP |
           CREATE_BREAKAWAY_FROM_JOB;
}

namespace {
std::wstring installedDirectory() {
    std::wstring executable(32768, L'\0');
    const auto length = GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));
    if (length == 0 || length >= executable.size()) return {};
    executable.resize(length);
    return std::filesystem::path(executable).parent_path().wstring();
}

bool launchHelper(const std::wstring& installDirectory, const std::wstring& archivePath,
                  bool recoverOnly, std::string& error) {
    if (installDirectory.empty()) {
        error = "Could not locate the macro installation directory.";
        return false;
    }
#ifdef OVERTURE_SINGLE_FILE
    const auto scriptPath = (runtime_files::directory() / L"Update.ps1").wstring();
#else
    const auto scriptPath = (std::filesystem::path(installDirectory) / L"Update.ps1").wstring();
#endif
    const auto scriptAttributes = GetFileAttributesW(scriptPath.c_str());
    if (scriptAttributes == INVALID_FILE_ATTRIBUTES || (scriptAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
        error = recoverOnly ? "安裝資料夾缺少 Update.ps1。請從原本的安裝包補回這個檔案，再重新開啟 Macro。"
                            : "Update.ps1 is missing from the installation.";
        return false;
    }

    std::wstring scriptToRun = copyScriptToTemp(scriptPath);
    if (scriptToRun.empty()) scriptToRun = scriptPath;

    std::wstring command =
        quoteArgument(powershellExecutable()) +
        L" -NoProfile -ExecutionPolicy Bypass -File " +
        quoteArgument(scriptToRun) +
        (recoverOnly ? L" -RecoverOnly" : L" -ArchivePath " + quoteArgument(archivePath)) +
        L" -TargetDirectory " +
        quoteArgument(installDirectory) + L" -ProcessId " +
        std::to_wstring(GetCurrentProcessId());
    std::vector<wchar_t> commandLine(command.begin(), command.end());
    commandLine.push_back(L'\0');

    auto startHelper = [&](DWORD flags, PROCESS_INFORMATION& process) {
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        process = PROCESS_INFORMATION{};
        return CreateProcessW(nullptr, commandLine.data(), nullptr, nullptr,
                              FALSE, flags, nullptr, nullptr, &startup,
                              &process) != FALSE;
    };

    PROCESS_INFORMATION process{};
    DWORD flags = updaterProcessCreationFlags();
    if (!startHelper(flags, process)) {
        flags = CREATE_NO_WINDOW | CREATE_NEW_PROCESS_GROUP;
        commandLine.assign(command.begin(), command.end());
        commandLine.push_back(L'\0');
        if (!startHelper(flags, process)) {
            error = recoverOnly ? "無法開啟 Windows PowerShell。請確認可以執行 Update.ps1，再重新開啟 Macro。"
                                : "Could not start the update helper.";
            return false;
        }
    }
    CloseHandle(process.hThread);
    Sleep(200);
    if (WaitForSingleObject(process.hProcess, 0) == WAIT_OBJECT_0) {
        error = recoverOnly ? "還原程式已提前結束。請保留備份，並查看安裝資料夾內的 update.log。"
                            : "The update helper exited before the macro could close.";
        CloseHandle(process.hProcess);
        return false;
    }
    CloseHandle(process.hProcess);
    return true;
}

}  // namespace

bool launchUpdater(const std::wstring& archivePath, std::string& error) {
    if (archivePath.empty() || GetFileAttributesW(archivePath.c_str()) == INVALID_FILE_ATTRIBUTES) {
        error = "The verified update archive is missing.";
        return false;
    }
    return launchHelper(installedDirectory(), archivePath, false, error);
}

RecoveryState recoveryState(const std::wstring& directory) {
    const auto dir = directory.empty() ? installedDirectory() : directory;
    if (dir.empty()) return RecoveryState::None;
    const auto work = (std::filesystem::path(dir) / L".overture-update").wstring();
    enum class Kind { Missing, File, Folder, Unknown };
    const auto kind = [](const std::wstring& path) {
        const auto attrs = GetFileAttributesW(path.c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES) {
            const auto error = GetLastError();
            return (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND)
                       ? Kind::Missing : Kind::Unknown;
        }
        if (attrs & FILE_ATTRIBUTE_REPARSE_POINT) return Kind::Unknown;
        return (attrs & FILE_ATTRIBUTE_DIRECTORY) ? Kind::Folder : Kind::File;
    };
    const auto folder = kind(work);
    if (folder == Kind::Missing) return RecoveryState::None;
    if (folder != Kind::Folder) return RecoveryState::Unavailable;
    const auto pending = kind(work + L"\\pending.json");
    const auto mirror = kind(work + L"\\recovery.json");
    const auto finished = kind(work + L"\\finished.json");
    for (auto entry : {pending, mirror, finished}) {
        if (entry != Kind::Missing && entry != Kind::File) return RecoveryState::Unavailable;
    }
    // Keep this decision in sync with Test-RecoveryNeeded in Update.ps1.
    // The second journal can still be present after a successful commit.
    if (finished == Kind::File)
        return pending == Kind::File ? RecoveryState::Unavailable : RecoveryState::None;
    if (pending == Kind::File || mirror == Kind::File) return RecoveryState::Pending;
    for (const auto* suffix : {L"\\old", L"\\discard"}) {
        const auto path = work + suffix;
        const auto entry = kind(path);
        if (entry == Kind::Missing) continue;
        std::error_code error;
        if (entry != Kind::Folder || !std::filesystem::is_empty(path, error) || error)
            return RecoveryState::Unavailable;
    }
    return RecoveryState::None;
}

bool launchRecovery(std::string& error) {
    const auto dir = installedDirectory();
    if (dir.empty() || recoveryState(dir) != RecoveryState::Pending) {
        error = "找不到尚未完成的更新紀錄。";
        return false;
    }
    return launchHelper(dir, {}, true, error);
}

}  // namespace updater
