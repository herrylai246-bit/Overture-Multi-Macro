#include "RobloxClientPrefs.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <sstream>
#include <string>

namespace roblox_client_prefs {
namespace {

constexpr const char* kMinimalSettings =
    "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
    "<roblox xmlns:xmime=\"http://www.w3.org/2005/05/xmlmime\" "
    "xmlns:xsi=\"http://www.w3.org/2001/XMLSchema-instance\" "
    "xsi:noNamespaceSchemaLocation=\"http://www.roblox.com/roblox.xsd\" "
    "version=\"4\">\n"
    "\t<External>null</External>\n"
    "\t<External>nil</External>\n"
    "\t<Item class=\"UserGameSettings\" referent=\"RBX0\">\n"
    "\t\t<Properties>\n"
    "\t\t\t<bool name=\"Fullscreen\">false</bool>\n"
    "\t\t\t<bool name=\"StartMaximized\">false</bool>\n"
    "\t\t\t<int name=\"GraphicsQualityLevel\">1</int>\n"
    "\t\t\t<token name=\"SavedQualityLevel\">1</token>\n"
    "\t\t</Properties>\n"
    "\t</Item>\n"
    "\t<Item class=\"RenderSettings\" referent=\"RBX1\">\n"
    "\t\t<Properties>\n"
    "\t\t\t<token name=\"QualityLevel\">1</token>\n"
    "\t\t</Properties>\n"
    "\t</Item>\n"
    "</roblox>\n";

bool isBlank(const std::string& text) {
    return std::all_of(text.begin(), text.end(), [](unsigned char character) {
        return std::isspace(character) != 0;
    });
}

std::string readFileUtf8(const std::wstring& path) {
    std::ifstream input(path.c_str(), std::ios::binary);
    if (!input) return {};
    std::ostringstream buffer;
    buffer << input.rdbuf();
    return buffer.str();
}

bool writeFileUtf8(const std::wstring& path, const std::string& contents) {
    const size_t slash = path.find_last_of(L"\\/");
    if (slash != std::wstring::npos) {
        CreateDirectoryW(path.substr(0, slash).c_str(), nullptr);
    }
    std::ofstream output(path.c_str(), std::ios::binary | std::ios::trunc);
    if (!output) return false;
    output.write(contents.data(),
                 static_cast<std::streamsize>(contents.size()));
    return static_cast<bool>(output);
}

bool isResetStub(const std::string& xml) {
    if (isBlank(xml)) return true;
    if (xml.find("UserGameSettings") != std::string::npos) return false;
    if (xml.find("RenderSettings") != std::string::npos) return false;
    return xml.find("<External>") != std::string::npos;
}

bool setVector2(std::string& xml, const std::string& name, int x, int y) {
    const std::string open = "<Vector2 name=\"" + name + "\">";
    const std::string close = "</Vector2>";
    size_t pos = xml.find(open);
    if (pos == std::string::npos) {
        const std::string itemOpen = "<Item class=\"UserGameSettings\"";
        const size_t itemPos = xml.find(itemOpen);
        size_t itemEnd =
            itemPos == std::string::npos ? std::string::npos
                                         : xml.find("</Item>", itemPos);
        const std::string propertiesClose = "</Properties>";
        size_t insertAt = itemEnd == std::string::npos
                              ? std::string::npos
                              : xml.rfind(propertiesClose, itemEnd);
        if (insertAt == std::string::npos) return false;
        const std::string block =
            "\t\t\t<Vector2 name=\"" + name + "\">\n\t\t\t\t<X>" +
            std::to_string(x) + "</X>\n\t\t\t\t<Y>" + std::to_string(y) +
            "</Y>\n\t\t\t</Vector2>\n";
        xml.insert(insertAt, block);
        return true;
    }
    const size_t end = xml.find(close, pos);
    if (end == std::string::npos) return false;
    std::string inner = xml.substr(pos, end - pos);
    auto replaceTag = [&inner](const char* tag, int value) {
        const std::string openTag = std::string("<") + tag + ">";
        const std::string closeTag = std::string("</") + tag + ">";
        const size_t valueBegin = inner.find(openTag);
        const size_t valueEnd = inner.find(closeTag, valueBegin);
        if (valueBegin == std::string::npos || valueEnd == std::string::npos) {
            return false;
        }
        inner.replace(valueBegin + openTag.size(),
                      valueEnd - (valueBegin + openTag.size()),
                      std::to_string(value));
        return true;
    };
    if (!replaceTag("X", x) || !replaceTag("Y", y)) return false;
    xml.replace(pos, end - pos, inner);
    return true;
}

bool upsertNamedValue(std::string& xml, size_t begin, size_t end,
                      const std::string& tag, const std::string& name,
                      const std::string& value) {
    if (begin >= end || end > xml.size()) return false;
    const std::string open = "<" + tag + " name=\"" + name + "\">";
    const std::string close = "</" + tag + ">";
    const size_t openPos = xml.find(open, begin);
    if (openPos != std::string::npos && openPos < end) {
        const size_t valueBegin = openPos + open.size();
        const size_t closePos = xml.find(close, valueBegin);
        if (closePos == std::string::npos || closePos > end) return false;
        xml.replace(valueBegin, closePos - valueBegin, value);
        return true;
    }

    const std::string propertiesClose = "</Properties>";
    size_t insertAt = xml.rfind(propertiesClose, end);
    if (insertAt == std::string::npos || insertAt < begin) return false;
    const std::string line =
        "\t\t\t<" + tag + " name=\"" + name + "\">" + value + "</" + tag +
        ">\n";
    xml.insert(insertAt, line);
    return true;
}

bool ensureItemWithProperty(std::string& xml, const std::string& className,
                            const std::string& tag, const std::string& name,
                            const std::string& value) {
    const std::string itemOpen = "<Item class=\"" + className + "\"";
    size_t itemPos = xml.find(itemOpen);
    if (itemPos == std::string::npos) {
        const std::string block =
            "\t<Item class=\"" + className + "\" referent=\"RBXGEN\">\n"
            "\t\t<Properties>\n"
            "\t\t\t<" +
            tag + " name=\"" + name + "\">" + value + "</" + tag +
            ">\n"
            "\t\t</Properties>\n"
            "\t</Item>\n";
        const size_t robloxClose = xml.rfind("</roblox>");
        if (robloxClose == std::string::npos) {
            xml = kMinimalSettings;
            return true;
        }
        xml.insert(robloxClose, block);
        itemPos = xml.find(itemOpen);
    }

    size_t itemEnd = xml.find("</Item>", itemPos);
    if (itemEnd == std::string::npos) return false;
    const size_t propertiesOpen = xml.find("<Properties>", itemPos);
    if (propertiesOpen == std::string::npos || propertiesOpen > itemEnd) {
        xml.insert(itemEnd, "\t\t<Properties>\n\t\t</Properties>\n");
        itemEnd = xml.find("</Item>", itemPos);
        if (itemEnd == std::string::npos) return false;
    }
    return upsertNamedValue(xml, itemPos, itemEnd, tag, name, value);
}

std::string patchSettingsXml(std::string xml) {
    if (isResetStub(xml)) xml = kMinimalSettings;

    ensureItemWithProperty(xml, "UserGameSettings", "bool", "Fullscreen",
                           "false");
    ensureItemWithProperty(xml, "UserGameSettings", "bool", "StartMaximized",
                           "false");
    ensureItemWithProperty(xml, "UserGameSettings", "int",
                           "GraphicsQualityLevel", "1");
    ensureItemWithProperty(xml, "UserGameSettings", "token",
                           "SavedQualityLevel", "1");
    // A saved 2560x1440 StartScreenSize opens a near-fullscreen window even
    // when Fullscreen and StartMaximized are false.
    const int screenWidth = std::max(1280, GetSystemMetrics(SM_CXSCREEN));
    const int screenHeight = std::max(720, GetSystemMetrics(SM_CYSCREEN));
    constexpr int kWindowWidth = 1280;
    constexpr int kWindowHeight = 720;
    setVector2(xml, "StartScreenSize", kWindowWidth, kWindowHeight);
    setVector2(xml, "StartScreenPosition",
               std::max(0, (screenWidth - kWindowWidth) / 2),
               std::max(0, (screenHeight - kWindowHeight) / 2));

    if (xml.find("<Item class=\"RenderSettings\"") != std::string::npos) {
        ensureItemWithProperty(xml, "RenderSettings", "token", "QualityLevel",
                               "1");
    }
    return xml;
}

bool coversMonitor(HWND window) {
    RECT windowRect{};
    if (!GetWindowRect(window, &windowRect)) return false;
    const HMONITOR monitor =
        MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST);
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    if (!GetMonitorInfoW(monitor, &info)) return false;
    const RECT& monitorRect = info.rcMonitor;
    const LONG windowWidth = windowRect.right - windowRect.left;
    const LONG windowHeight = windowRect.bottom - windowRect.top;
    const LONG monitorWidth = monitorRect.right - monitorRect.left;
    const LONG monitorHeight = monitorRect.bottom - monitorRect.top;
    if (windowWidth < monitorWidth - 16 || windowHeight < monitorHeight - 16) {
        return false;
    }
    return windowRect.left <= monitorRect.left + 8 &&
           windowRect.top <= monitorRect.top + 8 &&
           windowRect.right >= monitorRect.right - 8 &&
           windowRect.bottom >= monitorRect.bottom - 8;
}

// A 2560x1440 window above the taskbar is not WS_MAXIMIZE and does not cover
// the whole monitor, so the old check left it full size.
bool spansMostOfWorkArea(HWND window) {
    RECT windowRect{};
    if (!GetWindowRect(window, &windowRect)) return false;
    const HMONITOR monitor =
        MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST);
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    if (!GetMonitorInfoW(monitor, &info)) return false;
    const LONG windowWidth = windowRect.right - windowRect.left;
    const LONG windowHeight = windowRect.bottom - windowRect.top;
    const LONG workWidth = info.rcWork.right - info.rcWork.left;
    const LONG workHeight = info.rcWork.bottom - info.rcWork.top;
    if (workWidth <= 0 || workHeight <= 0 || windowWidth <= 0 ||
        windowHeight <= 0) {
        return false;
    }
    const long long windowArea =
        static_cast<long long>(windowWidth) * windowHeight;
    const long long workArea = static_cast<long long>(workWidth) * workHeight;
    return windowArea * 10 >= workArea * 8;
}

} // namespace

