#pragma once

#include <string>

#include "../common/Json.hpp"

namespace updater {

struct UpdateInfo {
    int updateCode = 0;
    std::string versionName;
    std::string downloadUrl;
    std::string sha256;
    long long size = 0;
    bool prerelease = false;
};

enum class CheckResult { UpToDate, Available, Failed };

CheckResult checkForUpdate(UpdateInfo& update, std::string& error,
                           bool includeBeta);
bool parseManifest(const json::Value& root, UpdateInfo& update,
                   std::string& error);
bool downloadUpdate(const UpdateInfo& update, std::wstring& archivePath,
                    std::string& error);
bool launchUpdater(const std::wstring& archivePath, std::string& error);
// Only an unfinished publish blocks startup. With no directory argument,
// inspect the executable's installation, regardless of the working directory.
enum class RecoveryState { None, Pending, Unavailable };
RecoveryState recoveryState(const std::wstring& directory = {});
bool launchRecovery(std::string& error);
// Creation flags for the PowerShell helper. DETACHED_PROCESS must never be
// included: PowerShell 5.1 then exits 0 without running Update.ps1.
unsigned long updaterProcessCreationFlags();

}  // namespace updater
