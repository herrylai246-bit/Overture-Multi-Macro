#pragma once

// Sol's RNG title Play/Start button. Live client rects, windows overlapping,
// put the center at the same full-client fraction on 2560×1369, 2551×599,
// and 800×1360. The 800×599 PrintWindow frame was white, so that size uses
// this fraction as well. GetClientRect already excludes the title bar.
// Truncation matches the inventory client pixel.
inline constexpr double kPlayClientX = 0.137;
inline constexpr double kPlayClientY = 0.925;

struct PlayClickPoint {
    int x = 0;
    int y = 0;
    bool valid = false;
};

inline PlayClickPoint playClientClick(int clientW, int clientH) {
    PlayClickPoint point;
    if (clientW < 64 || clientH < 64) return point;
    int x = static_cast<int>(kPlayClientX * static_cast<double>(clientW));
    int y = static_cast<int>(kPlayClientY * static_cast<double>(clientH));
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x >= clientW) x = clientW - 1;
    if (y >= clientH) y = clientH - 1;
    point.x = x;
    point.y = y;
    point.valid = true;
    return point;
}
