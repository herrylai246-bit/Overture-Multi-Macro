#pragma once

#include <string>

#include <windows.h>

// Forces Roblox cookie launches into windowed + low graphics by patching the
// shared GlobalBasicSettings_13.xml and restoring the new client HWND if it
// still opens fullscreen.
namespace roblox_client_prefs {

std::wstring globalBasicSettingsPath();

// Upserts Fullscreen/StartMaximized=false and quality level 1 into the given
// settings XML path. Creates a minimal skeleton when the file is missing or a
// Roblox reset stub. Returns false only on I/O failure.
bool applyLaunchPreferencesToFile(const std::wstring& settingsPath);

bool applyLaunchPreferences();

// Restores a Roblox client window that opened iconic, maximized, or as a
// monitor-covering borderless/fullscreen surface.
bool forceWindowed(HWND window);

} // namespace roblox_client_prefs
