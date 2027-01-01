#pragma once

#include <functional>
#include <string>

#include "AutoItemsPolicy.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

// Match a control in a small region of the foreground Roblox client.
namespace inventory_template {

struct ControlHit {
    bool checked = false;
    bool click = false;
    int x = 0;
    int y = 0;
    std::string status;
};

ControlHit findInventoryControl(HWND window,
                                auto_items::InventoryControl control,
                                const std::function<bool()>& canSend,
                                const InventoryPoint& hint = {});

}  // namespace inventory_template
