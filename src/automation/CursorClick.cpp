#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "CursorClick.hpp"

#include <algorithm>
#include <cmath>

#include "AutoItemsPolicy.hpp"

namespace cursor_click {
namespace {

bool waitMs(int milliseconds, const std::function<bool()>& canSend) {
    if (milliseconds <= 0) return !canSend || canSend();
    constexpr int kStepMs = 16;
    for (int slept = 0; slept < milliseconds;) {
        if (canSend && !canSend()) return false;
        const int slice = std::min(kStepMs, milliseconds - slept);
        Sleep(static_cast<DWORD>(slice));
        slept += slice;
    }
    return !canSend || canSend();
}

bool absoluteMouseMove(POINT screen) {
    const int originX = GetSystemMetrics(SM_XVIRTUALSCREEN);
    const int originY = GetSystemMetrics(SM_YVIRTUALSCREEN);
    const int width = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    const int height = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (width <= 1 || height <= 1) return false;

    INPUT move{};
    move.type = INPUT_MOUSE;
    move.mi.dwFlags =
        MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
    move.mi.dx = static_cast<LONG>(
        (static_cast<double>(screen.x - originX) * 65535.0) /
        static_cast<double>(width - 1));
    move.mi.dy = static_cast<LONG>(
        (static_cast<double>(screen.y - originY) * 65535.0) /
        static_cast<double>(height - 1));
    return SendInput(1, &move, sizeof(INPUT)) == 1;
}

bool glideCursor(POINT target, const std::function<bool()>& canSend) {
    POINT start{};
    if (!GetCursorPos(&start)) return false;
    const double dx = static_cast<double>(target.x - start.x);
    const double dy = static_cast<double>(target.y - start.y);
    const int distance = static_cast<int>(std::lround(std::hypot(dx, dy)));
    const int steps = auto_items::cursorTravelSteps(distance);
    for (int i = 1; i <= steps; ++i) {
        if (canSend && !canSend()) return false;
        const double t = static_cast<double>(i) / static_cast<double>(steps);
        const double eased = 1.0 - (1.0 - t) * (1.0 - t);
        POINT step{};
        step.x = start.x + static_cast<LONG>(std::lround(dx * eased));
        step.y = start.y + static_cast<LONG>(std::lround(dy * eased));
        if (!absoluteMouseMove(step)) return false;
        if (i < steps && !waitMs(auto_items::kCursorStepMs, canSend)) {
            return false;
        }
    }
    return true;
}

}  // namespace

bool clickClient(HWND window, int clientX, int clientY,
                 const std::function<bool()>& canSend) {
    if (canSend && !canSend()) return false;
    POINT screen{clientX, clientY};
    if (!ClientToScreen(window, &screen)) return false;
    if (!glideCursor(screen, canSend)) return false;
    if (!waitMs(auto_items::kCursorSettleMs, canSend)) return false;

    POINT currentTarget{clientX, clientY};
    POINT cursor{};
    if (!ClientToScreen(window, &currentTarget) ||
        currentTarget.x != screen.x || currentTarget.y != screen.y ||
        !GetCursorPos(&cursor) || std::abs(cursor.x - screen.x) > 2 ||
        std::abs(cursor.y - screen.y) > 2 ||
        GetAncestor(WindowFromPoint(cursor), GA_ROOT) != window ||
        (canSend && !canSend())) {
        return false;
    }

    INPUT down{};
    down.type = INPUT_MOUSE;
    down.mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
    if (SendInput(1, &down, sizeof(INPUT)) != 1) return false;
    // Once down was sent, releasing early can still complete the click. Do
    // not report it as an unstarted step and click again after preemption.
    waitMs(auto_items::kClickHoldMs, canSend);
    INPUT up{};
    up.type = INPUT_MOUSE;
    up.mi.dwFlags = MOUSEEVENTF_LEFTUP;
    return SendInput(1, &up, sizeof(INPUT)) == 1;
}

}  // namespace cursor_click
