#include "Util.hpp"

#include <windows.h>

#include <chrono>
#include <cstdio>
#include <ctime>

namespace util {

int64_t nowMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

int64_t nowSeconds() { return nowMs() / 1000; }

std::string isoTimestamp(int64_t epochSeconds) {
    std::time_t t = static_cast<std::time_t>(epochSeconds);
    std::tm tm{};
    gmtime_s(&tm, &t);
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", &tm);
    return buf;
}

std::string formatUptime(int64_t seconds) {
    if (seconds < 0) seconds = 0;
    const int64_t h = seconds / 3600;
    const int64_t m = (seconds % 3600) / 60;
    const int64_t s = seconds % 60;
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%lldhr %lldm %llds",
                  static_cast<long long>(h), static_cast<long long>(m),
                  static_cast<long long>(s));
    return buf;
}

std::string trim(const std::string& s) {
    size_t b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) return {};
    size_t e = s.find_last_not_of(" \t\r\n");
    return s.substr(b, e - b + 1);
}

void log(const std::string& message) {
    std::time_t t = static_cast<std::time_t>(nowSeconds());
    std::tm tm{};
    localtime_s(&tm, &t);
    char stamp[16];
    std::strftime(stamp, sizeof(stamp), "%H:%M:%S", &tm);
    std::printf("[%s] %s\n", stamp, message.c_str());
    std::fflush(stdout);
}

void enableConsoleUtf8() {
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
}

} // namespace util
