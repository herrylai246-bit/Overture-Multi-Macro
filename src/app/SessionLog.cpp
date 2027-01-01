#include "SessionLog.hpp"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <vector>

#include "Config.hpp"
#include "../common/Http.hpp"

namespace session_log {
namespace {

namespace fs = std::filesystem;

std::mutex g_mutex;
std::ofstream g_file;
std::ofstream g_latest;
std::string g_path;
std::string g_directory;

std::string formatLocalTimestamp() {
    SYSTEMTIME local{};
    GetLocalTime(&local);
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), "%04u-%02u-%02u %02u:%02u:%02u",
                  local.wYear, local.wMonth, local.wDay, local.wHour,
                  local.wMinute, local.wSecond);
    return buffer;
}

std::string formatFileStamp() {
    SYSTEMTIME local{};
    GetLocalTime(&local);
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), "%04u%02u%02u-%02u%02u%02u",
                  local.wYear, local.wMonth, local.wDay, local.wHour,
                  local.wMinute, local.wSecond);
    return buffer;
}

void pruneOldLogsLocked(const fs::path& dir) {
    std::error_code error;
    if (!fs::exists(dir, error)) return;

    std::vector<fs::directory_entry> sessions;
    for (const auto& entry : fs::directory_iterator(dir, error)) {
        if (error) {
            error.clear();
            continue;
        }
        if (!entry.is_regular_file(error)) {
            error.clear();
            continue;
        }
        const std::string name = entry.path().filename().string();
        if (name.rfind("session-", 0) == 0 &&
            entry.path().extension() == ".log") {
            sessions.push_back(entry);
        }
        error.clear();
    }
    if (sessions.size() <= 20) return;

    std::sort(sessions.begin(), sessions.end(),
              [](const fs::directory_entry& left,
                 const fs::directory_entry& right) {
                  std::error_code leftError;
                  std::error_code rightError;
                  return left.last_write_time(leftError) <
                         right.last_write_time(rightError);
              });
    const size_t removeCount = sessions.size() - 20;
    for (size_t i = 0; i < removeCount; ++i) {
        fs::remove(sessions[i].path(), error);
        error.clear();
    }
}

void writeLatestPointerLocked(const fs::path& dir,
                              const fs::path& sessionPath) {
    (void)sessionPath;
    const fs::path latest = dir / "latest.log";
    g_latest.close();
    g_latest.open(latest, std::ios::binary | std::ios::trunc);
}

} // namespace

bool start() {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_file.is_open()) return true;

    const std::string configDir = Config::configDir();
    if (configDir.empty()) return false;

    const fs::path dir = fs::path(http::toWide(configDir)) / L"logs";
    std::error_code error;
    fs::create_directories(dir, error);
    if (error) return false;

    pruneOldLogsLocked(dir);

    const fs::path session =
        dir / ("session-" + formatFileStamp() + ".log");
    g_file.open(session, std::ios::binary | std::ios::app);
    if (!g_file) return false;

    g_directory = http::toUtf8(dir.wstring());
    g_path = http::toUtf8(session.wstring());

    // UTF-8 BOM so Notepad / Explorer open Traditional Chinese correctly.
    g_file << "\xEF\xBB\xBF";
    g_file << "===== Overture Multi Macro session log =====\n";
    g_file << "started: " << formatLocalTimestamp() << "\n";
    g_file << "path: " << g_path << "\n";
    g_file << "============================================\n";
    g_file.flush();

    writeLatestPointerLocked(dir, session);
    if (g_latest) {
        g_latest << "\xEF\xBB\xBF";
        g_latest << "===== Overture Multi Macro session log =====\n";
        g_latest << "started: " << formatLocalTimestamp() << "\n";
        g_latest << "path: " << g_path << "\n";
        g_latest << "============================================\n";
        g_latest.flush();
    }
    return true;
}

void append(const std::string& line) {
    if (line.empty()) return;
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!g_file.is_open()) return;

    std::string text = line;
    while (!text.empty() &&
           (text.back() == '\n' || text.back() == '\r')) {
        text.pop_back();
    }
    if (text.empty()) return;

    g_file << '[' << formatLocalTimestamp() << "]  " << text << '\n';
    g_file.flush();
    if (g_latest) {
        g_latest << '[' << formatLocalTimestamp() << "]  " << text << '\n';
        g_latest.flush();
    }
}

void appendWide(const std::wstring& line) { append(http::toUtf8(line)); }

std::string currentPath() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_path;
}

std::string directory() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_directory;
}

} // namespace session_log
