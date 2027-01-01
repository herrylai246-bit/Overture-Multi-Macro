#pragma once

#include "../../src/app/LogView.hpp"
#include <richedit.h>
#include <string>
#include <vector>

template<class Check>
void logViewChecks(Check check) {
    HMODULE rich = LoadLibraryW(L"Msftedit.dll");
    HWND edit = rich ? CreateWindowExW(0, L"RICHEDIT50W", L"", WS_POPUP |
        ES_MULTILINE | ES_READONLY, 0, 0, 800, 300, nullptr, nullptr, nullptr, nullptr) : nullptr;
    check(edit != nullptr, "creates an offscreen read-only Rich Edit log");
    if (!edit) { if (rich) FreeLibrary(rich); return; }
    const struct Row { const wchar_t* text; COLORREF color; } rows[] = {
        {L"[INFO] 偵測日誌位置", RGB(210, 216, 228)},
        {L"[INFO] Roblox 日誌", RGB(210, 216, 228)},
        {L"[SUCCESS] 已啟用執行保護。", RGB(52, 211, 120)},
        {L"[WARNING] 等待帳戶", RGB(255, 174, 0)},
        {L"[ERROR] 錯誤\r\n第二行 \U0001F4CB", RGB(248, 82, 105)},
        {L"已儲存", RGB(52, 211, 120)},
        {L"[INFO] error is just text here", RGB(210, 216, 228)},
    };
    std::vector<CHARRANGE> ranges;
    LONG start = 0;
    for (const auto& row : rows) {
        SendMessageW(edit, EM_SETSEL, 0, 1); // The user can select old output.
        log_view::appendLine(edit, row.text);
        CHARRANGE end{};
        SendMessageW(edit, EM_EXGETSEL, 0, reinterpret_cast<LPARAM>(&end));
        ranges.push_back({start, end.cpMax - 1}); // Omit the terminating paragraph break.
        start = end.cpMax;
    }
    for (size_t i = 0; i < ranges.size(); ++i) {
        SendMessageW(edit, EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&ranges[i]));
        CHARFORMAT2W fmt{};
        fmt.cbSize = sizeof(fmt);
        SendMessageW(edit, EM_GETCHARFORMAT, SCF_SELECTION, reinterpret_cast<LPARAM>(&fmt));
        check(ranges[i].cpMax > ranges[i].cpMin + 12 && (fmt.dwMask & CFM_COLOR) &&
              fmt.crTextColor == rows[i].color, "entire timestamp, prefix and message retain their line color");
    }
    std::vector<wchar_t> text(static_cast<size_t>(GetWindowTextLengthW(edit)) + 1);
    GetWindowTextW(edit, text.data(), static_cast<int>(text.size()));
    check(std::wstring(text.data()).find(L"[SUCCESS] 已啟用執行保護。") != std::wstring::npos &&
          std::wstring(text.data()).find(L"[INFO] error is just text here") != std::wstring::npos,
          "appending with an old selection preserves log contents");
    DestroyWindow(edit);
    FreeLibrary(rich);
}
