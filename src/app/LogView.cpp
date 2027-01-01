#include "LogView.hpp"

#include <windows.h>
#include <richedit.h>
#include <climits>
#include <cwchar>
#include <string_view>

namespace log_view {
namespace {

struct Style {
    std::wstring_view prefix;
    COLORREF color;
};

constexpr Style info{L"[INFO] ", RGB(210, 216, 228)};
constexpr Style success{L"[SUCCESS] ", RGB(52, 211, 120)};
constexpr Style warning{L"[WARNING] ", RGB(255, 174, 0)};
constexpr Style error{L"[ERROR] ", RGB(248, 82, 105)};

const Style& styleFor(std::wstring_view message) {
    for (const Style* style : {&info, &success, &warning, &error}) {
        if (message.substr(0, style->prefix.size()) == style->prefix) return *style;
    }
    if (message.find(L"failed") != std::wstring_view::npos ||
        message.find(L"失敗") != std::wstring_view::npos ||
        message.find(L"error") != std::wstring_view::npos ||
        message.find(L"錯誤") != std::wstring_view::npos ||
        message.find(L"could not") != std::wstring_view::npos ||
        message.find(L"無法") != std::wstring_view::npos) {
        return error;
    }
    if (message.find(L"waiting") != std::wstring_view::npos ||
        message.find(L"等待") != std::wstring_view::npos ||
        message.find(L"skipped") != std::wstring_view::npos ||
        message.find(L"跳過") != std::wstring_view::npos ||
        message.find(L"cancelled") != std::wstring_view::npos ||
        message.find(L"取消") != std::wstring_view::npos) {
        return warning;
    }
    if (message.find(L"success") != std::wstring_view::npos ||
        message.find(L"confirmed") != std::wstring_view::npos ||
        message.find(L"attached") != std::wstring_view::npos ||
        message.find(L"enabled") != std::wstring_view::npos ||
        message.find(L"saved") != std::wstring_view::npos ||
        message.find(L"成功") != std::wstring_view::npos ||
        message.find(L"已確認") != std::wstring_view::npos ||
        message.find(L"已啟用") != std::wstring_view::npos ||
        message.find(L"已儲存") != std::wstring_view::npos) {
        return success;
    }
    return info;
}
} // namespace

std::wstring labelled(const std::wstring& message) {
    const auto prefix = styleFor(message).prefix;
    if (message.compare(0, prefix.size(), prefix) == 0) return message;
    return std::wstring(prefix) + message;
}

void appendLine(HWND log, const std::wstring& message) {
    if (!log) return;
    SYSTEMTIME time{};
    GetLocalTime(&time);
    wchar_t prefix[24]{};
    swprintf_s(prefix, L"[%02d:%02d:%02d]  ", time.wHour, time.wMinute, time.wSecond);
    const std::wstring line = std::wstring(prefix) + message + L"\r\n";

    // Append at the native end of the control. Rich Edit counts paragraph
    // breaks differently from GetWindowTextLengthW's CRLF string length.
    SendMessageW(log, EM_SETSEL, LONG_MAX, LONG_MAX);
    CHARFORMAT2W format{};
    format.cbSize = sizeof(format);
    format.dwMask = CFM_COLOR;
    format.crTextColor = styleFor(message).color;
    SendMessageW(log, EM_SETCHARFORMAT, SCF_SELECTION, reinterpret_cast<LPARAM>(&format));
    SendMessageW(log, EM_REPLACESEL, FALSE, reinterpret_cast<LPARAM>(line.c_str()));
    SendMessageW(log, EM_SCROLLCARET, 0, 0);
}
} // namespace log_view
