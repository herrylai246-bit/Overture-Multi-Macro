#ifdef OVERTURE_SINGLE_FILE
#include "../common/RuntimeFiles.hpp"
#endif
#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <commdlg.h>
#include <richedit.h>
#include <dwmapi.h>
#include <uxtheme.h>
#include <objidl.h>
#include <gdiplus.h>

#include <chrono>
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <future>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "AppIdentity.hpp"
#include "LogTranslation.hpp"
#include "LogView.hpp"
#include "../../res/app_icon_ids.hpp"
#include "../accounts/AccountLauncher.hpp"
#include "../accounts/AccountStore.hpp"
#include "../automation/AntiAfk.hpp"
#include "../automation/AutoItems.hpp"
#include "../detection/BiomeCatalog.hpp"
#include "../common/BoundedAlertQueue.hpp"
#include "../accounts/BrowserLogin.hpp"
#include "Config.hpp"
#include "../detection/ProtectionSettings.hpp"
#include "../detection/AccountAutomationGate.hpp"
#include "Diagnostics.hpp"
#include "../detection/DetectionEngine.hpp"
#include "../discord/DiscordWebhook.hpp"
#include "../detection/eden/EdenAlertDelivery.hpp"
#include "../detection/eden/EdenDetector.hpp"
#include "../common/Http.hpp"
#include "HotkeyDialog.hpp"
#include "../accounts/MultiInstanceGuard.hpp"
#include "ResourceMeter.hpp"
#include "../automation/RobloxInputCoordinator.hpp"
#include "../automation/RobloxInputGuard.hpp"
#include "../detection/BiomeStats.hpp"
#include "SettingsTransfer.hpp"
#include "SessionLog.hpp"
#include "../detection/sinister/SinisterHistory.hpp"
#include "UpdateChecker.hpp"
#include "../capture/WindowCapture.hpp"
#include "../capture/WgcCaptureClient.hpp"

namespace {

constexpr UINT WM_APP_LOG = WM_APP + 1;
constexpr UINT WM_APP_STATUS = WM_APP + 2;
constexpr UINT WM_APP_BIOME = WM_APP + 3;
constexpr UINT WM_APP_STOPPED = WM_APP + 4;
constexpr UINT WM_APP_CLIENT_COUNT = WM_APP + 5;
constexpr UINT WM_APP_LOGIN_RESULT = WM_APP + 6;
constexpr UINT WM_APP_ACCOUNT_LAUNCH_STATUS = WM_APP + 7;
constexpr UINT WM_APP_ANTI_AFK_LOG = WM_APP + 8;
constexpr UINT WM_APP_EDEN_LOG = WM_APP + 9;
constexpr UINT WM_APP_WEBHOOK_TEST_RESULT = WM_APP + 10;
constexpr UINT WM_APP_UPDATE_CHECK_RESULT = WM_APP + 11;
constexpr UINT WM_APP_UPDATE_INSTALL_RESULT = WM_APP + 12;
constexpr UINT WM_APP_ACCOUNT_RESOLVED_LINK = WM_APP + 13;
constexpr UINT WM_APP_ITEM_STATUS = WM_APP + 15;

constexpr UINT TIMER_UPTIME = 1;
constexpr UINT TIMER_GUARD_RETRY = 2;
constexpr UINT TIMER_ROBLOX_MULTI_STATUS = 3;
constexpr UINT TIMER_RESOURCES = 4;
// UI-thread motion only. Never started from capture / Eden / webhook workers.
constexpr UINT TIMER_UI_MOTION = 5;
constexpr UINT TIMER_AUTOMATION_STATE = 6;
constexpr UINT TIMER_AUTO_ITEMS_STOP = 7;
constexpr UINT TIMER_CLOSE = 8;
constexpr ULONGLONG kSummaryCloseWaitMs = 10000;
constexpr DWORD kButtonMotionMs = 120;
#ifndef SPI_GETCLIENTAREAANIMATION
#define SPI_GETCLIENTAREAANIMATION 0x1042
#endif
struct RegisteredHotkey {
    int id = 0;
    HotkeyBinding binding;

    bool matches(WPARAM messageId, LPARAM data) const {
        return id != 0 && messageId == static_cast<WPARAM>(id) &&
               binding == HotkeyBinding{HIWORD(data), LOWORD(data) & hotkeys::kModifiers};
    }
};

constexpr COLORREF C_BG = RGB(15, 17, 22);
constexpr COLORREF C_SIDEBAR = RGB(18, 20, 27);
constexpr COLORREF C_CARD = RGB(27, 30, 38);
constexpr COLORREF C_CARD_ALT = RGB(31, 35, 44);
constexpr COLORREF C_BORDER = RGB(46, 51, 63);
constexpr COLORREF C_TEXT = RGB(248, 250, 253);
constexpr COLORREF C_MUTED = RGB(210, 216, 228);
constexpr COLORREF C_ACCENT = RGB(116, 104, 255);
constexpr COLORREF C_ACCENT_HOVER = RGB(135, 123, 255);
constexpr COLORREF C_TEAL = RGB(37, 211, 178);
constexpr COLORREF C_GREEN = RGB(52, 211, 120);
constexpr COLORREF C_RED = RGB(248, 82, 105);
constexpr COLORREF C_INPUT = RGB(20, 23, 30);
constexpr COLORREF C_ORANGE = RGB(255, 174, 0);
constexpr COLORREF C_BLUE = RGB(88, 166, 255);
constexpr COLORREF C_PURPLE = RGB(184, 130, 255);
constexpr COLORREF C_BUTTON_TEXT = RGB(12, 18, 26);
constexpr COLORREF C_NAV_ACTIVE = RGB(44, 36, 56);
constexpr COLORREF C_TILE = RGB(20, 23, 30);
constexpr COLORREF C_LIST_ALT = RGB(24, 27, 34);
constexpr COLORREF C_LIST_HOT = RGB(28, 33, 42);
constexpr COLORREF C_LIST_SELECTED = RGB(36, 42, 54);
constexpr COLORREF C_LIST_HEADER = RGB(31, 35, 44);
constexpr const wchar_t kPreferredUiFont[] = L"Noto Sans HK";
constexpr const wchar_t kFallbackUiFont[] = L"Microsoft JhengHei UI";
const wchar_t* gUiFontFace = kPreferredUiFont;
#ifndef SES_EXTENDBACKCOLOR
#define SES_EXTENDBACKCOLOR 4
#endif
#ifndef EM_SETEDITSTYLE
#define EM_SETEDITSTYLE (WM_USER + 204)
#endif
#ifndef ODS_COMBOBOXEDIT
#define ODS_COMBOBOXEDIT 0x1000
#endif
// Sidebar-first chrome: no content top bar. Client is 1280×820.
constexpr int kSidebarW = 240;
constexpr int kNavX = 16;
constexpr int kNavW = 208;
constexpr int kNavCardH = 44;
constexpr int kNavHop = 16;
constexpr int kContentL = 286;
constexpr const wchar_t kAutoItemsLayoutTip[] =
    L"啟動前請關閉背包。自動道具會依各 Roblox 視窗大小計算點擊位置。";
constexpr const wchar_t kAutoItemsSingleLayoutTip[] =
    L"啟動前請關閉背包。需要時可校準背包點擊位置。";
constexpr int kContentR = 1252;
constexpr int kCardL = 268;
constexpr int kCardRadius = 16;
// Auto-item rows are created on demand. Control ids stay inside 16 bits:
// base + row * stride + field, so a few thousand rows still fit.
constexpr int kItemRowTop = 206;
constexpr int kItemRowStride = 46;
constexpr int kItemRowsVisible = 4;
constexpr int kItemRowIdBase = 12000;
constexpr int kItemRowIdStride = 8;
constexpr int kItemOnX = kContentL;
constexpr int kItemOnW = 72;
constexpr int kItemNameX = 366;
constexpr int kItemNameW = 248;
constexpr int kItemQtyX = 624;
constexpr int kItemQtyW = 56;
constexpr int kItemSecX = 688;
constexpr int kItemSecW = 80;
constexpr int kItemBiomeX = 780;
constexpr int kItemBiomeW = 156;
constexpr int kItemAccountsX = 948;
constexpr int kItemAccountsW = 176;
constexpr int kItemRemoveX = 1136;
constexpr int kItemRemoveW = 72;
constexpr int kItemScrollX = 1212;
constexpr int kItemScrollW = 16;
constexpr int kItemButtonH = 34;
constexpr int kItemEditH = 32;
constexpr int kItemFooterY = 476;
constexpr int kItemFooterH = 36;
constexpr int kItemCardBottom = kItemFooterY + kItemFooterH + 18;

enum ItemRowField : int {
    kItemFieldOn = 0,
    kItemFieldName = 1,
    kItemFieldQty = 2,
    kItemFieldSec = 3,
    kItemFieldBiome = 4,
    kItemFieldAccounts = 5,
    kItemFieldRemove = 6,
};

int itemRowControlId(int row, ItemRowField field) {
    return kItemRowIdBase + row * kItemRowIdStride + static_cast<int>(field);
}

// System STATIC is CS_PARENTDC. Under this frame's WS_CLIPCHILDREN that
// clips a label's own erase to nothing, so a text change leaves the old
// glyphs (and the unpainted black window surface) on screen.
WNDPROC gOriginalStaticProc = nullptr;
bool gOvertureStaticClass = false;

enum ControlId : int {
    ID_NAV_DASHBOARD = 100,
    ID_NAV_WEBHOOK,
    ID_NAV_SECURITY,
    ID_NAV_ACCOUNTS,
    ID_NAV_ANTI_AFK,
    ID_START_STOP,
    ID_TEST_WEBHOOK,
    ID_EXPORT_ALL,
    ID_EXPORT_SAFE,
    ID_IMPORT_SETTINGS,
    ID_SAVE_COOKIE,
    ID_CLEAR_COOKIE,
    ID_WEBHOOK,
    ID_PING_USER,
    ID_PING_EVERYONE,
    ID_OWNER_CHECK,
    ID_OWNER_OFF,
    ID_PROTECTION_POLICY_INFO,
    ID_PROTECTION_STATE,
    ID_PROTECTION_LIVE,
    ID_PROTECTION_INPUT_HINT,
    ID_AUTO_REJOIN,
    ID_AUTO_RECONNECT_DISCONNECT,
    ID_INPUT_LOCK,
    ID_COOKIE,
    ID_STATUS,
    ID_UPTIME,
    ID_LOG,
    ID_COOKIE_STATUS,
    ID_CLIENTS,
    ID_VERIFIED_CLIENTS,
    ID_WAITING_CLIENTS,
    ID_LATEST_BIOME,
    ID_LATEST_ERROR,
    ID_MULTI_GUARD_STATUS,
    ID_ACCOUNT_LIST,
    ID_ACCOUNT_EMPTY_HINT,
    ID_ACCOUNT_LOGIN,
    ID_ACCOUNT_LAUNCH,
    ID_ACCOUNT_LAUNCH_ALL,
    ID_ACCOUNT_STOP,
    ID_ACCOUNT_LAUNCH_STATUS,
    ID_ACCOUNT_TOGGLE,
    ID_ACCOUNT_DELETE,
    ID_ACCOUNT_LINK,
    ID_ACCOUNT_SAVE_LINK,
    ID_ACCOUNT_WEBHOOK,
    ID_ACCOUNT_SAVE_WEBHOOK,
    ID_CLOSE_ROBLOX,
    ID_ANTI_AFK_START,
    ID_ANTI_AFK_STOP,
    ID_ANTI_AFK_STATUS,
    ID_ANTI_AFK_LOG,
    ID_ROBLOX_MULTI,
    ID_ROBLOX_MULTI_STATUS,
    ID_ANTI_AFK_ACTION,
    ID_ANTI_AFK_STEP,
    ID_ANTI_AFK_ROUND,
    ID_ANTI_AFK_SAVE,
    ID_NAV_EDEN,
    ID_NAV_HALLOWEEN,
    ID_SINISTER_S_TOGGLE,
    ID_SINISTER_COUNT,
    ID_SINISTER_USER,
    ID_SINISTER_SAVE,
    ID_SINISTER_CLEAR,
    ID_SINISTER_LIST,
    ID_EDEN_START,
    ID_EDEN_STOP,
    ID_EDEN_TEST,
    ID_EDEN_SYNTHETIC_TEST,
    ID_EDEN_SAVE,
    ID_EDEN_INTERVAL,
    ID_EDEN_PING,
    ID_EDEN_SCREENSHOT,
    ID_RARE_SCREENSHOT,
    ID_EDEN_STATUS,
    ID_EDEN_LOG,
    ID_WEBHOOK_COUNTS,
    ID_ALL_TIME_COUNTS,
    ID_RESET_BIOME_STATS,
    ID_SESSION_BIOME_LIST,
    ID_ALLTIME_BIOME_LIST,
    ID_RESOURCE_METER,
    ID_EXPORT_DIAGNOSTICS,
    ID_CHECK_UPDATE,
    ID_BRAND_NAME,
    ID_BRAND_MODE,
    ID_MODE_MULTI,
    ID_MODE_SINGLE,
    ID_HOTKEY_SETTINGS,
    ID_NAV_ITEMS,
    ID_ITEM_SAVE,
    // Reserved. Auto Items follows detection Start/Stop, so these buttons
    // are not created. The values stay so later control ids do not move.
    ID_ITEM_START,
    ID_ITEM_STOP,
    ID_ITEM_STATUS,
    ID_ITEM_ADD,
    ID_ITEM_ROWS_SCROLL,
    ID_ITEM_ACCOUNT_LABEL,
    ID_ITEM_REMOVE_LABEL,
    ID_ITEM_CALIBRATE,
    ID_ITEM_LAYOUT,
    ID_NAV_MERCHANT,
    ID_NAV_FISHING,
    ID_SINISTER_P_TOGGLE,
};

enum class Page {
    Dashboard,
    Accounts,
    Webhook,
    Security,
    AntiAfk,
    Eden,
    Halloween,
    Items,
    Merchant,
    Fishing
};

struct SideTab {
    int id;
    int multiY;
    int singleY;
};

// Negative Y hides the tab in that mode. Pitch is 52px from y=108.
// Multi: Dashboard, Accounts, Items, Merchant, Webhook, Anti-AFK, Eden,
// Halloween, Security. Single swaps Accounts for Fishing. Items, Merchant,
// and Halloween stay in both.
constexpr SideTab kSideTabs[] = {
    {ID_NAV_DASHBOARD, 108, 108},
    {ID_NAV_ACCOUNTS, 160, -1},
    {ID_NAV_ITEMS, 212, 160},
    {ID_NAV_MERCHANT, 264, 212},
    {ID_NAV_FISHING, -1, 264},
    {ID_NAV_WEBHOOK, 316, 316},
    {ID_NAV_ANTI_AFK, 368, 368},
    {ID_NAV_EDEN, 420, 420},
    {ID_NAV_HALLOWEEN, 472, 472},
    {ID_NAV_SECURITY, 524, 524},
};

struct UpdateCheckUiResult {
    updater::CheckResult result = updater::CheckResult::Failed;
    updater::UpdateInfo update;
    std::string error;
};

struct UpdateInstallUiResult {
    bool success = false;
    std::string error;
};

struct EdenAlertWindow {
    HWND window = nullptr;
    DWORD processId = 0;
    DWORD threadId = 0;
    FILETIME created{};
    std::shared_ptr<void> process;

    std::int64_t creationTime() const {
        ULARGE_INTEGER value{};
        value.LowPart = created.dwLowDateTime;
        value.HighPart = created.dwHighDateTime;
        return static_cast<std::int64_t>(value.QuadPart);
    }

    static EdenAlertWindow snapshot(HWND window) {
        EdenAlertWindow source;
        source.window = window;
        if (!window) return source;
        source.threadId = GetWindowThreadProcessId(window, &source.processId);
        if (!source.threadId || !source.processId) return source;
        HANDLE handle = OpenProcess(
            PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE,
            source.processId);
        if (handle) {
            source.process = std::shared_ptr<void>(handle, CloseHandle);
            FILETIME exited{}, kernel{}, user{};
            if (!GetProcessTimes(handle, &source.created, &exited, &kernel,
                                 &user)) {
                source.process.reset();
            }
        }
        return source;
    }

    bool matches() const {
        if (!process || WaitForSingleObject(process.get(), 0) != WAIT_TIMEOUT) {
            return false;
        }
        DWORD currentProcessId = 0;
        if (GetWindowThreadProcessId(window, &currentProcessId) != threadId ||
            currentProcessId != processId) return false;
        HANDLE current =
            OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, currentProcessId);
        if (!current) return false;
        FILETIME currentCreated{}, exited{}, kernel{}, user{};
        const bool sameProcess =
            GetProcessTimes(current, &currentCreated, &exited, &kernel, &user) &&
            CompareFileTime(&created, &currentCreated) == 0;
        CloseHandle(current);
        return sameProcess &&
               WaitForSingleObject(process.get(), 0) == WAIT_TIMEOUT &&
               GetWindowThreadProcessId(window, &currentProcessId) == threadId &&
               currentProcessId == processId;
    }
};

bool recentEdenScreenshot(std::uint64_t capturedQpc) {
    LARGE_INTEGER now{}, frequency{};
    return capturedQpc != 0 && QueryPerformanceCounter(&now) &&
           QueryPerformanceFrequency(&frequency) && frequency.QuadPart > 0 &&
           capturedQpc <= static_cast<std::uint64_t>(now.QuadPart) &&
           static_cast<std::uint64_t>(now.QuadPart) - capturedQpc <=
               static_cast<std::uint64_t>(frequency.QuadPart) * 2;
}

std::wstring wide(const std::string& value) { return http::toWide(value); }
std::string utf8(const std::wstring& value) { return http::toUtf8(value); }

std::wstring controlText(HWND parent, int id) {
    HWND control = GetDlgItem(parent, id);
    const int length = GetWindowTextLengthW(control);
    std::wstring text(static_cast<size_t>(length) + 1, L'\0');
    GetWindowTextW(control, text.data(), length + 1);
    text.resize(static_cast<size_t>(length));
    return text;
}

void setControlText(HWND parent, int id, const std::wstring& text) {
    HWND control = GetDlgItem(parent, id);
    if (!control) return;
    const int length = GetWindowTextLengthW(control);
    if (length == static_cast<int>(text.size())) {
        std::wstring current(static_cast<size_t>(length) + 1, L'\0');
        GetWindowTextW(control, current.data(), length + 1);
        current.resize(static_cast<size_t>(length));
        if (current == text) return;
    }

    // Transparent STATIC labels paint over the custom card background without
    // erasing. Repaint the parent card under the control before changing text.
    RECT controlRect{};
    if (GetWindowRect(control, &controlRect)) {
        MapWindowPoints(HWND_DESKTOP, parent,
                        reinterpret_cast<POINT*>(&controlRect), 2);
        RedrawWindow(parent, &controlRect, nullptr,
                     RDW_INVALIDATE | RDW_UPDATENOW | RDW_NOCHILDREN);
    }
    SetWindowTextW(control, text.c_str());
    InvalidateRect(control, nullptr, FALSE);
    UpdateWindow(control);
}

std::wstring listViewItemText(HWND list, int row, int column) {
    wchar_t buffer[512]{};
    ListView_GetItemText(list, row, column, buffer,
                         static_cast<int>(std::size(buffer)));
    return buffer;
}

void setListViewItemTextIfChanged(HWND list, int row, int column,
                                  std::wstring text) {
    if (listViewItemText(list, row, column) == text) return;
    ListView_SetItemText(list, row, column, text.data());
}

void fillRect(HDC dc, const RECT& rect, COLORREF color) {
    HBRUSH brush = CreateSolidBrush(color);
    FillRect(dc, &rect, brush);
    DeleteObject(brush);
}

void roundedRect(HDC dc, const RECT& rect, COLORREF fill, COLORREF border,
                 int radius = kCardRadius) {
    HBRUSH brush = CreateSolidBrush(fill);
    HPEN pen = CreatePen(PS_SOLID, 1, border);
    HGDIOBJ oldBrush = SelectObject(dc, brush);
    HGDIOBJ oldPen = SelectObject(dc, pen);
    RoundRect(dc, rect.left, rect.top, rect.right, rect.bottom, radius, radius);
    SelectObject(dc, oldBrush);
    SelectObject(dc, oldPen);
    DeleteObject(brush);
    DeleteObject(pen);
}

bool clientAreaAnimationEnabled() {
    BOOL enabled = TRUE;
    if (!SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &enabled, 0)) {
        return true;
    }
    return enabled != FALSE;
}

COLORREF adjustColor(COLORREF color, int delta) {
    auto channel = [delta](int value) {
        return static_cast<BYTE>(std::clamp(value + delta, 0, 255));
    };
    return RGB(channel(GetRValue(color)), channel(GetGValue(color)),
               channel(GetBValue(color)));
}

COLORREF mixColor(COLORREF from, COLORREF to, int t256) {
    t256 = std::clamp(t256, 0, 256);
    const int u = 256 - t256;
    return RGB((GetRValue(from) * u + GetRValue(to) * t256) >> 8,
               (GetGValue(from) * u + GetGValue(to) * t256) >> 8,
               (GetBValue(from) * u + GetBValue(to) * t256) >> 8);
}

int motionProgress256(ULONGLONG startedMs, DWORD durationMs) {
    if (durationMs == 0) return 256;
    const ULONGLONG elapsed = GetTickCount64() - startedMs;
    if (elapsed >= durationMs) return 256;
    return static_cast<int>((elapsed * 256) / durationMs);
}

void frameRect(HDC dc, const RECT& rect, COLORREF color) {
    HBRUSH brush = CreateSolidBrush(color);
    FrameRect(dc, &rect, brush);
    DeleteObject(brush);
}

void fillEdge(HDC dc, const RECT& bounds, COLORREF color, bool bottom) {
    RECT line = bounds;
    if (bottom) {
        line.top = line.bottom - 1;
    } else {
        line.right = line.left + 1;
    }
    if (line.right > line.left && line.bottom > line.top) {
        fillRect(dc, line, color);
    }
}

COLORREF listCellTextColor(const wchar_t* text, bool selected) {
    if (selected) return C_TEXT;
    const std::wstring value = text ? text : L"";
    if (value.find(L"錯誤") != std::wstring::npos ||
        value.find(L"失敗") != std::wstring::npos) {
        return C_RED;
    }
    if (value.find(L"已停用") != std::wstring::npos) return C_MUTED;
    if (value.find(L"已啟用") != std::wstring::npos ||
        value.find(L"監控") != std::wstring::npos ||
        value.find(L"已確認") != std::wstring::npos) {
        return C_GREEN;
    }
    if (value.find(L"重進") != std::wstring::npos ||
        value.find(L"等待") != std::wstring::npos) {
        return C_ORANGE;
    }
    return C_TEXT;
}

struct DarkListState {
    WNDPROC original = DefWindowProcW;
    int hotRow = -1;
};

std::map<HWND, DarkListState> g_darkLists;

int darkListHotRow(HWND list) {
    const auto found = g_darkLists.find(list);
    return found == g_darkLists.end() ? -1 : found->second.hotRow;
}

LRESULT CALLBACK darkListProc(HWND hwnd, UINT message, WPARAM wParam,
                              LPARAM lParam) {
    const auto found = g_darkLists.find(hwnd);
    const WNDPROC original =
        found == g_darkLists.end() ? DefWindowProcW : found->second.original;
    if (found != g_darkLists.end()) {
        if (message == WM_MOUSEMOVE) {
            LVHITTESTINFO hit{};
            hit.pt.x = GET_X_LPARAM(lParam);
            hit.pt.y = GET_Y_LPARAM(lParam);
            ListView_HitTest(hwnd, &hit);
            const int row = hit.iItem;
            if (found->second.hotRow != row) {
                const int old = found->second.hotRow;
                found->second.hotRow = row;
                if (old >= 0) ListView_RedrawItems(hwnd, old, old);
                if (row >= 0) ListView_RedrawItems(hwnd, row, row);
            }
            TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, hwnd, 0};
            TrackMouseEvent(&track);
        } else if (message == WM_MOUSELEAVE) {
            const int old = found->second.hotRow;
            found->second.hotRow = -1;
            if (old >= 0) ListView_RedrawItems(hwnd, old, old);
        } else if (message == WM_NCDESTROY) {
            const WNDPROC proc = found->second.original;
            g_darkLists.erase(found);
            return CallWindowProcW(proc, hwnd, message, wParam, lParam);
        }
    }
    return CallWindowProcW(original, hwnd, message, wParam, lParam);
}

// An empty list theme drops back to the classic 3D scrollbar. Ask for the
// dark Explorer bar instead, without changing how rows are owner-drawn.
void enableDarkListScrollbar(HWND list) {
    if (!list) return;
    using AllowDarkModeForWindowFn = BOOL(WINAPI*)(HWND, BOOL);
    using SetPreferredAppModeFn = int(WINAPI*)(int);
    const HMODULE theme = GetModuleHandleW(L"uxtheme.dll");
    if (theme) {
        static bool preferredDark = false;
        if (!preferredDark) {
            const auto setMode = reinterpret_cast<SetPreferredAppModeFn>(
                GetProcAddress(theme, MAKEINTRESOURCEA(135)));
            // 1 = ForceDark. Process-wide, so every themed scrollbar matches
            // the dark chrome instead of the light Explorer default.
            if (setMode) setMode(1);
            preferredDark = true;
        }
        const auto allow = reinterpret_cast<AllowDarkModeForWindowFn>(
            GetProcAddress(theme, MAKEINTRESOURCEA(133)));
        if (allow) allow(list, TRUE);
        SetWindowTheme(list, L"DarkMode_Explorer", nullptr);
    } else {
        SetWindowTheme(list, L"", L"");
    }
}

void attachDarkListHover(HWND list) {
    if (!list || g_darkLists.count(list)) return;
    const auto original = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(
        list, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(darkListProc)));
    if (!original) return;
    DarkListState state;
    state.original = original;
    g_darkLists[list] = state;
}

struct HeaderPaintState {
    WNDPROC original = DefWindowProcW;
    HFONT font = nullptr;
};

std::map<HWND, HeaderPaintState> g_headers;

void paintLightHeader(HWND header, HDC dc, HFONT font) {
    RECT client{};
    GetClientRect(header, &client);
    fillRect(dc, client, C_LIST_HEADER);
    fillEdge(dc, client, C_BORDER, true);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, C_TEXT);
    HFONT old = nullptr;
    if (font) {
        old = reinterpret_cast<HFONT>(SelectObject(dc, font));
    }
    const int count = Header_GetItemCount(header);
    for (int index = 0; index < count; ++index) {
        RECT rc{};
        if (!Header_GetItemRect(header, index, &rc)) continue;
        wchar_t text[128]{};
        HDITEMW item{};
        item.mask = HDI_TEXT;
        item.pszText = text;
        item.cchTextMax = static_cast<int>(std::size(text));
        Header_GetItem(header, index, &item);
        RECT textRect = rc;
        textRect.left += 12;
        textRect.right -= 8;
        DrawTextW(dc, text, -1, &textRect,
                  DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
    }
    if (old) SelectObject(dc, old);
}

LRESULT CALLBACK lightHeaderProc(HWND hwnd, UINT message, WPARAM wParam,
                                 LPARAM lParam) {
    const auto found = g_headers.find(hwnd);
    const WNDPROC original =
        found == g_headers.end() ? DefWindowProcW : found->second.original;
    // Classic header text is COLOR_BTNTEXT (near black). Painting WM_PAINT
    // here is what makes the column titles readable. WM_PRINT is forwarded:
    // swallowing it makes UxTheme raise a fatal callback exception.
    if (message == WM_PAINT && found != g_headers.end()) {
        PAINTSTRUCT paint{};
        HDC dc = BeginPaint(hwnd, &paint);
        paintLightHeader(hwnd, dc, found->second.font);
        EndPaint(hwnd, &paint);
        return 0;
    }
    if (message == WM_NCDESTROY && found != g_headers.end()) {
        const WNDPROC proc = found->second.original;
        g_headers.erase(found);
        return CallWindowProcW(proc, hwnd, message, wParam, lParam);
    }
    return CallWindowProcW(original, hwnd, message, wParam, lParam);
}

void attachLightHeader(HWND header, HFONT font) {
    if (!header) return;
    const auto existing = g_headers.find(header);
    if (existing != g_headers.end()) {
        existing->second.font = font;
        return;
    }
    const auto original = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(
        header, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(lightHeaderProc)));
    if (!original) return;
    HeaderPaintState state;
    state.original = original;
    state.font = font;
    g_headers[header] = state;
}

struct MultiPickState {
    bool done = false;
    bool accepted = false;
    int allCommandId = 0;
    std::vector<std::string> ids;
    std::vector<std::string> result;
    HBRUSH background = nullptr;
    HWND allBox = nullptr;
    HWND list = nullptr;
    bool adjusting = false;
};

constexpr int kAccountPickAll = 2001;
constexpr int kBiomePickAll = 2002;

void finishMultiPick(MultiPickState* state, bool accept) {
    if (!state || state->done) return;
    state->accepted = accept;
    state->result.clear();
    if (accept && state->allBox &&
        Button_GetCheck(state->allBox) != BST_CHECKED && state->list) {
        const int count =
            static_cast<int>(SendMessageW(state->list, LB_GETCOUNT, 0, 0));
        for (int index = 0; index < count &&
                            index < static_cast<int>(state->ids.size());
             ++index) {
            if (SendMessageW(state->list, LB_GETSEL, static_cast<WPARAM>(index),
                             0) > 0) {
                state->result.push_back(state->ids[static_cast<size_t>(index)]);
            }
        }
    }
    state->done = true;
}

LRESULT CALLBACK multiPickProc(HWND hwnd, UINT message, WPARAM wParam,
                               LPARAM lParam) {
    auto* state = reinterpret_cast<MultiPickState*>(
        GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        auto* created = reinterpret_cast<CREATESTRUCTW*>(lParam);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA,
                          reinterpret_cast<LONG_PTR>(created->lpCreateParams));
        return TRUE;
    }
    if (!state) return DefWindowProcW(hwnd, message, wParam, lParam);
    switch (message) {
        case WM_ERASEBKGND: {
            RECT client{};
            GetClientRect(hwnd, &client);
            FillRect(reinterpret_cast<HDC>(wParam), &client, state->background);
            return 1;
        }
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLORLISTBOX:
        case WM_CTLCOLORBTN: {
            HDC dc = reinterpret_cast<HDC>(wParam);
            SetTextColor(dc, C_TEXT);
            SetBkColor(dc, C_BG);
            return reinterpret_cast<LRESULT>(state->background);
        }
        case WM_COMMAND: {
            const int id = LOWORD(wParam);
            const int code = HIWORD(wParam);
            if (id == IDOK) {
                finishMultiPick(state, true);
                return 0;
            }
            if (id == IDCANCEL) {
                finishMultiPick(state, false);
                return 0;
            }
            if (id == state->allCommandId && code == BN_CLICKED &&
                state->allBox && state->list &&
                Button_GetCheck(state->allBox) == BST_CHECKED) {
                state->adjusting = true;
                SendMessageW(state->list, LB_SETSEL, FALSE, -1);
                state->adjusting = false;
                return 0;
            }
            if (!state->adjusting && state->list &&
                reinterpret_cast<HWND>(lParam) == state->list &&
                code == LBN_SELCHANGE && state->allBox) {
                Button_SetCheck(state->allBox, BST_UNCHECKED);
                return 0;
            }
            return 0;
        }
        case WM_CLOSE:
            finishMultiPick(state, false);
            return 0;
        default:
            return DefWindowProcW(hwnd, message, wParam, lParam);
    }
}

HWND robloxWindowAtPoint(POINT screen) {
    const std::vector<HWND> windows = window_capture::robloxWindows();
    for (HWND cursor = WindowFromPoint(screen); cursor != nullptr;
         cursor = GetParent(cursor)) {
        for (HWND candidate : windows) {
            if (candidate == cursor) return candidate;
        }
    }
    for (HWND candidate : windows) {
        RECT rect{};
        if (!GetWindowRect(candidate, &rect)) continue;
        if (PtInRect(&rect, screen)) return candidate;
    }
    return nullptr;
}

class MainWindow {
public:
    ~MainWindow() {
        stopEdenWorkers();
        stopWebhookTestWorker();
        engine_.stop();
        antiAfk_.stop();
        autoItems_.stop();
        launchBatchCancel_->store(true);
        if (launchWorker_.joinable()) launchWorker_.join();
        destroyUiMotion();
        if (fontRegular_) DeleteObject(fontRegular_);
        if (fontMedium_) DeleteObject(fontMedium_);
        if (fontTitle_) DeleteObject(fontTitle_);
        if (fontHero_) DeleteObject(fontHero_);
        unloadBundledUiFont();
        if (brushInput_) DeleteObject(brushInput_);
        if (brushCard_) DeleteObject(brushCard_);
        if (brushBackground_) DeleteObject(brushBackground_);
        if (richEditModule_) FreeLibrary(richEditModule_);
    }

    bool create(HINSTANCE instance) {
        instance_ = instance;
        config_.load();
        multiInstanceGuard_.enable();

        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = staticWindowProc;
        wc.hInstance = instance;
        wc.lpszClassName = L"OvertureModernGui";
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        wc.hIcon = static_cast<HICON>(LoadImageW(
            instance, MAKEINTRESOURCEW(IDI_OVERTURE_APP), IMAGE_ICON,
            GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), LR_SHARED));
        wc.hIconSm = static_cast<HICON>(LoadImageW(
            instance, MAKEINTRESOURCEW(IDI_OVERTURE_APP), IMAGE_ICON,
            GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_SHARED));
        if (!wc.hIcon) wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
        if (!wc.hIconSm) wc.hIconSm = wc.hIcon;
        wc.hbrBackground = CreateSolidBrush(C_BG);
        wc.style = CS_HREDRAW | CS_VREDRAW;
        RegisterClassExW(&wc);
        registerSharpStaticClass(instance);

        constexpr DWORD style =
            (WS_OVERLAPPEDWINDOW & ~WS_MAXIMIZEBOX & ~WS_THICKFRAME) |
            WS_CLIPCHILDREN;
        RECT windowRect{0, 0, 1280, 820};
        AdjustWindowRectEx(&windowRect, style, FALSE, 0);

        hwnd_ = CreateWindowExW(
            0, wc.lpszClassName,
            AppIdentity::debugDisplayNameWide().c_str(), style,
            CW_USEDEFAULT, CW_USEDEFAULT, windowRect.right - windowRect.left,
            windowRect.bottom - windowRect.top, nullptr, nullptr, instance, this);
        if (hwnd_) {
            BOOL dark = TRUE;
            // 20 is DWMWA_USE_IMMERSIVE_DARK_MODE on current Windows 10/11;
            // older Windows 10 builds used 19.
            if (FAILED(DwmSetWindowAttribute(hwnd_, 20, &dark, sizeof(dark)))) {
                DwmSetWindowAttribute(hwnd_, 19, &dark, sizeof(dark));
            }
            registerHotkeys();
        }
        return hwnd_ != nullptr;
    }

    void show(int command) {
        if (command == SW_HIDE || command == SW_MINIMIZE ||
            command == SW_SHOWMINIMIZED || command == SW_SHOWMINNOACTIVE) {
            ShowWindow(hwnd_, command);
            return;
        }
        ShowWindow(hwnd_, command);
        repaintPageSurface();
    }