std::wstring globalBasicSettingsPath() {
    wchar_t buffer[MAX_PATH]{};
    const DWORD length =
        GetEnvironmentVariableW(L"LOCALAPPDATA", buffer, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) return {};
    return std::wstring(buffer, length) + L"\\Roblox\\GlobalBasicSettings_13.xml";
}

bool applyLaunchPreferencesToFile(const std::wstring& settingsPath) {
    if (settingsPath.empty()) return false;
    std::string xml = readFileUtf8(settingsPath);
    xml = patchSettingsXml(std::move(xml));
    return writeFileUtf8(settingsPath, xml);
}

bool applyLaunchPreferences() {
    const std::wstring path = globalBasicSettingsPath();
    if (path.empty()) return false;
    return applyLaunchPreferencesToFile(path);
}

bool forceWindowed(HWND window) {
    if (!window || !IsWindow(window)) return false;

    if (IsIconic(window)) ShowWindow(window, SW_RESTORE);

    LONG_PTR style = GetWindowLongPtrW(window, GWL_STYLE);
    LONG_PTR exStyle = GetWindowLongPtrW(window, GWL_EXSTYLE);
    const bool maximized = IsZoomed(window) != FALSE;
    const bool fullscreenLike =
        coversMonitor(window) || spansMostOfWorkArea(window) ||
        ((style & WS_POPUP) != 0 && (style & WS_CAPTION) == 0);

    if (!maximized && !fullscreenLike) return true;

    style |= WS_OVERLAPPEDWINDOW;
    style &= ~(WS_POPUP | WS_MAXIMIZE);
    exStyle &= ~WS_EX_TOPMOST;
    SetWindowLongPtrW(window, GWL_STYLE, style);
    SetWindowLongPtrW(window, GWL_EXSTYLE, exStyle);

    const HMONITOR monitor =
        MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST);
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    GetMonitorInfoW(monitor, &info);
    constexpr int width = 1280;
    constexpr int height = 720;
    const int left =
        info.rcWork.left +
        ((info.rcWork.right - info.rcWork.left) - width) / 2;
    const int top =
        info.rcWork.top +
        ((info.rcWork.bottom - info.rcWork.top) - height) / 2;

    // Resize in place. Do not activate the window or pull it above another
    // account that is already in game.
    SetWindowPos(window, nullptr, left, top, width, height,
                 SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    return true;
}

} // namespace roblox_client_prefs
