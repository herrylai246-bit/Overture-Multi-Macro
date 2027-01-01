#pragma once

#include <cwchar>
#include <filesystem>
#include <string>

namespace launch_policy {

inline bool isBloxstrap(const std::filesystem::path& handler) {
    return _wcsicmp(handler.filename().c_str(), L"Bloxstrap.exe") == 0;
}

enum class Request { shareLink, loginTicket };

inline bool accessDenied(int status) { return status == 401 || status == 403; }

inline std::string requestError(Request request, int status) {
    const bool share = request == Request::shareLink;
    const std::string operation = share ? "解析私服分享連結" : "取得 Roblox 啟動票證";
    if (status == 0) return operation + "時無法連線，請檢查網路後重試。";
    const auto prefix = operation + "失敗（HTTP " + std::to_string(status) + "）。";
    if (status == 401) return prefix + "Roblox 未接受此帳戶的登入資料。請在「帳戶」重新登入同一帳戶。";
    if (status == 403) return prefix + (share
        ? "Roblox 拒絕存取。請用同一帳戶在 Roblox 官網確認可以加入該私服。"
        : "Roblox 拒絕簽發票證。請用同一帳戶在官網確認可以啟動遊戲，並完成 Roblox 顯示的驗證。");
    return prefix + "請稍後重試。";
}
}
