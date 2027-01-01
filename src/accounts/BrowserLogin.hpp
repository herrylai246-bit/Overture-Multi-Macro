#pragma once

#include <string>
#include <windows.h>

struct BrowserLoginResult {
    bool success = false;
    std::string cookie;
    std::string userId;
    std::string username;
    std::string displayName;
    std::string error;
};

// Each interactive login uses its own WebView2 profile.
class BrowserLogin {
public:
    static BrowserLoginResult capture(int timeoutSeconds = 300, HWND owner = nullptr);
    static bool showPending(HWND owner);
};
