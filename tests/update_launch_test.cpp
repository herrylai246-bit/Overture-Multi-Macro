// Build the real downloader and helper command against in-memory HTTP and
// process fixtures. No network library is linked and no subprocess is run.
#define NOMINMAX
#include "TestEnvironment.hpp"
#include "../src/common/Http.hpp"
#include "../src/app/UpdateChecker.hpp"
#include <shellapi.h>
#include <algorithm>
#include <cstdio>
#include <fstream>

namespace fixture {
namespace fs = std::filesystem;
fs::path installation;
std::vector<std::wstring> command;
std::vector<DWORD> launches;
unsigned failures{};
void check(bool ok, const char* name) {
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", name);
    if (!ok) ++failures;
}
std::string read(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(file), {});
}
DWORD module(HMODULE, wchar_t* buffer, DWORD size) {
    const auto path = (installation / "Overture-Multi-Macro.exe").wstring();
    if (path.size() >= size) return 0;
    std::copy(path.begin(), path.end(), buffer);
    return static_cast<DWORD>(path.size());
}
UINT reserve(const wchar_t* dir, const wchar_t*, UINT, wchar_t* buffer) {
    const auto path = (fs::path(dir) / "reserved.tmp").wstring();
    if (path.size() >= MAX_PATH) return 0;
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return 0;
    CloseHandle(file);
    std::copy(path.begin(), path.end(), buffer);
    buffer[path.size()] = 0;
    return 1;
}
BOOL launch(LPCWSTR, LPWSTR line, LPSECURITY_ATTRIBUTES, LPSECURITY_ATTRIBUTES,
            BOOL, DWORD flags, LPVOID, LPCWSTR, LPSTARTUPINFOW, LPPROCESS_INFORMATION pi) {
    launches.push_back(flags);
    if (flags & CREATE_BREAKAWAY_FROM_JOB) {
        line[0] = 0; // CreateProcessW may modify the input on failure.
        return FALSE;
    }
    int count{};
    auto args = CommandLineToArgvW(line, &count);
    if (!args) return FALSE;
    command.assign(args, args + count);
    LocalFree(args);
    pi->hThread = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    pi->hProcess = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    return pi->hThread && pi->hProcess;
}
}  // namespace fixture

http::Response http::get(const std::string&, const std::vector<Header>&, Timeouts) {
    http::Response response;
    response.status = 200;
    response.body = "abc";
    return response;
}
#define GetModuleFileNameW fixture::module
#define GetTempFileNameW fixture::reserve
#define CreateProcessW fixture::launch
#include "../src/app/UpdateChecker.cpp"
#undef CreateProcessW
#undef GetTempFileNameW
#undef GetModuleFileNameW

int main() {
    TestEnvironment environment;
    using namespace fixture;
    const auto temp = fs::temp_directory_path();
    installation = temp / L"測試 Macro [A]";
    fs::create_directories(installation / ".overture-update");
    std::ofstream(installation / "Update.ps1") << "fixture";
    const auto archive = temp / "reserved.tmp.zip";
    const auto script = temp / "reserved.tmp.ps1";
    updater::UpdateInfo info;
    info.updateCode = 100000;
    info.size = 3;
    info.downloadUrl = "https://macro.114514.hk/offline";
    info.sha256 = std::string(64, '0');
    std::wstring path;
    std::string error;
    check(!updater::downloadUpdate(info, path, error) && !fs::exists(archive), "bad digest creates no archive");
    info.sha256 = "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";
    std::ofstream(archive) << "unrelated";
    path = archive.wstring();
    check(!updater::downloadUpdate(info, path, error) && path.empty() && read(archive) == "unrelated" &&
              !fs::exists(temp / "reserved.tmp"),
          "a reserved .tmp path cannot overwrite a different .zip file");
    fs::remove(archive);
    check(updater::downloadUpdate(info, path, error) && read(path) == "abc", "verified bytes reach the staged archive");
    check(updater::launchUpdater(path, error) && launches.size() == 2 &&
              launches.front() == updater::updaterProcessCreationFlags() &&
              launches.back() == (CREATE_NO_WINDOW | CREATE_NEW_PROCESS_GROUP) &&
              command.size() == 12 && command[4] == L"-File" && read(command[5]) == "fixture" &&
              command[6] == L"-ArchivePath" && command[7] == path &&
              command[8] == L"-TargetDirectory" && command[9] == installation.wstring() &&
              command[10] == L"-ProcessId" && command[11] == std::to_wstring(GetCurrentProcessId()),
          "normal helper retains the archive, quoted directory, parent PID and fallback flags");
    launches.clear();
    check(!updater::launchRecovery(error) && launches.empty(), "no recovery launch without a pending journal");
    std::ofstream(installation / ".overture-update" / "pending.json") << "{}";
    std::ofstream(script) << "unrelated";
    check(updater::launchRecovery(error) && launches.size() == 2 && command.size() == 11 &&
              command[5] == (installation / "Update.ps1").wstring() && command[6] == L"-RecoverOnly" &&
              command[7] == L"-TargetDirectory" && command[8] == installation.wstring() &&
              command[9] == L"-ProcessId" && command[10] == std::to_wstring(GetCurrentProcessId()) &&
              read(script) == "unrelated",
          "recovery uses the installed script when the temporary name is taken and never requests an archive");
    // Exercise parsing only. No read, write or process launch at these locations.
    const auto checkTarget = [](const wchar_t* location, const char* label) {
        installation = location;
        const auto directory = updater::installedDirectory();
        const auto line = L"test.exe -TargetDirectory " + updater::quoteArgument(directory) + L" -ProcessId 11";
        int argc = 0;
        auto parts = CommandLineToArgvW(line.c_str(), &argc);
        check(parts && argc == 5 && std::wstring(parts[2]) == location && std::wstring(parts[3]) == L"-ProcessId", label);
        if (parts) LocalFree(parts);
    };
    checkTarget(L"Q:\\", "a drive root never becomes a drive-relative update target");
    checkTarget(L"Q:\\測試 [A]\\Macro", "the helper receives a literal path with Unicode, spaces and brackets");
    checkTarget(L"\\\\server\\share\\Macro [1]", "helper argument quoting preserves the UNC prefix");
    installation = L"Q:\\";
    for (int i = 0; i < 48; ++i) installation /= "long-directory";
    check(updater::installedDirectory() == installation.wstring(),
          "an installation path longer than two MAX_PATH buffers is not mistaken for an absent directory");
    return failures ? 1 : 0;
}
