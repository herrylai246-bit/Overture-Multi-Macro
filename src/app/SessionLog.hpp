#pragma once

#include <string>

// Appends the same lines shown in the GUI log panel to
// %APPDATA%\OvertureMultiMacro\logs\ so debugging can read macro + Roblox
// logs from disk.
namespace session_log {

// Opens (or rotates) today's session file. Safe to call more than once.
bool start();

// UTF-8 line, with timestamp prefix written by the logger.
void append(const std::string& line);
void appendWide(const std::wstring& line);

// Absolute path of the active session file (empty if start failed).
std::string currentPath();

// Directory that holds session-*.log files.
std::string directory();

} // namespace session_log
