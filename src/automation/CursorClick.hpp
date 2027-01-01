#pragma once

#include <functional>

#include <windows.h>

// Inventory clicks, the title Play/Start click, and Daily Rewards Claim
// go through here:
// the same glide, settle, and hold. A false canSend between steps aborts
// and releases the mouse button.
namespace cursor_click {

bool clickClient(HWND window, int clientX, int clientY,
                 const std::function<bool()>& canSend);

}
