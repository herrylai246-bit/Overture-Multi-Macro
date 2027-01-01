#pragma once

#include <windows.h>
#include <string>

namespace log_view {
std::wstring labelled(const std::wstring& message);
void appendLine(HWND log, const std::wstring& message);
} // namespace log_view
