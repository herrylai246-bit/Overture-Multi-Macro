#pragma once

#include <windows.h>

#include <functional>
#include <string>

#include "HotkeySettings.hpp"

std::wstring hotkeyLabel(HotkeyBinding binding);

// Apply returns an empty string on success or a message to display in the dialog.
void showHotkeyDialog(
    HINSTANCE instance, HWND owner, const HotkeySettings& settings,
    const std::function<std::wstring(const HotkeySettings&)>& apply);
