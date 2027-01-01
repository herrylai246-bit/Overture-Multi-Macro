#pragma once

#include <algorithm>
#include <string>

#include "../../capture/WindowCapture.hpp"

namespace eden {

inline bool validFrame(const window_capture::Frame& frame) {
    return frame.width >= 64 && frame.height >= 64 &&
           static_cast<std::uint64_t>(frame.width) *
               static_cast<std::uint64_t>(frame.height) * 4 == frame.pixels.size();
}

inline double pixelRatio(const window_capture::Frame& frame, int x0, int y0,
                         int x1, int y1, bool bright) {
    size_t total = 0;
    size_t matching = 0;
    for (int y = y0; y < y1; y += 2) {
        for (int x = x0; x < x1; x += 2) {
            const size_t offset = (static_cast<size_t>(y) * frame.width + x) * 4;
            const auto* pixel = frame.pixels.data() + offset;
            ++total;
            if (bright ? (pixel[0] >= 180 && pixel[1] >= 180 && pixel[2] >= 180)
                       : (pixel[0] < 45 && pixel[1] < 45 && pixel[2] < 45)) {
                ++matching;
            }
        }
    }
    return total == 0 ? 0.0 : static_cast<double>(matching) / total;
}

inline double regionRatio(const window_capture::Frame& frame, double left,
                          double top, double right, double bottom, bool bright) {
    return pixelRatio(frame, std::max(0, static_cast<int>(frame.width * left)),
        std::max(0, static_cast<int>(frame.height * top)),
        std::min(frame.width, static_cast<int>(frame.width * right)),
        std::min(frame.height, static_cast<int>(frame.height * bottom)), bright);
}

inline double whiteRatio(const window_capture::Frame& frame, double left,
                         double top, double right, double bottom) {
    return regionRatio(frame, left, top, right, bottom, true);
}

inline double darkRatioRegion(const window_capture::Frame& frame, double left,
                              double top, double right, double bottom) {
    return regionRatio(frame, left, top, right, bottom, false);
}

inline double darkRatio(const window_capture::Frame& frame) {
    return pixelRatio(frame, frame.width / 20, frame.height / 20,
                      frame.width - frame.width / 20,
                      frame.height - frame.height / 20, false);
}

inline bool matchesVisual(const window_capture::Frame& frame,
                          std::string& metrics) {
    if (!validFrame(frame)) {
        metrics = "invalid frame";
        return false;
    }
    const double dark = darkRatio(frame);
    if (dark < 0.85) {
        metrics = "screen gate=no, dark=" + std::to_string(dark);
        return false;
    }
    const double mouth = whiteRatio(frame, 0.20, 0.18, 0.80, 0.72);
    if (mouth < 0.08) {
        metrics = "mouth gate=no, dark=" + std::to_string(dark) +
                  ", mouth=" + std::to_string(mouth);
        return false;
    }
    // The inexpensive gates above are necessary conditions of the original
    // matcher. Reject ordinary gameplay before scanning the remaining regions.
    const double upper = whiteRatio(frame, 0.20, 0.20, 0.80, 0.54);
    const double lower = whiteRatio(frame, 0.20, 0.50, 0.80, 0.86);
    const double center = darkRatioRegion(frame, 0.30, 0.30, 0.70, 0.75);
    const double hud = whiteRatio(frame, 0, 0, 1, 0.18) +
                       whiteRatio(frame, 0, 0.86, 1, 1);
    const double subtitle = whiteRatio(frame, 0.15, 0.70, 0.85, 0.92);
    const double menu = whiteRatio(frame, 0.10, 0.14, 0.90, 0.84);
    metrics = "dark=" + std::to_string(dark) + ", mouth=" + std::to_string(mouth) +
        ", upper=" + std::to_string(upper) + ", lower=" + std::to_string(lower) +
        ", centralDark=" + std::to_string(center) + ", hud=" + std::to_string(hud) +
        ", subtitle=" + std::to_string(subtitle) + ", menu=" + std::to_string(menu);
    return upper >= 0.03 && lower >= 0.03 && center >= 0.45 &&
           hud <= 0.20 && subtitle >= 0.002 && menu <= 0.30;
}

// Two dark, non-white corner colors. darkRatio ignores the outer 1/20, and
// neither color passes the white threshold, so a present tick can change the
// covered test window without moving the Eden gates.
inline void presentTickPixel(std::uint32_t generation, std::uint8_t bgra[4]) {
    const bool alternate = (generation & 1u) != 0;
    bgra[0] = alternate ? static_cast<std::uint8_t>(0)
                        : static_cast<std::uint8_t>(12);
    bgra[1] = 0;
    bgra[2] = alternate ? static_cast<std::uint8_t>(12)
                        : static_cast<std::uint8_t>(0);
    bgra[3] = 255;
}

inline void applyPresentTick(window_capture::Frame& frame,
                             std::uint32_t generation) {
    if (frame.width < 16 || frame.height < 16) return;
    const std::size_t bytes =
        static_cast<std::size_t>(frame.width) *
        static_cast<std::size_t>(frame.height) * 4;
    if (frame.pixels.size() < bytes) return;
    for (int y = 0; y < 16; ++y) {
        for (int x = 0; x < 16; ++x) {
            presentTickPixel(
                generation,
                frame.pixels.data() +
                    (static_cast<std::size_t>(y) * frame.width + x) * 4);
        }
    }
}

} // namespace eden
