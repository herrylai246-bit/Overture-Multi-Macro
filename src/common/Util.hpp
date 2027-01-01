#pragma once
#include <cstdint>
#include <string>

namespace util {

// Milliseconds since the Unix epoch.
int64_t nowMs();

// Seconds since the Unix epoch (used for Discord's <t:...:R> timestamps).
int64_t nowSeconds();

// ISO-8601 UTC timestamp, e.g. 2026-08-19T12:07:34Z, for Discord embeds.
std::string isoTimestamp(int64_t epochSeconds);

// "1hr 3m 7s", matching the Android macro's uptime formatting.
std::string formatUptime(int64_t seconds);

std::string trim(const std::string& s);

// Timestamped console line.
void log(const std::string& message);

// Enables UTF-8 output so Chinese/Japanese text renders in the console.
void enableConsoleUtf8();

} // namespace util