private:
    static LRESULT CALLBACK staticWindowProc(HWND hwnd, UINT message, WPARAM wParam,
                                             LPARAM lParam) {
        MainWindow* self = reinterpret_cast<MainWindow*>(
            GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (message == WM_NCCREATE) {
            auto* create = reinterpret_cast<CREATESTRUCTW*>(lParam);
            self = static_cast<MainWindow*>(create->lpCreateParams);
            self->hwnd_ = hwnd;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA,
                             reinterpret_cast<LONG_PTR>(self));
        }
        return self ? self->windowProc(message, wParam, lParam)
                    : DefWindowProcW(hwnd, message, wParam, lParam);
    }

    LRESULT windowProc(UINT message, WPARAM wParam, LPARAM lParam) {
        switch (message) {
            case WM_CREATE:
                createControls();
                return 0;
            case WM_PAINT:
                paint();
                return 0;
            case WM_PRINTCLIENT:
                // Draw directly into print DCs, which may not support BitBlt.
                paintFrame(reinterpret_cast<HDC>(wParam));
                return 0;
            case WM_ERASEBKGND:
                eraseBackground(reinterpret_cast<HDC>(wParam));
                return 1;
            case WM_DRAWITEM: {
                auto* item = reinterpret_cast<DRAWITEMSTRUCT*>(lParam);
                if (!item) return TRUE;
                // Owner buttons paint themselves. Drawing again here stacks
                // a second caption on the GDI button.
                if (item->hwndItem &&
                    GetPropW(item->hwndItem, L"OvertureOwnerProc")) {
                    return TRUE;
                }
                if (item->CtlType == ODT_COMBOBOX) {
                    drawCombo(item);
                    return TRUE;
                }
                if (item->CtlType == ODT_LISTVIEW) {
                    drawListViewItem(item);
                    return TRUE;
                }
                drawButton(item);
                return TRUE;
            }
            case WM_MEASUREITEM: {
                auto* measure = reinterpret_cast<MEASUREITEMSTRUCT*>(lParam);
                if (measure && (measure->CtlType == ODT_COMBOBOX ||
                                measure->CtlType == ODT_LISTVIEW)) {
                    measure->itemHeight = 28;
                    return TRUE;
                }
                return DefWindowProcW(hwnd_, message, wParam, lParam);
            }
            case WM_CTLCOLORSTATIC:
                return colorStatic(reinterpret_cast<HDC>(wParam),
                                   reinterpret_cast<HWND>(lParam));
            case WM_CTLCOLOREDIT:
            case WM_CTLCOLORLISTBOX:
                return colorEdit(reinterpret_cast<HDC>(wParam));
            case WM_CTLCOLORBTN:
                SetBkColor(reinterpret_cast<HDC>(wParam), C_CARD);
                SetTextColor(reinterpret_cast<HDC>(wParam), C_TEXT);
                return reinterpret_cast<LRESULT>(brushCard_);
            case WM_COMMAND:
                if (closePending_) return 0;
                handleCommand(LOWORD(wParam), HIWORD(wParam));
                return 0;
            case WM_MOUSEWHEEL:
                if (scrollItemRowsByWheel(GET_WHEEL_DELTA_WPARAM(wParam))) {
                    return 0;
                }
                return DefWindowProcW(hwnd_, message, wParam, lParam);
            case WM_VSCROLL:
                if (itemRowsScroll_ &&
                    reinterpret_cast<HWND>(lParam) == itemRowsScroll_) {
                    scrollItemRowsByCode(LOWORD(wParam));
                    return 0;
                }
                return DefWindowProcW(hwnd_, message, wParam, lParam);
            case WM_HOTKEY:
                if (closePending_) return 0;
                if (stopHotkey_.matches(wParam, lParam)) {
                    stopAllAutomation();
                } else if (!editingHotkeys_ && startHotkey_.matches(wParam, lParam)) {
                    startDetectionFromHotkey();
                }
                return 0;
            case WM_TIMER:
                if (wParam == TIMER_UPTIME) {
                    updateUptime();
                    updateDetectionSnapshot();
                }
                if (wParam == TIMER_GUARD_RETRY) retryMultiInstanceGuard();
                if (wParam == TIMER_ROBLOX_MULTI_STATUS) {
                    updateRobloxMultiInstanceStatus();
                }
                if (wParam == TIMER_RESOURCES) updateResourceMeter();
                if (wParam == TIMER_UI_MOTION) tickUiMotion();
                if (wParam == TIMER_AUTOMATION_STATE) refreshAutomationState();
                if (wParam == TIMER_AUTO_ITEMS_STOP) onAutoItemsStopTick();
                if (wParam == TIMER_CLOSE) {
                    finishClose();
                }
                return 0;
            case WM_APP_LOG:
                consumeString(lParam, [this](const std::wstring& value) {
                    appendLog(value);
                });
                return 0;
            case WM_APP_ANTI_AFK_LOG:
                consumeString(lParam, [this](const std::wstring& value) {
                    appendAntiAfkLog(value);
                });
                return 0;
            case WM_APP_EDEN_LOG:
                consumeString(lParam, [this, wParam](const std::wstring& value) {
                    if (wParam != edenSession_) {
                        appendEdenLog(L"[上次執行] " + value);
                        return;
                    }
                    appendEdenLog(value);
                    const bool syntheticFinished =
                        value == L"synthetic test completed" ||
                        value == L"synthetic test failed";
                    if (syntheticFinished) {
                        eden_.stop();
                        setEdenStatus(
                            value == L"synthetic test completed"
                                ? L"合成 Eden 測試已通過（WGC 背景擷取）。"
                                : L"合成 Eden 測試失敗。請確認 "
                                  L"OvertureCaptureHelper.exe 在程式旁。");
                        EnableWindow(GetDlgItem(hwnd_, ID_EDEN_START), TRUE);
                        EnableWindow(GetDlgItem(hwnd_, ID_EDEN_STOP), FALSE);
                        EnableWindow(GetDlgItem(hwnd_, ID_EDEN_TEST), TRUE);
                        EnableWindow(GetDlgItem(hwnd_, ID_EDEN_SYNTHETIC_TEST),
                                     TRUE);
                    }
                });
                return 0;
            case WM_APP_ACCOUNT_LAUNCH_STATUS:
                consumeString(lParam, [this, wParam](const std::wstring& value) {
                    // A newer launch session may already own the buttons.
                    // Progress text still shows; only this session's final
                    // line releases them.
                    const bool terminal =
                        value.find(L"已成功啟動") == 0 ||
                        value.find(L"啟動完成") == 0 ||
                        value.find(L"啟動失敗") == 0 ||
                        value.find(L"已停止啟動") == 0 ||
                        value.find(L"Successfully started") == 0 ||
                        value.find(L"Launch finished:") == 0 ||
                        value.find(L"Launch stopped:") == 0;
                    if (static_cast<std::uint32_t>(wParam) ==
                        launchEpoch_.load()) {
                        // A late "正在啟動" must not cover 正在停止 after the
                        // user has already asked the queue to cancel.
                        if (!launchBatchCancel_->load() || terminal) {
                            setControlText(hwnd_, ID_ACCOUNT_LAUNCH_STATUS,
                                           value);
                        }
                    }
                    if (!terminal || static_cast<std::uint32_t>(wParam) !=
                                         launchEpoch_.load()) {
                        return;
                    }
                    launchBatchRunning_->store(false);
                    if (!closePending_) launchBatchCancel_->store(false);
                    syncLaunchButtons();
                });
                return 0;
            case WM_APP_ACCOUNT_RESOLVED_LINK:
                consumeString(lParam, [this, wParam](const std::wstring& value) {
                    if (closePending_ || static_cast<std::uint32_t>(wParam) !=
                                             launchEpoch_.load()) return;
                    json::Value payload;
                    if (!json::parse(utf8(value), payload)) return;
                    const std::string userId = payload["userId"].as_string();
                    const std::string original = payload["originalLink"].as_string();
                    const std::string link = payload["resolvedLink"].as_string();
                    if (!accountStore_.applyResolvedPrivateServerLinkIfUnchanged(
                            userId, original, link)) {
                        return;
                    }
                    const bool saved = accountStore_.save();
                    if (selectedAccount() &&
                        selectedAccount()->userId == userId &&
                        utf8(controlText(hwnd_, ID_ACCOUNT_LINK)) == original) {
                        setControlText(hwnd_, ID_ACCOUNT_LINK, wide(link));
                    }
                    refreshAccountList();
                    appendLog(saved ? L"已將分享連結轉換為私人伺服器網址。"
                                    : L"[ERROR] 私人伺服器網址已轉換，但無法儲存設定。");
                });
                return 0;
            case WM_APP_STATUS:
                consumeString(lParam, [this](const std::wstring& value) {
                    const std::wstring localized =
                        value == L"Running"
                            ? L"執行中"
                            : value == L"Idle"
                                  ? L"閒置"
                                  : value == L"Stopped: not your server"
                                        ? L"已停止：私人伺服器驗證失敗"
                                        : value;
                    setControlText(hwnd_, ID_STATUS, localized);
                    status_ = localized;
                    InvalidateRect(hwnd_, nullptr, FALSE);
                });
                return 0;
            case WM_APP_BIOME:
                consumeString(lParam, [this, wParam](const std::wstring&) {
                    if (wParam) {
                        Beep(880, 180);
                        Beep(1180, 260);
                    }
                    updateCounts();
                    updateDetectionSnapshot();
                    refreshSinisterHistory();
                });
                return 0;
            case WM_APP_STOPPED:
                // The worker has left its poll loop. Do not join it here:
                // ownership HTTP and Play clicks unwind after this message,
                // and joining would freeze the window on 正在停止.
                finishDetectionStopUi();
                return 0;
            case WM_APP_CLIENT_COUNT:
                setControlText(hwnd_, ID_CLIENTS, std::to_wstring(wParam));
                return 0;
            case WM_APP_LOGIN_RESULT: {
                std::unique_ptr<BrowserLoginResult> result(
                    reinterpret_cast<BrowserLoginResult*>(lParam));
                handleBrowserLoginResult(*result);
                return 0;
            }
            case WM_APP_WEBHOOK_TEST_RESULT:
                if (!webhookTestRunning_ ||
                    static_cast<UINT_PTR>(lParam) != webhookTestEpoch_) return 0;
                if (webhookTestWorker_.joinable()) {
                    webhookTestWorker_.join();
                }
                webhookTestRunning_ = false;
                EnableWindow(GetDlgItem(hwnd_, ID_TEST_WEBHOOK), TRUE);
                appendLog(wParam ? L"Webhook 測試已成功傳送。"
                                 : L"Webhook 測試失敗，請檢查網址。");
                return 0;
            case WM_APP_ITEM_STATUS:
                consumeString(lParam, [this](const std::wstring& value) {
                    if (autoItemsStopPending_ || !autoItems_.running() ||
                        !auto_items::hasEnabledAutoItem(config_.autoItemSlots)) {
                        return;
                    }
                    setControlText(hwnd_, ID_ITEM_STATUS, value);
                    if (value != wide(auto_items::kRunningStatus)) {
                        appendLog(L"[自動道具] " + value);
                    }
                });
                return 0;
            case WM_APP_UPDATE_CHECK_RESULT: {
                std::unique_ptr<UpdateCheckUiResult> result(
                    reinterpret_cast<UpdateCheckUiResult*>(lParam));
                handleUpdateCheckResult(*result);
                return 0;
            }
            case WM_APP_UPDATE_INSTALL_RESULT: {
                std::unique_ptr<UpdateInstallUiResult> result(
                    reinterpret_cast<UpdateInstallUiResult*>(lParam));
                handleUpdateInstallResult(*result);
                return 0;
            }
            case WM_NOTIFY:
                return handleNotify(reinterpret_cast<NMHDR*>(lParam));
            case WM_ACTIVATE:
                if (LOWORD(wParam) == WA_INACTIVE) updateControlHover(nullptr);
                return DefWindowProcW(hwnd_, message, wParam, lParam);
            case WM_SETCURSOR:
                updateControlHover(reinterpret_cast<HWND>(wParam));
                return DefWindowProcW(hwnd_, message, wParam, lParam);
            case WM_CLOSE:
                if (closePending_) return 0;
                closePending_ = true;
                closeStartedMs_ = GetTickCount64();
                launchBatchCancel_->store(true);
                engine_.requestStop();
                autoItems_.requestStop();
                antiAfk_.requestStop();
                eden_.requestStop();
                robloxInputCoordinator().cancelAll();
                EnableWindow(hwnd_, FALSE);
                if (!finishClose()) {
                    SetWindowTextW(hwnd_, L"正在停止作業並完成本次結算…");
                    SetTimer(hwnd_, TIMER_CLOSE, 50, nullptr);
                }
                return 0;
            case WM_DESTROY:
                stopEdenWorkers();
                // Workers are joined before the HWND can be reused. Messages
                // posted while stopping still own strings, even without a pump.
                {
                    MSG pending{};
                    while (PeekMessageW(&pending, hwnd_, WM_APP_EDEN_LOG,
                                        WM_APP_EDEN_LOG, PM_REMOVE)) {
                        delete reinterpret_cast<std::wstring*>(pending.lParam);
                    }
                }
                KillTimer(hwnd_, TIMER_RESOURCES);
                KillTimer(hwnd_, TIMER_AUTOMATION_STATE);
                destroyUiMotion();
                unregisterHotkeys();
                PostQuitMessage(0);
                return 0;
            default:
                return DefWindowProcW(hwnd_, message, wParam, lParam);
        }
    }

    bool finishClose() {
        if (launchBatchRunning_->load()) return false;
        if ((engine_.workerIsActive() || engine_.hasPendingSessionSummary()) &&
            GetTickCount64() - closeStartedMs_ < kSummaryCloseWaitMs) return false;
        KillTimer(hwnd_, TIMER_CLOSE);
        if (launchWorker_.joinable()) launchWorker_.join();
        destroyUiMotion();
        KillTimer(hwnd_, TIMER_ROBLOX_MULTI_STATUS);
        stopEdenWorkers();
        stopWebhookTestWorker();
        engine_.stop();
        antiAfk_.stop();
        DestroyWindow(hwnd_);
        return true;
    }

    void loadBundledUiFont() {
        if (!bundledFontPath_.empty()) return;
#ifdef OVERTURE_SINGLE_FILE
        const auto directory = runtime_files::directory().wstring();
#else
        wchar_t executable[MAX_PATH]{};
        GetModuleFileNameW(nullptr, executable, MAX_PATH);
        std::wstring directory(executable);
        const auto slash = directory.find_last_of(L"\\/");
        if (slash != std::wstring::npos) directory.resize(slash);
#endif
        wchar_t windowsDirectory[MAX_PATH]{};
        GetWindowsDirectoryW(windowsDirectory, MAX_PATH);
        const std::wstring candidates[] = {
            directory + L"\\NotoSansHK-VF.ttf",
            directory + L"\\fonts\\NotoSansHK-VF.ttf",
            directory + L"\\..\\fonts\\NotoSansHK-VF.ttf",
            std::wstring(windowsDirectory) + L"\\Fonts\\NotoSansHK-VF.ttf",
        };
        for (const std::wstring& candidate : candidates) {
            wchar_t full[MAX_PATH]{};
            if (!GetFullPathNameW(candidate.c_str(), MAX_PATH, full, nullptr)) {
                continue;
            }
            if (GetFileAttributesW(full) == INVALID_FILE_ATTRIBUTES) continue;
            if (AddFontResourceExW(full, FR_PRIVATE, nullptr) > 0) {
                bundledFontPath_ = full;
                return;
            }
        }
    }

    void unloadBundledUiFont() {
        if (bundledFontPath_.empty()) return;
        RemoveFontResourceExW(bundledFontPath_.c_str(), FR_PRIVATE, nullptr);
        bundledFontPath_.clear();
    }

    bool fontFaceMatches(HFONT font, const wchar_t* expected) {
        if (!font || !expected) return false;
        HDC screen = GetDC(hwnd_);
        if (!screen) return false;
        const HGDIOBJ previous = SelectObject(screen, font);
        wchar_t face[LF_FACESIZE]{};
        GetTextFaceW(screen, LF_FACESIZE, face);
        SelectObject(screen, previous);
        ReleaseDC(hwnd_, screen);
        return lstrcmpiW(face, expected) == 0;
    }

    void createFonts() {
        loadBundledUiFont();
        HDC screen = GetDC(hwnd_);
        const int dpi = GetDeviceCaps(screen, LOGPIXELSX);
        ReleaseDC(hwnd_, screen);
        auto px = [dpi](int points) { return -MulDiv(points, dpi, 72); };
        // Grayscale edges. ClearType is tuned for white paper, and on these
        // dark cards it leaves a gray halo that reads as blur.
        auto make = [&](const wchar_t* face, int points, int weight) {
            return CreateFontW(px(points), 0, 0, 0, weight, FALSE, FALSE, FALSE,
                               DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                               ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_DONTCARE,
                               face);
        };
        gUiFontFace = kPreferredUiFont;
        fontRegular_ = make(kPreferredUiFont, 9, FW_NORMAL);
        if (!fontFaceMatches(fontRegular_, kPreferredUiFont)) {
            DeleteObject(fontRegular_);
            gUiFontFace = kFallbackUiFont;
            fontRegular_ = make(kFallbackUiFont, 9, FW_NORMAL);
            fontMedium_ = make(kFallbackUiFont, 9, FW_SEMIBOLD);
            fontTitle_ = make(kFallbackUiFont, 16, FW_SEMIBOLD);
            fontHero_ = make(kFallbackUiFont, 20, FW_BOLD);
            return;
        }
        // A synthetic bold of this variable font draws a second, offset copy
        // of every stroke. Medium is a real cut. If it is missing, stay at
        // regular weight instead of asking GDI to embolden the outlines.
        const wchar_t* mediumFace = L"Noto Sans HK Medium";
        fontMedium_ = make(mediumFace, 9, FW_NORMAL);
        const bool mediumInstalled = fontFaceMatches(fontMedium_, mediumFace);
        if (!mediumInstalled) {
            DeleteObject(fontMedium_);
            fontMedium_ = make(kPreferredUiFont, 9, FW_NORMAL);
        }
        const wchar_t* emphasis = mediumInstalled ? mediumFace : kPreferredUiFont;
        fontTitle_ = make(emphasis, 16, FW_NORMAL);
        fontHero_ = make(emphasis, 20, FW_NORMAL);
    }

    void registerSharpStaticClass(HINSTANCE instance) {
        WNDCLASSW existing{};
        if (GetClassInfoW(instance, L"OvertureStatic", &existing)) {
            gOvertureStaticClass = true;
            return;
        }
        WNDCLASSW super{};
        if (!GetClassInfoW(nullptr, L"STATIC", &super) || !super.lpfnWndProc) {
            return;
        }
        gOriginalStaticProc = super.lpfnWndProc;
        super.lpfnWndProc = sharpStaticProc;
        super.hInstance = instance;
        super.lpszClassName = L"OvertureStatic";
        super.style &= ~(CS_PARENTDC | CS_GLOBALCLASS);
        super.hbrBackground = nullptr;
        gOvertureStaticClass = RegisterClassW(&super) != 0;
    }

    HWND makeStatic(int id, const wchar_t* text, int x, int y, int width,
                    int height, HFONT font = nullptr, DWORD extra = 0) {
        const wchar_t* klass =
            gOvertureStaticClass ? L"OvertureStatic" : L"STATIC";
        HWND control = CreateWindowExW(
            0, klass, text, WS_CHILD | WS_VISIBLE | extra, x, y, width,
            height, hwnd_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
            instance_, nullptr);
        SendMessageW(control, WM_SETFONT,
                     reinterpret_cast<WPARAM>(font ? font : fontRegular_), TRUE);
        if (!gOvertureStaticClass) {
            const auto previous = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(
                control, GWLP_WNDPROC,
                reinterpret_cast<LONG_PTR>(sharpStaticProc)));
            if (previous && !gOriginalStaticProc) gOriginalStaticProc = previous;
        }
        return control;
    }

    HWND makeColoredStatic(int id, const wchar_t* text, int x, int y, int width,
                           int height, COLORREF color,
                           HFONT font = nullptr) {
        HWND control = makeStatic(id, text, x, y, width, height, font);
        staticColors_[control] = color;
        return control;
    }

    HWND makeEdit(int id, int x, int y, int width, int height, DWORD extra = 0) {
        HWND control = CreateWindowExW(
            0, L"EDIT", L"",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_CLIPSIBLINGS | ES_AUTOHSCROLL | extra, x, y,
            width, height, hwnd_,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance_, nullptr);
        SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(fontRegular_),
                     TRUE);
        SendMessageW(control, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN,
                     MAKELPARAM(10, 10));
        return control;
    }

    void setCueBanner(int id, const wchar_t* text) {
        SendMessageW(GetDlgItem(hwnd_, id), EM_SETCUEBANNER, TRUE,
                     reinterpret_cast<LPARAM>(text));
    }

    HWND makeCombo(int id, int x, int y, int width, int height) {
        HWND control = CreateWindowExW(
            0, WC_COMBOBOXW, L"",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_CLIPSIBLINGS | WS_VSCROLL | CBS_DROPDOWNLIST |
                CBS_HASSTRINGS | CBS_OWNERDRAWFIXED,
            x, y, width, height, hwnd_,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance_,
            nullptr);
        SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(fontRegular_),
                     TRUE);
        SetWindowTheme(control, L"", L"");
        const LONG_PTR ex = GetWindowLongPtrW(control, GWL_EXSTYLE);
        SetWindowLongPtrW(control, GWL_EXSTYLE, ex & ~WS_EX_CLIENTEDGE);
        SetWindowPos(control, nullptr, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
        return control;
    }

    static LRESULT CALLBACK ownerButtonProc(HWND hwnd, UINT message,
                                            WPARAM wParam, LPARAM lParam) {
        auto* original = reinterpret_cast<WNDPROC>(
            GetPropW(hwnd, L"OvertureOwnerProc"));
        if (message == WM_NCDESTROY && original) {
            RemovePropW(hwnd, L"OvertureOwnerProc");
        }
        auto* self = reinterpret_cast<MainWindow*>(
            GetWindowLongPtrW(GetParent(hwnd), GWLP_USERDATA));
        if (message == WM_MOUSEWHEEL && self &&
            self->scrollItemRowsByWheel(GET_WHEEL_DELTA_WPARAM(wParam))) {
            return 0;
        }
        // One GDI paint. DefWindowProc would also emit WM_DRAWITEM, and the
        // button class can then draw a second, unstyled caption.
        if (self && (message == WM_PAINT || message == WM_PRINTCLIENT)) {
            if (message == WM_PAINT) {
                PAINTSTRUCT paint{};
                HDC dc = BeginPaint(hwnd, &paint);
                self->paintOwnerButton(hwnd, dc);
                EndPaint(hwnd, &paint);
            } else {
                self->paintOwnerButton(hwnd, reinterpret_cast<HDC>(wParam));
            }
            return 0;
        }
        if (self && message == WM_ERASEBKGND) return 1;
        if (!original) return DefWindowProcW(hwnd, message, wParam, lParam);
        return CallWindowProcW(original, hwnd, message, wParam, lParam);
    }

    HWND makeButton(int id, const wchar_t* text, int x, int y, int width,
                    int height, bool ownerDraw = true) {
        const DWORD style =
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_CLIPSIBLINGS |
            (ownerDraw ? BS_OWNERDRAW : BS_AUTOCHECKBOX);
        HWND control = CreateWindowExW(
            0, L"BUTTON", text, style, x, y, width, height, hwnd_,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance_, nullptr);
        SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(fontMedium_),
                     TRUE);
        SetWindowTheme(control, L"", L"");
        if (ownerDraw) {
            const auto previous = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(
                control, GWLP_WNDPROC,
                reinterpret_cast<LONG_PTR>(ownerButtonProc)));
            if (previous) {
                SetPropW(control, L"OvertureOwnerProc",
                         reinterpret_cast<HANDLE>(previous));
            }
        }
        return control;
    }

    static LRESULT CALLBACK itemRowWheelProc(HWND hwnd, UINT message,
                                             WPARAM wParam, LPARAM lParam) {
        auto* original = reinterpret_cast<WNDPROC>(
            GetPropW(hwnd, L"OvertureRowWheelProc"));
        if (message == WM_NCDESTROY && original) {
            RemovePropW(hwnd, L"OvertureRowWheelProc");
        }
        if (message == WM_MOUSEWHEEL) {
            auto* self = reinterpret_cast<MainWindow*>(
                GetWindowLongPtrW(GetParent(hwnd), GWLP_USERDATA));
            if (self &&
                self->scrollItemRowsByWheel(GET_WHEEL_DELTA_WPARAM(wParam))) {
                return 0;
            }
        }
        if (!original) return DefWindowProcW(hwnd, message, wParam, lParam);
        return CallWindowProcW(original, hwnd, message, wParam, lParam);
    }

    void hookItemRowWheel(HWND control) {
        if (!control) return;
        const auto previous = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(
            control, GWLP_WNDPROC,
            reinterpret_cast<LONG_PTR>(itemRowWheelProc)));
        if (previous) {
            SetPropW(control, L"OvertureRowWheelProc",
                     reinterpret_cast<HANDLE>(previous));
        }
    }

    void styleLog(HWND log, bool limitText) {
        SetWindowTheme(log, L"DarkMode_Explorer", nullptr);
        SendMessageW(log, WM_SETFONT, reinterpret_cast<WPARAM>(fontRegular_),
                     TRUE);
        SendMessageW(log, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN,
                     MAKELPARAM(14, 14));
        SendMessageW(log, EM_SETBKGNDCOLOR, 0, static_cast<LPARAM>(C_INPUT));
        SendMessageW(log, EM_SETEDITSTYLE, SES_EXTENDBACKCOLOR,
                     SES_EXTENDBACKCOLOR);

        CHARFORMAT2W format{};
        format.cbSize = sizeof(format);
        format.dwMask =
            CFM_COLOR | CFM_BACKCOLOR | CFM_FACE | CFM_SIZE | CFM_WEIGHT;
        format.crTextColor = C_TEXT;
        format.crBackColor = C_INPUT;
        format.yHeight = 180;
        format.wWeight = FW_NORMAL;
        lstrcpynW(format.szFaceName, gUiFontFace, LF_FACESIZE);
        SendMessageW(log, EM_SETCHARFORMAT, SCF_DEFAULT,
                     reinterpret_cast<LPARAM>(&format));
        SendMessageW(log, EM_SETCHARFORMAT, SCF_ALL,
                     reinterpret_cast<LPARAM>(&format));

        PARAFORMAT2 para{};
        para.cbSize = sizeof(para);
        para.dwMask = PFM_SPACEAFTER;
        para.dySpaceAfter = 40;
        SendMessageW(log, EM_SETPARAFORMAT, 0, reinterpret_cast<LPARAM>(&para));

        RECT inner{};
        GetClientRect(log, &inner);
        inner.left += 8;
        inner.top += 6;
        inner.right -= 8;
        inner.bottom -= 6;
        SendMessageW(log, EM_SETRECT, 0, reinterpret_cast<LPARAM>(&inner));

        const LONG_PTR ex = GetWindowLongPtrW(log, GWL_EXSTYLE);
        SetWindowLongPtrW(log, GWL_EXSTYLE, ex & ~WS_EX_CLIENTEDGE);
        SetWindowPos(log, nullptr, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);

        if (limitText) {
            SendMessageW(log, EM_EXLIMITTEXT, 0, 100000);
        }
    }

    void styleDarkListView(HWND list) {
        SendMessageW(list, WM_SETFONT, reinterpret_cast<WPARAM>(fontRegular_),
                     TRUE);
        ListView_SetExtendedListViewStyle(
            list, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
        ListView_SetExtendedListViewStyleEx(list, LVS_EX_GRIDLINES, 0);
        ListView_SetBkColor(list, C_INPUT);
        ListView_SetTextBkColor(list, C_INPUT);
        ListView_SetTextColor(list, C_TEXT);
        ListView_SetOutlineColor(list, C_BORDER);
        enableDarkListScrollbar(list);
        const LONG_PTR listEx = GetWindowLongPtrW(list, GWL_EXSTYLE);
        SetWindowLongPtrW(list, GWL_EXSTYLE,
                          listEx & ~WS_EX_CLIENTEDGE & ~WS_EX_STATICEDGE);
        HWND header = ListView_GetHeader(list);
        if (header) {
            SetWindowTheme(header, L"", L"");
            SendMessageW(header, WM_SETFONT,
                         reinterpret_cast<WPARAM>(fontMedium_), TRUE);
            const LONG_PTR headerStyle = GetWindowLongPtrW(header, GWL_STYLE);
            SetWindowLongPtrW(header, GWL_STYLE,
                              (headerStyle | HDS_FLAT) & ~HDS_BUTTONS);
            const LONG_PTR headerEx = GetWindowLongPtrW(header, GWL_EXSTYLE);
            SetWindowLongPtrW(header, GWL_EXSTYLE,
                              headerEx & ~WS_EX_CLIENTEDGE);
        }
        attachDarkListHover(list);
        SetWindowPos(list, nullptr, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
    }

    void polishListHeader(HWND list) {
        HWND header = ListView_GetHeader(list);
        if (!header) return;
        SetWindowTheme(header, L"", L"");
        const LONG_PTR headerStyle = GetWindowLongPtrW(header, GWL_STYLE);
        SetWindowLongPtrW(header, GWL_STYLE,
                          (headerStyle | HDS_FLAT) & ~HDS_BUTTONS);
        attachLightHeader(header, fontMedium_);
        InvalidateRect(header, nullptr, TRUE);
    }

    void createControls() {
        createFonts();
        richEditModule_ = LoadLibraryW(L"Msftedit.dll");
        const wchar_t* logClass =
            richEditModule_ ? L"RICHEDIT50W" : L"EDIT";
        brushInput_ = CreateSolidBrush(C_INPUT);
        brushCard_ = CreateSolidBrush(C_CARD);
        brushBackground_ = CreateSolidBrush(C_BG);

        // Sidebar brand. Mode stays under the version so it cannot replace
        // the English product name. Nav cards start at y=108.
        makeColoredStatic(ID_BRAND_NAME, AppIdentity::kBrandWide, kNavX, 12,
                          kNavW, 26, C_TEXT, fontTitle_);
        makeColoredStatic(0, AppIdentity::kProductWide, kNavX, 38, kNavW, 18,
                          C_MUTED, fontMedium_);
        {
            std::wstring ver(AppIdentity::kDebugVersion,
                             AppIdentity::kDebugVersion +
                                 std::char_traits<char>::length(
                                     AppIdentity::kDebugVersion));
            makeColoredStatic(0, ver.c_str(), kNavX, 56, kNavW, 16,
                              RGB(92, 101, 120), fontRegular_);
        }
        makeColoredStatic(ID_BRAND_MODE, L"多開模式", kNavX, 74, kNavW, 16,
                          RGB(92, 101, 120), fontRegular_);
        makeButton(ID_NAV_DASHBOARD, L"儀表板", kNavX, 108, kNavW, 44);
        makeButton(ID_NAV_ACCOUNTS, L"帳戶", kNavX, 160, kNavW, 44);
        makeButton(ID_NAV_ITEMS, L"自動道具", kNavX, 212, kNavW, 44);
        makeButton(ID_NAV_MERCHANT, L"商人", kNavX, 264, kNavW, 44);
        makeButton(ID_NAV_FISHING, L"釣魚", kNavX, 264, kNavW, 44);
        ShowWindow(GetDlgItem(hwnd_, ID_NAV_FISHING), SW_HIDE);
        makeButton(ID_NAV_WEBHOOK, L"通知", kNavX, 316, kNavW, 44);
        makeButton(ID_NAV_ANTI_AFK, L"防掛機", kNavX, 368, kNavW, 44);
        makeButton(ID_NAV_EDEN, L"Eden", kNavX, 420, kNavW, 44);
        makeButton(ID_NAV_HALLOWEEN, L"萬聖節活動", kNavX, 472, kNavW, 44);
        makeButton(ID_NAV_SECURITY, L"防誤報", kNavX, 524, kNavW, 44);

        pageTitle_ = makeColoredStatic(0, L"儀表板", kContentL, 24, 600, 36,
                                       C_TEXT, fontHero_);
        pageSubtitle_ =
            makeStatic(0, L"即時偵測 Sol's RNG", kContentL,
                       64, 940, 20, nullptr, SS_ENDELLIPSIS | SS_NOPREFIX);

        // Dashboard
        // 104px each, 16px apart, 16px from the 1280 client edge. The page
        // title ends at x=886, so these never meet it or each other.
        dashboard_.push_back(
            makeButton(ID_HOTKEY_SETTINGS, L"快捷鍵", 920, 16, 104, 36));
        dashboard_.push_back(
            makeButton(ID_MODE_MULTI, L"多開", 1040, 16, 104, 36));
        dashboard_.push_back(
            makeButton(ID_MODE_SINGLE, L"單帳", 1160, 16, 104, 36));
        dashboard_.push_back(makeColoredStatic(
            0, L"偵測狀態", 300, 118, 120, 16, C_MUTED, fontMedium_));
        dashboard_.push_back(
            makeStatic(ID_STATUS, L"閒置", 300, 142, 130, 28, fontTitle_));
        dashboard_.push_back(makeColoredStatic(
            0, L"監控中", 474, 118, 80, 16, C_MUTED, fontMedium_));
        dashboard_.push_back(
            makeStatic(ID_CLIENTS, L"0", 474, 142, 80, 28, fontTitle_));
        dashboard_.push_back(makeColoredStatic(
            0, L"已驗證", 594, 118, 80, 16, C_MUTED, fontMedium_));
        dashboard_.push_back(
            makeStatic(ID_VERIFIED_CLIENTS, L"0", 594, 142, 80, 28, fontTitle_));
        dashboard_.push_back(makeColoredStatic(
            0, L"等待驗證", 714, 118, 86, 16, C_MUTED, fontMedium_));
        dashboard_.push_back(
            makeStatic(ID_WAITING_CLIENTS, L"0", 714, 142, 80, 28, fontTitle_));
        dashboard_.push_back(makeColoredStatic(
            0, L"執行時間", 834, 118, 90, 16, C_MUTED, fontMedium_));
        dashboard_.push_back(
            makeStatic(ID_UPTIME, L"00:00:00", 834, 142, 120, 28, fontTitle_));
        dashboard_.push_back(
            makeButton(ID_START_STOP, L"開始偵測", 1080, 132, 148, 42));
        dashboard_.push_back(makeColoredStatic(
            ID_RESOURCE_METER,
            L"Macro --  Helper --  Roblox --",
            kContentL, 198, 920, 18, C_MUTED, fontMedium_));
        dashboard_.push_back(makeColoredStatic(
            0, L"即時活動", kContentL, 260, 120, 18, C_BLUE, fontMedium_));
        dashboard_.push_back(makeColoredStatic(
            0, L"最近天氣", 430, 260, 80, 18, C_MUTED, fontMedium_));
        dashboard_.push_back(
            makeStatic(ID_LATEST_BIOME, L"無", 510, 260, 220, 18,
                       fontMedium_, SS_ENDELLIPSIS | SS_NOPREFIX));
        dashboard_.push_back(makeColoredStatic(
            0, L"最近錯誤", 760, 260, 80, 18, C_MUTED, fontMedium_));
        dashboard_.push_back(
            makeStatic(ID_LATEST_ERROR, L"無", 840, 260, 380, 18,
                       fontMedium_, SS_ENDELLIPSIS | SS_NOPREFIX));
        HWND log = CreateWindowExW(
            0, logClass, L"",
            WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_HSCROLL | ES_MULTILINE |
                ES_AUTOVSCROLL | ES_AUTOHSCROLL | ES_READONLY,
            kContentL, 290, 942, 280, hwnd_,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(ID_LOG)), instance_,
            nullptr);
        styleLog(log, true);
        dashboard_.push_back(log);
        dashboard_.push_back(makeColoredStatic(
            0, L"設定轉移", kContentL, 622, 160, 18, C_PURPLE, fontMedium_));
        dashboard_.push_back(makeButton(
            ID_CHECK_UPDATE, L"檢查更新", 1060, 616, 168, 32));
        dashboard_.push_back(makeButton(
            ID_EXPORT_ALL, L"匯出全部（含 cookie）", kContentL, 660, 190, 38));
        dashboard_.push_back(makeButton(
            ID_EXPORT_SAFE, L"匯出偏好（不含 cookie）", 490, 660, 200, 38));
        dashboard_.push_back(makeButton(
            ID_EXPORT_DIAGNOSTICS, L"匯出安全診斷", 704, 660, 170, 38));
        dashboard_.push_back(makeButton(
            ID_IMPORT_SETTINGS, L"匯入設定", 888, 660, 150, 38));

        // Accounts
        accountsPage_.push_back(makeButton(
            ID_ROBLOX_MULTI, L"啟用 Roblox 多開", kContentL, 118,
            942, 38));
        accountsPage_.push_back(makeStatic(
            ID_ROBLOX_MULTI_STATUS, L"", kContentL, 164, 942, 18, fontMedium_));
        // Two rows, one height. Login and launch stay together, with a wider
        // gap before stop. The next row is enable/disable, then delete and
        // close-all. The launch result sits to the right of those, not on a
        // button.
        constexpr int kAccountBtnY1 = 194;
        constexpr int kAccountBtnY2 = 246;
        constexpr int kAccountBtnH = 40;
        constexpr int kAccountGap = 12;
        constexpr int kAccountRight = kContentL + 942;
        int accountX = kContentL;
        accountsPage_.push_back(makeButton(
            ID_ACCOUNT_LOGIN, L"使用瀏覽器登入", accountX, kAccountBtnY1, 196,
            kAccountBtnH));
        accountX += 196 + kAccountGap;
        accountsPage_.push_back(makeButton(
            ID_ACCOUNT_LAUNCH, L"啟動所選帳戶", accountX, kAccountBtnY1, 128,
            kAccountBtnH));
        accountX += 128 + kAccountGap;
        accountsPage_.push_back(makeButton(
            ID_ACCOUNT_LAUNCH_ALL, L"全部啟動", accountX, kAccountBtnY1, 128,
            kAccountBtnH));
        accountX += 128 + 36;
        accountsPage_.push_back(makeButton(
            ID_ACCOUNT_STOP, L"停止啟動", accountX, kAccountBtnY1, 128,
            kAccountBtnH));
        accountX = kContentL;
        accountsPage_.push_back(makeButton(
            ID_ACCOUNT_TOGGLE, L"啟用 / 停用", accountX, kAccountBtnY2, 160,
            kAccountBtnH));
        accountX += 160 + 28;
        accountsPage_.push_back(makeButton(
            ID_ACCOUNT_DELETE, L"刪除", accountX, kAccountBtnY2, 108,
            kAccountBtnH));
        accountX += 108 + kAccountGap;
        accountsPage_.push_back(makeButton(
            ID_CLOSE_ROBLOX, L"關閉全部 Roblox", accountX, kAccountBtnY2, 212,
            kAccountBtnH));
        accountX += 212 + 16;
        accountsPage_.push_back(makeStatic(
            ID_ACCOUNT_LAUNCH_STATUS, L"尚未啟動帳戶。", accountX, kAccountBtnY2,
            kAccountRight - accountX, kAccountBtnH, fontMedium_,
            SS_CENTERIMAGE | SS_ENDELLIPSIS | SS_NOPREFIX));
        accountsPage_.push_back(makeColoredStatic(
            0, L"帳戶列表", kContentL, 310, 160, 18, C_BLUE, fontMedium_));
        accountsPage_.push_back(makeColoredStatic(
            0, L"修改帳戶資料前，請先停止全部作業。", kContentL + 200, 310, 720, 18,
            C_MUTED, fontMedium_));
        HWND accountList = CreateWindowExW(
            0, WC_LISTVIEWW, L"",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL |
                LVS_SHOWSELALWAYS | LVS_NOSORTHEADER | LVS_OWNERDRAWFIXED,
            kContentL, 338, 942, 190, hwnd_,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(ID_ACCOUNT_LIST)),
            instance_, nullptr);
        styleDarkListView(accountList);
        LVCOLUMNW column{};
        column.mask = LVCF_TEXT | LVCF_WIDTH;
        column.pszText = const_cast<wchar_t*>(L"帳戶");
        column.cx = 320;
        ListView_InsertColumn(accountList, 0, &column);
        column.pszText = const_cast<wchar_t*>(L"伺服器代碼");
        column.cx = 280;
        ListView_InsertColumn(accountList, 1, &column);
        column.pszText = const_cast<wchar_t*>(L"狀態");
        column.cx = 300;
        ListView_InsertColumn(accountList, 2, &column);
        polishListHeader(accountList);
        accountsPage_.push_back(accountList);
        accountsPage_.push_back(makeColoredStatic(
            ID_ACCOUNT_EMPTY_HINT,
            L"尚未新增帳戶。請先使用瀏覽器登入，再設定私人伺服器連結。",
            kContentL, 400, 900, 40, C_ORANGE, fontMedium_));
        accountsPage_.push_back(makeColoredStatic(
            0, L"私人伺服器連結", kContentL, 570, 400, 16, C_BLUE, fontMedium_));
        accountsPage_.push_back(makeEdit(ID_ACCOUNT_LINK, kContentL, 592, 740, 34));
        accountsPage_.push_back(makeButton(ID_ACCOUNT_SAVE_LINK, L"儲存連結",
                                           1044, 592, 168, 34));
        accountsPage_.push_back(makeColoredStatic(
            0, L"帳戶 Webhook（留空使用預設）", kContentL, 640, 400, 16, C_TEAL,
            fontMedium_));
        accountsPage_.push_back(
            makeEdit(ID_ACCOUNT_WEBHOOK, kContentL, 662, 740, 34));
        accountsPage_.push_back(makeButton(ID_ACCOUNT_SAVE_WEBHOOK, L"儲存 Webhook",
                                           1044, 662, 168, 34));

        // Notifications
        webhookPage_.push_back(makeColoredStatic(
            0, L"Discord Webhook", kContentL, 118, 300, 18, C_BLUE,
            fontMedium_));
        webhookPage_.push_back(makeEdit(ID_WEBHOOK, kContentL, 146, 780, 38));
        webhookPage_.push_back(
            makeButton(ID_TEST_WEBHOOK, L"傳送測試", 1084, 146, 140, 38));
        webhookPage_.push_back(makeButton(
            ID_RARE_SCREENSHOT, L"稀有天氣截圖通知", kContentL, 200, 280, 36));
        webhookPage_.push_back(makeColoredStatic(
            0, L"本次天氣統計", kContentL, 290, 200, 18, C_PURPLE, fontMedium_));
        webhookPage_.push_back(makeColoredStatic(
            0, L"累計天氣統計", 790, 290, 160, 18, C_PURPLE, fontMedium_));
        webhookPage_.push_back(makeButton(
            ID_RESET_BIOME_STATS, L"重設", 1084, 284, 140, 32));
        auto styleBiomeList = [this](HWND list, int nameWidth, int countWidth) {
            styleDarkListView(list);
            LVCOLUMNW col{};
            col.mask = LVCF_TEXT | LVCF_WIDTH;
            col.pszText = const_cast<wchar_t*>(L"天氣");
            col.cx = nameWidth;
            ListView_InsertColumn(list, 0, &col);
            col.pszText = const_cast<wchar_t*>(L"次數");
            col.cx = countWidth;
            ListView_InsertColumn(list, 1, &col);
            polishListHeader(list);
        };
        HWND sessionList = CreateWindowExW(
            0, WC_LISTVIEWW, L"",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL |
                LVS_NOSORTHEADER | LVS_OWNERDRAWFIXED,
            kContentL, 320, 460, 430, hwnd_,
            reinterpret_cast<HMENU>(
                static_cast<INT_PTR>(ID_SESSION_BIOME_LIST)),
            instance_, nullptr);
        styleBiomeList(sessionList, 280, 160);
        webhookPage_.push_back(sessionList);
        HWND allTimeList = CreateWindowExW(
            0, WC_LISTVIEWW, L"",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL |
                LVS_NOSORTHEADER | LVS_OWNERDRAWFIXED,
            776, 320, 452, 430, hwnd_,
            reinterpret_cast<HMENU>(
                static_cast<INT_PTR>(ID_ALLTIME_BIOME_LIST)),
            instance_, nullptr);
        styleBiomeList(allTimeList, 280, 150);
        webhookPage_.push_back(allTimeList);

        // Explicit policy choices; reconnect and temporary input protection
        // are independent settings, not additional ownership actions.
        securityPage_.push_back(makeColoredStatic(
            0, L"私人伺服器驗證", kContentL, 118, 400, 20, C_ORANGE,
            fontMedium_));
        securityPage_.push_back(makeColoredStatic(
            0, L"確認進入公開伺服器或他人私服時，如何處理該帳戶？", kContentL, 148, 920, 18, C_TEXT,
            fontMedium_));
        securityPage_.push_back(makeButton(
            ID_OWNER_OFF, L"不驗證", kContentL, 180, 302, 44));
        securityPage_.push_back(makeButton(
            ID_OWNER_CHECK, L"暫停該帳戶", kContentL + 320, 180, 302, 44));
        securityPage_.push_back(makeButton(
            ID_AUTO_REJOIN, L"重新加入本人私服", kContentL + 640, 180, 302, 44));
        securityPage_.push_back(makeColoredStatic(
            ID_PROTECTION_POLICY_INFO, L"", kContentL, 238, 942, 20, C_TEXT, fontMedium_));
        securityPage_.push_back(makeColoredStatic(
            0, L"暫停會停止該帳戶的通知、防掛機及道具操作；確認回到本人私服後才恢復。",
            kContentL, 268, 942, 18, C_MUTED, fontMedium_));
        securityPage_.push_back(makeColoredStatic(
            0, L"啟用驗證後：尚未確認或查詢失敗時會保留 Roblox 並重試，未通過驗證不會送出天氣通知。",
            kContentL, 294, 942, 18, C_MUTED, fontMedium_));
        securityPage_.push_back(makeColoredStatic(
            ID_PROTECTION_LIVE, L"", kContentL, 326, 942, 20, C_BLUE, fontMedium_));

        securityPage_.push_back(makeColoredStatic(
            0, L"斷線處理", kContentL, 384, 400, 20, C_BLUE, fontMedium_));
        securityPage_.push_back(makeButton(
            ID_AUTO_RECONNECT_DISCONNECT, L"斷線後重新加入私服，並處理 Start 與每日獎勵",
            kContentL, 416, 942, 44));
        securityPage_.push_back(makeColoredStatic(
            0, L"此開關獨立於伺服器驗證。需要已啟用帳戶的登入資料與私人伺服器連結。",
            kContentL, 472, 942, 18, C_MUTED, fontMedium_));
        securityPage_.push_back(makeColoredStatic(
            0, L"只處理斷線帳戶；其他帳戶繼續。因伺服器驗證而暫停的帳戶會等待驗證恢復。",
            kContentL, 498, 942, 18, C_MUTED, fontMedium_));

        securityPage_.push_back(makeColoredStatic(
            0, L"操作期間保護", kContentL, 556, 400, 20, C_PURPLE, fontMedium_));
        securityPage_.push_back(makeButton(
            ID_INPUT_LOCK, L"處理 Start 與每日獎勵時，暫時鎖定鍵盤與滑鼠", kContentL, 588, 942,
            44));
        securityPage_.push_back(makeColoredStatic(
            ID_PROTECTION_INPUT_HINT, L"", kContentL, 646, 942, 18, C_MUTED, fontMedium_));
        securityPage_.push_back(makeColoredStatic(
            ID_PROTECTION_STATE, L"", kContentL, 724, 942, 20, C_MUTED, fontMedium_));

        // Anti-AFK
        antiAfkPage_.push_back(makeColoredStatic(
            0, L"設定", kContentL, 118, 200, 18, C_PURPLE, fontMedium_));
        antiAfkPage_.push_back(makeColoredStatic(
            0,
            L"空白鍵會依序讓各帳戶跳躍。F15 只會送到前景的 Roblox 視窗。修改設定前請先停止防掛機。",
            kContentL, 148, 920, 18, C_MUTED, fontMedium_));
        antiAfkPage_.push_back(makeColoredStatic(
            0, L"動作", kContentL, 196, 50, 18, C_MUTED, fontMedium_));
        HWND actionCombo = makeCombo(ID_ANTI_AFK_ACTION, 350, 190, 180, 120);
        SendMessageW(actionCombo, CB_ADDSTRING, 0,
                     reinterpret_cast<LPARAM>(L"F15（前景）"));
        SendMessageW(actionCombo, CB_ADDSTRING, 0,
                     reinterpret_cast<LPARAM>(L"空白鍵（跳躍）"));
        antiAfkPage_.push_back(actionCombo);
        antiAfkPage_.push_back(makeColoredStatic(
            0, L"帳戶間隔（秒）", 560, 196, 120, 18, C_MUTED, fontMedium_));
        antiAfkPage_.push_back(makeEdit(ID_ANTI_AFK_STEP, 690, 190, 90, 32,
                                          ES_NUMBER));
        antiAfkPage_.push_back(makeColoredStatic(
            0, L"每輪間隔（秒）", 810, 196, 120, 18, C_MUTED, fontMedium_));
        antiAfkPage_.push_back(makeEdit(ID_ANTI_AFK_ROUND, 940, 190, 90, 32,
                                          ES_NUMBER));
        antiAfkPage_.push_back(makeButton(
            ID_ANTI_AFK_SAVE, L"儲存", kContentL, 250, 120, 38));
        antiAfkPage_.push_back(makeButton(
            ID_ANTI_AFK_START, L"啟動防掛機", 422, 250, 170, 38));
        antiAfkPage_.push_back(makeButton(
            ID_ANTI_AFK_STOP, L"停止", 608, 250, 120, 38));
        antiAfkPage_.push_back(makeStatic(
            ID_ANTI_AFK_STATUS, L"防掛機尚未啟動。", kContentL, 304, 942, 18,
            fontMedium_));
        antiAfkPage_.push_back(makeColoredStatic(
            0, L"運作紀錄", kContentL, 380, 200, 18, C_BLUE, fontMedium_));
        HWND antiAfkLog = CreateWindowExW(
            0, logClass, L"",
            WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_AUTOVSCROLL |
                ES_READONLY,
            kContentL, 410, 942, 340, hwnd_,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(ID_ANTI_AFK_LOG)),
            instance_, nullptr);
        styleLog(antiAfkLog, true);
        antiAfkPage_.push_back(antiAfkLog);

        // Auto Items follows detection Start/Stop in both account modes.
        itemsPage_.push_back(makeColoredStatic(
            0, L"背包", kContentL, 118, 200, 18, C_PURPLE, fontMedium_));
        itemsPage_.push_back(makeColoredStatic(
            0,
            L"啟用或停用會立即生效。修改名稱、數量或間隔後，請按「儲存變更」。",
            kContentL, 146, 940, 18, C_MUTED, fontMedium_));
        itemsPage_.push_back(makeColoredStatic(
            0, L"狀態", kContentL, 180, 70, 16, C_MUTED, fontMedium_));
        itemsPage_.push_back(makeColoredStatic(
            0, L"道具名稱", 366, 180, 120, 16, C_MUTED, fontMedium_));
        itemsPage_.push_back(makeColoredStatic(
            0, L"數量", 624, 180, 52, 16, C_MUTED, fontMedium_));
        itemsPage_.push_back(makeColoredStatic(
            0, L"間隔（秒）", 688, 180, 84, 16, C_MUTED, fontMedium_));
        itemsPage_.push_back(makeColoredStatic(
            0, L"天氣", 780, 180, 70, 16, C_MUTED, fontMedium_));
        itemsPage_.push_back(makeColoredStatic(
            ID_ITEM_ACCOUNT_LABEL, L"帳戶", kItemAccountsX, 180, 80, 16, C_MUTED,
            fontMedium_));
        itemsPage_.push_back(makeColoredStatic(
            ID_ITEM_REMOVE_LABEL, L"刪除", kItemRemoveX, 180, kItemRemoveW, 16,
            C_MUTED, fontMedium_));
        itemRowsScroll_ = CreateWindowExW(
            0, L"SCROLLBAR", nullptr, WS_CHILD | WS_VISIBLE | SBS_VERT,
            kItemScrollX, kItemRowTop, kItemScrollW,
            kItemRowsVisible * kItemRowStride, hwnd_,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(ID_ITEM_ROWS_SCROLL)),
            instance_, nullptr);
        enableDarkListScrollbar(itemRowsScroll_);
        hookItemRowWheel(itemRowsScroll_);
        itemsPage_.push_back(itemRowsScroll_);
        itemsPage_.push_back(
            makeButton(ID_ITEM_ADD, L"＋新增道具", kContentL, 400, 132, 38));
        itemsPage_.push_back(
            makeButton(ID_ITEM_SAVE, L"儲存變更", 430, 400, 110, 38));
        HWND calibrate = makeButton(ID_ITEM_CALIBRATE, L"校準背包",
                                    552, 400, 150, 38);
        ShowWindow(calibrate, SW_HIDE);
        itemsPage_.push_back(makeStatic(
            ID_ITEM_STATUS, L"開始偵測後，會自動使用已啟用的道具。", kContentL, 452, 940, 20,
            fontMedium_));
        itemsPage_.push_back(makeColoredStatic(
            ID_ITEM_LAYOUT, kAutoItemsLayoutTip, kContentL, kItemFooterY, 700,
            kItemFooterH, C_MUTED, fontMedium_));

        merchantPage_.push_back(makeColoredStatic(
            0, L"此版本未提供商人偵測。", kContentL, 150, 700, 22, C_MUTED,
            fontMedium_));
        fishingPage_.push_back(makeColoredStatic(
            0, L"此版本未提供自動釣魚。", kContentL, 150, 700, 22, C_MUTED,
            fontMedium_));

        // Eden
        edenPage_.push_back(makeColoredStatic(
            0, L"Eden 偵測", kContentL, 118, 200, 18, C_PURPLE, fontMedium_));
        edenPage_.push_back(makeColoredStatic(
            0,
            L"可偵測被其他視窗遮住的 Roblox。請先執行合成測試。",
            kContentL, 148, 942, 18, C_MUTED, fontMedium_));
        edenPage_.push_back(makeColoredStatic(
            0, L"掃描間隔（毫秒）", kContentL, 196, 140, 18, C_MUTED, fontMedium_));
        edenPage_.push_back(makeEdit(ID_EDEN_INTERVAL, 440, 190, 100, 32,
                                      ES_NUMBER));
        edenPage_.push_back(makeColoredStatic(
            0, L"Discord 通知對象 ID", 570, 196, 200, 18, C_MUTED,
            fontMedium_));
        edenPage_.push_back(makeEdit(ID_EDEN_PING, 790, 190, 280, 32));
        edenPage_.push_back(makeButton(
            ID_EDEN_SCREENSHOT, L"Eden 截圖通知", kContentL, 246, 220, 36));
        edenPage_.push_back(makeButton(
            ID_EDEN_SYNTHETIC_TEST, L"測試合成 Eden", 522, 246, 180, 36));
        edenPage_.push_back(makeButton(
            ID_EDEN_SAVE, L"儲存", kContentL, 300, 110, 38));
        edenPage_.push_back(makeButton(
            ID_EDEN_START, L"開始", 414, 300, 110, 38));
        edenPage_.push_back(makeButton(
            ID_EDEN_STOP, L"停止", 540, 300, 110, 38));
        edenPage_.push_back(makeButton(
            ID_EDEN_TEST, L"測試 YouTube 視窗", 666, 300, 200, 38));
        edenPage_.push_back(makeStatic(
            ID_EDEN_STATUS, L"Eden 偵測尚未啟動。", kContentL, 356, 942, 18,
            fontMedium_));
        edenPage_.push_back(makeColoredStatic(
            0, L"偵測紀錄", kContentL, 420, 200, 18, C_BLUE, fontMedium_));
        HWND edenLog = CreateWindowExW(
            0, logClass, L"",
            WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_HSCROLL | ES_MULTILINE |
                ES_AUTOVSCROLL | ES_AUTOHSCROLL | ES_READONLY,
            kContentL, 450, 942, 300, hwnd_,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(ID_EDEN_LOG)),
            instance_, nullptr);
        styleLog(edenLog, true);
        edenPage_.push_back(edenLog);

        halloweenPage_.push_back(makeColoredStatic(
            0, L"Sinister S. 與 Sinister P.", kContentL, 118, 450, 20,
            C_PURPLE, fontMedium_));
        halloweenPage_.push_back(makeColoredStatic(
            0,
            L"Graveyard 或 Pumpkin Moon 持續滿 3 分鐘，且帳戶仍在線、日誌仍有更新時，推定對應 NPC 出現。",
            kContentL, 146, 920, 18, C_MUTED, fontMedium_));
        halloweenPage_.push_back(makeButton(
            ID_SINISTER_S_TOGGLE, L"Sinister S. 偵測：開", kContentL, 178, 280, 40));
        halloweenPage_.push_back(makeButton(
            ID_SINISTER_P_TOGGLE, L"Sinister P. 偵測：開", kContentL + 296, 178, 280, 40));
        halloweenPage_.push_back(makeStatic(
            ID_SINISTER_COUNT, L"已偵測 0 次", kContentL, 230, 420, 28,
            fontTitle_));
        halloweenPage_.push_back(makeColoredStatic(
            0, L"Discord 使用者 ID", kContentL, 274, 200, 18, C_MUTED,
            fontMedium_));
        halloweenPage_.push_back(
            makeEdit(ID_SINISTER_USER, kContentL, 298, 360, 34));
        halloweenPage_.push_back(
            makeButton(ID_SINISTER_SAVE, L"儲存", kContentL, 346, 120, 38));
        halloweenPage_.push_back(makeColoredStatic(
            0, L"偵測紀錄", kContentL, 404, 200, 18, C_BLUE, fontMedium_));
        halloweenPage_.push_back(
            makeButton(ID_SINISTER_CLEAR, L"清除紀錄", 1060, 396, 140, 32));
        HWND sinisterList = CreateWindowExW(
            0, WC_LISTVIEWW, L"",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL |
                LVS_NOSORTHEADER | LVS_OWNERDRAWFIXED,
            kContentL, 436, 942, 324, hwnd_,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(ID_SINISTER_LIST)),
            instance_, nullptr);
        styleDarkListView(sinisterList);
        {
            LVCOLUMNW col{};
            col.mask = LVCF_TEXT | LVCF_WIDTH;
            col.pszText = const_cast<wchar_t*>(L"時間");
            col.cx = 180;
            ListView_InsertColumn(sinisterList, 0, &col);
            col.pszText = const_cast<wchar_t*>(L"NPC");
            col.cx = 130;
            ListView_InsertColumn(sinisterList, 1, &col);
            col.pszText = const_cast<wchar_t*>(L"帳戶");
            col.cx = 240;
            ListView_InsertColumn(sinisterList, 2, &col);
            col.pszText = const_cast<wchar_t*>(L"Job");
            col.cx = 370;
            ListView_InsertColumn(sinisterList, 3, &col);
            polishListHeader(sinisterList);
        }
        halloweenPage_.push_back(sinisterList);

        EnableWindow(GetDlgItem(hwnd_, ID_ACCOUNT_STOP), FALSE);
        EnableWindow(GetDlgItem(hwnd_, ID_ANTI_AFK_STOP), FALSE);
        EnableWindow(GetDlgItem(hwnd_, ID_EDEN_STOP), FALSE);
        EnableWindow(GetDlgItem(hwnd_, ID_EDEN_SYNTHETIC_TEST), TRUE);
        loadConfigIntoControls();
        setCueBanner(ID_WEBHOOK, L"貼上 Discord Webhook 網址");
        setCueBanner(ID_ACCOUNT_LINK, L"貼上 roblox.com 私人伺服器連結");
        setCueBanner(ID_ACCOUNT_WEBHOOK, L"留空時使用通知頁面的預設 Webhook");
        setCueBanner(ID_EDEN_PING, L"選填，例如 123456789012345678");
        setCueBanner(ID_SINISTER_USER, L"留空時不標註使用者");
        refreshSinisterHistory();
        accountStore_.load();
        refreshAccountList();
        updateDetectionSnapshot();
        updateCounts();
        updateResourceMeter();
        SetTimer(hwnd_, TIMER_RESOURCES, 2500, nullptr);
        switchPage(Page::Dashboard);
        session_log::start();
        if (!session_log::currentPath().empty()) {
            appendLog(L"[INFO] 偵測日誌位置：" +
                      wide(session_log::currentPath()));
            appendLog(L"[INFO] Roblox 日誌：%LOCALAPPDATA%\\Roblox\\logs");
        } else {
            appendLog(L"[WARNING] 無法建立日誌檔。");
        }
        appendLog(wide(multiInstanceGuard_.statusText()));
        if (!multiInstanceGuard_.active()) {
            SetTimer(hwnd_, TIMER_GUARD_RETRY, 2000, nullptr);
            MessageBoxW(
                hwnd_,
                L"已有另一個程式視窗正在執行。\n\n請先關閉另一個視窗，"
                L"再啟動本程式。",
                L"程式已在執行", MB_ICONWARNING);
        }
    }

    RegisteredHotkey reserveHotkey(HotkeyBinding binding, int reserved = 0) {
        if (startHotkey_.id && startHotkey_.binding == binding) return startHotkey_;
        if (stopHotkey_.id && stopHotkey_.binding == binding) return stopHotkey_;
        // Two IDs for the current pair and two for a proposed pair.
        for (int id = 1; id <= 4; ++id) {
            if (id == startHotkey_.id || id == stopHotkey_.id || id == reserved) continue;
            if (RegisterHotKey(hwnd_, id, binding.modifiers | MOD_NOREPEAT,
                               binding.key)) {
                return {id, binding};
            }
            break;
        }
        return {};
    }

    static std::wstring hotkeyUnavailable(HotkeyBinding binding) {
        return L"無法使用 " + hotkeyLabel(binding) +
               L"。這個快捷鍵可能已被 Windows 或其他程式使用。";
    }

    void updateHotkeyDisplay() {
        setGuardStopHotkey(stopHotkey_.binding);
        if (currentPage_ == Page::Dashboard) {
            SetWindowTextW(pageSubtitle_, dashboardSubtitle().c_str());
            InvalidateRect(pageSubtitle_, nullptr, TRUE);
        }
    }

    void registerHotkeys() {
        stopHotkey_ = reserveHotkey(config_.hotkeys.stop);
        startHotkey_ = reserveHotkey(config_.hotkeys.start);
        if (!stopHotkey_.id) appendLog(hotkeyUnavailable(config_.hotkeys.stop));
        if (!startHotkey_.id) appendLog(hotkeyUnavailable(config_.hotkeys.start));
        updateHotkeyDisplay();
    }

    std::wstring replaceHotkeys(const HotkeySettings& desired) {
        if (!hotkeys::validSettings(desired)) {
            return L"請為開始偵測與停止全部選擇不同且有效的快捷鍵。";
        }
        // Keep the existing registrations until both replacements succeed.
        // A swap can reuse the existing IDs without a registration gap.
        const auto nextStop = reserveHotkey(desired.stop);
        if (!nextStop.id) return hotkeyUnavailable(desired.stop);
        const auto nextStart = reserveHotkey(desired.start, nextStop.id);
        if (!nextStart.id) {
            if (nextStop.id != startHotkey_.id && nextStop.id != stopHotkey_.id) {
                UnregisterHotKey(hwnd_, nextStop.id);
            }
            return hotkeyUnavailable(desired.start);
        }
        for (int old : {startHotkey_.id, stopHotkey_.id}) {
            if (old && old != nextStart.id && old != nextStop.id) {
                UnregisterHotKey(hwnd_, old);
            }
        }
        startHotkey_ = nextStart;
        stopHotkey_ = nextStop;
        updateHotkeyDisplay();
        return {};
    }

    void unregisterHotkeys() {
        for (int id : {startHotkey_.id, stopHotkey_.id}) {
            if (id) UnregisterHotKey(hwnd_, id);
        }
        startHotkey_ = {};
        stopHotkey_ = {};
        setGuardStopHotkey({});
    }

    void editHotkeys() {
        bool saveFailed = false;
        editingHotkeys_ = true;
        showHotkeyDialog(instance_, hwnd_, config_.hotkeys,
            [this, &saveFailed](const HotkeySettings& desired) {
                const std::wstring error = replaceHotkeys(desired);
                if (!error.empty()) return error;
                config_.hotkeys = desired;
                saveFailed = !config_.save();
                appendLog(L"已套用快捷鍵：" + hotkeyLabel(desired.start) +
                          L" 開始偵測，" + hotkeyLabel(desired.stop) + L" 停止全部。");
                return std::wstring{};
            });
        editingHotkeys_ = false;
        if (saveFailed) {
            MessageBoxW(hwnd_, L"快捷鍵已生效，但無法儲存到本機。",
                        L"快捷鍵", MB_OK | MB_ICONWARNING);
        }
    }

    void loadConfigIntoControls() {
        setControlText(hwnd_, ID_WEBHOOK, wide(config_.webhookUrl));
        ownerProtectionChecked_ = config_.serverOwnershipCheckEnabled;
        autoRejoinChecked_ = config_.autoRejoinPrivateServerEnabled;
        if (!ownerProtectionChecked_ && !autoRejoinChecked_) {
            engine_.resetProtectionState();
        }
        disconnectReconnectChecked_ =
            config_.autoReconnectOnDisconnectEnabled;
        inputLockChecked_ = config_.lockUserInputDuringPlayNavigation;
        const std::vector<std::string> actions = {"F15", "Space"};
        int actionIndex = 0;
        for (size_t i = 0; i < actions.size(); ++i) {
            if (actions[i] == config_.antiAfkAction) {
                actionIndex = static_cast<int>(i);
                break;
            }
        }
        SendMessageW(GetDlgItem(hwnd_, ID_ANTI_AFK_ACTION), CB_SETCURSEL,
                     actionIndex, 0);
        setControlText(hwnd_, ID_ANTI_AFK_STEP,
                       std::to_wstring(std::clamp(config_.antiAfkStepDelaySeconds,
                                                  1, 60)));
        setControlText(
            hwnd_, ID_ANTI_AFK_ROUND,
            std::to_wstring(std::clamp(config_.antiAfkRoundIntervalSeconds,
                                       60, 86400)));
        setControlText(
            hwnd_, ID_MULTI_GUARD_STATUS,
            wide(multiInstanceGuard_.statusText()));
        setControlText(hwnd_, ID_EDEN_INTERVAL,
                       std::to_wstring(std::clamp(config_.edenScanIntervalMs,
                                                  300, 5000)));
        setControlText(hwnd_, ID_EDEN_PING, wide(config_.edenPingUserId));
        // Role ping removed: never surface or keep a Discord role id.
        config_.sinisterPingRoleId.clear();
        setControlText(hwnd_, ID_SINISTER_USER, wide(config_.sinisterPingUserId));
        edenScreenshotChecked_ = config_.edenScreenshotEnabled;
        rareScreenshotChecked_ = config_.rareBiomeScreenshotEnabled;
        config_.autoItemSlots = auto_items::editorSlots(config_.autoItemSlots);
        rebuildItemRows(config_.autoItemSlots);
        publishAutoItemSettings();
        applyItemModeChrome();
        showModeNav(config_.singleAccountMode, false);
        updateToggleLabels();
        updateRobloxMultiInstanceStatus();
    }

    void updateToggleLabels() {
        SetWindowTextW(GetDlgItem(hwnd_, ID_OWNER_CHECK), L"暫停該帳戶");
        SetWindowTextW(GetDlgItem(hwnd_, ID_AUTO_REJOIN),
                       L"重新加入本人私服");
        SetWindowTextW(GetDlgItem(hwnd_, ID_AUTO_RECONNECT_DISCONNECT),
                       L"斷線後重新加入私服，並處理 Start 與每日獎勵");
        SetWindowTextW(GetDlgItem(hwnd_, ID_INPUT_LOCK),
                       L"處理 Start 與每日獎勵時，暫時鎖定鍵盤與滑鼠");
        SetWindowTextW(GetDlgItem(hwnd_, ID_SINISTER_S_TOGGLE),
                       config_.sinisterSDetectionEnabled ? L"Sinister S. 偵測：開"
                                                         : L"Sinister S. 偵測：關");
        SetWindowTextW(GetDlgItem(hwnd_, ID_SINISTER_P_TOGGLE),
                       config_.sinisterPDetectionEnabled ? L"Sinister P. 偵測：開"
                                                         : L"Sinister P. 偵測：關");
        SetWindowTextW(GetDlgItem(hwnd_, ID_EDEN_SCREENSHOT), L"Eden 截圖通知");
        SetWindowTextW(GetDlgItem(hwnd_, ID_RARE_SCREENSHOT),
                       L"稀有天氣截圖通知");
    }

    void updateCookieStatus() {
        setControlText(
            hwnd_, ID_COOKIE_STATUS,
            config_.hasRobloxCookie()
                ? L"●  Roblox 登入資訊已安全儲存"
                : L"○  尚未儲存共用登入資料；請確認各帳戶已有有效的登入資料。");
    }

    void retryMultiInstanceGuard() {
        if (multiInstanceGuard_.active()) {
            KillTimer(hwnd_, TIMER_GUARD_RETRY);
            return;
        }
        if (!multiInstanceGuard_.enable()) return;

        KillTimer(hwnd_, TIMER_GUARD_RETRY);
        setControlText(
            hwnd_, ID_MULTI_GUARD_STATUS,
            wide(multiInstanceGuard_.statusText()));
        appendLog(L"Macro guard 現在已啟用。");
        InvalidateRect(hwnd_, nullptr, FALSE);
    }

    void updateRobloxMultiInstanceStatus() {
        if (currentPage_ != Page::Accounts) return;
        const bool enabled =
            multiInstanceGuard_.robloxMultiInstanceEnabled();
        setControlText(
            hwnd_, ID_ROBLOX_MULTI_STATUS,
            wide(multiInstanceGuard_.robloxMultiInstanceStatusText()));
        const std::wstring buttonText =
            enabled ? L"停用 Roblox multi-instance"
                    : L"啟用 Roblox 多開";
        HWND button = GetDlgItem(hwnd_, ID_ROBLOX_MULTI);
        if (button) {
            const int length = GetWindowTextLengthW(button);
            std::wstring current(static_cast<size_t>(length) + 1, L'\0');
            GetWindowTextW(button, current.data(), length + 1);
            current.resize(static_cast<size_t>(std::max(0, length)));
            if (current != buttonText) {
                SetWindowTextW(button, buttonText.c_str());
            }
        }
    }

    void toggleRobloxMultiInstance() {
        if (multiInstanceGuard_.robloxMultiInstanceEnabled()) {
            multiInstanceGuard_.disableRobloxMultiInstance();
            KillTimer(hwnd_, TIMER_ROBLOX_MULTI_STATUS);
            appendLog(L"Roblox multi-instance 實驗模式已停用。");
            updateRobloxMultiInstanceStatus();
            return;
        }
        if (!ensureGuardReady()) return;
        if (!multiInstanceGuard_.enableRobloxMultiInstance()) {
            appendLog(L"無法啟用 Roblox 多開： " +
                      wide(multiInstanceGuard_.robloxMultiInstanceStatusText()));
            updateRobloxMultiInstanceStatus();
            return;
        }
        SetTimer(hwnd_, TIMER_ROBLOX_MULTI_STATUS, 1000, nullptr);
        appendLog(
            L"Roblox multi-instance 實驗模式已啟用；請先關閉所有 Roblox，"
            L"取得 Roblox 多開鎖後，即可啟動其他帳戶。");
        updateRobloxMultiInstanceStatus();
    }

    void switchPage(Page page) {
        currentPage_ = page;
        const std::pair<Page, const std::vector<HWND>*> pages[] = {
            {Page::Dashboard, &dashboard_}, {Page::Accounts, &accountsPage_},
            {Page::Webhook, &webhookPage_}, {Page::Security, &securityPage_},
            {Page::AntiAfk, &antiAfkPage_}, {Page::Eden, &edenPage_},
            {Page::Halloween, &halloweenPage_}, {Page::Items, &itemsPage_},
            {Page::Merchant, &merchantPage_}, {Page::Fishing, &fishingPage_},
        };
        // Hide overlapping sibling controls before showing the new page.
        for (const auto& [pageId, controls] : pages) {
            if (pageId != page) showPage(*controls, false);
        }
        for (const auto& [pageId, controls] : pages) {
            if (pageId == page) showPage(*controls, true);
        }

        switch (page) {
            case Page::Dashboard:
                SetWindowTextW(pageTitle_, L"儀表板");
                SetWindowTextW(pageSubtitle_, dashboardSubtitle().c_str());
                break;
            case Page::Accounts:
                SetWindowTextW(pageTitle_, L"帳戶");
                SetWindowTextW(
                    pageSubtitle_,
                    L"登入並儲存私人伺服器連結後，雙擊帳戶即可啟動。");
                refreshAccountList();
                break;
            case Page::Webhook:
                SetWindowTextW(pageTitle_, L"通知");
                SetWindowTextW(pageSubtitle_,
                              L"Discord 通知、稀有天氣截圖與天氣統計");
                updateCounts();
                break;
            case Page::Security:
                SetWindowTextW(pageTitle_, L"防誤報");
                SetWindowTextW(pageSubtitle_,
                              L"每個帳戶獨立驗證與恢復，不影響其他帳戶");
                refreshProtectionControls();
                break;
            case Page::AntiAfk:
                SetWindowTextW(pageTitle_, L"防掛機");
                SetWindowTextW(
                    pageSubtitle_,
                    L"輪流對各個 Roblox 視窗執行防掛機操作。");
                break;
            case Page::Eden:
                SetWindowTextW(pageTitle_, L"Eden 偵測");
                SetWindowTextW(pageSubtitle_,
                              L"使用背景擷取偵測 Eden，可先執行合成測試。");
                if (!eden_.running()) {
                    setEdenStatus(
                        window_capture::backgroundCaptureAvailable()
                            ? L"背景擷取已就緒，可偵測被遮住的 Roblox 視窗。"
                            : L"找不到擷取助手，無法在背景擷取 Roblox 畫面。");
                }
                break;
            case Page::Halloween:
                SetWindowTextW(pageTitle_, L"萬聖節活動");
                SetWindowTextW(pageSubtitle_,
                              L"Graveyard 與 Pumpkin Moon 的 NPC 偵測與通知");
                refreshSinisterHistory();
                break;
            case Page::Items:
                SetWindowTextW(pageTitle_, L"自動道具");
                SetWindowTextW(pageSubtitle_, itemsSubtitle().c_str());
                break;
            case Page::Merchant:
                SetWindowTextW(pageTitle_, L"商人");
                SetWindowTextW(pageSubtitle_, L"此版本未提供");
                break;
            case Page::Fishing:
                SetWindowTextW(pageTitle_, L"釣魚");
                SetWindowTextW(pageSubtitle_, L"此版本未提供");
                break;
        }
        // Owner-draw nav buttons paint themselves. The parent has
        // WS_CLIPCHILDREN, so invalidating the frame leaves every tab that
        // was previously selected looking selected until that button is
        // hovered. Repaint the whole nav set from currentPage_.
        applyItemModeChrome();
        invalidateNavButtons();
        // Hide/show does not erase a label that stays up, and the title is
        // one of those. Paint the content band now so the previous page's
        // title cannot remain over the new one.
        repaintPageSurface();
    }

    void repaintPageSurface() {
        RECT client{};
        GetClientRect(hwnd_, &client);
        RECT content{kSidebarW, 0, client.right, client.bottom};
        // HWND children clip the frame repaint. They need their own background
        // erase to remove pixels from controls that previously occupied this spot.
        UINT flags = RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN;
        if (IsWindowVisible(hwnd_)) flags |= RDW_UPDATENOW;
        RedrawWindow(hwnd_, &content, nullptr, flags);
        auto redrawLabel = [&](HWND label) {
            if (!label) return;
            InvalidateRect(label, nullptr, TRUE);
            if (IsWindowVisible(hwnd_)) UpdateWindow(label);
        };
        redrawLabel(pageTitle_);
        redrawLabel(pageSubtitle_);
    }

    void invalidateNavButtons() {
        const int ids[] = {
            ID_NAV_DASHBOARD, ID_NAV_ACCOUNTS, ID_NAV_ITEMS,
            ID_NAV_MERCHANT,  ID_NAV_FISHING,  ID_NAV_WEBHOOK,
            ID_NAV_ANTI_AFK,  ID_NAV_EDEN,     ID_NAV_HALLOWEEN,
            ID_NAV_SECURITY,  ID_MODE_MULTI,   ID_MODE_SINGLE,
        };
        for (int id : ids) {
            if (HWND button = GetDlgItem(hwnd_, id)) {
                InvalidateRect(button, nullptr, FALSE);
            }
        }
    }

    std::wstring dashboardSubtitle() const {
        std::wstring text = L"即時偵測 Sol's RNG　";
        text += startHotkey_.id ? hotkeyLabel(startHotkey_.binding) + L" 開始偵測"
                                : L"開始快捷鍵未啟用";
        text += L" ／ ";
        text += stopHotkey_.id ? hotkeyLabel(stopHotkey_.binding) + L" 停止全部"
                               : L"停止快捷鍵未啟用";
        if (!window_capture::backgroundCaptureAvailable()) {
            text += L"　·　找不到 Eden 擷取助手";
        }
        return text;
    }

    static void showPage(const std::vector<HWND>& controls, bool show) {
        for (HWND control : controls) {
            ShowWindow(control, show ? SW_SHOW : SW_HIDE);
        }
    }

    void saveWebhookSettings(bool announce = true) {
        config_.webhookUrl = utf8(controlText(hwnd_, ID_WEBHOOK));
        config_.save();
        if (announce) appendLog(L"Webhook 設定已自動儲存。");
    }

    bool saveAntiAfkSettings() {
        const int actionIndex = static_cast<int>(SendMessageW(
            GetDlgItem(hwnd_, ID_ANTI_AFK_ACTION), CB_GETCURSEL, 0, 0));
        const std::vector<std::string> actions = {"F15", "Space"};
        if (actionIndex < 0 ||
            static_cast<size_t>(actionIndex) >= actions.size()) {
            MessageBoxW(hwnd_, L"請選擇 Anti-AFK 動作。", L"設定錯誤",
                        MB_ICONWARNING);
            return false;
        }
        const int step = _wtoi(controlText(hwnd_, ID_ANTI_AFK_STEP).c_str());
        const int round = _wtoi(controlText(hwnd_, ID_ANTI_AFK_ROUND).c_str());
        if (step < 1 || step > 60 || round < 60 || round > 86400) {
            MessageBoxW(hwnd_, L"帳戶間隔必須為 1–60 秒，輪次間隔必須為 60–86400 秒。",
                        L"設定錯誤", MB_ICONWARNING);
            return false;
        }
        config_.antiAfkAction = actions[static_cast<size_t>(actionIndex)];
        config_.antiAfkStepDelaySeconds = step;
        config_.antiAfkRoundIntervalSeconds = round;
        config_.antiAfkIntervalSeconds = round;
        if (!config_.save()) {
            appendAntiAfkLog(L"無法儲存防掛機設定，請重試。");
            return false;
        }
        appendLog(L"Anti-AFK 設定已儲存。");
        return true;
    }

    void startAntiAfk() {
        if (browserLoginPending_) return;
        if (automationStopPending_ || antiAfkStopPending_) return;
        if (antiAfk_.running()) {
            appendAntiAfkLog(L"已在執行中。");
            return;
        }
        if (!saveAntiAfkSettings()) return;
        // Rejoin, Anti-AFK, and Auto Items share one input turn. Anti-AFK
        // outranks Auto Items, so a running inventory session waits out a tap
        // and then continues. Account mode is not part of that turn.
        const bool itemsRunning = autoItems_.running();

        HWND target = hwnd_;
        AntiAfkSettings settings;
        settings.action = config_.antiAfkAction;
        settings.stepDelaySeconds = config_.antiAfkStepDelaySeconds;
        settings.roundIntervalSeconds = config_.antiAfkRoundIntervalSeconds;
        settings.onDebug = [target](const std::string& message) {
            postString(target, WM_APP_ANTI_AFK_LOG, 0, message);
        };
        if (!antiAfk_.start(settings)) {
            appendAntiAfkLog(L"無法啟動防掛機。");
            return;
        }
        if (itemsRunning) {
            appendAntiAfkLog(L"防掛機執行時會暫停道具操作，完成後會自動繼續。");
        }
        config_.antiAfkEnabled = true;
        config_.save();
        appendAntiAfkLog(L"已啟動防掛機");
        refreshAutomationState();
    }

    bool requestAntiAfkStop() {
        if (antiAfkStopPending_) return true;
        if (antiAfk_.running()) {
            antiAfkStopPending_ = true;
            antiAfk_.requestStop();
            return true;
        }
        setControlText(hwnd_, ID_ANTI_AFK_STATUS, L"防掛機已停止。");
        return false;
    }

    void refreshAntiAfkControls() {
        const bool running = antiAfk_.running();
        if (antiAfkStopPending_) {
            antiAfkStopPending_ = running;
            setControlText(hwnd_, ID_ANTI_AFK_STATUS,
                           running ? L"正在停止防掛機。" : L"防掛機已停止。");
        } else if (running) {
            setControlText(hwnd_, ID_ANTI_AFK_STATUS, L"防掛機執行中。");
        }
        EnableWindow(GetDlgItem(hwnd_, ID_ANTI_AFK_START),
                     !running && !automationStopPending_ && !browserLoginPending_);
        EnableWindow(GetDlgItem(hwnd_, ID_ANTI_AFK_STOP),
                     running && !antiAfkStopPending_ && !automationStopPending_);
        for (int id : {ID_ANTI_AFK_ACTION, ID_ANTI_AFK_STEP,
                       ID_ANTI_AFK_ROUND, ID_ANTI_AFK_SAVE}) {
            EnableWindow(GetDlgItem(hwnd_, id), !running && !automationStopPending_);
        }
    }

    void stopAntiAfk() {
        if (antiAfkStopPending_) return;
        const bool stopping = requestAntiAfkStop();
        if (config_.antiAfkEnabled) {
            config_.antiAfkEnabled = false;
            config_.save();
        }
        appendAntiAfkLog(stopping ? L"正在停止防掛機。" : L"目前未執行。");
        refreshAutomationState();
    }

    bool saveEdenSettings() {
        const int interval = _wtoi(controlText(hwnd_, ID_EDEN_INTERVAL).c_str());
        if (interval < 300 || interval > 5000) {
            MessageBoxW(hwnd_, L"掃描間隔必須為 300–5000 毫秒。",
                        L"設定錯誤", MB_ICONWARNING);
            return false;
        }
        config_.edenScanIntervalMs = interval;
        config_.edenPingUserId = utf8(controlText(hwnd_, ID_EDEN_PING));
        config_.save();
        appendEdenLog(L"Eden 設定已儲存。");
        return true;
    }

    void startEden(bool desktopTest = false, bool syntheticTest = false) {
        if (browserLoginPending_) return;
        if (automationStopPending_) return;
        if (eden_.running()) {
            appendEdenLog(L"已在執行中。");
            return;
        }
        if (!saveEdenSettings()) return;
        stopEdenWorkers();
        const WPARAM session = ++edenSession_;
        HWND target = hwnd_;
        EdenDetectorSettings settings;
        settings.scanIntervalMs = config_.edenScanIntervalMs;
        settings.cooldownSeconds = 60;
        const std::string pingUserId = config_.edenPingUserId;
        const std::string webhookUrl = config_.webhookUrl;
        const bool screenshotEnabled = config_.edenScreenshotEnabled;
        const auto debug = [target, session](const std::string& value) {
            postString(target, WM_APP_EDEN_LOG, session, value);
        };
        if (!edenAlerts_.start([debug] {
                debug("[Eden alerts] Notification failed: unexpected exception");
            })) {
            appendEdenLog(L"無法建立 Eden 通知工作");
            return;
        }
        // A dedicated helper connection keeps alert capture/PNG/network work
        // from contending with the detector's capture client.
        auto capture = std::make_shared<window_capture::WgcCaptureClient>();
        auto* alerts = &edenAlerts_;
        const auto detected =
            [alerts, debug, capture, pingUserId, webhookUrl, desktopTest,
             syntheticTest, screenshotEnabled](
                const std::string& value, HWND matchedWindow,
                const std::vector<std::uint8_t>& confirmedPng) {
            const bool liveGame = !desktopTest && !syntheticTest;
            const auto source = !syntheticTest
                                    ? EdenAlertWindow::snapshot(matchedWindow)
                                    : EdenAlertWindow{};
            const auto revision = account_automation::gate().pauseRevision(
                source.processId, source.creationTime());
            if (liveGame && (!source.matches() ||
                !account_automation::gate().allowedSince(
                    source.processId, source.creationTime(), revision))) return;
            debug(value);
            if (webhookUrl.empty()) {
                debug("[Eden alerts] Discord alert skipped: webhook URL is empty");
                return;
            }
            auto grabScreenshot = [&](HWND window, std::uint32_t timeoutMs,
                                      std::vector<std::uint8_t>& png) {
                const EdenAlertWindow source = EdenAlertWindow::snapshot(window);
                window_capture::ProcessCaptureResult result;
                if (!source.matches() ||
                    !capture->capture(source.processId, source.window, result,
                                      timeoutMs) ||
                    result.state != window_capture::CaptureState::Live ||
                    !result.fresh || !recentEdenScreenshot(result.qpc) ||
                    result.window !=
                        reinterpret_cast<std::uint64_t>(source.window) ||
                    !source.matches() ||
                    !window_capture::encodeFramePng(result.frame, png)) {
                    png.clear();
                    return false;
                }
                return true;
            };
            // The confirming frame is already a live capture. A second WGC
            // session often returns Stale, and the synthetic window closes
            // when this callback returns.
            std::vector<std::uint8_t> earlyScreenshot =
                screenshotEnabled ? confirmedPng : std::vector<std::uint8_t>{};
            if (screenshotEnabled && earlyScreenshot.empty() && syntheticTest &&
                !grabScreenshot(matchedWindow, 1500, earlyScreenshot)) {
                debug("[Eden alerts] Screenshot skipped: synthetic window had "
                      "no live frame before it closed");
            }
            const ULONGLONG queuedAt = GetTickCount64();
            const auto accepted = alerts->enqueue(
                [debug, capture, source, revision, liveGame, queuedAt, screenshotEnabled,
                 webhookUrl, pingUserId, desktopTest, syntheticTest,
                 earlyScreenshot = std::move(earlyScreenshot)](
                    const std::atomic<bool>& stopping) {
                    const auto cancelled = [&] {
                        if (!stopping.load() && (!liveGame ||
                            (source.matches() && account_automation::gate().allowedSince(
                                source.processId, source.creationTime(), revision)))) return false;
                        debug("[Eden alerts] In-flight notification cancelled");
                        return true;
                    };
                    if (cancelled()) return;
                    std::vector<std::uint8_t> screenshot = earlyScreenshot;
                    if (screenshotEnabled && screenshot.empty() &&
                        !syntheticTest) {
                        window_capture::ProcessCaptureResult result;
                        if (GetTickCount64() - queuedAt > 2000 ||
                            !source.matches()) {
                            debug("[Eden alerts] Screenshot skipped: source "
                                  "closed/changed or queued frame too old");
                        } else if (!capture->capture(source.processId,
                                                     source.window, result,
                                                     1500) ||
                                   result.state !=
                                       window_capture::CaptureState::Live ||
                                   !result.fresh ||
                                   !recentEdenScreenshot(result.qpc) ||
                                   result.window !=
                                       reinterpret_cast<std::uint64_t>(
                                           source.window) ||
                                   !source.matches()) {
                            debug("[Eden alerts] Screenshot skipped: no timely "
                                  "live background frame from the detected window");
                        } else if (cancelled()) {
                            return;
                        } else if (!window_capture::encodeFramePng(
                                       result.frame, screenshot)) {
                            debug("[Eden alerts] Screenshot PNG encoding failed");
                        } else {
                            debug("[Eden alerts] Background screenshot captured");
                        }
                    } else if (!screenshot.empty()) {
                        debug("[Eden alerts] Background screenshot captured");
                    }
                    if (cancelled()) return;
                    const auto status = eden_alert::sendBounded(
                        webhookUrl, pingUserId,
                        desktopTest ? "the YouTube screen test"
                        : syntheticTest ? "the synthetic Eden test window"
                                        : "a Roblox window",
                        screenshot, stopping, cancelled);
                    debug(status >= 200 && status < 300
                              ? "[Eden alerts] Discord Eden alert sent"
                              : "[Eden alerts] Discord Eden alert failed (HTTP " +
                                    std::to_string(status) + "; delivery budget ended)");
                });
            if (accepted != BoundedAlertQueue::EnqueueResult::Accepted) {
                debug(accepted == BoundedAlertQueue::EnqueueResult::Full
                          ? "[Eden alerts] Queue full (8 pending); newest alert dropped"
                          : "[Eden alerts] Queue stopping; alert dropped");
            }
        };
        const bool started =
            desktopTest
                ? eden_.startDesktopTest(settings, debug, detected)
                : syntheticTest
                      ? eden_.startSyntheticTest(settings, debug, detected)
                      : eden_.start(settings, debug, detected);
        if (!started) {
            stopEdenWorkers();
            appendEdenLog(L"無法建立 Eden 工作");
            return;
        }
        setEdenStatus(
            desktopTest
                ? L"YouTube 螢幕測試執行中。"
                : syntheticTest ? L"合成 Eden 測試執行中。"
                                 : L"Eden 偵測執行中。");
        EnableWindow(GetDlgItem(hwnd_, ID_EDEN_START), FALSE);
        EnableWindow(GetDlgItem(hwnd_, ID_EDEN_STOP), TRUE);
        EnableWindow(GetDlgItem(hwnd_, ID_EDEN_TEST), FALSE);
        EnableWindow(GetDlgItem(hwnd_, ID_EDEN_SYNTHETIC_TEST), FALSE);
        appendEdenLog(desktopTest       ? L"已開始 YouTube 視窗測試"
                      : syntheticTest ? L"已開始合成 Eden 測試"
                                      : L"已開始 Eden 偵測");
        refreshAutomationState();
    }

    void setEdenStatus(const wchar_t* text) {
        if (!text) return;
        setControlText(hwnd_, ID_EDEN_STATUS, text);
    }

    void stopEden() {
        appendEdenLog(L"已停止 Eden 偵測");
        stopEdenWorkers();
        ++edenSession_;
        setEdenStatus(L"Eden 偵測已停止。");
        EnableWindow(GetDlgItem(hwnd_, ID_EDEN_START), TRUE);
        EnableWindow(GetDlgItem(hwnd_, ID_EDEN_STOP), FALSE);
        EnableWindow(GetDlgItem(hwnd_, ID_EDEN_TEST), TRUE);
        EnableWindow(GetDlgItem(hwnd_, ID_EDEN_SYNTHETIC_TEST), TRUE);
    }

    void stopEdenWorkers() {
        const std::size_t dropped = edenAlerts_.requestStop();
        // No producer may outlive the queue or post to a destroyed/reused HWND.
        eden_.stop();
        edenAlerts_.join();
        if (dropped != 0 && IsWindow(hwnd_)) {
            appendEdenLog(L"[Eden alerts] Stopped; discarded " +
                          std::to_wstring(dropped) + L" queued notification(s)");
        }
    }

    void handleCommand(int id, int notification) {
        if (id == ID_WEBHOOK && notification == EN_CHANGE) {
            saveWebhookSettings(false);
            return;
        }
        if (id == ID_EDEN_PING && notification == EN_CHANGE) {
            config_.edenPingUserId = utf8(controlText(hwnd_, ID_EDEN_PING));
            config_.save();
            return;
        }
        if (id == ID_EDEN_INTERVAL && notification == EN_CHANGE) {
            const int interval =
                _wtoi(controlText(hwnd_, ID_EDEN_INTERVAL).c_str());
            if (interval >= 300 && interval <= 5000) {
                config_.edenScanIntervalMs = interval;
                config_.save();
            }
            return;
        }
        if (notification != BN_CLICKED && notification != 0) return;
        if (id == ID_ACCOUNT_LOGIN && browserLoginPending_) {
            if (!closePending_) BrowserLogin::showPending(hwnd_);
            return;
        }
        if ((id == ID_ACCOUNT_LOGIN || id == ID_ACCOUNT_DELETE ||
             id == ID_ACCOUNT_TOGGLE || id == ID_ACCOUNT_SAVE_LINK ||
             id == ID_ACCOUNT_SAVE_WEBHOOK || id == ID_SAVE_COOKIE ||
             id == ID_CLEAR_COOKIE || id == ID_IMPORT_SETTINGS) &&
            !canEditAccountSettings()) {
            appendLog(L"請先完成登入並停止全部作業，再修改帳戶或匯入設定。");
            return;
        }
        if (handleItemRowCommand(id)) return;
        switch (id) {
            case ID_NAV_DASHBOARD:
                switchPage(Page::Dashboard);
                break;
            case ID_HOTKEY_SETTINGS:
                editHotkeys();
                break;
            case ID_NAV_ACCOUNTS:
                switchPage(Page::Accounts);
                break;
            case ID_NAV_WEBHOOK:
                switchPage(Page::Webhook);
                break;
            case ID_NAV_SECURITY:
                switchPage(Page::Security);
                break;
            case ID_NAV_ANTI_AFK:
                switchPage(Page::AntiAfk);
                break;
            case ID_NAV_EDEN:
                switchPage(Page::Eden);
                break;
            case ID_NAV_HALLOWEEN:
                switchPage(Page::Halloween);
                break;
            case ID_SINISTER_S_TOGGLE:
                toggleSinisterDetection(SinisterNpc::S);
                break;
            case ID_SINISTER_P_TOGGLE:
                toggleSinisterDetection(SinisterNpc::P);
                break;
            case ID_SINISTER_SAVE:
                saveSinisterSettings();
                break;
            case ID_SINISTER_CLEAR:
                clearSinisterHistory();
                break;
            case ID_NAV_ITEMS:
                switchPage(Page::Items);
                break;
            case ID_NAV_MERCHANT:
                switchPage(Page::Merchant);
                break;
            case ID_NAV_FISHING:
                switchPage(Page::Fishing);
                break;
            case ID_MODE_MULTI:
                setSingleAccountMode(false);
                break;
            case ID_MODE_SINGLE:
                setSingleAccountMode(true);
                break;
            case ID_ITEM_ADD:
                addItemRow();
                break;
            case ID_ITEM_SAVE:
                saveAutoItems(true);
                break;
            case ID_ITEM_CALIBRATE:
                calibrateInventoryPoints();
                break;
            case ID_START_STOP:
                toggleDetection();
                break;
            case ID_TEST_WEBHOOK:
                testWebhook();
                break;
            case ID_EXPORT_ALL:
                exportSettings(true);
                break;
            case ID_EXPORT_SAFE:
                exportSettings(false);
                break;
            case ID_EXPORT_DIAGNOSTICS:
                exportDiagnostics();
                break;
            case ID_IMPORT_SETTINGS:
                importSettings();
                break;
            case ID_CHECK_UPDATE:
                checkForUpdates();
                break;
            case ID_SAVE_COOKIE:
                saveCookie();
                break;
            case ID_CLEAR_COOKIE:
                config_.clearRobloxCookie();
                config_.save();
                updateCookieStatus();
                appendLog(L"Roblox 登入 cookie 已清除。");
                break;
            case ID_OWNER_CHECK:
            case ID_OWNER_OFF:
                toggleCheck(id);
                break;
            case ID_AUTO_REJOIN:
                toggleCheck(ID_AUTO_REJOIN);
                break;
            case ID_AUTO_RECONNECT_DISCONNECT:
                toggleCheck(ID_AUTO_RECONNECT_DISCONNECT);
                break;
            case ID_INPUT_LOCK:
                toggleCheck(ID_INPUT_LOCK);
                break;
            case ID_ANTI_AFK_START:
                startAntiAfk();
                break;
            case ID_ANTI_AFK_STOP:
                stopAntiAfk();
                break;
            case ID_ANTI_AFK_SAVE:
                saveAntiAfkSettings();
                break;
            case ID_EDEN_START:
                startEden();
                break;
            case ID_EDEN_TEST:
                startEden(true);
                break;
            case ID_EDEN_SYNTHETIC_TEST:
                startEden(false, true);
                break;
            case ID_EDEN_STOP:
                stopEden();
                break;
            case ID_EDEN_SAVE:
                saveEdenSettings();
                break;
            case ID_EDEN_SCREENSHOT:
                toggleCheck(ID_EDEN_SCREENSHOT);
                break;
            case ID_RARE_SCREENSHOT:
                toggleCheck(ID_RARE_SCREENSHOT);
                break;
            case ID_RESET_BIOME_STATS:
                resetAllTimeBiomeStats();
                break;
            case ID_ROBLOX_MULTI:
                toggleRobloxMultiInstance();
                break;
            case ID_ACCOUNT_LOGIN:
                beginBrowserLogin();
                break;
            case ID_ACCOUNT_LAUNCH:
                launchSelectedAccount();
                break;
            case ID_ACCOUNT_LAUNCH_ALL:
                launchAllAccounts();
                break;
            case ID_ACCOUNT_STOP:
                stopLaunchingAccounts();
                break;
            case ID_ACCOUNT_DELETE:
                deleteSelectedAccount();
                break;
            case ID_ACCOUNT_TOGGLE:
                toggleSelectedAccount();
                break;
            case ID_ACCOUNT_SAVE_LINK:
                saveSelectedAccountLink();
                break;
            case ID_ACCOUNT_SAVE_WEBHOOK:
                saveSelectedAccountWebhook();
                break;
            case ID_CLOSE_ROBLOX:
                closeAllRoblox();
                break;
        }
    }

    void toggleCheck(int id) {
        if (isProtectionControl(id)) {
            if (automationRunning() || automationStopPending_ || closePending_) {
                appendLog(L"請先停止全部作業，再修改防誤報設定。");
                return;
            }
            const Config previous = config_;
            if (id == ID_INPUT_LOCK) {
                config_.lockUserInputDuringPlayNavigation = !config_.lockUserInputDuringPlayNavigation;
            } else if (id == ID_AUTO_RECONNECT_DISCONNECT) {
                config_.autoReconnectOnDisconnectEnabled = !config_.autoReconnectOnDisconnectEnabled;
            } else {
                const auto mode = id == ID_OWNER_OFF ? protection::OwnershipMode::Off
                    : id == ID_OWNER_CHECK ? protection::OwnershipMode::PauseAccount
                                          : protection::OwnershipMode::Rejoin;
                protection::applyMode(mode, config_.serverOwnershipCheckEnabled,
                                      config_.autoRejoinPrivateServerEnabled);
            }
            if (!config_.save()) {
                config_ = previous;
                protectionSaveError_ = L"無法儲存防誤報設定，已保留原設定。請重試。";
                appendLog(L"[ERROR] " + protectionSaveError_);
            } else {
                protectionSaveError_.clear();
                if (id == ID_OWNER_OFF) engine_.resetProtectionState();
            }
            ownerProtectionChecked_ = config_.serverOwnershipCheckEnabled;
            autoRejoinChecked_ = config_.autoRejoinPrivateServerEnabled;
            disconnectReconnectChecked_ = config_.autoReconnectOnDisconnectEnabled;
            inputLockChecked_ = config_.lockUserInputDuringPlayNavigation;
            for (int control : {ID_OWNER_OFF, ID_OWNER_CHECK, ID_AUTO_REJOIN,
                                ID_AUTO_RECONNECT_DISCONNECT, ID_INPUT_LOCK}) {
                InvalidateRect(GetDlgItem(hwnd_, control), nullptr, FALSE);
            }
            refreshProtectionControls();
            return;
        }
        if (id == ID_EDEN_SCREENSHOT) {
            edenScreenshotChecked_ = !edenScreenshotChecked_;
            config_.edenScreenshotEnabled = edenScreenshotChecked_;
        } else if (id == ID_RARE_SCREENSHOT) {
            rareScreenshotChecked_ = !rareScreenshotChecked_;
            config_.rareBiomeScreenshotEnabled = rareScreenshotChecked_;
        }
        config_.save();
        updateToggleLabels();
        InvalidateRect(GetDlgItem(hwnd_, id), nullptr, TRUE);
    }

    static bool isOwnershipChoice(int id) {
        return id == ID_OWNER_OFF || id == ID_OWNER_CHECK || id == ID_AUTO_REJOIN;
    }

    static bool isProtectionControl(int id) {
        return isOwnershipChoice(id) || id == ID_INPUT_LOCK ||
               id == ID_AUTO_RECONNECT_DISCONNECT;
    }

    bool controlChecked(int id) const {
        switch (id) {
            case ID_OWNER_OFF: return !ownerProtectionChecked_ && !autoRejoinChecked_;
            case ID_OWNER_CHECK: return ownerProtectionChecked_;
            case ID_AUTO_REJOIN: return autoRejoinChecked_;
            case ID_AUTO_RECONNECT_DISCONNECT: return disconnectReconnectChecked_;
            case ID_INPUT_LOCK: return inputLockChecked_;
            case ID_EDEN_SCREENSHOT: return edenScreenshotChecked_;
            case ID_SINISTER_S_TOGGLE: return config_.sinisterSDetectionEnabled;
            case ID_SINISTER_P_TOGGLE: return config_.sinisterPDetectionEnabled;
            case ID_RARE_SCREENSHOT: return rareScreenshotChecked_;
            default: return false;
        }
    }

    void refreshProtectionControls() {
        const bool busy = automationRunning() || automationStopPending_ || closePending_;
        for (int id : {ID_OWNER_OFF, ID_OWNER_CHECK, ID_AUTO_REJOIN,
                       ID_AUTO_RECONNECT_DISCONNECT, ID_INPUT_LOCK}) {
            EnableWindow(GetDlgItem(hwnd_, id), !busy);
        }
        const auto mode = protection::modeFromFlags(ownerProtectionChecked_, autoRejoinChecked_);
        const wchar_t* info = mode == protection::OwnershipMode::Off
            ? L"不檢查伺服器歸屬，天氣通知會直接送出。"
            : mode == protection::OwnershipMode::PauseAccount
                ? L"只暫停進入錯誤伺服器的帳戶，其他帳戶照常執行。"
                : L"只關閉並重開錯服帳戶的 Roblox，依該帳戶設定的私服連結重新加入。";
        setControlText(hwnd_, ID_PROTECTION_POLICY_INFO, info);
        setControlText(hwnd_, ID_PROTECTION_INPUT_HINT,
            L"完成或取消後會解除鎖定。按 " + hotkeyLabel(config_.hotkeys.stop) + L" 可停止全部作業。");
        setControlText(hwnd_, ID_PROTECTION_STATE,
            !protectionSaveError_.empty() ? protectionSaveError_
            : busy ? L"目前有作業執行中。請先「停止全部」，再修改本頁設定。"
                   : L"設定會自動儲存，於下次開始偵測或啟動帳戶時套用。");
        const auto snapshot = engine_.snapshot();
        if (engine_.isRunning()) {
            setControlText(hwnd_, ID_PROTECTION_LIVE,
                mode == protection::OwnershipMode::Off ? L"執行中：伺服器驗證已關閉。"
                : L"已驗證 " + std::to_wstring(snapshot.verifiedAccounts) +
                  L" 個帳戶　待確認 " + std::to_wstring(snapshot.waitingVerificationAccounts) +
                  L" 個　已暫停 " + std::to_wstring(snapshot.pausedAccounts) + L" 個");
        } else {
            setControlText(hwnd_, ID_PROTECTION_LIVE,
                config_.singleAccountMode
                    ? L"驗證需要登入資料。請切換至多開模式，在「帳戶」新增或重新登入。"
                    : L"驗證需要帳戶登入資料。未登入或資料失效時，請先至「帳戶」重新登入。");
        }
    }

    bool chooseSettingsFile(bool save, std::wstring& path) {
        wchar_t filename[MAX_PATH * 2]{};
        OPENFILENAMEW dialog{};
        dialog.lStructSize = sizeof(dialog);
        dialog.hwndOwner = hwnd_;
        dialog.lpstrFilter =
            L"Overture settings (*.json)\0*.json\0All files (*.*)\0*.*\0\0";
        dialog.lpstrFile = filename;
        dialog.nMaxFile = static_cast<DWORD>(std::size(filename));
        dialog.lpstrDefExt = L"json";
        dialog.Flags = OFN_PATHMUSTEXIST | OFN_HIDEREADONLY;
        if (save) {
            dialog.Flags |= OFN_OVERWRITEPROMPT;
            if (!GetSaveFileNameW(&dialog)) return false;
        } else {
            dialog.Flags |= OFN_FILEMUSTEXIST;
            if (!GetOpenFileNameW(&dialog)) return false;
        }
        path = filename;
        return true;
    }

    void exportSettings(bool includeSecrets) {
        if (includeSecrets &&
            MessageBoxW(
                hwnd_,
                L"匯出全部設定會將 Roblox cookie 以未加密文字寫入檔案。"
                L"請只把檔案傳送到你信任的電腦，匯入後立即刪除檔案。"
                L"\n\n要繼續嗎？",
                L"匯出敏感資料", MB_YESNO | MB_ICONWARNING) != IDYES) {
            return;
        }

        std::wstring path;
        if (!chooseSettingsFile(true, path)) return;

        std::string error;
        if (!settings_transfer::exportFile(
                utf8(path), config_, accountStore_, includeSecrets, error)) {
            MessageBoxW(hwnd_, wide(error).c_str(), L"匯出失敗",
                         MB_OK | MB_ICONERROR);
            return;
        }
        appendLog(includeSecrets ? L"全部設定已匯出（包含帳號 cookie）。"
                                 : L"偏好與帳戶資料已匯出（不包含 cookie）。");
    }

    void exportDiagnostics() {
        std::wstring path;
        if (!chooseSettingsFile(true, path)) return;

        std::vector<std::string> recentLogs(recentLogLines_.begin(),
                                           recentLogLines_.end());
        std::string error;
        if (!diagnostics::exportSafeFile(
                utf8(path), config_, accountStore_, engine_.snapshot(),
                recentLogs, error, discardedRecentLogLines_)) {
            MessageBoxW(hwnd_, wide(error).c_str(), L"診斷匯出失敗",
                        MB_OK | MB_ICONERROR);
            appendLog(L"[ERROR] 安全診斷匯出失敗：" + wide(error));
            return;
        }
        appendLog(L"[SUCCESS] 安全診斷已匯出（不包含 cookie、Webhook URL 或私人伺服器連結）。");
    }

    void checkForUpdates() {
        if (updateCheckRunning_ || updateInstallRunning_) return;

        updateCheckRunning_ = true;
        EnableWindow(GetDlgItem(hwnd_, ID_CHECK_UPDATE), FALSE);
        SetWindowTextW(GetDlgItem(hwnd_, ID_CHECK_UPDATE), L"檢查中…");
        const HWND target = hwnd_;
        std::thread([target]() {
            auto* result = new UpdateCheckUiResult();
            result->result =
                updater::checkForUpdate(result->update, result->error, true);
            if (!PostMessageW(target, WM_APP_UPDATE_CHECK_RESULT, 0,
                              reinterpret_cast<LPARAM>(result))) {
                delete result;
            }
        }).detach();
    }

    void handleUpdateCheckResult(const UpdateCheckUiResult& result) {
        updateCheckRunning_ = false;
        EnableWindow(GetDlgItem(hwnd_, ID_CHECK_UPDATE), TRUE);
        SetWindowTextW(GetDlgItem(hwnd_, ID_CHECK_UPDATE), L"檢查更新");

        if (result.result == updater::CheckResult::Failed) {
            appendLog(L"[ERROR] 更新檢查失敗：" + wide(result.error));
            return;
        }
        if (result.result == updater::CheckResult::UpToDate) {
            appendLog(L"[SUCCESS] 目前沒有可用的更新。");
            return;
        }

        const std::wstring prompt =
            L"發現新版本 " + wide(result.update.versionName) +
            L"（update code " + std::to_wstring(result.update.updateCode) +
            L"）。\n\n現在下載並安裝嗎？";
        if (MessageBoxW(hwnd_, prompt.c_str(), L"發現更新",
                        MB_YESNO | MB_ICONINFORMATION) == IDYES) {
            downloadAndInstall(result.update);
        }
    }

    void downloadAndInstall(const updater::UpdateInfo& update) {
        if (updateInstallRunning_) return;

        updateInstallRunning_ = true;
        EnableWindow(GetDlgItem(hwnd_, ID_CHECK_UPDATE), FALSE);
        SetWindowTextW(GetDlgItem(hwnd_, ID_CHECK_UPDATE), L"下載中…");
        appendLog(L"[INFO] 正在下載並驗證更新檔案…");
        const HWND target = hwnd_;
        std::thread([target, update]() {
            auto* result = new UpdateInstallUiResult();
            std::wstring archivePath;
            if (updater::downloadUpdate(update, archivePath,
                                        result->error) &&
                updater::launchUpdater(archivePath, result->error)) {
                result->success = true;
            } else if (!archivePath.empty()) {
                DeleteFileW(archivePath.c_str());
            }
            if (!PostMessageW(target, WM_APP_UPDATE_INSTALL_RESULT, 0,
                              reinterpret_cast<LPARAM>(result))) {
                delete result;
            }
        }).detach();
    }

    void handleUpdateInstallResult(const UpdateInstallUiResult& result) {
        updateInstallRunning_ = false;
        EnableWindow(GetDlgItem(hwnd_, ID_CHECK_UPDATE), TRUE);
        SetWindowTextW(GetDlgItem(hwnd_, ID_CHECK_UPDATE), L"檢查更新");
        if (!result.success) {
            appendLog(L"[ERROR] 更新安裝準備失敗：" + wide(result.error));
            return;
        }

        appendLog(L"[SUCCESS] 更新驗證完成。程式將關閉並安裝新版本。");
        PostMessageW(hwnd_, WM_CLOSE, 0, 0);
    }

    void importSettings() {
        if (automationRunning() || automationStopPending_) {
            MessageBoxW(hwnd_, L"請先按「停止全部」，等待作業停止後再匯入設定。",
                        L"請先停止 Macro", MB_OK | MB_ICONINFORMATION);
            return;
        }
        std::wstring path;
        if (!chooseSettingsFile(false, path)) return;
        if (MessageBoxW(
                hwnd_,
                L"匯入會取代目前的偏好設定與帳戶清單。"
                L"安全匯出檔不會覆蓋現有 cookie；全部設定匯出檔會重新加密 cookie。"
                L"\n\n要繼續嗎？",
                L"匯入設定", MB_YESNO | MB_ICONWARNING) != IDYES) {
            return;
        }

        // A global hotkey can start work while a file/dialog message loop runs.
        if (automationRunning() || automationStopPending_) {
            MessageBoxW(hwnd_, L"Macro 已開始執行。請先停止全部，再匯入設定。",
                        L"匯入已取消", MB_OK | MB_ICONINFORMATION);
            return;
        }

        const HotkeySettings previousHotkeys = config_.hotkeys;
        std::string error;
        if (!settings_transfer::importFile(
                utf8(path), config_, accountStore_, error)) {
            MessageBoxW(hwnd_, wide(error).c_str(), L"匯入失敗",
                         MB_OK | MB_ICONERROR);
            return;
        }
        if (config_.hotkeys != previousHotkeys) {
            const std::wstring hotkeyError = replaceHotkeys(config_.hotkeys);
            if (!hotkeyError.empty()) {
                config_.hotkeys = previousHotkeys;
                appendLog(hotkeyError + L" 已保留原本的快捷鍵。");
            }
        }
        if (!config_.save() || !accountStore_.save()) {
            MessageBoxW(hwnd_, L"設定已讀取，但儲存到本機失敗。",
                         L"匯入失敗", MB_OK | MB_ICONERROR);
            return;
        }
        loadConfigIntoControls();
        alignAutoItemsWithDetection();
        refreshAccountList();
        updateCounts();
        appendLog(L"設定已匯入並儲存。");
    }

    void testWebhook() {
        if (browserLoginPending_) return;
        if (webhookTestRunning_ || automationStopPending_) return;

        saveWebhookSettings();
        if (config_.webhookUrl.empty()) {
            MessageBoxW(hwnd_, L"請先輸入 Discord Webhook 網址。",
                        L"需要 Webhook", MB_ICONWARNING);
            return;
        }
        appendLog(L"正在傳送 Webhook 測試…");
        EnableWindow(GetDlgItem(hwnd_, ID_TEST_WEBHOOK), FALSE);
        webhookTestRunning_ = true;
        webhookTestCancelled_ = std::make_shared<std::atomic<bool>>(false);
        const UINT_PTR epoch = ++webhookTestEpoch_;

        const HWND target = hwnd_;
        const std::string webhookUrl = config_.webhookUrl;
        const auto cancelled = webhookTestCancelled_;
        try {
            webhookTestWorker_ =
                std::thread([target, webhookUrl, cancelled, epoch]() {
                DiscordWebhook webhook(webhookUrl);
                bool success = false;
                try {
                    if (!cancelled->load()) success = webhook.sendTest();
                } catch (const std::exception&) {
                    success = false;
                }
                if (!cancelled->load()) {
                    PostMessageW(target, WM_APP_WEBHOOK_TEST_RESULT,
                                 success ? TRUE : FALSE, static_cast<LPARAM>(epoch));
                }
            });
        } catch (const std::exception&) {
            webhookTestRunning_ = false;
            EnableWindow(GetDlgItem(hwnd_, ID_TEST_WEBHOOK), TRUE);
            appendLog(L"無法啟動 Webhook 測試。");
        }
        refreshAutomationState();
    }

    void stopWebhookTestWorker() {
        webhookTestCancelled_->store(true);
        if (webhookTestWorker_.joinable()) {
            webhookTestWorker_.detach();
        }
        webhookTestRunning_ = false;
    }

    void saveCookie() {
        const std::string cookie = utf8(controlText(hwnd_, ID_COOKIE));
        if (cookie.empty()) {
            MessageBoxW(hwnd_, L"請先貼上 Roblox cookie。", L"需要 Cookie",
                        MB_ICONWARNING);
            return;
        }
        config_.setRobloxCookie(cookie);
        config_.save();
        setControlText(hwnd_, ID_COOKIE, L"");
        updateCookieStatus();
        appendLog(L"Roblox 登入 cookie 已使用 DPAPI 加密儲存。");
    }

    void startDetectionFromHotkey() {
        if (!engine_.isRunning() && !automationStopPending_) startDetection();
    }

    bool automationRunning() const {
        return engine_.workerIsActive() || autoItems_.running() ||
               launchBatchRunning_->load() || antiAfk_.running() ||
               eden_.running() || calibrating_ ||
               webhookTestRunning_;
    }

    bool canEditAccountSettings() const {
        return !automationRunning() && !automationStopPending_ &&
               !closePending_ && !browserLoginPending_;
    }

    void refreshAccountEditControls() {
        const bool editable = canEditAccountSettings();
        const bool hasAccounts = !accountStore_.accounts().empty();
        EnableWindow(GetDlgItem(hwnd_, ID_ACCOUNT_LOGIN),
                     editable || (browserLoginPending_ && !closePending_));
        for (int id : {ID_IMPORT_SETTINGS, ID_SAVE_COOKIE, ID_CLEAR_COOKIE}) {
            EnableWindow(GetDlgItem(hwnd_, id), editable);
        }
        for (int id : {ID_ACCOUNT_TOGGLE, ID_ACCOUNT_DELETE, ID_ACCOUNT_LINK,
                       ID_ACCOUNT_WEBHOOK, ID_ACCOUNT_SAVE_LINK,
                       ID_ACCOUNT_SAVE_WEBHOOK}) {
            EnableWindow(GetDlgItem(hwnd_, id), editable && hasAccounts);
        }
    }

    void refreshAutomationState() {
        const bool running = automationRunning();
        if (automationStopPending_ && !running) {
            automationStopPending_ = false;
            EnableWindow(GetDlgItem(hwnd_, ID_EDEN_START), TRUE);
            EnableWindow(GetDlgItem(hwnd_, ID_EDEN_TEST), TRUE);
            EnableWindow(GetDlgItem(hwnd_, ID_EDEN_SYNTHETIC_TEST), TRUE);
            EnableWindow(GetDlgItem(hwnd_, ID_TEST_WEBHOOK), TRUE);
            syncLaunchButtons();
            appendLog(L"所有自動化作業已停止。");
        }
        refreshAntiAfkControls();
        refreshProtectionControls();
        refreshAccountEditControls();
        syncLaunchButtons();
        for (int id : {ID_EDEN_START, ID_EDEN_TEST, ID_EDEN_SYNTHETIC_TEST}) {
            EnableWindow(GetDlgItem(hwnd_, id), !eden_.running() &&
                         !automationStopPending_ && !browserLoginPending_);
        }
        if (running != automationButtonActive_) {
            automationButtonActive_ = running;
            beginStartStopMotion(running ? C_GREEN : C_RED,
                                 running ? C_RED : C_GREEN);
        }
        setControlText(hwnd_, ID_START_STOP,
                       automationStopPending_ ? L"正在停止…" :
                       running ? L"停止全部" : L"開始偵測");
        EnableWindow(GetDlgItem(hwnd_, ID_START_STOP), !automationStopPending_ && !browserLoginPending_);
        if (running && !automationTimerActive_) {
            automationTimerActive_ = SetTimer(hwnd_, TIMER_AUTOMATION_STATE,
                                             150, nullptr) != 0;
        } else if (!running && automationTimerActive_) {
            KillTimer(hwnd_, TIMER_AUTOMATION_STATE);
            automationTimerActive_ = false;
        }
    }

    void stopAllAutomation() {
        if (automationStopPending_) return;
        const bool running = automationRunning();
        automationStopPending_ = running;
        engine_.requestStop();
        stopLaunchingAccounts();
        onDetectionStopRequested();

        if (antiAfk_.running() || config_.antiAfkEnabled) {
            requestAntiAfkStop();
        }
        edenAlerts_.requestStop();
        if (eden_.running()) {
            eden_.requestStop();
            ++edenSession_;
            setEdenStatus(L"Eden 偵測已停止。");
            EnableWindow(GetDlgItem(hwnd_, ID_EDEN_STOP), FALSE);
        }
        // Cancel producers before cancelling the queue, so a worker racing
        // with Stop cannot submit a new click after the queue was cleared.
        robloxInputCoordinator().cancelAll();

        if (config_.antiAfkEnabled) {
            config_.antiAfkEnabled = false;
            config_.save();
        }

        calibrationCancelled_ = calibrating_;
        if (webhookTestRunning_) stopWebhookTestWorker();
        refreshAutomationState();
    }

    void toggleDetection() {
        if (automationRunning()) stopAllAutomation();
        else if (!automationStopPending_) startDetection();
    }

    void startDetection() {
        if (browserLoginPending_) return;

        saveWebhookSettings();
        config_.serverOwnershipCheckEnabled = ownerProtectionChecked_;
        config_.autoRejoinPrivateServerEnabled = autoRejoinChecked_;
        config_.autoReconnectOnDisconnectEnabled =
            disconnectReconnectChecked_;
        config_.save();

        if (config_.webhookUrl.empty()) {
            MessageBoxW(hwnd_, L"開始前請先設定 Discord Webhook。",
                        L"需要 Webhook", MB_ICONWARNING);
            switchPage(Page::Webhook);
            return;
        }

        if (autoRejoinChecked_) {
            int missingSetup = 0;
            for (const RobloxAccount& account : accountStore_.accounts()) {
                if (!account.enabled) continue;
                if (account.cookie().empty() ||
                    account.privateServerLink.empty()) {
                    ++missingSetup;
                }
            }
            if (missingSetup > 0 &&
                MessageBoxW(
                    hwnd_,
                    L"自動重新加入已啟用，但部分帳戶尚未登入或未設定私人伺服器連結。\n"
                    L"這些帳戶在斷線或驗證失敗時無法重新加入。仍要開始偵測嗎？",
                    L"帳戶設定不完整", MB_YESNO | MB_ICONWARNING) != IDYES) {
                switchPage(Page::Accounts);
                return;
            }
        }

        DetectionEngine::Callbacks callbacks;
        HWND target = hwnd_;
        callbacks.onLog = [target](const std::string& value) {
            postString(target, WM_APP_LOG, 0, value);
        };
        callbacks.onStatus = [target](const std::string& value) {
            postString(target, WM_APP_STATUS, 0, value);
        };
        callbacks.onBiome = [target](const std::string& value, bool rare) {
            postString(target, WM_APP_BIOME, rare ? 1 : 0, value);
        };
        callbacks.onStopped = [target]() {
            PostMessageW(target, WM_APP_STOPPED, 0, 0);
        };
        callbacks.onClientCount = [target](size_t count) {
            PostMessageW(target, WM_APP_CLIENT_COUNT,
                         static_cast<WPARAM>(count), 0);
        };

        if (engine_.start(config_, callbacks)) {
            sessionStartedMs_ = GetTickCount64();
            SetTimer(hwnd_, TIMER_UPTIME, 1000, nullptr);
            updateResourceMeter();
            setControlText(hwnd_, ID_UPTIME, L"00:00:00");
            appendLog(L"正在啟動偵測…");
            onDetectionStartSuccess();
            refreshAutomationState();
            switchPage(Page::Dashboard);
            return;
        }
        if (engine_.workerIsActive()) {
            appendLog(L"偵測尚未完全停止，請稍候再試。");
        }
    }

    void finishDetectionStopUi() {
        if (engine_.isRunning()) return;
        onDetectionStopRequested();
        KillTimer(hwnd_, TIMER_UPTIME);
        sessionStartedMs_ = 0;
        updateDetectionSnapshot();
        refreshAccountList();
        updateCounts();
        refreshAutomationState();
        InvalidateRect(hwnd_, nullptr, FALSE);
    }

    int selectedAccountIndex() const {
        return ListView_GetNextItem(GetDlgItem(hwnd_, ID_ACCOUNT_LIST), -1,
                                    LVNI_SELECTED);
    }

    RobloxAccount* selectedAccount() {
        const int index = selectedAccountIndex();
        auto& accounts = accountStore_.accounts();
        if (index < 0 || static_cast<size_t>(index) >= accounts.size()) {
            return nullptr;
        }
        return &accounts[static_cast<size_t>(index)];
    }

    static int statusPriority(const std::string& status) {
        if (status == "Paused: wrong server") return 10;
        if (status == "Needs login") return 9;
        if (status == "Verification error") return 8;
        if (status == "Error") return 7;
        if (status == "Rejoining") return 6;
        if (status == "Biome held") return 5;
        if (status == "Verifying server") return 4;
        if (status == "Unconfirmed server" || status == "Waiting for account") return 4;
        if (status == "Verified") return 3;
        if (status == "Monitoring") return 2;
        if (status == "Waiting for join") return 1;
        return 0;
    }

    static std::wstring localizedClientStatus(const std::string& status) {
        if (status == "Superseded session") return L"舊連線，已忽略";
        if (status == "Waiting for account") return L"等待帳戶身分";
        if (status == "Needs login") return L"需要重新登入";
        if (status == "Unconfirmed server") return L"尚未確認伺服器";
        if (status == "Verification error") return L"驗證失敗，稍後重試";
        if (status == "Paused: wrong server") return L"帳戶已暫停，等待本人私服";
        if (status == "Waiting for log") return L"等待 Roblox 日誌";
        if (status == "Waiting for join") return L"等待加入";
        if (status == "Verifying server") return L"正在驗證伺服器";
        if (status == "Verified") return L"已確認";
        if (status == "Biome held") return L"天氣暫緩";
        if (status == "Rejoining") return L"正在重新加入";
        if (status == "Error") return L"錯誤";
        if (status == "Monitoring") return L"監控中";
        if (status == "Disabled") return L"已停用";
        if (status == "Enabled") return L"已啟用";
        return wide(status);
    }

    // Full VIP URLs share the same long prefix, so the list column used to look
    // identical for every account. Show the distinguishing link code instead.
    static std::wstring privateServerListText(const std::string& link) {
        if (link.empty()) return L"⚠ 未設定";
        std::string placeId;
        std::string linkCode;
        if (AccountLauncher::parseDirectPrivateServerLink(link, placeId,
                                                          linkCode) &&
            !linkCode.empty()) {
            if (linkCode.size() <= 14) return wide(linkCode);
            return wide(linkCode.substr(0, 8) + "…" +
                        linkCode.substr(linkCode.size() - 6));
        }
        std::string shareCode;
        if (AccountLauncher::parseSharePrivateServerLink(link, shareCode) &&
            !shareCode.empty()) {
            return wide(shareCode);
        }
        if (link.size() <= 36) return wide(link);
        return wide(link.substr(0, 16) + "…" + link.substr(link.size() - 10));
    }

    static std::wstring accountRuntimeStatus(
        const RobloxAccount& account, const DetectionSnapshot& snapshot,
        bool detectionRunning) {
        if (!detectionRunning) {
            return localizedClientStatus(account.enabled ? "Enabled"
                                                         : "Disabled");
        }

        const DetectionClientSnapshot* best = nullptr;
        SinisterNpc npc = SinisterNpc::None;
        for (const DetectionClientSnapshot& item : snapshot.clients) {
            if (item.client.join.userId != account.userId) continue;
            if (item.automationPaused) return localizedClientStatus("Paused: wrong server");
            if (item.sinisterNpc != SinisterNpc::None) npc = item.sinisterNpc;
            if (!best || statusPriority(item.status) >=
                             statusPriority(best->status)) {
                best = &item;
            }
        }
        if (npc != SinisterNpc::None) return wide(sinisterNpcName(npc));
        return best ? localizedClientStatus(best->status)
                    : localizedClientStatus(account.enabled ? "Waiting for log"
                                                             : "Disabled");
    }

    void refreshAccountList() {
        HWND list = GetDlgItem(hwnd_, ID_ACCOUNT_LIST);
        if (!list) return;
        std::string selectedUserId;
        const int selectedIndex = selectedAccountIndex();
        if (selectedIndex >= 0 &&
            static_cast<size_t>(selectedIndex) < accountStore_.accounts().size()) {
            selectedUserId =
                accountStore_.accounts()[static_cast<size_t>(selectedIndex)].userId;
        }

        const DetectionSnapshot snapshot = engine_.snapshot();
        const bool detectionRunning = engine_.isRunning();
        const auto& accounts = accountStore_.accounts();
        // WM_SETREDRAW(TRUE) can make a hidden control visible. Only suspend
        // drawing when the list already has its own WS_VISIBLE flag.
        const bool listVisible = (GetWindowLongPtrW(list, GWL_STYLE) & WS_VISIBLE) != 0;
        if (listVisible) SendMessageW(list, WM_SETREDRAW, FALSE, 0);

        const int existingRows = ListView_GetItemCount(list);
        if (existingRows != static_cast<int>(accounts.size())) {
            ListView_DeleteAllItems(list);
            for (size_t i = 0; i < accounts.size(); ++i) {
                const RobloxAccount& account = accounts[i];
                std::wstring label = wide(account.label());
                LVITEMW item{};
                item.mask = LVIF_TEXT;
                item.iItem = static_cast<int>(i);
                item.pszText = label.data();
                ListView_InsertItem(list, &item);
            }
        }

        for (size_t i = 0; i < accounts.size(); ++i) {
            const RobloxAccount& account = accounts[i];
            const int row = static_cast<int>(i);
            setListViewItemTextIfChanged(list, row, 0, wide(account.label()));
            setListViewItemTextIfChanged(
                list, row, 1, privateServerListText(account.privateServerLink));
            setListViewItemTextIfChanged(
                list, row, 2,
                accountRuntimeStatus(account, snapshot, detectionRunning));
            if (!selectedUserId.empty() && account.userId == selectedUserId) {
                ListView_SetItemState(
                    list, row, LVIS_SELECTED | LVIS_FOCUSED,
                    LVIS_SELECTED | LVIS_FOCUSED);
            }
        }

        if (listVisible) SendMessageW(list, WM_SETREDRAW, TRUE, 0);
        if (existingRows != static_cast<int>(accounts.size())) {
            RedrawWindow(list, nullptr, nullptr,
                         RDW_ERASE | RDW_FRAME | RDW_INVALIDATE |
                             RDW_ALLCHILDREN);
        }

        const bool hasAccounts = !accounts.empty();
        syncLaunchButtons();
        refreshAccountEditControls();
        ShowWindow(GetDlgItem(hwnd_, ID_ACCOUNT_EMPTY_HINT),
                   (!hasAccounts && currentPage_ == Page::Accounts) ? SW_SHOW
                                                                    : SW_HIDE);
        lastAccountListFingerprint_ =
            accountListFingerprint(snapshot, detectionRunning);
        refreshItemAccountButtons();
    }

    // Timer path: never rebuild the list; only touch status cells that changed.
    void updateAccountListStatuses() {
        HWND list = GetDlgItem(hwnd_, ID_ACCOUNT_LIST);
        if (!list || currentPage_ != Page::Accounts) return;

        const DetectionSnapshot snapshot = engine_.snapshot();
        const bool detectionRunning = engine_.isRunning();
        const std::wstring fingerprint =
            accountListFingerprint(snapshot, detectionRunning);
        if (fingerprint == lastAccountListFingerprint_) return;
        lastAccountListFingerprint_ = fingerprint;

        const auto& accounts = accountStore_.accounts();
        if (ListView_GetItemCount(list) != static_cast<int>(accounts.size())) {
            refreshAccountList();
            return;
        }
        for (size_t i = 0; i < accounts.size(); ++i) {
            setListViewItemTextIfChanged(
                list, static_cast<int>(i), 2,
                accountRuntimeStatus(accounts[i], snapshot, detectionRunning));
        }
    }

    LRESULT handleNotify(NMHDR* header) {
        if (!header) return 0;
        const HWND accountList = GetDlgItem(hwnd_, ID_ACCOUNT_LIST);
        const HWND sessionList = GetDlgItem(hwnd_, ID_SESSION_BIOME_LIST);
        const HWND allTimeList = GetDlgItem(hwnd_, ID_ALLTIME_BIOME_LIST);
        const bool isOurHeader =
            header->hwndFrom == ListView_GetHeader(accountList) ||
            header->hwndFrom == ListView_GetHeader(sessionList) ||
            header->hwndFrom == ListView_GetHeader(allTimeList);
        const bool isOurList = header->hwndFrom == accountList ||
                               header->hwndFrom == sessionList ||
                               header->hwndFrom == allTimeList;
        if (header->code == NM_CUSTOMDRAW && isOurHeader) {
            return drawListHeader(reinterpret_cast<NMCUSTOMDRAW*>(header));
        }
        if (header->code == NM_CUSTOMDRAW && isOurList) {
            const auto* draw = reinterpret_cast<NMCUSTOMDRAW*>(header);
            if (draw->dwDrawStage == CDDS_PREPAINT) {
                // Do not SKIPDEFAULT at PREPAINT: that can swallow
                // WM_DRAWITEM. Ask for per-item notices so stock glyphs
                // can be skipped without blocking owner-draw.
                return CDRF_NOTIFYITEMDRAW;
            }
            if (draw->dwDrawStage == CDDS_ITEMPREPAINT) {
                // SKIPDEFAULT on this stage cancels WM_DRAWITEM, so the
                // owner-draw row never paints and the list looks empty
                // even though the items (and selection) are still there.
                // CDIS_SELECTED at this stage is not per-row: comctl sets it
                // on every item when any row is selected. Selection is read
                // from LVIS_SELECTED inside drawListViewItem.
                DRAWITEMSTRUCT item{};
                item.CtlType = ODT_LISTVIEW;
                item.hwndItem = header->hwndFrom;
                item.hDC = draw->hdc;
                item.itemID = static_cast<UINT>(draw->dwItemSpec);
                item.itemAction = ODA_DRAWENTIRE;
                item.rcItem = draw->rc;
                drawListViewItem(&item);
                return CDRF_SKIPDEFAULT;
            }
            return CDRF_SKIPDEFAULT;
        }
        if (header->idFrom != ID_ACCOUNT_LIST) return 0;
        if (header->code == LVN_ITEMCHANGED) {
            const auto* change = reinterpret_cast<const NMLISTVIEW*>(header);
            // Runtime status/text refreshes also raise LVN_ITEMCHANGED. Only
            // selecting a different row should replace the user's draft edits.
            if (!(change->uChanged & LVIF_STATE) ||
                !(change->uNewState & LVIS_SELECTED) ||
                (change->uOldState & LVIS_SELECTED)) return 0;
            if (RobloxAccount* account = selectedAccount()) {
                setControlText(hwnd_, ID_ACCOUNT_LINK,
                               wide(account->privateServerLink));
                setControlText(hwnd_, ID_ACCOUNT_WEBHOOK,
                               wide(account->webhookUrl()));
            }
        } else if (header->code == NM_DBLCLK) {
            launchSelectedAccount();
        }
        return 0;
    }

    void beginBrowserLogin() {
        if (!canEditAccountSettings()) return;
        browserLoginPending_ = true;
        refreshAutomationState();
        SetWindowTextW(GetDlgItem(hwnd_, ID_ACCOUNT_LOGIN),
                       L"返回登入視窗");
        appendLog(L"請在 Roblox 視窗完成登入。按「返回登入視窗」可再次顯示，關閉該視窗即可取消。");
        HWND target = hwnd_;
        std::thread([target]() {
            auto* result = new BrowserLoginResult(BrowserLogin::capture(300, target));
            if (!PostMessageW(target, WM_APP_LOGIN_RESULT, 0,
                              reinterpret_cast<LPARAM>(result))) {
                delete result;
            }
        }).detach();
    }

    void handleBrowserLoginResult(const BrowserLoginResult& result) {
        browserLoginPending_ = false;
        refreshAutomationState();
        refreshAccountEditControls();
        SetWindowTextW(GetDlgItem(hwnd_, ID_ACCOUNT_LOGIN),
                       L"使用瀏覽器登入");
        if (!result.success) {
            appendLog(L"Roblox 登入失敗：" + wide(result.error));
            MessageBoxW(hwnd_, wide(result.error).c_str(), L"登入失敗",
                        MB_ICONERROR);
            return;
        }

        RobloxAccount account;
        account.userId = result.userId;
        account.username = result.username;
        account.displayName = result.displayName;
        account.enabled = true;
        account.setCookie(result.cookie);
        accountStore_.addOrUpdate(std::move(account));
        accountStore_.save();
        switchPage(Page::Accounts);
        HWND list = GetDlgItem(hwnd_, ID_ACCOUNT_LIST);
        const auto& accounts = accountStore_.accounts();
        for (size_t i = 0; i < accounts.size(); ++i) {
            if (accounts[i].userId != result.userId) continue;
            ListView_SetItemState(list, static_cast<int>(i),
                                  LVIS_SELECTED | LVIS_FOCUSED,
                                  LVIS_SELECTED | LVIS_FOCUSED);
            setControlText(hwnd_, ID_ACCOUNT_LINK,
                           wide(accounts[i].privateServerLink));
            setControlText(hwnd_, ID_ACCOUNT_WEBHOOK,
                           wide(accounts[i].webhookUrl()));
            break;
        }
        appendLog(L"帳戶已儲存：" + wide(result.displayName) + L" (@" +
                  wide(result.username) + L")");
        const RobloxAccount* stored = accountStore_.findByUserId(result.userId);
        if (stored && stored->privateServerLink.empty()) {
            appendLog(L"接著請貼上私人伺服器連結，然後按「儲存連結」。");
        }
    }

    bool ensureGuardReady() {
        if (multiInstanceGuard_.active()) return true;
        MessageBoxW(
            hwnd_,
            L"目前無法取得程式的執行權限。\n\n請先關閉另一個執行中的程式視窗，"
            L"再啟動本程式。",
            L"程式已在執行", MB_ICONWARNING);
        return false;
    }

    // Dialogs stay on the UI thread. The mutex poll does not: Sleep here used
    // to freeze the window, so a click on 停止啟動 was dropped while the
    // button was still disabled. *needsWait tells the worker to poll.
    bool prepareRobloxMultiInstanceForLaunch(bool* needsWait) {
        if (needsWait) *needsWait = false;
        if (multiInstanceGuard_.robloxMultiInstanceHeld()) return true;

        const auto players = AccountLauncher::runningPlayerPids();
        if (!players.empty()) {
            MessageBoxW(
                hwnd_,
                L"Roblox 正在執行，但多開功能尚未取得 "
                L"singletonMutex。\n\n"
                L"啟動其他帳戶前，請先完成多開設定，以免 Roblox 關閉現有視窗。\n\n"
                L"請先：\n"
                L"1. 關閉全部 Roblox\n"
                L"2. 按「啟用 Roblox 多開」\n"
                L"3. 等待狀態顯示已取得多開鎖\n"
                L"4. 再啟動帳戶",
                L"請先啟用多開", MB_ICONWARNING);
            return false;
        }

        if (!multiInstanceGuard_.robloxMultiInstanceEnabled()) {
            if (!multiInstanceGuard_.enableRobloxMultiInstance()) {
                MessageBoxW(
                    hwnd_,
                    wide(multiInstanceGuard_.robloxMultiInstanceStatusText())
                        .c_str(),
                    L"無法啟用多開", MB_ICONWARNING);
                return false;
            }
            updateRobloxMultiInstanceStatus();
            appendLog(L"已自動啟用 Roblox 多開（啟動前取得 "
                      L"多開鎖。");
            SetTimer(hwnd_, TIMER_ROBLOX_MULTI_STATUS, 1000, nullptr);
        }

        if (multiInstanceGuard_.robloxMultiInstanceHeld()) return true;
        if (needsWait) *needsWait = true;
        return true;
    }

    void syncLaunchButtons() {
        const bool busy = launchBatchRunning_->load();
        const bool hasAccounts = !accountStore_.accounts().empty();
        EnableWindow(GetDlgItem(hwnd_, ID_ACCOUNT_LAUNCH),
                     hasAccounts && !busy && !browserLoginPending_ && !automationStopPending_ && !closePending_);
        EnableWindow(GetDlgItem(hwnd_, ID_ACCOUNT_LAUNCH_ALL),
                     hasAccounts && !busy && !browserLoginPending_ && !automationStopPending_ && !closePending_);
        EnableWindow(GetDlgItem(hwnd_, ID_ACCOUNT_STOP), busy);
    }

    bool beginLaunchSession(std::uint32_t* epoch) {
        if (automationStopPending_ || closePending_) return false;
        if (launchBatchRunning_->load()) {
            appendLog(L"已有帳戶正在啟動。如需取消，請按「停止啟動」。");
            return false;
        }
        if (launchWorker_.joinable()) launchWorker_.join();
        // Clear cancel before the session is marked running. A stop click
        // after that exchange must stick; clearing afterwards would drop it.
        launchBatchCancel_->store(false);
        if (launchBatchRunning_->exchange(true)) {
            appendLog(L"已有帳戶正在啟動。如需取消，請按「停止啟動」。");
            return false;
        }
        const std::uint32_t next = launchEpoch_.fetch_add(1) + 1;
        if (epoch) *epoch = next;
        syncLaunchButtons();
        refreshAutomationState();
        return true;
    }

    static void postLaunchStatus(HWND target, std::uint32_t epoch,
                          const std::wstring& text) {
        postString(target, WM_APP_ACCOUNT_LAUNCH_STATUS,
                   static_cast<WPARAM>(epoch), utf8(text));
    }

    static void postResolvedLink(HWND target, std::uint32_t epoch,
                                 const RobloxAccount& account,
                                 const std::string& resolvedLink) {
        json::Value payload;
        payload.set("userId", account.userId);
        payload.set("originalLink", account.privateServerLink);
        payload.set("resolvedLink", resolvedLink);
        postString(target, WM_APP_ACCOUNT_RESOLVED_LINK, epoch, payload.dump());
    }

    bool waitForRobloxMultiInstance(
        const std::shared_ptr<std::atomic<bool>>& cancel) {
        if (multiInstanceGuard_.robloxMultiInstanceHeld()) return true;
        for (int i = 0; i < 40; ++i) {
            if (cancel->load()) return false;
            if (multiInstanceGuard_.robloxMultiInstanceHeld()) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        return multiInstanceGuard_.robloxMultiInstanceHeld() && !cancel->load();
    }

    void launchSelectedAccount() {
        if (browserLoginPending_) return;
        if (automationStopPending_) return;
        if (!ensureGuardReady()) return;
        RobloxAccount* account = selectedAccount();
        if (!account) {
            MessageBoxW(hwnd_, L"請先選取一個帳戶。",
                        L"尚未選取帳戶", MB_ICONINFORMATION);
            return;
        }
        if (account->cookie().empty()) {
            MessageBoxW(hwnd_, L"此帳戶尚未登入，請先按「使用瀏覽器登入」。",
                        L"需要登入", MB_ICONWARNING);
            return;
        }
        if (account->privateServerLink.empty()) {
            MessageBoxW(hwnd_,
                        L"請先設定此帳戶的私人伺服器連結。",
                        L"需要私人伺服器連結", MB_ICONWARNING);
            return;
        }
        bool needsWait = false;
        if (!prepareRobloxMultiInstanceForLaunch(&needsWait)) return;
        std::uint32_t epoch = 0;
        if (!beginLaunchSession(&epoch)) return;

        HWND target = hwnd_;
        const auto cancel = launchBatchCancel_;
        const auto running = launchBatchRunning_;
        const bool lockInput = config_.lockUserInputDuringPlayNavigation;
        RobloxAccount copy = *account;
        launchWorker_ = std::thread([this, target, epoch, needsWait, cancel, running, lockInput,
                     account = std::move(copy)]() {
            auto finish = [&](const std::wstring& text) {
                // Drop the busy flag before the status message. The UI
                // thread can start a newer session before it drains the
                // queue, and that session must not be cleared by this one.
                running->store(false);
                postLaunchStatus(target, epoch, text);
            };
            if (cancel->load()) {
                finish(L"已停止啟動：0/1");
                return;
            }
            if (needsWait && !waitForRobloxMultiInstance(cancel)) {
                finish(cancel->load() ? L"已停止啟動：0/1"
                                      : L"啟動失敗：未能取得 Roblox 多開鎖。"
                                        L"請關閉仍在執行的 Roblox 視窗，再試一次。");
                return;
            }
            postLaunchStatus(target, epoch, L"正在啟動 0/1 …");
            const LaunchResult result = AccountLauncher::launch(
                account, [cancel] { return cancel->load(); }, false, nullptr, false, lockInput);
            if (result.success &&
                !result.resolvedPrivateServerLink.empty() &&
                result.resolvedPrivateServerLink != account.privateServerLink) {
                postResolvedLink(target, epoch, account, result.resolvedPrivateServerLink);
            }
            if (result.cancelled || cancel->load()) {
                postString(target, WM_APP_LOG, 0,
                           utf8(L"已取消啟動 " + wide(account.label())));
                finish(L"已停止啟動：0/1");
                return;
            }
            postString(target, WM_APP_LOG, 0,
                       result.success
                           ? utf8(L"已啟動 " + wide(account.label()))
                           : utf8(L"啟動失敗（" + wide(account.label()) +
                                  L"）：" + wide(result.error)));
            finish(result.success ? L"已成功啟動 1/1"
                                  : L"啟動失敗：" + wide(result.error));
        });
    }

    int sideY(const SideTab& tab, bool single) const {
        return single ? tab.singleY : tab.multiY;
    }

    // Sidebar only. The right wall is the sidebar edge, and a card never
    // crosses into the page beside it.
    int navCardX(int x) const {
        if (x < -kNavW) return -kNavW;
        const int rightWall = kSidebarW - kNavW;
        if (x > rightWall) return rightWall;
        return x;
    }

    void moveNavCard(HWND window, int x, int y) {
        if (!window) return;
        SetWindowPos(window, HWND_TOP, navCardX(x), y, kNavW, kNavCardH,
                     SWP_NOACTIVATE);
    }

    void invalidateSidebarNav() {
        // Security ends at y=568. The mode-swap hop can push a card lower.
        RECT dirty{0, 88, kSidebarW, 640};
        InvalidateRect(hwnd_, &dirty, FALSE);
    }

    void placeSideTabs(bool single) {
        for (const SideTab& tab : kSideTabs) {
            HWND window = GetDlgItem(hwnd_, tab.id);
            if (!window) continue;
            const int y = sideY(tab, single);
            if (y < 0) {
                ShowWindow(window, SW_HIDE);
                SetWindowPos(window, nullptr, kNavX, 160, kNavW, kNavCardH,
                             SWP_NOZORDER | SWP_NOACTIVATE);
                continue;
            }
            SetWindowPos(window, nullptr, kNavX, y, kNavW, kNavCardH,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            ShowWindow(window, SW_SHOW);
        }
        invalidateSidebarNav();
    }

    struct CardSlide {
        int x;
        int hop;
    };

    CardSlide leaveSlide(int t) const {
        const int rightX = kSidebarW - kNavW;
        const int offX = -kNavW;
        CardSlide slide{kNavX, 0};
        if (t < 80) {
            const int u = t * 256 / 80;
            const int eased = 256 - ((256 - u) * (256 - u)) / 256;
            slide.x = kNavX + ((rightX - kNavX) * eased) / 256;
        } else if (t < 128) {
            const int u = (t - 80) * 256 / 48;
            const int eased = 256 - ((256 - u) * (256 - u)) / 256;
            slide.x = rightX;
            slide.hop = (kNavHop * eased) / 256;
        } else {
            int u = (t - 128) * 256 / 128;
            if (u > 256) u = 256;
            const int easedOut = (u * u) / 256;
            const int fall = 256 - ((256 - u) * (256 - u)) / 256;
            slide.x = rightX + ((offX - rightX) * easedOut) / 256;
            slide.hop = kNavHop - (kNavHop * fall) / 256;
        }
        return slide;
    }

    CardSlide enterSlide(int t) const {
        const int offX = -kNavW;
        const int eased = 256 - ((256 - t) * (256 - t)) / 256;
        CardSlide slide{offX + ((kNavX - offX) * eased) / 256, 0};
        if (t < 110) {
            const int u = t * 256 / 110;
            const int rise = 256 - ((256 - u) * (256 - u)) / 256;
            slide.hop = (kNavHop * rise) / 256;
        } else {
            int u = (t - 110) * 256 / 146;
            if (u > 256) u = 256;
            const int fall = 256 - ((256 - u) * (256 - u)) / 256;
            slide.hop = (kNavHop * (256 - fall)) / 256;
        }
        return slide;
    }

    void movingSpan(bool targetSingle, bool entering, int& top,
                    int& bottom) const {
        top = 10000;
        bottom = -1;
        for (const SideTab& tab : kSideTabs) {
            const int fromY = sideY(tab, !targetSingle);
            const int toY = sideY(tab, targetSingle);
            const bool match = entering ? fromY < 0 && toY >= 0
                                        : fromY >= 0 && toY < 0;
            if (!match) continue;
            const int y = entering ? toY : fromY;
            if (y < top) top = y;
            if (y > bottom) bottom = y;
        }
    }

    void showModeNav(bool single, bool animate) {
        if (HWND brand = GetDlgItem(hwnd_, ID_BRAND_MODE)) {
            SetWindowTextW(brand, single ? L"單帳模式" : L"多開模式");
            InvalidateRect(brand, nullptr, TRUE);
            if (IsWindowVisible(hwnd_)) UpdateWindow(brand);
        }
        if (HWND multi = GetDlgItem(hwnd_, ID_MODE_MULTI)) {
            InvalidateRect(multi, nullptr, FALSE);
        }
        if (HWND one = GetDlgItem(hwnd_, ID_MODE_SINGLE)) {
            InvalidateRect(one, nullptr, FALSE);
        }
        if (!animate || !clientAreaAnimationEnabled()) {
            placeSideTabs(single);
            navSwap_ = NavSwap::None;
            return;
        }
        const bool fromSingle = !single;
        for (const SideTab& tab : kSideTabs) {
            HWND window = GetDlgItem(hwnd_, tab.id);
            if (!window) continue;
            const int fromY = sideY(tab, fromSingle);
            const int toY = sideY(tab, single);
            if (fromY >= 0 && toY < 0) {
                SetWindowPos(window, nullptr, kNavX, fromY, kNavW, kNavCardH,
                             SWP_NOZORDER | SWP_NOACTIVATE);
                ShowWindow(window, SW_SHOW);
            } else if (fromY < 0 && toY >= 0) {
                moveNavCard(window, -kNavW, toY);
                ShowWindow(window, SW_HIDE);
            }
        }
        navSwapToSingle_ = single;
        navSwap_ = NavSwap::Leave;
        navSwapStart_ = GetTickCount64();
        ensureUiMotionTimer();
    }

    void setSingleAccountMode(bool single) {
        if (navSwap_ != NavSwap::None) return;
        if (config_.singleAccountMode == single) return;
        if (!single && calibrating_) calibrationCancelled_ = true;
        if (single && currentPage_ == Page::Accounts) {
            switchPage(Page::Dashboard);
        }
        if (!single && currentPage_ == Page::Fishing) {
            switchPage(Page::Dashboard);
        }
        if (single && antiAfk_.running()) {
            stopAntiAfk();
            appendLog(L"切換至單帳模式時會停止防掛機。");
        }
        // Switching multi <-> single does not stop auto items. The predicate
        // is false for both directions; Anti-AFK remains the keyboard conflict.
        if (autoItems_.running() &&
            auto_items::stoppedOnAccountModeChange(config_.singleAccountMode,
                                                   single)) {
            stopAutoItems();
        }
        config_.singleAccountMode = single;
        config_.save();
        autoItems_.setSingleAccountMode(single);
        applyItemModeChrome();
        showModeNav(single, true);
    }

    std::wstring itemsSubtitle() const {
        if (config_.singleAccountMode) {
            return L"單帳模式只使用一個 Roblox 視窗。若有多個視窗，請切換到要使用的視窗。";
        }
        return L"依帳戶與天氣條件自動使用道具。未選擇天氣時，適用於所有天氣。";
    }

    std::vector<std::string> orderedAccountUserIds() const {
        std::vector<std::string> ids;
        for (const RobloxAccount& account : accountStore_.accounts()) {
            if (auto_items::isAccountUserId(account.userId)) {
                ids.push_back(account.userId);
            }
        }
        return ids;
    }

    struct ItemEditorRow {
        HWND on = nullptr;
        HWND name = nullptr;
        HWND quantity = nullptr;
        HWND seconds = nullptr;
        HWND biome = nullptr;
        HWND accounts = nullptr;
        HWND remove = nullptr;
        bool enabled = false;
        std::uint64_t runtimeId = 0;
        std::vector<std::string> biomes;
        std::vector<std::string> accountUserIds;
    };

    bool itemRowIdFits(size_t row) const {
        return row <=
               static_cast<size_t>((0xFFFF - kItemRowIdBase) / kItemRowIdStride);
    }

    int itemRowMaxScroll() const {
        const int extra =
            static_cast<int>(itemRows_.size()) - kItemRowsVisible;
        return extra > 0 ? extra : 0;
    }

    bool itemRowFromId(int id, int& row, ItemRowField& field) const {
        if (id < kItemRowIdBase) return false;
        const int offset = id - kItemRowIdBase;
        const int index = offset / kItemRowIdStride;
        const int which = offset % kItemRowIdStride;
        if (which < kItemFieldOn || which > kItemFieldRemove) return false;
        if (index < 0 || static_cast<size_t>(index) >= itemRows_.size()) {
            return false;
        }
        row = index;
        field = static_cast<ItemRowField>(which);
        return true;
    }

    void moveItemControl(HWND control, int x, int y, int width, int height,
                         bool show) {
        if (!control) return;
        if (!show && GetFocus() == control) SetFocus(hwnd_);
        LONG_PTR style = GetWindowLongPtrW(control, GWL_STYLE);
        if (show) style |= WS_TABSTOP;
        else style &= ~static_cast<LONG_PTR>(WS_TABSTOP);
        SetWindowLongPtrW(control, GWL_STYLE, style);
        SetWindowPos(control, nullptr, x, y, width, height,
                     SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOCOPYBITS |
                         SWP_FRAMECHANGED);
        ShowWindow(control, show ? SW_SHOW : SW_HIDE);
    }

    void layoutItemRows() {
        const bool onItems = currentPage_ == Page::Items;
        const bool showAccounts = onItems && !config_.singleAccountMode;
        if (itemRowScroll_ > itemRowMaxScroll()) {
            itemRowScroll_ = itemRowMaxScroll();
        }
        if (itemRowScroll_ < 0) itemRowScroll_ = 0;
        for (size_t index = 0; index < itemRows_.size(); ++index) {
            ItemEditorRow& row = itemRows_[index];
            const bool inView =
                onItems && static_cast<int>(index) >= itemRowScroll_ &&
                static_cast<int>(index) < itemRowScroll_ + kItemRowsVisible;
            const int y =
                inView ? kItemRowTop + (static_cast<int>(index) - itemRowScroll_) *
                                         kItemRowStride
                       : kItemRowTop;
            moveItemControl(row.on, kItemOnX, y, kItemOnW, kItemButtonH, inView);
            moveItemControl(row.name, kItemNameX, y, kItemNameW, kItemEditH,
                            inView);
            moveItemControl(row.quantity, kItemQtyX, y, kItemQtyW, kItemEditH,
                            inView);
            moveItemControl(row.seconds, kItemSecX, y, kItemSecW, kItemEditH,
                            inView);
            moveItemControl(row.biome, kItemBiomeX, y, kItemBiomeW, kItemButtonH,
                            inView);
            moveItemControl(row.accounts, kItemAccountsX, y, kItemAccountsW,
                            kItemButtonH, inView && showAccounts);
            const int removeX = showAccounts ? kItemRemoveX : kItemAccountsX;
            moveItemControl(row.remove, removeX, y, kItemRemoveW, kItemButtonH,
                            inView);
        }
        if (HWND header = GetDlgItem(hwnd_, ID_ITEM_REMOVE_LABEL)) {
            const int removeX = showAccounts ? kItemRemoveX : kItemAccountsX;
            SetWindowPos(header, nullptr, removeX, 180, kItemRemoveW, 16,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            ShowWindow(header, onItems ? SW_SHOW : SW_HIDE);
        }
        if (itemRowsScroll_) {
            const bool needScroll = onItems && itemRowMaxScroll() > 0;
            ShowWindow(itemRowsScroll_, needScroll ? SW_SHOW : SW_HIDE);
            SCROLLINFO info{};
            info.cbSize = sizeof(info);
            info.fMask = SIF_RANGE | SIF_PAGE | SIF_POS;
            info.nMin = 0;
            info.nMax = std::max(0, static_cast<int>(itemRows_.size()) - 1);
            info.nPage = static_cast<UINT>(kItemRowsVisible);
            info.nPos = itemRowScroll_;
            SetScrollInfo(itemRowsScroll_, SB_CTL, &info, TRUE);
        }
        if (onItems && hwnd_) {
            RECT headers{kItemAccountsX - 4, 176, kItemRemoveX + kItemRemoveW + 4,
                         200};
            RECT band{kContentL - 4, kItemRowTop - 4, kContentR,
                      kItemRowTop + kItemRowsVisible * kItemRowStride + 4};
            InvalidateRect(hwnd_, &headers, FALSE);
            InvalidateRect(hwnd_, &band, FALSE);
        }
    }

    bool scrollItemRowsByWheel(int delta) {
        if (currentPage_ != Page::Items || itemRowMaxScroll() <= 0 ||
            delta == 0) {
            return false;
        }
        POINT cursor{};
        if (!GetCursorPos(&cursor) || !ScreenToClient(hwnd_, &cursor)) {
            return false;
        }
        RECT band{kContentL, kItemRowTop, kItemScrollX + kItemScrollW,
                  kItemRowTop + kItemRowsVisible * kItemRowStride};
        if (!PtInRect(&band, cursor)) return false;
        int steps = delta / WHEEL_DELTA;
        if (steps == 0) steps = delta > 0 ? 1 : -1;
        const int pos =
            std::clamp(itemRowScroll_ - steps, 0, itemRowMaxScroll());
        if (pos != itemRowScroll_) {
            itemRowScroll_ = pos;
            layoutItemRows();
        }
        return true;
    }

    void scrollItemRowsByCode(int code) {
        int pos = itemRowScroll_;
        const int maxPos = itemRowMaxScroll();
        switch (code) {
            case SB_LINEUP:
                pos -= 1;
                break;
            case SB_LINEDOWN:
                pos += 1;
                break;
            case SB_PAGEUP:
                pos -= kItemRowsVisible;
                break;
            case SB_PAGEDOWN:
                pos += kItemRowsVisible;
                break;
            case SB_THUMBPOSITION:
            case SB_THUMBTRACK: {
                SCROLLINFO info{};
                info.cbSize = sizeof(info);
                info.fMask = SIF_TRACKPOS;
                GetScrollInfo(itemRowsScroll_, SB_CTL, &info);
                pos = info.nTrackPos;
                break;
            }
            case SB_TOP:
                pos = 0;
                break;
            case SB_BOTTOM:
                pos = maxPos;
                break;
            default:
                return;
        }
        pos = std::clamp(pos, 0, maxPos);
        if (pos == itemRowScroll_) return;
        itemRowScroll_ = pos;
        layoutItemRows();
    }

    void destroyItemRowWindows(ItemEditorRow& row) {
        HWND controls[] = {row.on,       row.name,     row.quantity, row.seconds,
                           row.biome,    row.accounts, row.remove};
        for (HWND control : controls) {
            if (control) DestroyWindow(control);
        }
        row.on = nullptr;
        row.name = nullptr;
        row.quantity = nullptr;
        row.seconds = nullptr;
        row.biome = nullptr;
        row.accounts = nullptr;
        row.remove = nullptr;
    }

    void setItemRowIds(ItemEditorRow& row, int index) {
        auto setId = [](HWND control, int id) {
            if (control) {
                SetWindowLongPtrW(control, GWLP_ID, static_cast<LONG_PTR>(id));
            }
        };
        setId(row.on, itemRowControlId(index, kItemFieldOn));
        setId(row.name, itemRowControlId(index, kItemFieldName));
        setId(row.quantity, itemRowControlId(index, kItemFieldQty));
        setId(row.seconds, itemRowControlId(index, kItemFieldSec));
        setId(row.biome, itemRowControlId(index, kItemFieldBiome));
        setId(row.accounts, itemRowControlId(index, kItemFieldAccounts));
        setId(row.remove, itemRowControlId(index, kItemFieldRemove));
    }

    void clearItemRows() {
        for (ItemEditorRow& row : itemRows_) destroyItemRowWindows(row);
        itemRows_.clear();
        itemRowScroll_ = 0;
    }

    void appendItemRow(const AutoItemSlot& source) {
        const int index = static_cast<int>(itemRows_.size());
        itemRows_.push_back(ItemEditorRow{});
        ItemEditorRow& row = itemRows_.back();
        row.enabled = source.enabled;
        row.runtimeId = nextItemRuntimeId_++;
        row.biomes = source.biomes;
        auto_items::normalizeBiomeNames(row.biomes);
        row.accountUserIds = source.accountUserIds;
        auto_items::normalizeAccountUserIds(row.accountUserIds);
        const int y = kItemRowTop;
        row.on = makeButton(itemRowControlId(index, kItemFieldOn),
                            row.enabled ? L"已啟用" : L"已停用", kItemOnX, y,
                            kItemOnW, kItemButtonH);
        row.name = makeEdit(itemRowControlId(index, kItemFieldName), kItemNameX,
                            y, kItemNameW, kItemEditH);
        row.quantity =
            makeEdit(itemRowControlId(index, kItemFieldQty), kItemQtyX, y,
                     kItemQtyW, kItemEditH, ES_NUMBER);
        row.seconds =
            makeEdit(itemRowControlId(index, kItemFieldSec), kItemSecX, y,
                     kItemSecW, kItemEditH, ES_NUMBER);
        row.biome = makeButton(itemRowControlId(index, kItemFieldBiome), L"任何",
                               kItemBiomeX, y, kItemBiomeW, kItemButtonH);
        row.accounts =
            makeButton(itemRowControlId(index, kItemFieldAccounts), L"全部",
                       kItemAccountsX, y, kItemAccountsW, kItemButtonH);
        row.remove =
            makeButton(itemRowControlId(index, kItemFieldRemove), L"刪除",
                       kItemRemoveX, y, kItemRemoveW, kItemButtonH);
        setControlText(hwnd_, itemRowControlId(index, kItemFieldName),
                       wide(source.itemName));
        setControlText(hwnd_, itemRowControlId(index, kItemFieldQty),
                       std::to_wstring(auto_items::normalizeQuantity(
                           source.quantity)));
        setControlText(hwnd_, itemRowControlId(index, kItemFieldSec),
                       std::to_wstring(auto_items::normalizeInterval(
                           source.intervalSeconds)));
        setCueBanner(itemRowControlId(index, kItemFieldName),
                     L"例如 Strange Controller");
        setCueBanner(itemRowControlId(index, kItemFieldQty), L"1");
        setCueBanner(itemRowControlId(index, kItemFieldSec), L"秒");
        hookItemRowWheel(row.name);
        hookItemRowWheel(row.quantity);
        hookItemRowWheel(row.seconds);
        // Stay hidden until layoutItemRows places the visible window.
        ShowWindow(row.on, SW_HIDE);
        ShowWindow(row.name, SW_HIDE);
        ShowWindow(row.quantity, SW_HIDE);
        ShowWindow(row.seconds, SW_HIDE);
        ShowWindow(row.biome, SW_HIDE);
        ShowWindow(row.accounts, SW_HIDE);
        ShowWindow(row.remove, SW_HIDE);
    }

    void rebuildItemRows(std::vector<AutoItemSlot>& slots) {
        clearItemRows();
        for (AutoItemSlot& slot : slots) {
            if (!itemRowIdFits(itemRows_.size())) break;
            appendItemRow(slot);
            slot.runtimeId = itemRows_.back().runtimeId;
        }
        itemRowScroll_ = 0;
        refreshItemBiomeButtons();
        refreshItemAccountButtons();
        layoutItemRows();
    }

    void addItemRow() {
        if (calibrating_) return;
        if (!itemRowIdFits(itemRows_.size())) {
            setControlText(hwnd_, ID_ITEM_STATUS, L"已達道具數量上限。");
            return;
        }
        AutoItemSlot blank;
        blank.quantity = 1;
        blank.intervalSeconds = 60;
        appendItemRow(blank);
        itemRowScroll_ = itemRowMaxScroll();
        refreshItemBiomeButtons();
        refreshItemAccountButtons();
        layoutItemRows();
        if (!itemRows_.empty() && itemRows_.back().name) {
            SetFocus(itemRows_.back().name);
        }
        setControlText(hwnd_, ID_ITEM_STATUS, L"已新增道具。請儲存變更。");
    }

    void removeItemRow(int index) {
        if (calibrating_ || index < 0 ||
            static_cast<size_t>(index) >= itemRows_.size()) {
            return;
        }
        destroyItemRowWindows(itemRows_[static_cast<size_t>(index)]);
        itemRows_.erase(itemRows_.begin() + index);
        for (size_t i = static_cast<size_t>(index); i < itemRows_.size(); ++i) {
            setItemRowIds(itemRows_[i], static_cast<int>(i));
        }
        if (itemRowScroll_ > itemRowMaxScroll()) {
            itemRowScroll_ = itemRowMaxScroll();
        }
        layoutItemRows();
        setControlText(hwnd_, ID_ITEM_STATUS, L"已移除道具。請儲存變更。");
    }

    bool handleItemRowCommand(int id) {
        int row = -1;
        ItemRowField field = kItemFieldOn;
        if (!itemRowFromId(id, row, field)) return false;
        switch (field) {
            case kItemFieldOn:
                toggleItemSlot(row);
                return true;
            case kItemFieldBiome:
                pickItemBiomes(row);
                return true;
            case kItemFieldAccounts:
                pickItemAccounts(row);
                return true;
            case kItemFieldRemove:
                removeItemRow(row);
                return true;
            case kItemFieldName:
            case kItemFieldQty:
            case kItemFieldSec:
                return true;
            default: {
                const ItemRowField unhandled = field;
                (void)unhandled;
                return false;
            }
        }
    }

    void refreshItemBiomeButtons() {
        for (ItemEditorRow& row : itemRows_) {
            if (!row.biome) continue;
            const std::string label =
                auto_items::formatBiomeSelection(row.biomes);
            SetWindowTextW(row.biome, wide(label).c_str());
            InvalidateRect(row.biome, nullptr, FALSE);
        }
    }

    void refreshItemAccountButtons() {
        const std::vector<std::string> ordered = orderedAccountUserIds();
        for (ItemEditorRow& row : itemRows_) {
            if (!row.accounts) continue;
            const auto_items::AccountSelectionLabel label =
                auto_items::accountSelectionLabel(row.accountUserIds, ordered);
            SetWindowTextW(
                row.accounts,
                wide(auto_items::formatAccountSelection(label)).c_str());
            InvalidateRect(row.accounts, nullptr, FALSE);
        }
    }

    void refreshInventoryLayoutStatus() {
        HWND status = GetDlgItem(hwnd_, ID_ITEM_LAYOUT);
        if (!status) return;
        SetWindowTextW(status, config_.singleAccountMode
                                  ? kAutoItemsSingleLayoutTip
                                  : kAutoItemsLayoutTip);
    }

    void publishAutoItemSettings() {
        autoItems_.setSlots(config_.autoItemSlots);
        autoItems_.setLayout(config_.inventoryLayout);
        autoItems_.setSingleAccountMode(config_.singleAccountMode);
        const HWND target = hwnd_;
        autoItems_.setStatusSink([target](const std::string& text) {
            postString(target, WM_APP_ITEM_STATUS, 0, text);
        });
    }

    void applyItemModeChrome() {
        const bool onItems = currentPage_ == Page::Items;
        const bool showAccounts = onItems && !config_.singleAccountMode;
        if (HWND control = GetDlgItem(hwnd_, ID_ITEM_ACCOUNT_LABEL)) {
            ShowWindow(control, showAccounts ? SW_SHOW : SW_HIDE);
        }
        if (HWND control = GetDlgItem(hwnd_, ID_ITEM_CALIBRATE)) {
            const bool showCalibration = onItems && config_.singleAccountMode;
            EnableWindow(control, showCalibration && !calibrating_);
            ShowWindow(control, showCalibration ? SW_SHOW : SW_HIDE);
        }
        if (!calibrating_) refreshInventoryLayoutStatus();
        layoutItemRows();
        if (onItems && pageSubtitle_) {
            SetWindowTextW(pageSubtitle_, itemsSubtitle().c_str());
        }
    }

    void setItemActionsEnabled(bool enabled) {
        EnableWindow(GetDlgItem(hwnd_, ID_ITEM_SAVE), enabled);
        EnableWindow(GetDlgItem(hwnd_, ID_ITEM_CALIBRATE),
                     enabled && config_.singleAccountMode &&
                         currentPage_ == Page::Items);
        EnableWindow(GetDlgItem(hwnd_, ID_ITEM_ADD), enabled);
        for (const ItemEditorRow& row : itemRows_) {
            EnableWindow(row.on, enabled);
            EnableWindow(row.biome, enabled);
            EnableWindow(row.accounts, enabled);
            EnableWindow(row.remove, enabled);
        }
    }

    bool chooseMarkedList(const wchar_t* className, const wchar_t* title,
                          const wchar_t* helpText, const wchar_t* allLabel,
                          int allCommandId, int clientW, int clientH,
                          const std::vector<std::wstring>& labels,
                          const std::vector<std::string>& ids,
                          const std::vector<std::string>& selected,
                          std::vector<std::string>& chosen) {
        WNDCLASSW existing{};
        if (!GetClassInfoW(instance_, className, &existing)) {
            WNDCLASSW windowClass{};
            windowClass.lpfnWndProc = multiPickProc;
            windowClass.hInstance = instance_;
            windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
            windowClass.hbrBackground = brushBackground_;
            windowClass.lpszClassName = className;
            if (RegisterClassW(&windowClass) == 0) return false;
        }
        MultiPickState state;
        state.allCommandId = allCommandId;
        state.ids = ids;
        state.background = brushBackground_;
        RECT owner{};
        GetWindowRect(hwnd_, &owner);
        RECT framed{0, 0, clientW, clientH};
        const DWORD pickStyle = WS_POPUP | WS_CAPTION | WS_SYSMENU;
        const DWORD pickEx = WS_EX_DLGMODALFRAME | WS_EX_TOPMOST;
        AdjustWindowRectEx(&framed, pickStyle, FALSE, pickEx);
        const int windowW = framed.right - framed.left;
        const int windowH = framed.bottom - framed.top;
        const int x = static_cast<int>(owner.left) +
                      std::max(0, static_cast<int>(
                                     ((owner.right - owner.left) - windowW) / 2));
        const int y = owner.top + 72;
        HWND dialog = CreateWindowExW(
            pickEx, className, title, pickStyle, x, y, windowW, windowH, hwnd_,
            nullptr, instance_, &state);
        if (!dialog) return false;

        HWND help = CreateWindowExW(
            0, L"STATIC", helpText, WS_CHILD | WS_VISIBLE, 16, 12, clientW - 32,
            22, dialog, nullptr, instance_, nullptr);
        state.allBox = CreateWindowExW(
            0, L"BUTTON", allLabel,
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX, 16, 40, 220,
            24, dialog,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(allCommandId)),
            instance_, nullptr);
        state.list = CreateWindowExW(
            WS_EX_CLIENTEDGE, L"LISTBOX", L"",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | LBS_MULTIPLESEL |
                LBS_HASSTRINGS | LBS_NOTIFY,
            16, 72, clientW - 32, clientH - 148, dialog,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(2100)), instance_,
            nullptr);
        HWND ok = CreateWindowExW(
            0, L"BUTTON", L"確定",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON, clientW - 188,
            clientH - 52, 80, 30, dialog,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDOK)), instance_,
            nullptr);
        HWND cancel = CreateWindowExW(
            0, L"BUTTON", L"取消", WS_CHILD | WS_VISIBLE | WS_TABSTOP,
            clientW - 100, clientH - 52, 80, 30, dialog,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDCANCEL)), instance_,
            nullptr);
        if (!state.allBox || !state.list || !ok || !cancel) {
            DestroyWindow(dialog);
            return false;
        }
        for (HWND child : {help, state.allBox, state.list, ok, cancel}) {
            SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(fontMedium_),
                         TRUE);
            SetWindowTheme(child, L"", L"");
        }
        const bool selectAll = selected.empty();
        Button_SetCheck(state.allBox, selectAll ? BST_CHECKED : BST_UNCHECKED);
        for (const std::wstring& label : labels) {
            SendMessageW(state.list, LB_ADDSTRING, 0,
                         reinterpret_cast<LPARAM>(label.c_str()));
        }
        if (!selectAll) {
            for (int index = 0; index < static_cast<int>(ids.size()); ++index) {
                if (std::find(selected.begin(), selected.end(),
                              ids[static_cast<size_t>(index)]) !=
                    selected.end()) {
                    SendMessageW(state.list, LB_SETSEL, TRUE, index);
                }
            }
        }
        EnableWindow(hwnd_, FALSE);
        ShowWindow(dialog, SW_SHOW);
        UpdateWindow(dialog);
        MSG message{};
        while (!state.done && GetMessageW(&message, nullptr, 0, 0) > 0) {
            if (message.message == WM_KEYDOWN && message.wParam == VK_ESCAPE) {
                finishMultiPick(&state, false);
                break;
            }
            if (!IsDialogMessageW(dialog, &message)) {
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
        }
        if (message.message == WM_QUIT) {
            PostQuitMessage(static_cast<int>(message.wParam));
        }
        EnableWindow(hwnd_, TRUE);
        SetForegroundWindow(hwnd_);
        DestroyWindow(dialog);
        if (!state.accepted) return false;
        chosen = std::move(state.result);
        return true;
    }

    bool chooseAccounts(const std::vector<std::wstring>& labels,
                        const std::vector<std::string>& userIds,
                        const std::vector<std::string>& selected,
                        std::vector<std::string>& chosen) {
        if (!chooseMarkedList(
                L"OvertureAccountPick", L"選擇帳戶",
                L"未選取時會套用到所有帳戶。編號與帳戶清單相同。", L"全部帳戶",
                kAccountPickAll, 420, 460, labels, userIds, selected, chosen)) {
            return false;
        }
        auto_items::normalizeAccountUserIds(chosen);
        return true;
    }

    void pickItemAccounts(int index) {
        if (index < 0 || static_cast<size_t>(index) >= itemRows_.size() ||
            config_.singleAccountMode || calibrating_) {
            return;
        }
        const std::vector<std::string> ordered = orderedAccountUserIds();
        std::vector<std::wstring> labels;
        labels.reserve(ordered.size());
        for (size_t i = 0; i < ordered.size(); ++i) {
            const RobloxAccount* account = accountStore_.findByUserId(ordered[i]);
            std::wstring label = std::to_wstring(i + 1) + L"  ";
            label += account ? wide(account->label()) : wide(ordered[i]);
            labels.push_back(std::move(label));
        }
        std::vector<std::string> chosen;
        if (!chooseAccounts(labels, ordered,
                            itemRows_[static_cast<size_t>(index)].accountUserIds,
                            chosen)) {
            return;
        }
        itemRows_[static_cast<size_t>(index)].accountUserIds = std::move(chosen);
        refreshItemAccountButtons();
        // 確定 commits the row, including the account subset, so a running
        // loop picks it up without a second click on 儲存.
        const bool saved = saveAutoItems(false);
        if (saved && !autoItemsFollowDetection_) {
            setControlText(hwnd_, ID_ITEM_STATUS, L"已儲存此道具的帳戶設定。");
        }
    }

    void pickItemBiomes(int index) {
        if (index < 0 || static_cast<size_t>(index) >= itemRows_.size() ||
            calibrating_) {
            return;
        }
        std::vector<std::string> ids;
        std::vector<std::wstring> labels;
        const auto& profiles = BiomeCatalog::pickerProfiles();
        const std::vector<std::string>& selected =
            itemRows_[static_cast<size_t>(index)].biomes;
        ids.reserve(profiles.size() + selected.size());
        labels.reserve(ids.capacity());
        for (const BiomeProfile& profile : profiles) {
            ids.push_back(profile.name);
            std::wstring label = wide(profile.name);
            if (profile.kind == BiomeKind::Rare) {
                label += L"（稀有）";
            } else if (profile.kind == BiomeKind::Event) {
                label += L"（活動）";
            }
            labels.push_back(std::move(label));
        }
        for (const std::string& saved : selected) {
            bool known = false;
            for (const std::string& id : ids) {
                if (id == saved) {
                    known = true;
                    break;
                }
            }
            if (known) continue;
            ids.push_back(saved);
            labels.push_back(wide(saved));
        }
        std::vector<std::string> chosen;
        // Same dialog as the account picker: the "any" box means an empty
        // selection, and checking a row clears that box. Taller so the wiki
        // list is on screen without hunting for the last event biomes.
        if (!chooseMarkedList(
                L"OvertureBiomePick", L"選擇天氣",
                L"未選取時不限制天氣。", L"任何天氣",
                kBiomePickAll, 420, 560, labels, ids, selected, chosen)) {
            return;
        }
        auto_items::normalizeBiomeNames(chosen);
        itemRows_[static_cast<size_t>(index)].biomes = std::move(chosen);
        refreshItemBiomeButtons();
        const bool saved = saveAutoItems(false);
        if (saved && !autoItemsFollowDetection_) {
            setControlText(hwnd_, ID_ITEM_STATUS, L"已儲存此道具的天氣條件。");
        }
    }

    enum class CalibrationSample { Point, Miss, Quit };

    CalibrationSample sampleInventoryPoint(const wchar_t* label,
                                           InventoryPoint& point) {
        const ULONGLONG start = GetTickCount64();
        while (!calibrationCancelled_ && config_.singleAccountMode &&
               GetTickCount64() - start < 3000) {
            const int secondsLeft = static_cast<int>(
                3 - static_cast<int>((GetTickCount64() - start) / 1000));
            setControlText(
                hwnd_, ID_ITEM_LAYOUT,
                std::wstring(L"記錄「") + label + L"」… " +
                    std::to_wstring(std::max(secondsLeft, 1)) +
                    L" 秒內將游標移到 Roblox 的指定位置。");
            MSG message{};
            while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
                if (message.message == WM_QUIT) {
                    PostQuitMessage(static_cast<int>(message.wParam));
                    return CalibrationSample::Quit;
                }
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
            Sleep(20);
        }
        if (calibrationCancelled_ || !config_.singleAccountMode) {
            return CalibrationSample::Quit;
        }
        POINT cursor{};
        if (!GetCursorPos(&cursor)) return CalibrationSample::Miss;
        const HWND window = robloxWindowAtPoint(cursor);
        if (!window) return CalibrationSample::Miss;
        POINT client = cursor;
        if (!ScreenToClient(window, &client)) return CalibrationSample::Miss;
        RECT rect{};
        if (!GetClientRect(window, &rect)) return CalibrationSample::Miss;
        point = auto_items::normalizeClientPoint(
            client.x, client.y, rect.right - rect.left, rect.bottom - rect.top);
        return point.set ? CalibrationSample::Point : CalibrationSample::Miss;
    }

    void assignInventoryPoint(InventoryLayout& layout,
                              auto_items::InventoryControl control,
                              const InventoryPoint& point) {
        switch (control) {
            case auto_items::InventoryControl::Open:
                layout.open = point;
                break;
            case auto_items::InventoryControl::ItemsTab:
                layout.itemsTab = point;
                break;
            case auto_items::InventoryControl::Search:
                layout.search = point;
                break;
            case auto_items::InventoryControl::FirstSlot:
                layout.firstSlot = point;
                break;
            case auto_items::InventoryControl::Use:
                layout.use = point;
                break;
            case auto_items::InventoryControl::Close:
                layout.close = point;
                break;
        }
    }

    void calibrateInventoryPoints() {
        if (browserLoginPending_) return;
        if (!config_.singleAccountMode || currentPage_ != Page::Items ||
            calibrating_ || automationStopPending_) return;
        calibrating_ = true;
        calibrationCancelled_ = false;
        refreshAutomationState();
        setItemActionsEnabled(false);
        struct Step {
            auto_items::InventoryControl control;
            const wchar_t* title;
            const wchar_t* help;
        };
        const Step steps[] = {
            {auto_items::InventoryControl::Open, L"打開背包",
             L"第 1/6 步：打開背包。\n\n"
             L"請並排顯示此視窗與 Roblox，並先關閉背包。\n"
             L"按下「確定」後，請在 3 秒內將游標移到開啟背包的按鈕。"},
            {auto_items::InventoryControl::ItemsTab, L"物品分頁",
             L"第 2/6 步：物品分頁。\n\n"
             L"請先開啟背包。按下「確定」後，在 3 秒內將游標移到「物品」分頁。"},
            {auto_items::InventoryControl::Search, L"搜尋框",
             L"第 3/6 步：搜尋框。\n\n"
             L"請保持背包開啟。按下「確定」後，在 3 秒內將游標移到搜尋欄。"},
            {auto_items::InventoryControl::FirstSlot, L"第一格",
             L"第 4/6 步：第一格道具。\n\n"
             L"請先搜尋道具，讓搜尋結果顯示在背包中。\n"
             L"按下「確定」後，請在 3 秒內將游標移到第一個道具的中央。"},
            {auto_items::InventoryControl::Use, L"使用",
             L"第 5/6 步：使用。\n\n"
             L"請先選取道具，讓「使用」按鈕顯示。\n"
             L"按下「確定」後，請在 3 秒內將游標移到「使用」按鈕。"},
            {auto_items::InventoryControl::Close, L"關閉背包",
             L"第 6/6 步：關閉背包。\n\n"
             L"按下「確定」後，請在 3 秒內將游標移到關閉背包的按鈕。"},
        };
        InventoryLayout layout = config_.inventoryLayout;
        bool finished = true;
        for (const Step& step : steps) {
            if (calibrationCancelled_ ||
                MessageBoxW(hwnd_, step.help, L"校準背包",
                            MB_OKCANCEL | MB_ICONINFORMATION) != IDOK ||
                calibrationCancelled_) {
                finished = false;
                break;
            }
            bool captured = false;
            while (!captured) {
                InventoryPoint point;
                const CalibrationSample sample =
                    sampleInventoryPoint(step.title, point);
                if (sample == CalibrationSample::Quit) {
                    finished = false;
                    captured = true;
                    break;
                }
                if (sample == CalibrationSample::Point) {
                    assignInventoryPoint(layout, step.control, point);
                    captured = true;
                    break;
                }
                const int retry = MessageBoxW(
                    hwnd_, L"游標不在 Roblox 視窗內。要重新記錄這個位置嗎？",
                    L"校準背包", MB_RETRYCANCEL | MB_ICONWARNING);
                if (retry != IDRETRY) {
                    finished = false;
                    captured = true;
                }
            }
            if (!finished) break;
        }
        if (finished && auto_items::layoutReady(layout)) {
            config_.inventoryLayout = layout;
            const bool saved = config_.save();
            autoItems_.setLayout(config_.inventoryLayout);
            setControlText(
                hwnd_, ID_ITEM_STATUS,
                saved ? L"已儲存單帳模式的背包點擊位置。"
                      : L"本次已套用校準，但無法儲存；重新開啟 Macro 後需再次校準。");
            if (!saved) appendLog(L"[ERROR] 無法儲存背包校準設定。");
        } else if (finished) {
            setControlText(hwnd_, ID_ITEM_STATUS, L"背包校準尚未完成。");
        } else {
            setControlText(hwnd_, ID_ITEM_STATUS,
                           L"已取消校準，原有設定已保留。");
        }
        refreshInventoryLayoutStatus();
        calibrating_ = false;
        setItemActionsEnabled(true);
    }

    void toggleItemSlot(int index) {
        if (index < 0 || static_cast<size_t>(index) >= itemRows_.size()) return;
        const size_t rowIndex = static_cast<size_t>(index);
        ItemEditorRow& row = itemRows_[rowIndex];
        const bool enabling = !row.enabled;
        auto& savedSlots = config_.autoItemSlots;
        // IDs follow the editor's row order, even when new rows are enabled out of order.
        const auto savedSlot = std::find_if(
            savedSlots.begin(), savedSlots.end(),
            [runtimeId = row.runtimeId](const AutoItemSlot& slot) {
                return slot.runtimeId >= runtimeId;
            });
        const bool hasSavedSlot = savedSlot != savedSlots.end() &&
                                  savedSlot->runtimeId == row.runtimeId;
        if (enabling) {
            AutoItemSlot slot = readAutoItemSlot(rowIndex);
            if (slot.itemName.empty()) {
                setControlText(hwnd_, ID_ITEM_STATUS, L"請先輸入道具名稱。");
                return;
            }
            slot.enabled = true;
            if (hasSavedSlot) {
                *savedSlot = std::move(slot);
            } else {
                savedSlots.insert(savedSlot, std::move(slot));
            }
        } else if (hasSavedSlot) {
            savedSlot->enabled = false;
        }
        row.enabled = enabling;
        SetWindowTextW(row.on, row.enabled ? L"已啟用" : L"已停用");
        InvalidateRect(row.on, nullptr, FALSE);

        // Publish the toggled row right away without saving edits to other rows.
        autoItems_.setSlots(savedSlots);
        const bool saved = config_.save();
        alignAutoItemsWithDetection();
        if (!saved) {
            appendLog(L"[ERROR] 無法將道具設定儲存到本機。");
            setControlText(hwnd_, ID_ITEM_STATUS,
                           L"本次執行已套用變更，但無法儲存設定。");
        } else if (!autoItemsStopPending_ &&
                   (!autoItemsFollowDetection_ || !engine_.isRunning() ||
                    (autoItems_.running() &&
                     auto_items::hasEnabledAutoItem(savedSlots)))) {
            setControlText(hwnd_, ID_ITEM_STATUS,
                           enabling ? L"已啟用此道具。" : L"已停用此道具。");
        }
    }

    AutoItemSlot readAutoItemSlot(size_t index) const {
        const ItemEditorRow& row = itemRows_[index];
        const int rowIndex = static_cast<int>(index);
        AutoItemSlot item;
        item.enabled = row.enabled;
        item.runtimeId = row.runtimeId;
        item.itemName = auto_items::normalizeItemName(utf8(controlText(
            hwnd_, itemRowControlId(rowIndex, kItemFieldName))));
        item.quantity = auto_items::normalizeQuantity(_wtoi(
            controlText(hwnd_, itemRowControlId(rowIndex, kItemFieldQty))
                .c_str()));
        item.intervalSeconds = auto_items::normalizeInterval(_wtoi(
            controlText(hwnd_, itemRowControlId(rowIndex, kItemFieldSec))
                .c_str()));
        item.biomes = row.biomes;
        auto_items::normalizeBiomeNames(item.biomes);
        item.accountUserIds = row.accountUserIds;
        auto_items::normalizeAccountUserIds(item.accountUserIds);
        return item;
    }

    bool persistAutoItems() {
        std::vector<AutoItemSlot> slots;
        slots.reserve(itemRows_.size());
        for (size_t index = 0; index < itemRows_.size(); ++index) {
            slots.push_back(readAutoItemSlot(index));
        }
        config_.autoItemSlots = std::move(slots);
        publishAutoItemSettings();
        return config_.save();
    }

    void reportAutoItemsSaveFailure() {
        appendLog(L"[ERROR] 無法將道具設定儲存到本機。");
        setControlText(hwnd_, ID_ITEM_STATUS,
                       L"本次執行已套用變更，但無法儲存設定。請重試「儲存變更」。");
    }

    bool saveAutoItems(bool tellUser) {
        const bool saved = persistAutoItems();
        if (engine_.isRunning() && autoItemsFollowDetection_) {
            const bool wasRunning = autoItems_.running();
            alignAutoItemsWithDetection();
            if (!saved) {
                reportAutoItemsSaveFailure();
            } else if (tellUser && wasRunning == autoItems_.running() &&
                !autoItemsStopPending_) {
                setControlText(hwnd_, ID_ITEM_STATUS, L"已儲存道具設定。");
            }
            return saved;
        }
        if (!saved) {
            reportAutoItemsSaveFailure();
        } else if (tellUser) {
            setControlText(hwnd_, ID_ITEM_STATUS, L"已儲存道具設定。");
        }
        return saved;
    }

    void startAutoItems() {
        if (autoItemsStopPending_) {
            setControlText(hwnd_, ID_ITEM_STATUS, L"正在停止自動使用道具…");
            return;
        }
        if (autoItems_.running()) return;
        if (auto_items::blockedByAccountMode(config_.singleAccountMode)) {
            setControlText(hwnd_, ID_ITEM_STATUS, L"無法啟動自動使用道具。");
            return;
        }
        if (!auto_items::hasEnabledAutoItem(config_.autoItemSlots)) {
            if (autoItemsFollowDetection_ && engine_.isRunning()) {
                setControlText(
                    hwnd_, ID_ITEM_STATUS,
                    L"偵測中，目前沒有已啟用的道具。");
            } else {
                setControlText(hwnd_, ID_ITEM_STATUS,
                               L"請先啟用要自動使用的道具。");
            }
            return;
        }
        if (auto_items::startBlockedByLayout(
                auto_items::layoutReady(config_.inventoryLayout))) {
            setControlText(hwnd_, ID_ITEM_STATUS,
                           L"請先校準背包，再開始偵測。");
            return;
        }
        autoItems_.setSlots(config_.autoItemSlots);
        if (!autoItems_.start()) {
            setControlText(hwnd_, ID_ITEM_STATUS, L"無法啟動自動使用道具。");
            return;
        }
        setControlText(hwnd_, ID_ITEM_STATUS, wide(auto_items::kRunningStatus));
    }

    void stopAutoItems() {
        if (autoItemsStopPending_) return;
        if (!autoItems_.running()) return;
        autoItemsStopPending_ = true;
        autoItemsStopSlowNoted_ = false;
        autoItemsStopStarted_ = GetTickCount64();
        autoItems_.requestStop();
        setControlText(hwnd_, ID_ITEM_STATUS, L"正在停止自動使用道具…");
        SetTimer(hwnd_, TIMER_AUTO_ITEMS_STOP, 50, nullptr);
    }

    void alignAutoItemsWithDetection() {
        if (!autoItemsFollowDetection_ || !engine_.isRunning()) {
            if (autoItems_.running() && !autoItemsStopPending_) stopAutoItems();
            return;
        }
        if (autoItemsStopPending_) {
            setControlText(hwnd_, ID_ITEM_STATUS, L"正在停止自動使用道具…");
            return;
        }
        if (!auto_items::hasEnabledAutoItem(config_.autoItemSlots)) {
            setControlText(hwnd_, ID_ITEM_STATUS,
                           L"偵測中，目前沒有已啟用的道具。");
            return;
        }
        startAutoItems();
    }

    void onDetectionStartSuccess() {
        autoItemsFollowDetection_ = true;
        const bool saved = persistAutoItems();
        alignAutoItemsWithDetection();
        if (!saved) reportAutoItemsSaveFailure();
    }

    void onDetectionStopRequested() {
        autoItemsFollowDetection_ = false;
        if (autoItems_.running() || autoItemsStopPending_) {
            stopAutoItems();
        } else {
            setControlText(hwnd_, ID_ITEM_STATUS, L"尚未自動使用道具。");
        }
    }

    void onAutoItemsStopTick() {
        if (autoItems_.running()) {
            if (!autoItemsStopSlowNoted_ &&
                GetTickCount64() - autoItemsStopStarted_ > 8000) {
                autoItemsStopSlowNoted_ = true;
                setControlText(
                    hwnd_, ID_ITEM_STATUS,
                    L"正在等待道具操作結束。");
            }
            return;
        }
        KillTimer(hwnd_, TIMER_AUTO_ITEMS_STOP);
        autoItems_.reap();
        autoItemsStopPending_ = false;
        if (autoItemsFollowDetection_ && engine_.isRunning()) {
            alignAutoItemsWithDetection();
            return;
        }
        setControlText(hwnd_, ID_ITEM_STATUS, L"已停止自動使用道具。");
    }

    void layoutNavFrame(int t, bool entering) {
        const CardSlide slide = entering ? enterSlide(t) : leaveSlide(t);
        int top = 10000;
        int bottom = -1;
        movingSpan(navSwapToSingle_, entering, top, bottom);
        for (const SideTab& tab : kSideTabs) {
            HWND window = GetDlgItem(hwnd_, tab.id);
            if (!window) continue;
            const int fromY = sideY(tab, !navSwapToSingle_);
            const int toY = sideY(tab, navSwapToSingle_);
            const bool leaves = fromY >= 0 && toY < 0;
            const bool arrives = fromY < 0 && toY >= 0;
            const bool stays = fromY >= 0 && toY >= 0;
            if (!entering && leaves) {
                moveNavCard(window, slide.x, fromY - slide.hop);
            } else if (entering && arrives) {
                moveNavCard(window, slide.x, toY - slide.hop);
            } else if (stays) {
                int y = entering ? toY
                                 : fromY + ((toY - fromY) * t) / 256;
                const int slot = entering ? toY : fromY;
                if (bottom >= 0) {
                    if (slot < top) y -= slide.hop;
                    else if (slot > bottom) y += slide.hop;
                }
                SetWindowPos(window, nullptr, kNavX, y, kNavW, kNavCardH,
                             SWP_NOZORDER | SWP_NOACTIVATE);
            }
        }
        invalidateSidebarNav();
    }

    void openEnteringTabs() {
        for (const SideTab& tab : kSideTabs) {
            HWND window = GetDlgItem(hwnd_, tab.id);
            if (!window) continue;
            const int fromY = sideY(tab, !navSwapToSingle_);
            const int toY = sideY(tab, navSwapToSingle_);
            if (fromY >= 0 && toY < 0) {
                ShowWindow(window, SW_HIDE);
                SetWindowPos(window, nullptr, kNavX, 160, kNavW, kNavCardH,
                             SWP_NOZORDER | SWP_NOACTIVATE);
            } else if (fromY >= 0 && toY >= 0) {
                SetWindowPos(window, nullptr, kNavX, toY, kNavW, kNavCardH,
                             SWP_NOZORDER | SWP_NOACTIVATE);
            } else if (fromY < 0 && toY >= 0) {
                moveNavCard(window, -kNavW, toY);
                ShowWindow(window, SW_SHOW);
            }
        }
    }

    bool tickNavSwap() {
        if (navSwap_ == NavSwap::None) return false;
        if (navSwap_ == NavSwap::Leave) {
            const int t = motionProgress256(navSwapStart_, 520);
            if (t >= 256) {
                openEnteringTabs();
                navSwap_ = NavSwap::Enter;
                navSwapStart_ = GetTickCount64();
                return true;
            }
            layoutNavFrame(t, false);
            return true;
        }
        const int t = motionProgress256(navSwapStart_, 360);
        if (t >= 256) {
            placeSideTabs(navSwapToSingle_);
            navSwap_ = NavSwap::None;
            return false;
        }
        layoutNavFrame(t, true);
        return true;
    }

    void launchAllAccounts() {
        if (browserLoginPending_) return;
        if (automationStopPending_) return;
        if (config_.singleAccountMode) {
            appendLog(L"單帳模式僅能啟動一個帳戶。");
            return;
        }
        if (!ensureGuardReady()) return;
        std::vector<RobloxAccount> accounts;
        for (const RobloxAccount& account : accountStore_.accounts()) {
            if (account.enabled) accounts.push_back(account);
        }
        if (accounts.empty()) {
            MessageBoxW(hwnd_, L"目前沒有已啟用的帳戶。", L"沒有帳戶",
                        MB_ICONINFORMATION);
            return;
        }
        int missingSetup = 0;
        for (const RobloxAccount& account : accounts) {
            if (account.cookie().empty() || account.privateServerLink.empty()) {
                ++missingSetup;
            }
        }
        if (missingSetup > 0 &&
            MessageBoxW(
                hwnd_,
                L"部分帳戶尚未登入或未設定私人伺服器連結。\n"
                L"這些帳戶將無法啟動。仍要繼續嗎？",
                L"帳戶設定不完整", MB_YESNO | MB_ICONWARNING) != IDYES) {
            return;
        }

        bool needsWait = false;
        if (!prepareRobloxMultiInstanceForLaunch(&needsWait)) return;
        std::uint32_t epoch = 0;
        if (!beginLaunchSession(&epoch)) return;

        const auto cancel = launchBatchCancel_;
        const auto running = launchBatchRunning_;
        const bool lockInput = config_.lockUserInputDuringPlayNavigation;
        HWND target = hwnd_;
        launchWorker_ = std::thread([this, target, epoch, needsWait, cancel, running, lockInput,
                     accounts = std::move(accounts)]() {
            constexpr int kMaxLaunchAttempts = 3;
            constexpr size_t kMaxConcurrentLaunches = 2;
            constexpr int kRetryWaitTicks = 15;   // 1.5s between retries
            constexpr int kStaggerTicks = 8;      // 800ms — fewer bot challenges
            const int total = static_cast<int>(accounts.size());
            std::atomic<int> started{0};
            auto finish = [&](const std::wstring& text) {
                running->store(false);
                postLaunchStatus(target, epoch, text);
            };
            if (cancel->load()) {
                finish(L"已停止啟動：0/" + std::to_wstring(total));
                return;
            }
            if (needsWait && !waitForRobloxMultiInstance(cancel)) {
                finish(cancel->load()
                           ? L"已停止啟動：0/" + std::to_wstring(total)
                           : L"啟動失敗：未能取得 Roblox 多開鎖。"
                             L"請關閉仍在執行的 Roblox 視窗，再試一次。");
                return;
            }
            postLaunchStatus(target, epoch,
                             L"正在啟動 0/" + std::to_wstring(total) + L" …");

            struct BatchLaunchOutcome {
                RobloxAccount account;
                LaunchResult result;
            };

            auto launchOne = [this, target, epoch, cancel, &started, total, lockInput](
                                 RobloxAccount account) -> BatchLaunchOutcome {
                LaunchResult result;
                for (int attempt = 1; attempt <= kMaxLaunchAttempts; ++attempt) {
                    if (cancel->load()) {
                        result.cancelled = true;
                        result.error = "Launch cancelled.";
                        break;
                    }
                    if (attempt > 1) {
                        postString(
                            target, WM_APP_LOG, 0,
                            utf8(L"重試啟動 " + wide(account.label()) + L"（第 " +
                                 std::to_wstring(attempt) + L"/" +
                                 std::to_wstring(kMaxLaunchAttempts) + L" 次）…"));
                        for (int i = 0; i < kRetryWaitTicks && !cancel->load();
                             ++i) {
                            std::this_thread::sleep_for(
                                std::chrono::milliseconds(100));
                        }
                    }

                    result = AccountLauncher::launch(
                        account, [cancel] { return cancel->load(); }, true, nullptr, false, lockInput);
                    if (result.clientLeftOpen && !result.success) {
                        postString(target, WM_APP_LOG, 0,
                                   utf8(L"啟動失敗（" + wide(account.label()) +
                                        L"）：" + wide(result.error) +
                                        L"（已保留現有 Roblox 視窗）"));
                        break;
                    }
                    if (!result.canRetry()) break;

                    postString(target, WM_APP_LOG, 0,
                               utf8(L"啟動失敗（" + wide(account.label()) +
                                    L"）：" + wide(result.error)));
                }

                if (result.success &&
                    !result.resolvedPrivateServerLink.empty() &&
                    result.resolvedPrivateServerLink !=
                        account.privateServerLink) {
                    postResolvedLink(target, epoch, account, result.resolvedPrivateServerLink);
                }
                if (result.cancelled) {
                    postString(target, WM_APP_LOG, 0,
                               utf8(L"已取消啟動 " + wide(account.label())));
                } else if (result.success) {
                    const int n = ++started;
                    postString(target, WM_APP_LOG, 0,
                               utf8(L"已啟動 " + wide(account.label())));
                    if (!cancel->load()) {
                        postLaunchStatus(target, epoch,
                                         L"正在啟動 " + std::to_wstring(n) +
                                             L"/" + std::to_wstring(total) +
                                             L" …");
                    }
                } else if (result.requiresUserAction) {
                    postString(target, WM_APP_LOG, 0, utf8(L"[ERROR] " + wide(account.label()) +
                        L"：" + wide(result.error) + L" 本次已略過此帳戶。"));
                } else if (result.botChallengeBlocked) {
                    postString(
                        target, WM_APP_LOG, 0,
                        utf8(L"[WARNING] " + wide(account.label()) +
                             L" 需要完成 Roblox 驗證（Start Puzzle）。"
                             L"請在 Roblox 視窗中完成驗證。"));
                } else if (result.clientLeftOpen) {
                    postString(
                        target, WM_APP_LOG, 0,
                        utf8(L"保留 " + wide(account.label()) +
                             L" 的 Roblox 視窗。"));
                } else {
                    postString(
                        target, WM_APP_LOG, 0,
                        utf8(L"略過 " + wide(account.label()) +
                             L"。重試後仍無法啟動，將繼續處理下一個帳戶。"));
                    if (result.abortedToProtectPeers) {
                        postString(
                            target, WM_APP_LOG, 0,
                            utf8(L"Roblox 更新可能關閉現有視窗，已停止後續"
                                 L"帳戶啟動。"));
                        cancel->store(true);
                    }
                }
                return BatchLaunchOutcome{std::move(account), std::move(result)};
            };

            std::vector<std::future<BatchLaunchOutcome>> inflight;
            bool stopDispatch = false;
            for (size_t index = 0; index < accounts.size(); ++index) {
                if (cancel->load()) {
                    stopDispatch = true;
                    break;
                }
                while (inflight.size() >= kMaxConcurrentLaunches) {
                    bool reaped = false;
                    for (auto it = inflight.begin(); it != inflight.end();) {
                        if (it->wait_for(std::chrono::milliseconds(50)) !=
                            std::future_status::ready) {
                            ++it;
                            continue;
                        }
                        BatchLaunchOutcome outcome = it->get();
                        it = inflight.erase(it);
                        reaped = true;
                        if (outcome.result.cancelled ||
                            outcome.result.abortedToProtectPeers) {
                            cancel->store(true);
                            stopDispatch = true;
                        }
                    }
                    if (stopDispatch) break;
                    if (!reaped) {
                        std::this_thread::sleep_for(
                            std::chrono::milliseconds(50));
                    }
                }
                if (stopDispatch || cancel->load()) break;

                inflight.push_back(std::async(
                    std::launch::async, launchOne, accounts[index]));
                // Short stagger so Roblox does not get hammered at once.
                for (int i = 0; i < kStaggerTicks && !cancel->load(); ++i) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                }
            }

            for (auto& future : inflight) {
                if (future.valid()) future.wait();
            }
            inflight.clear();

            const bool cancelled = cancel->load() || stopDispatch;
            const int startedCount = started.load();
            finish(cancelled
                       ? L"已停止啟動：" + std::to_wstring(startedCount) +
                             L"/" + std::to_wstring(total)
                       : startedCount == total
                             ? L"已成功啟動 " + std::to_wstring(startedCount) +
                                   L"/" + std::to_wstring(total)
                             : L"啟動完成：" + std::to_wstring(startedCount) +
                                   L"/" + std::to_wstring(total));
        });
    }

    void stopLaunchingAccounts() {
        launchBatchCancel_->store(true);
        if (!launchBatchRunning_->load()) {
            syncLaunchButtons();
            return;
        }
        setControlText(hwnd_, ID_ACCOUNT_LAUNCH_STATUS, L"正在停止啟動…");
        // Stay enabled. The next click is harmless, and disabling this button
        // made a one-by-one stop look like it did nothing.
        syncLaunchButtons();
    }

    void saveSelectedAccountLink() {
        if (!canEditAccountSettings()) return;
        RobloxAccount* account = selectedAccount();
        if (!account) {
            MessageBoxW(hwnd_, L"請先選取帳戶。",
                        L"尚未選取帳戶", MB_ICONINFORMATION);
            return;
        }
        const std::string link = utf8(controlText(hwnd_, ID_ACCOUNT_LINK));
        std::string error;
        if (!AccountLauncher::looksLikePrivateServerLink(link, &error)) {
            setControlText(hwnd_, ID_ACCOUNT_LAUNCH_STATUS, wide(error));
            MessageBoxW(hwnd_, wide(error).c_str(), L"私人伺服器連結格式錯誤",
                        MB_ICONWARNING);
            return;
        }
        const std::string label = account->label();
        account->privateServerLink = link;
        accountStore_.save();
        refreshAccountList();
        appendLog(L"已儲存 " + wide(label) + L" 的私人伺服器連結。");
    }

    void saveSelectedAccountWebhook() {
        if (!canEditAccountSettings()) return;
        RobloxAccount* account = selectedAccount();
        if (!account) {
            MessageBoxW(hwnd_, L"請先選取帳戶。",
                        L"尚未選取帳戶", MB_ICONINFORMATION);
            return;
        }
        const std::string label = account->label();
        account->setWebhookUrl(utf8(controlText(hwnd_, ID_ACCOUNT_WEBHOOK)));
        if (!accountStore_.save()) {
            appendLog(L"[ERROR] 無法儲存 " + wide(label) +
                      L" 的帳戶 Webhook。");
            return;
        }
        refreshAccountList();
        appendLog(account->webhookUrl().empty()
                      ? L"[SUCCESS] " + wide(label) +
                            L" 將使用預設 Webhook。"
                      : L"[SUCCESS] 已儲存 " + wide(label) +
                            L" 的帳戶 Webhook（已加密）。");
    }

    void deleteSelectedAccount() {
        if (!canEditAccountSettings()) return;
        RobloxAccount* account = selectedAccount();
        if (!account) return;
        const std::string label = account->label();
        const std::string userId = account->userId;
        if (MessageBoxW(hwnd_, (L"要刪除 " + wide(label) + L" 嗎？").c_str(),
                        L"刪除帳戶", MB_YESNO | MB_ICONWARNING) != IDYES) {
            return;
        }
        if (!canEditAccountSettings()) return;
        accountStore_.removeByUserId(userId);
        accountStore_.save();
        refreshAccountList();
        setControlText(hwnd_, ID_ACCOUNT_LINK, L"");
        appendLog(L"已刪除 " + wide(label) + L"。");
    }

    void toggleSelectedAccount() {
        if (!canEditAccountSettings()) return;
        RobloxAccount* account = selectedAccount();
        if (!account) {
            MessageBoxW(hwnd_, L"請先選取帳戶。",
                        L"尚未選取帳戶", MB_ICONINFORMATION);
            return;
        }
        account->enabled = !account->enabled;
        accountStore_.save();
        refreshAccountList();
    }

    void closeAllRoblox() {
        if (MessageBoxW(hwnd_, L"確定要關閉所有 Roblox 視窗嗎？",
                        L"關閉全部 Roblox",
                        MB_YESNO | MB_ICONWARNING) != IDYES) {
            return;
        }
        engine_.suppressAutoReconnectFor(30000);
        const int closed = AccountLauncher::closeAllRobloxClients();
        appendLog(L"已關閉 " + std::to_wstring(closed) + L" 個 Roblox 視窗。");
        updateRobloxMultiInstanceStatus();
        if (!multiInstanceGuard_.active()) {
            SetTimer(hwnd_, TIMER_GUARD_RETRY, 500, nullptr);
        }
    }

    void updateUptime() {
        if (currentPage_ != Page::Dashboard) return;
        const ULONGLONG totalSeconds =
            (GetTickCount64() - sessionStartedMs_) / 1000;
        wchar_t value[32];
        swprintf_s(value, L"%02llu:%02llu:%02llu", totalSeconds / 3600,
                   (totalSeconds % 3600) / 60, totalSeconds % 60);
        setControlText(hwnd_, ID_UPTIME, value);
    }

    void updateDetectionSnapshot() {
        if (currentPage_ == Page::Security) refreshProtectionControls();
        const DetectionSnapshot snapshot = engine_.snapshot();
        std::vector<auto_items::ClientBiome> biomes;
        biomes.reserve(snapshot.clients.size());
        for (const DetectionClientSnapshot& item : snapshot.clients) {
            if (item.client.processId == 0) continue;
            auto_items::ClientBiome row;
            row.processId = item.client.processId;
            if (item.sinisterNpc == SinisterNpc::S) {
                row.biome = "Sinister S.";
            } else if (!item.client.currentBiome.empty()) {
                row.biome = BiomeCatalog::forName(item.client.currentBiome).name;
            }
            row.userId = item.client.join.userId;
            row.jobId = item.client.join.jobId;
            row.sessionGeneration = item.client.sessionGeneration;
            biomes.push_back(std::move(row));
        }
        autoItems_.setBiomeContext(std::move(biomes), snapshot.latestBiome);
        if (currentPage_ == Page::Dashboard) {
            setControlText(hwnd_, ID_CLIENTS,
                           std::to_wstring(snapshot.monitoredClients));
            setControlText(hwnd_, ID_VERIFIED_CLIENTS,
                           std::to_wstring(snapshot.verifiedAccounts));
            setControlText(hwnd_, ID_WAITING_CLIENTS,
                           std::to_wstring(snapshot.waitingVerificationAccounts));
            const std::wstring biomeText = !snapshot.activeSinister.empty()
                                               ? wide(snapshot.activeSinister)
                                               : snapshot.latestBiome.empty()
                                                     ? L"無"
                                                     : wide(snapshot.latestBiome);
            setControlText(hwnd_, ID_LATEST_BIOME, biomeText);
            setControlText(
                hwnd_, ID_LATEST_ERROR,
                snapshot.latestError.empty()
                    ? L"無"
                    : localizeUserFacingLog(wide(snapshot.latestError)));
        }
        if (engine_.isRunning()) updateAccountListStatuses();
    }

    std::wstring accountListFingerprint(const DetectionSnapshot& snapshot,
                                        bool detectionRunning) const {
        std::wstring fingerprint;
        for (const RobloxAccount& account : accountStore_.accounts()) {
            fingerprint += wide(account.userId);
            fingerprint += L'\t';
            fingerprint += accountRuntimeStatus(account, snapshot,
                                                detectionRunning);
            fingerprint += L'\n';
        }
        return fingerprint;
    }

    void updateResourceMeter() {
        if (currentPage_ != Page::Dashboard) return;
        setControlText(hwnd_, ID_RESOURCE_METER,
                       resource_meter::formatLine(resource_meter::sample()));
    }

    void resetAllTimeBiomeStats() {
        if (MessageBoxW(hwnd_, L"確定要清除累計天氣統計嗎？本次統計會保留。",
                        L"重設累積統計", MB_YESNO | MB_ICONQUESTION) != IDYES) {
            return;
        }
        biome_stats::reset();
        updateCounts();
        appendLog(L"已重設累計天氣統計。");
    }

    void fillBiomeStatsList(int listId,
                            const std::map<std::string, int>& counts) {
        HWND list = GetDlgItem(hwnd_, listId);
        if (!list) return;
        // pickerProfiles() is the wiki biomes / rare / event list. Every row
        // stays visible at count 0 so the table is not "biomes we have seen".
        const auto& profiles = BiomeCatalog::pickerProfiles();
        if (ListView_GetItemCount(list) != static_cast<int>(profiles.size())) {
            const bool listVisible = (GetWindowLongPtrW(list, GWL_STYLE) & WS_VISIBLE) != 0;
            if (listVisible) SendMessageW(list, WM_SETREDRAW, FALSE, 0);
            ListView_DeleteAllItems(list);
            for (size_t i = 0; i < profiles.size(); ++i) {
                std::wstring name = wide(profiles[i].name);
                LVITEMW item{};
                item.mask = LVIF_TEXT;
                item.iItem = static_cast<int>(i);
                item.pszText = name.data();
                ListView_InsertItem(list, &item);
            }
            if (listVisible) SendMessageW(list, WM_SETREDRAW, TRUE, 0);
        }
        for (size_t i = 0; i < profiles.size(); ++i) {
            int count = 0;
            for (const auto& entry : counts) {
                if (BiomeCatalog::forName(entry.first).name == profiles[i].name) {
                    count += entry.second;
                }
            }
            setListViewItemTextIfChanged(list, static_cast<int>(i), 1,
                                         std::to_wstring(count));
        }
    }

    void refreshSinisterHistory() {
        const std::vector<SinisterSighting> sightings = sinister_history::load();
        setControlText(hwnd_, ID_SINISTER_COUNT,
                       L"已偵測 " + std::to_wstring(sightings.size()) + L" 次");
        HWND list = GetDlgItem(hwnd_, ID_SINISTER_LIST);
        if (!list) return;
        const bool listVisible = (GetWindowLongPtrW(list, GWL_STYLE) & WS_VISIBLE) != 0;
        if (listVisible) SendMessageW(list, WM_SETREDRAW, FALSE, 0);
        ListView_DeleteAllItems(list);
        for (size_t i = 0; i < sightings.size(); ++i) {
            const SinisterSighting& sighting = sightings[i];
            std::wstring when = L"—";
            if (sighting.atEpochMs > 0) {
                ULARGE_INTEGER ticks{};
                ticks.QuadPart =
                    static_cast<unsigned long long>(sighting.atEpochMs) *
                        10000ULL +
                    116444736000000000ULL;
                FILETIME utc{};
                utc.dwLowDateTime = ticks.LowPart;
                utc.dwHighDateTime = ticks.HighPart;
                FILETIME local{};
                SYSTEMTIME time{};
                if (FileTimeToLocalFileTime(&utc, &local) &&
                    FileTimeToSystemTime(&local, &time)) {
                    wchar_t buffer[32]{};
                    swprintf_s(buffer, L"%04u-%02u-%02u %02u:%02u",
                               time.wYear, time.wMonth, time.wDay, time.wHour,
                               time.wMinute);
                    when = buffer;
                }
            }
            std::wstring account = wide(sighting.account);
            if (account.empty()) account = wide(sighting.userId);
            if (account.empty()) account = L"—";
            std::wstring job = wide(sighting.jobId);
            if (job.empty()) job = wide(sighting.placeId);
            if (job.empty()) job = L"—";
            LVITEMW item{};
            item.mask = LVIF_TEXT;
            item.iItem = static_cast<int>(i);
            item.pszText = when.data();
            ListView_InsertItem(list, &item);
            std::wstring npcName = wide(sinisterNpcName(sighting.npc));
            ListView_SetItemText(list, static_cast<int>(i), 1, npcName.data());
            ListView_SetItemText(list, static_cast<int>(i), 2, account.data());
            ListView_SetItemText(list, static_cast<int>(i), 3, job.data());
        }
        if (listVisible) SendMessageW(list, WM_SETREDRAW, TRUE, 0);
        InvalidateRect(list, nullptr, FALSE);
    }

    bool applySinisterSettings() {
        engine_.setSinisterNotify(config_.sinisterSDetectionEnabled,
                                  config_.sinisterPDetectionEnabled,
                                  config_.sinisterPingRoleId,
                                  config_.sinisterPingUserId);
        if (config_.save()) return true;
        appendLog(L"[ERROR] 萬聖節活動設定已套用，但無法儲存到本機。");
        return false;
    }

    void saveSinisterSettings() {
        const std::string user = discordSnowflake(utf8(controlText(hwnd_, ID_SINISTER_USER)));
        setControlText(hwnd_, ID_SINISTER_USER, wide(user));
        config_.sinisterPingRoleId.clear();  // role id feature removed
        config_.sinisterPingUserId = user;
        if (applySinisterSettings()) {
            appendLog(L"萬聖節活動設定已儲存。");
        }
    }

    void toggleSinisterDetection(SinisterNpc npc) {
        const bool isS = npc == SinisterNpc::S;
        bool& enabled = isS ? config_.sinisterSDetectionEnabled
                            : config_.sinisterPDetectionEnabled;
        enabled = !enabled;
        applySinisterSettings();
        updateToggleLabels();
        appendLog(wide(sinisterNpcName(npc)) + (enabled ? L" 偵測已開啟。" : L" 偵測已關閉。"));
        InvalidateRect(GetDlgItem(hwnd_, isS ? ID_SINISTER_S_TOGGLE
                                             : ID_SINISTER_P_TOGGLE), nullptr, FALSE);
    }

    void clearSinisterHistory() {
        if (MessageBoxW(hwnd_, L"確定要清除 Sinister 偵測紀錄嗎？", L"清除紀錄",
                        MB_YESNO | MB_ICONQUESTION) != IDYES) {
            return;
        }
        sinister_history::clear();
        refreshSinisterHistory();
        appendLog(L"Sinister 偵測紀錄已清除。");
    }

    void updateCounts() {
        fillBiomeStatsList(ID_SESSION_BIOME_LIST, engine_.biomeCounts());
        fillBiomeStatsList(ID_ALLTIME_BIOME_LIST, biome_stats::load());
    }

    void appendLog(const std::wstring& message) {
        const std::wstring labelled =
            log_view::labelled(localizeUserFacingLog(message));
        recentLogLines_.push_back(diagnostics::timestampLog(utf8(labelled)));
        while (recentLogLines_.size() > diagnostics::kMaxRecentLogLines) {
            recentLogLines_.pop_front();
            ++discardedRecentLogLines_;
        }
        session_log::appendWide(labelled);
        log_view::appendLine(GetDlgItem(hwnd_, ID_LOG), labelled);
    }

    void appendAntiAfkLog(const std::wstring& message) {
        const std::wstring localized = localizeUserFacingLog(message);
        log_view::appendLine(GetDlgItem(hwnd_, ID_ANTI_AFK_LOG), localized);
        appendLog(L"[防掛機] " + localized);
    }

    void appendEdenLog(const std::wstring& message) {
        const std::wstring localized = localizeUserFacingLog(message);
        log_view::appendLine(GetDlgItem(hwnd_, ID_EDEN_LOG), localized);
        appendLog(L"[Eden] " + localized);
    }

    template <typename Callback>
    static void consumeString(LPARAM value, Callback callback) {
        std::unique_ptr<std::wstring> text(
            reinterpret_cast<std::wstring*>(value));
        callback(*text);
    }

    static void postString(HWND target, UINT message, WPARAM extra,
                           const std::string& value) {
        auto* text = new std::wstring(wide(value));
        if (!PostMessageW(target, message, extra,
                          reinterpret_cast<LPARAM>(text))) {
            delete text;
        }
    }

    LRESULT colorStatic(HDC dc, HWND control) {
        // Disabled and read-only EDITs also receive WM_CTLCOLORSTATIC.
        // They must clear the whole field, including an empty Webhook field.
        wchar_t className[16]{};
        if (GetClassNameW(control, className, static_cast<int>(std::size(className))) &&
            _wcsicmp(className, L"Edit") == 0) {
            return colorEdit(dc);
        }
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, staticTextColor(control));
        // Returning a hollow brush preserves the card/background already
        // painted beneath the label instead of erasing it to a black strip.
        return reinterpret_cast<LRESULT>(GetStockObject(HOLLOW_BRUSH));
    }

    COLORREF staticTextColor(HWND control) const {
        auto color = staticColors_.find(control);
        COLORREF text = color == staticColors_.end() ? C_TEXT : color->second;
        const int id = GetDlgCtrlID(control);
        if (id == ID_COOKIE_STATUS) {
            text = config_.hasRobloxCookie() ? C_GREEN : C_MUTED;
        } else if (id == ID_STATUS) {
            text = engine_.isRunning() ? C_GREEN : C_MUTED;
        } else if (id == ID_LATEST_ERROR) {
            text = engine_.snapshot().latestError.empty() ? C_MUTED : C_RED;
        } else if (id == ID_LATEST_BIOME) {
            text = C_TEAL;
        } else if (id == ID_EDEN_STATUS) {
            text = !window_capture::backgroundCaptureAvailable()
                       ? C_ORANGE
                       : eden_.running() ? C_GREEN : C_TEAL;
        } else if (id == ID_ACCOUNT_LAUNCH_STATUS) {
            wchar_t label[256]{};
            GetWindowTextW(control, label, 256);
            const std::wstring value = label;
            if (value.find(L"失敗") != std::wstring::npos ||
                value.find(L"不對") != std::wstring::npos ||
                value.find(L"啟動完成：0") != std::wstring::npos) {
                text = C_RED;
            } else if (value.find(L"已成功") == 0) {
                text = C_GREEN;
            } else if (value.find(L"正在啟動") == 0) {
                text = C_ORANGE;
            } else {
                text = C_MUTED;
            }
        } else if (id == ID_MULTI_GUARD_STATUS ||
                   id == ID_ROBLOX_MULTI_STATUS) {
            text = C_MUTED;
        } else if (id == ID_BRAND_NAME) {
            text = C_TEXT;
        } else if (id == ID_ANTI_AFK_STATUS) {
            text = antiAfk_.running() && !antiAfkStopPending_ ? C_GREEN : C_MUTED;
        }
        return text;
    }

    // Labels sit on the sidebar, the page background, a card, or a dashboard
    // tile. Fill that same color before DrawText so grayscale edges blend
    // once, against the real surface, instead of against a previous glyph.
    COLORREF staticBackground(HWND control) const {
        RECT window{};
        if (!GetWindowRect(control, &window)) return C_BG;
        MapWindowPoints(HWND_DESKTOP, hwnd_, reinterpret_cast<POINT*>(&window),
                        2);
        const int x = (window.left + window.right) / 2;
        const int y = (window.top + window.bottom) / 2;
        if (x < kSidebarW) return C_SIDEBAR;
        if (y < 100) return C_BG;
        if (currentPage_ == Page::Dashboard && y >= 110 && y < 186 &&
            x >= 286 && x < 970) {
            return C_TILE;
        }
        if (currentPage_ == Page::Security && y >= 704) return C_BG;
        return C_CARD;
    }

    void paintSharpStaticDc(HWND control, HDC dc) {
        RECT rect{};
        GetClientRect(control, &rect);
        fillRect(dc, rect, staticBackground(control));
        wchar_t text[1024]{};
        GetWindowTextW(control, text, 1024);
        if (text[0] == L'\0') return;
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, staticTextColor(control));
        const HFONT font = reinterpret_cast<HFONT>(
            SendMessageW(control, WM_GETFONT, 0, 0));
        const HGDIOBJ old = SelectObject(dc, font);
        const DWORD style = static_cast<DWORD>(GetWindowLongW(control, GWL_STYLE));
        UINT format = DT_SINGLELINE | DT_NOPREFIX | DT_VCENTER;
        if ((style & SS_CENTER) == SS_CENTER) {
            format |= DT_CENTER;
        } else if ((style & SS_RIGHT) == SS_RIGHT) {
            format |= DT_RIGHT;
        } else {
            format |= DT_LEFT;
        }
        if (style & SS_ENDELLIPSIS) format |= DT_END_ELLIPSIS;
        DrawTextW(dc, text, -1, &rect, format);
        if (old) SelectObject(dc, old);
    }

    void paintSharpStatic(HWND control) {
        PAINTSTRUCT paint{};
        HDC dc = BeginPaint(control, &paint);
        paintSharpStaticDc(control, dc);
        EndPaint(control, &paint);
    }

    static LRESULT CALLBACK sharpStaticProc(HWND hwnd, UINT message,
                                            WPARAM wParam, LPARAM lParam) {
        auto* self = reinterpret_cast<MainWindow*>(
            GetWindowLongPtrW(GetParent(hwnd), GWLP_USERDATA));
        if (message == WM_ERASEBKGND && self) {
            RECT rect{};
            GetClientRect(hwnd, &rect);
            HDC dc = reinterpret_cast<HDC>(wParam);
            fillRect(dc, rect, self->staticBackground(hwnd));
            return 1;
        }
        const bool printClient =
            message == WM_PRINTCLIENT ||
            (message == WM_PRINT && (static_cast<UINT>(lParam) & PRF_CLIENT) != 0);
        if (self && (message == WM_PAINT || printClient)) {
            if (message == WM_PAINT) {
                self->paintSharpStatic(hwnd);
            } else {
                self->paintSharpStaticDc(hwnd, reinterpret_cast<HDC>(wParam));
            }
            return 0;
        }
        // A text change must erase the whole label. The system static often
        // invalidates only the new glyph bounds, which leaves the previous
        // title painted beside or under the new one.
        if (message == WM_SETTEXT && gOriginalStaticProc) {
            const LRESULT result = CallWindowProcW(
                gOriginalStaticProc, hwnd, message, wParam, lParam);
            InvalidateRect(hwnd, nullptr, TRUE);
            return result;
        }
        if (!gOriginalStaticProc) {
            return DefWindowProcW(hwnd, message, wParam, lParam);
        }
        return CallWindowProcW(gOriginalStaticProc, hwnd, message, wParam, lParam);
    }

    LRESULT colorEdit(HDC dc) {
        SetBkMode(dc, OPAQUE);
        SetTextColor(dc, C_TEXT);
        SetBkColor(dc, C_INPUT);
        return reinterpret_cast<LRESULT>(brushInput_);
    }

    LRESULT drawListHeader(NMCUSTOMDRAW* draw) {
        if (!draw) return CDRF_SKIPDEFAULT;
        HWND headerWindow = draw->hdr.hwndFrom;
        // Unthemed SysHeader honors SKIPDEFAULT at ITEMPREPAINT. Never
        // subclass WM_PAINT/WM_PRINT: AnimateWindow sends WM_PRINT to
        // children and UxTheme raises STATUS_FATAL_USER_CALLBACK_EXCEPTION
        // if that paint is swallowed. Never CDRF_DODEFAULT — that was the
        // black-on-white ghost (stock COLOR_BTNTEXT over light glyphs).
        // POSTPAINT redraw covers the case where themed headers ignore skip.
        auto paintItem = [&]() {
            const int index = static_cast<int>(draw->dwItemSpec);
            RECT rc = draw->rc;
            if (rc.right <= rc.left) {
                Header_GetItemRect(headerWindow, index, &rc);
            }
            fillRect(draw->hdc, rc, C_LIST_HEADER);
            fillEdge(draw->hdc, rc, C_BORDER, false);
            wchar_t text[128]{};
            HDITEMW item{};
            item.mask = HDI_TEXT;
            item.pszText = text;
            item.cchTextMax = static_cast<int>(std::size(text));
            Header_GetItem(headerWindow, index, &item);
            SetBkMode(draw->hdc, TRANSPARENT);
            SetBkColor(draw->hdc, C_LIST_HEADER);
            SetTextColor(draw->hdc, C_TEXT);
            HFONT old =
                reinterpret_cast<HFONT>(SelectObject(draw->hdc, fontMedium_));
            RECT textRect = rc;
            textRect.left += 12;
            textRect.right -= 8;
            DrawTextW(draw->hdc, text, -1, &textRect,
                      DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS |
                          DT_NOPREFIX);
            if (old) SelectObject(draw->hdc, old);
        };
        if (draw->dwDrawStage == CDDS_PREPAINT) {
            RECT client{};
            GetClientRect(headerWindow, &client);
            fillRect(draw->hdc, client, C_LIST_HEADER);
            fillEdge(draw->hdc, client, C_BORDER, true);
            SetBkMode(draw->hdc, TRANSPARENT);
            SetBkColor(draw->hdc, C_LIST_HEADER);
            SetTextColor(draw->hdc, C_TEXT);
            return CDRF_NOTIFYITEMDRAW;
        }
        if (draw->dwDrawStage == CDDS_ITEMPREPAINT) {
            paintItem();
            return CDRF_SKIPDEFAULT | CDRF_NOTIFYPOSTPAINT;
        }
        if (draw->dwDrawStage == CDDS_ITEMPOSTPAINT) {
            paintItem();
            return CDRF_SKIPDEFAULT;
        }
        return CDRF_SKIPDEFAULT;
    }

    void drawListViewItem(DRAWITEMSTRUCT* item) {
        if (!item || item->itemID == static_cast<UINT>(-1)) return;
        HWND list = item->hwndItem;
        const int row = static_cast<int>(item->itemID);
        RECT bounds{};
        if (!list || !ListView_GetItemRect(list, row, &bounds, LVIR_BOUNDS)) {
            bounds = item->rcItem;
        }
        RECT client{};
        if (!GetClientRect(list, &client)) return;
        const int saved = SaveDC(item->hDC);
        if (saved == 0) return;
        IntersectClipRect(item->hDC, client.left, client.top, client.right, client.bottom);
        // Notification item state is not a reliable selected bit (see
        // NM_CUSTOMDRAW). The list's own selection is.
        const bool selected =
            list && (ListView_GetItemState(list, row, LVIS_SELECTED) &
                     LVIS_SELECTED) != 0;
        const bool hot = !selected && darkListHotRow(list) == row;
        const COLORREF background = selected ? C_LIST_SELECTED
                                   : hot       ? C_LIST_HOT
                                   : (row % 2) ? C_LIST_ALT
                                               : C_INPUT;
        fillRect(item->hDC, bounds, background);
        if (selected) {
            RECT mark = bounds;
            mark.right = mark.left + 3;
            fillRect(item->hDC, mark, C_BLUE);
        }
        fillEdge(item->hDC, bounds, C_BORDER, true);

        HWND header = ListView_GetHeader(list);
        const int columns = header ? Header_GetItemCount(header) : 1;
        SetBkMode(item->hDC, TRANSPARENT);
        HFONT old =
            reinterpret_cast<HFONT>(SelectObject(item->hDC, fontRegular_));
        for (int column = 0; column < columns; ++column) {
            RECT cell = bounds;
            if (column == 0) {
                cell.right = cell.left + ListView_GetColumnWidth(list, 0);
            } else {
                ListView_GetSubItemRect(list, row, column, LVIR_BOUNDS, &cell);
                cell.top = bounds.top;
                cell.bottom = bounds.bottom;
            }
            wchar_t text[512]{};
            ListView_GetItemText(list, row, column, text,
                                 static_cast<int>(std::size(text)));
            SetTextColor(item->hDC, listCellTextColor(text, selected));
            RECT textRect = cell;
            textRect.left += 12;
            textRect.right -= 8;
            DrawTextW(item->hDC, text, -1, &textRect,
                      DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS |
                          DT_NOPREFIX);
        }
        SelectObject(item->hDC, old);
        RestoreDC(item->hDC, saved);
    }

    void drawCombo(DRAWITEMSTRUCT* item) {
        if (!item) return;
        const int saved = SaveDC(item->hDC);
        if (saved == 0) return;
        IntersectClipRect(item->hDC, item->rcItem.left, item->rcItem.top,
                          item->rcItem.right, item->rcItem.bottom);
        const bool selected = (item->itemState & ODS_SELECTED) != 0;
        const bool disabled = (item->itemState & ODS_DISABLED) != 0;
        const bool closed = (item->itemState & ODS_COMBOBOXEDIT) != 0;
        COLORREF background = C_INPUT;
        if (!closed && selected) background = C_NAV_ACTIVE;
        if (closed) background = C_INPUT;
        fillRect(item->hDC, item->rcItem, background);
        if (closed) frameRect(item->hDC, item->rcItem, C_BORDER);

        wchar_t text[256]{};
        int index = static_cast<int>(item->itemID);
        if (index < 0) {
            index = static_cast<int>(
                SendMessageW(item->hwndItem, CB_GETCURSEL, 0, 0));
        }
        if (index >= 0) {
            SendMessageW(item->hwndItem, CB_GETLBTEXT,
                         static_cast<WPARAM>(index),
                         reinterpret_cast<LPARAM>(text));
        }

        RECT textRect = item->rcItem;
        textRect.left += 12;
        if (closed) textRect.right -= 28;
        SetBkMode(item->hDC, TRANSPARENT);
        SetTextColor(item->hDC, disabled ? C_MUTED : C_TEXT);
        HFONT old =
            reinterpret_cast<HFONT>(SelectObject(item->hDC, fontRegular_));
        DrawTextW(item->hDC, text, -1, &textRect,
                  DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
        if (closed) {
            RECT chevron = item->rcItem;
            chevron.left = chevron.right - 24;
            SetTextColor(item->hDC, C_TEXT);
            DrawTextW(item->hDC, L"▾", -1, &chevron,
                      DT_SINGLELINE | DT_CENTER | DT_VCENTER);
        }
        SelectObject(item->hDC, old);
        RestoreDC(item->hDC, saved);
    }

    void paintOwnerButton(HWND button, HDC dc) {
        if (!button || !dc) return;
        DRAWITEMSTRUCT item{};
        item.CtlType = ODT_BUTTON;
        item.CtlID = static_cast<UINT>(GetDlgCtrlID(button));
        item.hwndItem = button;
        item.hDC = dc;
        GetClientRect(button, &item.rcItem);
        const LRESULT state = SendMessageW(button, BM_GETSTATE, 0, 0);
        if (state & BST_PUSHED) item.itemState |= ODS_SELECTED;
        if (!IsWindowEnabled(button)) item.itemState |= ODS_DISABLED;
        drawButton(&item);
    }

    void drawButton(DRAWITEMSTRUCT* item) {
        if (!item) return;
        wchar_t text[512]{};
        GetWindowTextW(item->hwndItem, text, static_cast<int>(std::size(text)));
        const bool pressed = (item->itemState & ODS_SELECTED) != 0;
        const bool disabled = (item->itemState & ODS_DISABLED) != 0;
        const int id = item->hwndItem ? GetDlgCtrlID(item->hwndItem)
                                      : static_cast<int>(item->CtlID);
        int itemRow = -1;
        ItemRowField itemField = kItemFieldOn;
        const bool isItemRow = itemRowFromId(id, itemRow, itemField);

        COLORREF background = C_CARD_ALT;
        COLORREF foreground = C_TEXT;
        COLORREF border = C_BORDER;

        const bool isNav = id == ID_NAV_DASHBOARD ||
                           id == ID_NAV_ACCOUNTS || id == ID_NAV_ITEMS ||
                           id == ID_NAV_MERCHANT || id == ID_NAV_FISHING ||
                           id == ID_NAV_WEBHOOK || id == ID_NAV_SECURITY ||
                           id == ID_NAV_ANTI_AFK || id == ID_NAV_EDEN ||
                           id == ID_NAV_HALLOWEEN;
        const bool isMode = id == ID_MODE_MULTI || id == ID_MODE_SINGLE;
        const bool isCheck = id == ID_OWNER_OFF || id == ID_OWNER_CHECK ||
                             id == ID_AUTO_REJOIN ||
                             id == ID_AUTO_RECONNECT_DISCONNECT ||
                             id == ID_INPUT_LOCK ||
                             id == ID_EDEN_SCREENSHOT ||
                             id == ID_RARE_SCREENSHOT ||
                             id == ID_SINISTER_S_TOGGLE || id == ID_SINISTER_P_TOGGLE;
        const bool activeNav =
            (id == ID_NAV_DASHBOARD && currentPage_ == Page::Dashboard) ||
            (id == ID_NAV_ACCOUNTS && currentPage_ == Page::Accounts) ||
            (id == ID_NAV_WEBHOOK && currentPage_ == Page::Webhook) ||
            (id == ID_NAV_SECURITY && currentPage_ == Page::Security) ||
            (id == ID_NAV_ANTI_AFK && currentPage_ == Page::AntiAfk) ||
            (id == ID_NAV_EDEN && currentPage_ == Page::Eden) ||
            (id == ID_NAV_HALLOWEEN && currentPage_ == Page::Halloween) ||
            (id == ID_NAV_ITEMS && currentPage_ == Page::Items) ||
            (id == ID_NAV_MERCHANT && currentPage_ == Page::Merchant) ||
            (id == ID_NAV_FISHING && currentPage_ == Page::Fishing);
        if (isMode) {
            const bool selected =
                (id == ID_MODE_SINGLE) == config_.singleAccountMode;
            background = selected ? C_NAV_ACTIVE : C_CARD_ALT;
            foreground = selected ? C_PURPLE : C_TEXT;
            border = selected ? C_PURPLE : C_BORDER;
        } else if (isNav) {
            const bool hot = id == hoverCtlId_;
            background = activeNav ? C_NAV_ACTIVE
                                   : hot ? RGB(32, 36, 46) : C_SIDEBAR;
            foreground = activeNav ? C_PURPLE : hot ? C_TEXT : C_MUTED;
            border = activeNav ? C_PURPLE : background;
        } else if (isCheck) {
            const bool checked = controlChecked(id);
            background = checked ? RGB(36, 40, 52) : C_CARD_ALT;
            border = checked ? C_ACCENT : C_BORDER;
            foreground = C_TEXT;
        } else if (isItemRow && itemField == kItemFieldOn) {
            const bool on =
                itemRows_[static_cast<size_t>(itemRow)].enabled;
            background = on ? RGB(24, 51, 43) : C_CARD_ALT;
            border = on ? C_GREEN : C_BORDER;
            foreground = on ? C_GREEN : C_MUTED;
        } else if (isItemRow && itemField == kItemFieldRemove) {
            background = C_CARD_ALT;
            foreground = C_RED;
            border = C_BORDER;
        } else if (id == ID_ITEM_ADD) {
            background = C_PURPLE;
            foreground = C_BUTTON_TEXT;
            border = C_PURPLE;
        } else if (id == ID_ITEM_CALIBRATE) {
            background = C_BLUE;
            foreground = C_BUTTON_TEXT;
            border = C_BLUE;
        } else if (id == ID_START_STOP) {
            background = automationButtonActive_ ? C_RED : C_GREEN;
            foreground = C_BUTTON_TEXT;
            border = background;
        } else if (id == ID_EDEN_START) {
            background = C_GREEN;
            foreground = C_BUTTON_TEXT;
            border = C_GREEN;
        } else if (id == ID_EDEN_STOP) {
            background = C_RED;
            foreground = C_BUTTON_TEXT;
            border = C_RED;
        } else if (id == ID_EDEN_TEST) {
            background = C_BLUE;
            foreground = C_BUTTON_TEXT;
            border = C_BLUE;
        } else if (id == ID_EDEN_SYNTHETIC_TEST) {
            background = C_TEAL;
            foreground = C_BUTTON_TEXT;
            border = C_TEAL;
        } else if (id == ID_ACCOUNT_LOGIN) {
            background = C_GREEN;
            foreground = C_BUTTON_TEXT;
            border = C_GREEN;
        } else if (id == ID_ACCOUNT_LAUNCH) {
            background = C_BLUE;
            foreground = C_BUTTON_TEXT;
            border = C_BLUE;
        } else if (id == ID_ACCOUNT_LAUNCH_ALL) {
            background = C_ORANGE;
            foreground = C_BUTTON_TEXT;
            border = C_ORANGE;
        } else if (id == ID_ACCOUNT_STOP) {
            background = C_RED;
            foreground = C_BUTTON_TEXT;
            border = C_RED;
        } else if (id == ID_ANTI_AFK_START) {
            background = C_GREEN;
            foreground = C_BUTTON_TEXT;
            border = C_GREEN;
        } else if (id == ID_ANTI_AFK_STOP) {
            background = C_RED;
            foreground = C_BUTTON_TEXT;
            border = C_RED;
        } else if (id == ID_ACCOUNT_TOGGLE) {
            background = C_PURPLE;
            foreground = C_BUTTON_TEXT;
            border = C_PURPLE;
        } else if (id == ID_ACCOUNT_DELETE) {
            background = C_RED;
            foreground = C_BUTTON_TEXT;
            border = C_RED;
        } else if (id == ID_ACCOUNT_SAVE_LINK ||
                   id == ID_ACCOUNT_SAVE_WEBHOOK) {
            background = C_BLUE;
            foreground = C_BUTTON_TEXT;
            border = C_BLUE;
        } else if (id == ID_SAVE_COOKIE) {
            background = C_ACCENT;
            border = C_ACCENT;
        } else if (id == ID_CLOSE_ROBLOX) {
            background = C_RED;
            foreground = C_BUTTON_TEXT;
            border = C_RED;
        } else if (id == ID_TEST_WEBHOOK) {
            background = C_GREEN;
            foreground = C_BUTTON_TEXT;
            border = C_GREEN;
        } else if (id == ID_EXPORT_ALL) {
            background = C_ORANGE;
            foreground = C_BUTTON_TEXT;
            border = C_ORANGE;
        } else if (id == ID_EXPORT_SAFE || id == ID_IMPORT_SETTINGS) {
            background = C_BLUE;
            foreground = C_BUTTON_TEXT;
            border = C_BLUE;
        } else if (id == ID_EXPORT_DIAGNOSTICS) {
            background = C_PURPLE;
            foreground = C_BUTTON_TEXT;
            border = C_PURPLE;
        } else if (id == ID_CHECK_UPDATE) {
            background = C_TEAL;
            foreground = C_BUTTON_TEXT;
            border = C_TEAL;
        }

        if (id == ID_START_STOP && startStopMotionActive_) {
            const int t = motionProgress256(startStopMotionStart_, kButtonMotionMs);
            background = mixColor(startStopFrom_, startStopTo_, t);
            border = background;
            foreground = C_BUTTON_TEXT;
        }

        const bool hot = !disabled && id == hoverCtlId_;
        if (hot && !pressed) {
            background = adjustColor(background, isNav ? 10 : 18);
            if (!isNav && !isCheck) {
                border = adjustColor(border, 12);
            }
        }
        if (pressed && !disabled) {
            background = adjustColor(background, -30);
            border = adjustColor(background, -8);
        }
        if (disabled && !(id == ID_START_STOP && startStopMotionActive_)) {
            background = RGB(40, 44, 54);
            foreground = C_MUTED;
        }

        fillRect(item->hDC, item->rcItem, isNav ? C_SIDEBAR : C_CARD);
        RECT face = item->rcItem;
        RECT textRect = item->rcItem;
        if (pressed && !disabled) {
            OffsetRect(&face, 1, 1);
            OffsetRect(&textRect, 1, 1);
        }
        roundedRect(item->hDC, face, background, border, isNav ? 12 : 10);
        if (isNav && activeNav) {
            fillRect(item->hDC,
                     RECT{face.left + 4, face.top + 8, face.left + 7,
                          face.bottom - 8},
                     C_PURPLE);
        }
        if (isCheck) {
            const bool checked = controlChecked(id);
            if (checked) {
                fillRect(item->hDC,
                         RECT{face.left + 4, face.top + 8, face.left + 7,
                              face.bottom - 8},
                         C_ACCENT);
            }
        }
        SetBkMode(item->hDC, TRANSPARENT);
        SetTextColor(item->hDC, foreground);
        HFONT old = reinterpret_cast<HFONT>(
            SelectObject(item->hDC, isNav ? fontMedium_ : fontMedium_));
        const bool itemBiome = isItemRow && itemField == kItemFieldBiome;
        if (isNav) textRect.left += 18;
        if (itemBiome) {
            textRect.left += 10;
            textRect.right -= 10;
        }
        if (isCheck) {
            const bool checked = controlChecked(id);
            RECT box{face.left + 14, face.top + 11, face.left + 30,
                     face.top + 27};
            const bool radio = isOwnershipChoice(id);
            roundedRect(item->hDC, box, radio ? C_INPUT : checked ? C_ACCENT : C_INPUT,
                        checked ? C_ACCENT : C_MUTED, radio ? 16 : 4);
            if (checked && radio) {
                RECT dot = box;
                InflateRect(&dot, -4, -4);
                roundedRect(item->hDC, dot, C_ACCENT, C_ACCENT, 8);
            } else if (checked) {
                SetTextColor(item->hDC, RGB(255, 255, 255));
                DrawTextW(item->hDC, L"✓", -1, &box,
                          DT_SINGLELINE | DT_CENTER | DT_VCENTER);
                SetTextColor(item->hDC, foreground);
            }
            textRect.left += 40;
        }
        DrawTextW(item->hDC, text, -1, &textRect,
                  DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX |
                      (itemBiome ? DT_END_ELLIPSIS : 0) |
                      ((isNav || isCheck) ? DT_LEFT : DT_CENTER));
        SelectObject(item->hDC, old);
    }

    void updateControlHover(HWND child) {
        int next = 0;
        if (child && child != hwnd_ && IsWindowEnabled(child)) {
            wchar_t className[16]{};
            GetClassNameW(child, className,
                          static_cast<int>(std::size(className)));
            if (lstrcmpiW(className, L"BUTTON") == 0) {
                next = GetDlgCtrlID(child);
            }
        }
        if (next == hoverCtlId_) return;
        const int old = hoverCtlId_;
        hoverCtlId_ = next;
        if (old) {
            InvalidateRect(GetDlgItem(hwnd_, old), nullptr, FALSE);
        }
        if (next) {
            InvalidateRect(GetDlgItem(hwnd_, next), nullptr, FALSE);
        }
    }

    void ensureUiMotionTimer() {
        SetTimer(hwnd_, TIMER_UI_MOTION, 16, nullptr);
    }

    void destroyUiMotion() {
        if (hwnd_ && IsWindow(hwnd_)) {
            KillTimer(hwnd_, TIMER_UI_MOTION);
        }
        startStopMotionActive_ = false;
    }

    void beginStartStopMotion(COLORREF from, COLORREF to) {
        HWND button = GetDlgItem(hwnd_, ID_START_STOP);
        if (button) InvalidateRect(button, nullptr, FALSE);
        if (from == to || !clientAreaAnimationEnabled()) {
            startStopMotionActive_ = false;
            return;
        }
        startStopFrom_ = from;
        startStopTo_ = to;
        startStopMotionStart_ = GetTickCount64();
        startStopMotionActive_ = true;
        ensureUiMotionTimer();
    }

    void tickUiMotion() {
        bool keepTimer = false;
        if (startStopMotionActive_) {
            const int t =
                motionProgress256(startStopMotionStart_, kButtonMotionMs);
            HWND button = GetDlgItem(hwnd_, ID_START_STOP);
            if (button) InvalidateRect(button, nullptr, FALSE);
            if (t >= 256) {
                startStopMotionActive_ = false;
            } else {
                keepTimer = true;
            }
        }
        if (tickNavSwap()) keepTimer = true;
        if (!keepTimer) KillTimer(hwnd_, TIMER_UI_MOTION);
    }

    void eraseBackground(HDC dc) {
        if (!dc) return;
        RECT client{};
        GetClientRect(hwnd_, &client);
        if (client.right <= 0 || client.bottom <= 0) return;
        fillRect(dc, client, C_BG);
        fillRect(dc, RECT{0, 0, kSidebarW, client.bottom}, C_SIDEBAR);
    }

    void paintFrame(HDC dc) {
        if (!dc) return;
        RECT client{};
        GetClientRect(hwnd_, &client);
        fillRect(dc, client, C_BG);
        fillRect(dc, RECT{0, 0, kSidebarW, client.bottom}, C_SIDEBAR);
        fillRect(dc, RECT{kSidebarW - 1, 0, kSidebarW, client.bottom},
                 RGB(33, 36, 44));

        if (currentPage_ == Page::Dashboard) {
            roundedRect(dc, RECT{kCardL, 100, kContentR, 228}, C_CARD,
                        C_BORDER);
            roundedRect(dc, RECT{286, 110, 448, 186}, C_TILE, C_BORDER, 12);
            roundedRect(dc, RECT{460, 110, 568, 186}, C_TILE, C_BORDER, 12);
            roundedRect(dc, RECT{580, 110, 688, 186}, C_TILE, C_BORDER, 12);
            roundedRect(dc, RECT{700, 110, 808, 186}, C_TILE, C_BORDER, 12);
            roundedRect(dc, RECT{820, 110, 970, 186}, C_TILE, C_BORDER, 12);
            roundedRect(dc, RECT{kCardL, 244, kContentR, 590}, C_CARD,
                        C_BORDER);
            roundedRect(dc, RECT{kCardL, 606, kContentR, 780}, C_CARD,
                        C_BORDER);
        } else if (currentPage_ == Page::Webhook) {
            roundedRect(dc, RECT{kCardL, 100, kContentR, 260}, C_CARD,
                        C_BORDER);
            roundedRect(dc, RECT{kCardL, 276, 760, 780}, C_CARD, C_BORDER);
            roundedRect(dc, RECT{776, 276, kContentR, 780}, C_CARD,
                        C_BORDER);
        } else if (currentPage_ == Page::Accounts) {
            roundedRect(dc, RECT{kCardL, 100, kContentR, 296}, C_CARD,
                        C_BORDER);
            roundedRect(dc, RECT{kCardL, 312, kContentR, 548}, C_CARD,
                        C_BORDER);
            roundedRect(dc, RECT{kCardL, 564, kContentR, 780}, C_CARD,
                        C_BORDER);
        } else if (currentPage_ == Page::AntiAfk) {
            roundedRect(dc, RECT{kCardL, 100, kContentR, 360}, C_CARD,
                        C_BORDER);
            roundedRect(dc, RECT{kCardL, 376, kContentR, 780}, C_CARD,
                        C_BORDER);
        } else if (currentPage_ == Page::Items) {
            roundedRect(dc, RECT{kCardL, 100, kContentR, kItemCardBottom}, C_CARD,
                        C_BORDER);
        } else if (currentPage_ == Page::Merchant ||
                   currentPage_ == Page::Fishing) {
            roundedRect(dc, RECT{kCardL, 100, kContentR, 240}, C_CARD,
                        C_BORDER);
        } else if (currentPage_ == Page::Eden) {
            roundedRect(dc, RECT{kCardL, 100, kContentR, 400}, C_CARD,
                        C_BORDER);
            roundedRect(dc, RECT{kCardL, 416, kContentR, 780}, C_CARD,
                        C_BORDER);
        } else if (currentPage_ == Page::Halloween) {
            roundedRect(dc, RECT{kCardL, 100, kContentR, 396}, C_CARD,
                        C_BORDER);
            roundedRect(dc, RECT{kCardL, 412, kContentR, 780}, C_CARD,
                        C_BORDER);
        } else if (currentPage_ == Page::Security) {
            roundedRect(dc, RECT{kCardL, 100, kContentR, 360}, C_CARD,
                        C_BORDER);
            roundedRect(dc, RECT{kCardL, 372, kContentR, 534}, C_CARD,
                        C_BORDER);
            roundedRect(dc, RECT{kCardL, 546, kContentR, 694}, C_CARD,
                        C_BORDER);
        } else {
            roundedRect(dc, RECT{kCardL, 100, kContentR, 400}, C_CARD,
                        C_BORDER);
        }

    }

    void paintTo(HDC dc) {
        if (!dc) return;
        RECT client{};
        GetClientRect(hwnd_, &client);
        if (client.right <= 0 || client.bottom <= 0) return;
        HDC buffer = CreateCompatibleDC(dc);
        HBITMAP bitmap =
            buffer ? CreateCompatibleBitmap(dc, client.right, client.bottom)
                   : nullptr;
        if (!buffer || !bitmap) {
            if (bitmap) DeleteObject(bitmap);
            if (buffer) DeleteDC(buffer);
            paintFrame(dc);
            return;
        }
        HGDIOBJ oldBitmap = SelectObject(buffer, bitmap);
        paintFrame(buffer);
        BitBlt(dc, 0, 0, client.right, client.bottom, buffer, 0, 0, SRCCOPY);
        SelectObject(buffer, oldBitmap);
        DeleteObject(bitmap);
        DeleteDC(buffer);
    }

    void paint() {
        PAINTSTRUCT paint{};
        HDC dc = BeginPaint(hwnd_, &paint);
        paintTo(dc);
        EndPaint(hwnd_, &paint);
    }

    HINSTANCE instance_ = nullptr;
    HWND hwnd_ = nullptr;
    HWND pageTitle_ = nullptr;
    HWND pageSubtitle_ = nullptr;
    HFONT fontRegular_ = nullptr;
    HFONT fontMedium_ = nullptr;
    HFONT fontTitle_ = nullptr;
    HFONT fontHero_ = nullptr;
    std::wstring bundledFontPath_;
    HMODULE richEditModule_ = nullptr;
    HBRUSH brushInput_ = nullptr;
    HBRUSH brushCard_ = nullptr;
    HBRUSH brushBackground_ = nullptr;
    Page currentPage_ = Page::Dashboard;
    int hoverCtlId_ = 0;
    bool startStopMotionActive_ = false;
    bool automationButtonActive_ = false;
    bool automationStopPending_ = false;
    bool antiAfkStopPending_ = false;
    bool automationTimerActive_ = false;
    ULONGLONG startStopMotionStart_ = 0;
    COLORREF startStopFrom_ = C_GREEN;
    COLORREF startStopTo_ = C_GREEN;
    std::wstring status_ = L"閒置";
    ULONGLONG sessionStartedMs_ = 0;
    Config config_;
    AccountStore accountStore_;
    DetectionEngine engine_;
    AntiAfk antiAfk_;
    AutoItems autoItems_;
    bool autoItemsFollowDetection_ = false;
    bool autoItemsStopPending_ = false;
    bool autoItemsStopSlowNoted_ = false;
    ULONGLONG autoItemsStopStarted_ = 0;
    std::vector<ItemEditorRow> itemRows_;
    std::uint64_t nextItemRuntimeId_ = 1;
    int itemRowScroll_ = 0;
    HWND itemRowsScroll_ = nullptr;
    bool calibrating_ = false;
    bool calibrationCancelled_ = false;
    enum class NavSwap { None, Leave, Enter };
    NavSwap navSwap_ = NavSwap::None;
    bool navSwapToSingle_ = false;
    ULONGLONG navSwapStart_ = 0;
    BoundedAlertQueue edenAlerts_;
    EdenDetector eden_;
    WPARAM edenSession_ = 0;
    MultiInstanceGuard multiInstanceGuard_;
    bool ownerProtectionChecked_ = false;
    std::wstring protectionSaveError_;
    bool autoRejoinChecked_ = false;
    bool disconnectReconnectChecked_ = false;
    bool inputLockChecked_ = true;
    bool edenScreenshotChecked_ = true;
    bool rareScreenshotChecked_ = true;
    RegisteredHotkey startHotkey_;
    RegisteredHotkey stopHotkey_;
    bool editingHotkeys_ = false;
    bool webhookTestRunning_ = false;
    UINT_PTR webhookTestEpoch_ = 0;
    bool updateCheckRunning_ = false;
    bool updateInstallRunning_ = false;
    std::shared_ptr<std::atomic<bool>> webhookTestCancelled_ =
        std::make_shared<std::atomic<bool>>(false);
    std::thread webhookTestWorker_;
    std::shared_ptr<std::atomic<bool>> launchBatchCancel_ =
        std::make_shared<std::atomic<bool>>(false);
    std::shared_ptr<std::atomic<bool>> launchBatchRunning_ =
        std::make_shared<std::atomic<bool>>(false);
    std::thread launchWorker_;
    bool closePending_ = false;
    ULONGLONG closeStartedMs_ = 0;
    bool browserLoginPending_ = false;
    // Status messages carry this so a finished launch cannot reset a newer
    // one. 0 means no session has started.
    std::atomic<std::uint32_t> launchEpoch_{0};
    std::vector<HWND> dashboard_;
    std::vector<HWND> accountsPage_;
    std::vector<HWND> webhookPage_;
    std::vector<HWND> securityPage_;
    std::vector<HWND> antiAfkPage_;
    std::vector<HWND> edenPage_;
    std::vector<HWND> halloweenPage_;
    std::vector<HWND> itemsPage_;
    std::vector<HWND> merchantPage_;
    std::vector<HWND> fishingPage_;
    std::deque<std::string> recentLogLines_;
    std::size_t discardedRecentLogLines_ = 0;
    std::map<HWND, COLORREF> staticColors_;
    std::wstring lastAccountListFingerprint_;
};

} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int showCommand) {
#ifdef OVERTURE_SINGLE_FILE
    std::wstring failed;
    if (!runtime_files::prepare(failed)) {
        const std::wstring error = L"無法準備 Macro 所需檔案。請確認有足夠空間及寫入權限，再重新開啟程式。\n\n" + failed;
        MessageBoxW(nullptr, error.c_str(), L"無法啟動 Macro", MB_OK | MB_ICONERROR);
        return 1;
    }
#endif
    const auto recovery = updater::recoveryState();
    if (recovery != updater::RecoveryState::None) {
        if (recovery == updater::RecoveryState::Unavailable) {
            MessageBoxW(nullptr, L"無法讀取更新紀錄。請確認安裝資料夾可供讀取，再重新開啟 Macro。",
                        L"無法確認更新狀態", MB_OK | MB_ICONERROR);
            return 1;
        }
        if (MessageBoxW(nullptr,
                        L"上次更新尚未完成。要還原更新前的檔案並重新啟動 Macro 嗎？\n\n"
                        L"選「否」會關閉 Macro，保留備份供下次還原。",
                        L"還原上次更新", MB_YESNO | MB_ICONWARNING) != IDYES) return 0;
        std::string error;
        if (updater::launchRecovery(error)) return 0;
        MessageBoxW(nullptr, wide(error).c_str(), L"還原失敗", MB_OK | MB_ICONERROR);
        return 1;
    }
    window_capture::ensureBundledCaptureFiles();

    INITCOMMONCONTROLSEX controls{
        sizeof(controls),
        ICC_STANDARD_CLASSES | ICC_LISTVIEW_CLASSES | ICC_BAR_CLASSES};
    InitCommonControlsEx(&controls);

    MainWindow window;
    if (!window.create(instance)) return 1;
    window.show(showCommand);

    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0)) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    return static_cast<int>(message.wParam);
}
