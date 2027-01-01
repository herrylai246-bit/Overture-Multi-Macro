#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "../automation/AutoItemsPolicy.hpp"

// Local stand-in for OpenCV's TM_CCOEFF_NORMED. The macro is a single MinGW
// g++ link with no libopencv, so this is the same zero-mean normalized
// cross-correlation cv::matchTemplate computes for a one-channel image:
//
//   T' = T - mean(T)
//   I' = I_window - mean(I_window)
//   R  = sum(T' * I') / sqrt(sum(T'^2) * sum(I'^2))
//
// Grayscale uses OpenCV's BGR weights (frames and templates are BGRA).
// A flat window or template scores 0. The best peak is the maximum.
//
// Templates may ignore fill. When alpha is a mix of transparent and opaque
// pixels, only the opaque pixels — the white glyph, white text, and corner
// brackets — enter the sums. A capture whose alpha is all zero or all opaque
// stays unmasked, so fog, sky, and floor are never baked into the frame.
namespace inventory_match {

inline constexpr double kMinimumScore = 0.80;
inline constexpr const char* kRunningStatus =
    "自動使用道具中。";
inline constexpr const char* kCaptureMissStatus =
    "無法擷取遊戲視窗，請校準背包。";
inline constexpr const char* kTemplateMissStatus =
    "找不到背包定位範本，請校準背包。";

struct GrayImage {
    int width = 0;
    int height = 0;
    std::vector<double> samples;
    // Empty, or one byte per sample. 0 is ignored fill. 1 is kept chrome.
    std::vector<std::uint8_t> mask;
};

inline bool hasMask(const GrayImage& image) {
    return image.width > 0 && image.height > 0 &&
           image.mask.size() == static_cast<size_t>(image.width) *
                                    static_cast<size_t>(image.height);
}

struct MatchOptions {
    double minimumScore = kMinimumScore;
    bool preferTopLeft = false;
    // Empty uses the default size range. Tests pass a single scale.
    std::vector<double> scales;
    // 0 picks a downsample factor. 1 forces a full-resolution scan.
    int forceFactor = 0;
    std::function<bool()> canContinue;
};

struct MatchResult {
    bool found = false;
    double score = -1;
    double leftX = 0;
    double leftY = 0;
    double centerX = 0;
    double centerY = 0;
    double scale = 1;
};

struct ControlPolicy {
    auto_items::InventoryControl control = auto_items::InventoryControl::Open;
    const char* fileName = "";
    bool preferTopLeft = false;
    bool anchorOnly = false;
    int anchorX = 0;
    int anchorY = 0;
    int anchorW = 0;
    int anchorH = 0;
    // The backpack icon lives on the left nav. The rest of the window is not
    // searched, so bright chrome elsewhere cannot bury that peak.
    bool searchLeftStrip = false;
};

enum class ClickKind { Match, Calibrated, Stop };

struct ClickDecision {
    ClickKind kind = ClickKind::Stop;
    int x = 0;
    int y = 0;
};

struct ScoreGrid {
    int width = 0;
    int height = 0;
    int step = 1;
    std::vector<double> scores;
};

struct Peak {
    bool valid = false;
    int x = 0;
    int y = 0;
    double score = -1;
};

// One template per control. Open searches the left sidebar for the backpack
// icon. FirstSlot uses the cell's corner brackets and prefers the upper cell.
// Search can anchor on the magnifier and left brackets.
inline ControlPolicy policyFor(auto_items::InventoryControl control) {
    switch (control) {
        case auto_items::InventoryControl::Open:
            return {control, "open.png", false, false, 0, 0, 0, 0, true};
        case auto_items::InventoryControl::ItemsTab:
            return {control, "itemsTab.png", false, false, 0, 0, 0, 0, false};
        case auto_items::InventoryControl::Search:
            return {control, "search.png", false, false, 0, 0, 34, 43, false};
        case auto_items::InventoryControl::FirstSlot:
            return {control, "firstSlot.png", true, false, 0, 0, 0, 0, false};
        case auto_items::InventoryControl::Use:
            return {control, "use.png", false, false, 0, 0, 0, 0, false};
        case auto_items::InventoryControl::Close:
            return {control, "close.png", false, false, 0, 0, 0, 0, false};
    }
    const auto_items::InventoryControl unhandled = control;
    (void)unhandled;
    return {};
}

inline const char* controlLabel(auto_items::InventoryControl control) {
    switch (control) {
        case auto_items::InventoryControl::Open:
            return "打開背包";
        case auto_items::InventoryControl::ItemsTab:
            return "物品分頁";
        case auto_items::InventoryControl::Search:
            return "搜尋框";
        case auto_items::InventoryControl::FirstSlot:
            return "第一格";
        case auto_items::InventoryControl::Use:
            return "使用";
        case auto_items::InventoryControl::Close:
            return "關閉背包";
    }
    const auto_items::InventoryControl unhandled = control;
    (void)unhandled;
    return "按鈕";
}

inline std::string inventoryMissStatus(auto_items::InventoryControl control) {
    return std::string("找不到「") + controlLabel(control) + "」，請校準背包。";
}

inline GrayImage grayFromBgra(const std::uint8_t* pixels, int width, int height,
                              int strideBytes) {
    GrayImage image;
    if (pixels == nullptr || width <= 0 || height <= 0 ||
        strideBytes < width * 4) {
        return image;
    }
    image.width = width;
    image.height = height;
    const int pixelsCount = width * height;
    image.samples.resize(static_cast<size_t>(pixelsCount));
    int lowAlpha = 0;
    int highAlpha = 0;
    for (int y = 0; y < height; ++y) {
        const std::uint8_t* row = pixels + static_cast<size_t>(y) * strideBytes;
        double* destination =
            image.samples.data() + static_cast<size_t>(y) * width;
        for (int x = 0; x < width; ++x) {
            const int alpha = row[x * 4 + 3];
            if (alpha < 16) ++lowAlpha;
            else if (alpha > 240) ++highAlpha;
            const double blue = row[x * 4];
            const double green = row[x * 4 + 1];
            const double red = row[x * 4 + 2];
            destination[x] = 0.114 * blue + 0.587 * green + 0.299 * red;
        }
    }
    // Authored templates are clearly transparent or clearly opaque. Live
    // frames are not: GDI often stores alpha 0 everywhere, and a pasted
    // icon on a test canvas leaves the surrounding alpha untouched.
    if (lowAlpha > 8 && highAlpha > 12 &&
        lowAlpha + highAlpha > pixelsCount * 4 / 5) {
        image.mask.assign(static_cast<size_t>(pixelsCount), 0);
        for (int y = 0; y < height; ++y) {
            const std::uint8_t* row =
                pixels + static_cast<size_t>(y) * strideBytes;
            std::uint8_t* mask =
                image.mask.data() + static_cast<size_t>(y) * width;
            for (int x = 0; x < width; ++x) mask[x] = row[x * 4 + 3] > 128 ? 1 : 0;
        }
    }
    return image;
}

inline GrayImage cropGray(const GrayImage& source, int originX, int originY,
                          int width, int height) {
    GrayImage image;
    if (width <= 0 || height <= 0 || originX < 0 || originY < 0 ||
        originX + width > source.width || originY + height > source.height) {
        return image;
    }
    image.width = width;
    image.height = height;
    image.samples.resize(static_cast<size_t>(width) * static_cast<size_t>(height));
    for (int y = 0; y < height; ++y) {
        const double* row = source.samples.data() +
                            static_cast<size_t>(originY + y) * source.width +
                            originX;
        std::copy_n(row, width,
                    image.samples.data() + static_cast<size_t>(y) * width);
    }
    if (hasMask(source)) {
        image.mask.resize(image.samples.size());
        for (int y = 0; y < height; ++y) {
            const std::uint8_t* row = source.mask.data() +
                                      static_cast<size_t>(originY + y) *
                                          source.width +
                                      originX;
            std::copy_n(row, width,
                        image.mask.data() + static_cast<size_t>(y) * width);
        }
    }
    return image;
}

namespace detail {

inline int chooseFactor(int imageW, int imageH, int templW, int templH,
                        int forced) {
    auto fits = [&](int factor) {
        return factor >= 1 && imageW / factor >= 1 && imageH / factor >= 1 &&
               templW / factor >= 1 && templH / factor >= 1;
    };
    if (forced == 1) return 1;
    if (forced > 1) {
        int factor = 1;
        while (factor < forced && fits(factor * 2)) factor *= 2;
        return factor;
    }
    int factor = 1;
    while (factor < 16 && fits(factor * 2)) {
        const int next = factor * 2;
        if (imageW / next < 96 || imageH / next < 64) break;
        if (templW / next < 4 || templH / next < 4) break;
        factor = next;
    }
    return factor;
}

inline int searchStep(int gridW, int gridH, int templW, int templH) {
    int step = 1;
    while (step < 8) {
        const long long positions =
            static_cast<long long>((gridW + step - 1) / step) *
            ((gridH + step - 1) / step);
        const long long work = positions * templW * templH;
        if (work <= 25000000LL) break;
        step *= 2;
    }
    return step;
}

inline GrayImage downscaleMasked(const GrayImage& source, int factor) {
    GrayImage image;
    image.width = source.width / factor;
    image.height = source.height / factor;
    if (image.width < 1 || image.height < 1) return {};
    const size_t count =
        static_cast<size_t>(image.width) * static_cast<size_t>(image.height);
    image.samples.resize(count);
    image.mask.assign(count, 0);
    for (int y = 0; y < image.height; ++y) {
        for (int x = 0; x < image.width; ++x) {
            double sum = 0;
            int kept = 0;
            for (int row = 0; row < factor; ++row) {
                const size_t rowIndex =
                    static_cast<size_t>(y * factor + row) * source.width +
                    static_cast<size_t>(x * factor);
                for (int col = 0; col < factor; ++col) {
                    const size_t index = rowIndex + static_cast<size_t>(col);
                    if (source.mask[index] == 0) continue;
                    sum += source.samples[index];
                    ++kept;
                }
            }
            const size_t dest = static_cast<size_t>(y) * image.width + x;
            if (kept > 0) {
                image.samples[dest] = sum / static_cast<double>(kept);
                image.mask[dest] = 1;
            }
        }
    }
    return image;
}

inline GrayImage downscale(const GrayImage& source, int factor) {
    if (factor <= 1) return source;
    if (hasMask(source)) return downscaleMasked(source, factor);
    GrayImage image;
    image.width = source.width / factor;
    image.height = source.height / factor;
    if (image.width < 1 || image.height < 1) return {};
    image.samples.resize(static_cast<size_t>(image.width) *
                         static_cast<size_t>(image.height));
    const double area = static_cast<double>(factor * factor);
    for (int y = 0; y < image.height; ++y) {
        for (int x = 0; x < image.width; ++x) {
            double sum = 0;
            for (int row = 0; row < factor; ++row) {
                const double* sourceRow =
                    source.samples.data() +
                    static_cast<size_t>(y * factor + row) * source.width +
                    x * factor;
                for (int col = 0; col < factor; ++col) sum += sourceRow[col];
            }
            image.samples[static_cast<size_t>(y) * image.width + x] = sum / area;
        }
    }
    return image;
}

inline GrayImage resizeMasked(const GrayImage& source, int dstW, int dstH) {
    GrayImage image;
    image.width = dstW;
    image.height = dstH;
    const size_t count = static_cast<size_t>(dstW) * static_cast<size_t>(dstH);
    image.samples.resize(count);
    image.mask.assign(count, 0);
    const bool shrink = dstW <= source.width && dstH <= source.height;
    for (int y = 0; y < dstH; ++y) {
        for (int x = 0; x < dstW; ++x) {
            const size_t dest = static_cast<size_t>(y) * dstW + x;
            if (shrink) {
                const double x0 = static_cast<double>(x) * source.width / dstW;
                const double x1 =
                    static_cast<double>(x + 1) * source.width / dstW;
                const double y0 = static_cast<double>(y) * source.height / dstH;
                const double y1 =
                    static_cast<double>(y + 1) * source.height / dstH;
                const int ix0 =
                    std::clamp(static_cast<int>(x0), 0, source.width - 1);
                const int iy0 =
                    std::clamp(static_cast<int>(y0), 0, source.height - 1);
                int ix1 = static_cast<int>(std::ceil(x1 - 1e-9));
                int iy1 = static_cast<int>(std::ceil(y1 - 1e-9));
                ix1 = std::clamp(ix1, ix0 + 1, source.width);
                iy1 = std::clamp(iy1, iy0 + 1, source.height);
                double sum = 0;
                int kept = 0;
                for (int row = iy0; row < iy1; ++row) {
                    const size_t rowIndex =
                        static_cast<size_t>(row) * source.width;
                    for (int col = ix0; col < ix1; ++col) {
                        const size_t index = rowIndex + static_cast<size_t>(col);
                        if (source.mask[index] == 0) continue;
                        sum += source.samples[index];
                        ++kept;
                    }
                }
                if (kept > 0) {
                    image.samples[dest] = sum / static_cast<double>(kept);
                    image.mask[dest] = 1;
                }
            } else {
                const double fx = (static_cast<double>(x) + 0.5) * source.width /
                                      dstW -
                                  0.5;
                const double fy = (static_cast<double>(y) + 0.5) *
                                      source.height / dstH -
                                  0.5;
                const int sx = std::clamp(static_cast<int>(std::lround(fx)), 0,
                                          source.width - 1);
                const int sy = std::clamp(static_cast<int>(std::lround(fy)), 0,
                                          source.height - 1);
                const size_t index =
                    static_cast<size_t>(sy) * source.width + sx;
                if (source.mask[index] != 0) {
                    image.samples[dest] = source.samples[index];
                    image.mask[dest] = 1;
                }
            }
        }
    }
    return image;
}

inline GrayImage resizeGray(const GrayImage& source, int dstW, int dstH) {
    if (dstW <= 0 || dstH <= 0) return {};
    if (dstW == source.width && dstH == source.height) return source;
    if (hasMask(source)) return resizeMasked(source, dstW, dstH);
    GrayImage image;
    image.width = dstW;
    image.height = dstH;
    image.samples.resize(static_cast<size_t>(dstW) * static_cast<size_t>(dstH));
    const bool shrink = dstW <= source.width && dstH <= source.height;
    for (int y = 0; y < dstH; ++y) {
        for (int x = 0; x < dstW; ++x) {
            double value = 0;
            if (shrink) {
                const double x0 =
                    static_cast<double>(x) * source.width / dstW;
                const double x1 =
                    static_cast<double>(x + 1) * source.width / dstW;
                const double y0 =
                    static_cast<double>(y) * source.height / dstH;
                const double y1 =
                    static_cast<double>(y + 1) * source.height / dstH;
                const int ix0 = std::clamp(static_cast<int>(x0), 0, source.width - 1);
                const int iy0 = std::clamp(static_cast<int>(y0), 0, source.height - 1);
                int ix1 = static_cast<int>(std::ceil(x1 - 1e-9));
                int iy1 = static_cast<int>(std::ceil(y1 - 1e-9));
                ix1 = std::clamp(ix1, ix0 + 1, source.width);
                iy1 = std::clamp(iy1, iy0 + 1, source.height);
                double sum = 0;
                int count = 0;
                for (int row = iy0; row < iy1; ++row) {
                    const double* sourceRow =
                        source.samples.data() +
                        static_cast<size_t>(row) * source.width;
                    for (int col = ix0; col < ix1; ++col) {
                        sum += sourceRow[col];
                        ++count;
                    }
                }
                value = count == 0 ? 0 : sum / static_cast<double>(count);
            } else {
                const double fx =
                    (static_cast<double>(x) + 0.5) * source.width / dstW - 0.5;
                const double fy =
                    (static_cast<double>(y) + 0.5) * source.height / dstH - 0.5;
                const int x0 = std::clamp(static_cast<int>(std::floor(fx)), 0,
                                          source.width - 1);
                const int y0 = std::clamp(static_cast<int>(std::floor(fy)), 0,
                                          source.height - 1);
                const int x1 = (std::min)(x0 + 1, source.width - 1);
                const int y1 = (std::min)(y0 + 1, source.height - 1);
                const double tx = std::clamp(fx - x0, 0.0, 1.0);
                const double ty = std::clamp(fy - y0, 0.0, 1.0);
                const double top =
                    source.samples[static_cast<size_t>(y0) * source.width + x0] *
                        (1 - tx) +
                    source.samples[static_cast<size_t>(y0) * source.width + x1] *
                        tx;
                const double bottom =
                    source.samples[static_cast<size_t>(y1) * source.width + x0] *
                        (1 - tx) +
                    source.samples[static_cast<size_t>(y1) * source.width + x1] *
                        tx;
                value = top * (1 - ty) + bottom * ty;
            }
            image.samples[static_cast<size_t>(y) * dstW + x] = value;
        }
    }
    return image;
}

inline double scoreAt(const GrayImage& image, const GrayImage& templ, int x,
                      int y, double sumT, double sumTT, int count) {
    if (count <= 0) return 0;
    const double samples = static_cast<double>(count);
    const double denT = sumTT - (sumT * sumT) / samples;
    if (!(denT > 1e-8)) return 0;
    double sumI = 0;
    double sumII = 0;
    double dot = 0;
    const bool masked = hasMask(templ);
    for (int row = 0; row < templ.height; ++row) {
        const double* imageRow = image.samples.data() +
                                 static_cast<size_t>(y + row) * image.width + x;
        const double* templRow =
            templ.samples.data() + static_cast<size_t>(row) * templ.width;
        const std::uint8_t* maskRow =
            masked ? templ.mask.data() + static_cast<size_t>(row) * templ.width
                   : nullptr;
        for (int col = 0; col < templ.width; ++col) {
            if (masked && maskRow[col] == 0) continue;
            const double sample = imageRow[col];
            sumI += sample;
            sumII += sample * sample;
            dot += sample * templRow[col];
        }
    }
    const double num = dot - (sumI * sumT) / samples;
    const double denI = sumII - (sumI * sumI) / samples;
    if (!(denI > 1e-8)) return 0;
    const double score = num / std::sqrt(denT * denI);
    if (score > 1) return 1;
    if (score < -1) return -1;
    return score;
}

struct KeptSample {
    int x = 0;
    int y = 0;
    double value = 0;
};

struct TemplateStats {
    double sumT = 0;
    double sumTT = 0;
    int count = 0;
};

inline TemplateStats templateStats(const GrayImage& templ) {
    TemplateStats stats;
    const bool masked = hasMask(templ);
    const int pixels = templ.width * templ.height;
    for (int index = 0; index < pixels; ++index) {
        if (masked && templ.mask[static_cast<size_t>(index)] == 0) continue;
        const double sample = templ.samples[static_cast<size_t>(index)];
        stats.sumT += sample;
        stats.sumTT += sample * sample;
        ++stats.count;
    }
    return stats;
}

inline std::vector<KeptSample> keptSamples(const GrayImage& templ) {
    std::vector<KeptSample> kept;
    if (!hasMask(templ)) return kept;
    kept.reserve(static_cast<size_t>(templ.width) * templ.height / 4 + 1);
    for (int y = 0; y < templ.height; ++y) {
        for (int x = 0; x < templ.width; ++x) {
            const size_t index = static_cast<size_t>(y) * templ.width + x;
            if (templ.mask[index] == 0) continue;
            KeptSample sample;
            sample.x = x;
            sample.y = y;
            sample.value = templ.samples[index];
            kept.push_back(sample);
        }
    }
    return kept;
}

inline double scoreKept(const GrayImage& image, const std::vector<KeptSample>& kept,
                        int x, int y, double sumT, double sumTT) {
    const int count = static_cast<int>(kept.size());
    if (count <= 0) return 0;
    const double samples = static_cast<double>(count);
    const double denT = sumTT - (sumT * sumT) / samples;
    if (!(denT > 1e-8)) return 0;
    double sumI = 0;
    double sumII = 0;
    double dot = 0;
    for (const KeptSample& pixel : kept) {
        const double sample =
            image.samples[static_cast<size_t>(y + pixel.y) * image.width + x +
                          pixel.x];
        sumI += sample;
        sumII += sample * sample;
        dot += sample * pixel.value;
    }
    const double num = dot - (sumI * sumT) / samples;
    const double denI = sumII - (sumI * sumI) / samples;
    if (!(denI > 1e-8)) return 0;
    const double score = num / std::sqrt(denT * denI);
    if (score > 1) return 1;
    if (score < -1) return -1;
    return score;
}

}  // namespace detail

// Peaks within 0.05 of the best score are the same button. preferTopLeft
// picks the upper-left of those, which is the first inventory cell.
inline Peak selectPeak(const ScoreGrid& grid, int templWidth, int templHeight,
                       bool preferTopLeft) {
    Peak none;
    if (grid.width <= 0 || grid.height <= 0 || grid.step < 1 ||
        grid.scores.size() <
            static_cast<size_t>(grid.width) * static_cast<size_t>(grid.height)) {
        return none;
    }
    const int step = grid.step;
    double bestScore = -2;
    for (int y = 0; y < grid.height; y += step) {
        for (int x = 0; x < grid.width; x += step) {
            bestScore = (std::max)(
                bestScore, grid.scores[static_cast<size_t>(y) * grid.width + x]);
        }
    }
    if (bestScore < -1.5) return none;

    const double floor = preferTopLeft ? bestScore - 0.05 : bestScore - 1e-12;
    const int suppress =
        (std::max)(2, (std::min)((std::max)(templWidth, 1), (std::max)(templHeight, 1)) / 2);
    std::vector<Peak> peaks;
    for (int y = 0; y < grid.height; y += step) {
        for (int x = 0; x < grid.width; x += step) {
            const double score =
                grid.scores[static_cast<size_t>(y) * grid.width + x];
            if (score < floor) continue;
            bool local = true;
            for (int dy = -step; dy <= step && local; dy += step) {
                for (int dx = -step; dx <= step && local; dx += step) {
                    if (dx == 0 && dy == 0) continue;
                    const int nx = x + dx;
                    const int ny = y + dy;
                    if (nx < 0 || ny < 0 || nx >= grid.width || ny >= grid.height) {
                        continue;
                    }
                    if (grid.scores[static_cast<size_t>(ny) * grid.width + nx] >
                        score) {
                        local = false;
                    }
                }
            }
            if (!local) continue;
            Peak peak;
            peak.valid = true;
            peak.x = x;
            peak.y = y;
            peak.score = score;
            peaks.push_back(peak);
        }
    }
    if (peaks.empty()) return none;
    std::sort(peaks.begin(), peaks.end(), [](const Peak& left, const Peak& right) {
        if (left.score != right.score) return left.score > right.score;
        if (left.y != right.y) return left.y < right.y;
        return left.x < right.x;
    });
    std::vector<Peak> kept;
    for (const Peak& peak : peaks) {
        bool adjacent = false;
        for (const Peak& other : kept) {
            if (std::abs(peak.x - other.x) <= suppress &&
                std::abs(peak.y - other.y) <= suppress) {
                adjacent = true;
                break;
            }
        }
        if (!adjacent) kept.push_back(peak);
    }
    if (!preferTopLeft) return kept.front();
    Peak choice = kept.front();
    for (const Peak& peak : kept) {
        if (peak.score < bestScore - 0.05) continue;
        if (peak.y < choice.y || (peak.y == choice.y && peak.x < choice.x)) {
            choice = peak;
        }
    }
    return choice;
}

inline MatchResult matchGray(const GrayImage& image, const GrayImage& templ,
                             const MatchOptions& options) {
    MatchResult result;
    if (image.width < 4 || image.height < 4 || templ.width < 4 ||
        templ.height < 4 ||
        image.samples.size() <
            static_cast<size_t>(image.width) * static_cast<size_t>(image.height) ||
        templ.samples.size() <
            static_cast<size_t>(templ.width) * static_cast<size_t>(templ.height)) {
        return result;
    }
    std::vector<double> scales = options.scales;
    if (scales.empty()) {
        scales = {0.40, 0.55, 0.70, 0.85, 1.0, 1.15, 1.30, 1.50, 1.75};
    }

    struct CoarseHit {
        double scale = 1;
        Peak peak;
        int factor = 1;
        int step = 1;
    };
    std::vector<CoarseHit> hits;
    for (double scale : scales) {
        if (options.canContinue && !options.canContinue()) return {};
        // Daily Claim passes a scale near 3.2 when the button is larger.
        if (!(scale > 0.2 && scale < 4.5)) continue;
        const int dstW =
            (std::max)(1, static_cast<int>(std::lround(templ.width * scale)));
        const int dstH =
            (std::max)(1, static_cast<int>(std::lround(templ.height * scale)));
        if (dstW < 4 || dstH < 4 || dstW > image.width || dstH > image.height) {
            continue;
        }
        GrayImage scaledStorage;
        const GrayImage* scaled = &templ;
        if (dstW != templ.width || dstH != templ.height) {
            scaledStorage = detail::resizeGray(templ, dstW, dstH);
            scaled = &scaledStorage;
        }
        int factor = detail::chooseFactor(image.width, image.height,
                                          scaled->width, scaled->height,
                                          options.forceFactor);
        // A 4x average mixes thin white chrome into the fill and can rank a
        // noise patch above the button. Masked templates stay at 2x, then the
        // full-resolution pass confirms the peak.
        if (hasMask(*scaled) && factor > 2) factor = 2;
        if (hasMask(*scaled)) {
            while (factor > 1 && (scaled->width / factor < 8 ||
                                  scaled->height / factor < 8)) {
                factor /= 2;
            }
        }
        GrayImage coarseImageStorage;
        const GrayImage* coarseImage = &image;
        if (factor > 1) {
            coarseImageStorage = detail::downscale(image, factor);
            coarseImage = &coarseImageStorage;
        }
        GrayImage coarseTemplStorage;
        const GrayImage* coarseTempl = scaled;
        if (factor > 1) {
            coarseTemplStorage = detail::downscale(*scaled, factor);
            coarseTempl = &coarseTemplStorage;
        }
        if (coarseTempl->width < 2 || coarseTempl->height < 2 ||
            coarseTempl->width > coarseImage->width ||
            coarseTempl->height > coarseImage->height) {
            continue;
        }
        const int gridW = coarseImage->width - coarseTempl->width + 1;
        const int gridH = coarseImage->height - coarseTempl->height + 1;
        int step =
            detail::searchStep(gridW, gridH, coarseTempl->width, coarseTempl->height);
        // White chrome is only a few pixels thick. Skipping coarse positions
        // can miss the only alignment where those pixels line up.
        if (hasMask(*coarseTempl)) step = 1;
        ScoreGrid grid;
        grid.width = gridW;
        grid.height = gridH;
        grid.step = step;
        grid.scores.assign(static_cast<size_t>(gridW) * static_cast<size_t>(gridH),
                           -2);
        const detail::TemplateStats stats = detail::templateStats(*coarseTempl);
        if (stats.count < 4) continue;
        const std::vector<detail::KeptSample> coarseKept =
            detail::keptSamples(*coarseTempl);
        for (int y = 0; y < gridH; y += step) {
            if (options.canContinue && !options.canContinue()) return {};
            for (int x = 0; x < gridW; x += step) {
                grid.scores[static_cast<size_t>(y) * gridW + x] =
                    coarseKept.empty()
                        ? detail::scoreAt(*coarseImage, *coarseTempl, x, y,
                                          stats.sumT, stats.sumTT, stats.count)
                        : detail::scoreKept(*coarseImage, coarseKept, x, y,
                                            stats.sumT, stats.sumTT);
            }
        }
        const Peak peak =
            selectPeak(grid, coarseTempl->width, coarseTempl->height,
                       options.preferTopLeft);
        if (!peak.valid) continue;
        CoarseHit hit;
        hit.scale = scale;
        hit.peak = peak;
        hit.factor = factor;
        hit.step = step;
        hits.push_back(hit);
    }
    std::vector<MatchResult> refined;
    if (!hits.empty()) {
        std::sort(hits.begin(), hits.end(),
                  [](const CoarseHit& left, const CoarseHit& right) {
                      return left.peak.score > right.peak.score;
                  });

        // A 16x downsample can score a neighboring scale above the true size.
        // Re-check the close ones at full resolution around each coarse peak.
        constexpr double kCoarseBand = 0.25;
        constexpr int kMaxRefines = 4;
        const double bestCoarse = hits.front().peak.score;
        int attempts = 0;
        bool refinedScaleOne = false;
        for (const CoarseHit& hit : hits) {
            if (options.canContinue && !options.canContinue()) return {};
            const bool scaleOne = std::fabs(hit.scale - 1.0) < 0.02;
            const bool inBand = hit.peak.score >= bestCoarse - kCoarseBand;
            // The true UI size is often 1. A shrunk template can outscore it on
            // the coarse grid and would otherwise hide that hit.
            if (!inBand && !scaleOne) continue;
            if (scaleOne) {
                if (refinedScaleOne) continue;
                refinedScaleOne = true;
            } else if (attempts >= kMaxRefines) {
                continue;
            } else {
                ++attempts;
            }
            const int dstW =
                (std::max)(1, static_cast<int>(std::lround(templ.width * hit.scale)));
            const int dstH =
                (std::max)(1, static_cast<int>(std::lround(templ.height * hit.scale)));
            if (dstW < 4 || dstH < 4 || dstW > image.width || dstH > image.height) {
                continue;
            }
            GrayImage scaledStorage;
            const GrayImage* scaled = &templ;
            if (dstW != templ.width || dstH != templ.height) {
                scaledStorage = detail::resizeGray(templ, dstW, dstH);
                scaled = &scaledStorage;
            }
            const int radius = hit.factor * hit.step + hit.factor;
            const int maxLeftX = image.width - scaled->width;
            const int maxLeftY = image.height - scaled->height;
            const int originX =
                std::clamp(hit.peak.x * hit.factor, 0, (std::max)(0, maxLeftX));
            const int originY =
                std::clamp(hit.peak.y * hit.factor, 0, (std::max)(0, maxLeftY));
            const int xBegin = (std::max)(0, originX - radius);
            const int yBegin = (std::max)(0, originY - radius);
            const int xEnd = (std::min)(maxLeftX, originX + radius);
            const int yEnd = (std::min)(maxLeftY, originY + radius);
            const detail::TemplateStats stats = detail::templateStats(*scaled);
            if (stats.count < 4) continue;
            const std::vector<detail::KeptSample> refinedKept =
                detail::keptSamples(*scaled);
            double refinedScore = -2;
            int refinedX = originX;
            int refinedY = originY;
            for (int y = yBegin; y <= yEnd; ++y) {
                if (options.canContinue && !options.canContinue()) return {};
                for (int x = xBegin; x <= xEnd; ++x) {
                    const double score =
                        refinedKept.empty()
                            ? detail::scoreAt(image, *scaled, x, y, stats.sumT,
                                              stats.sumTT, stats.count)
                            : detail::scoreKept(image, refinedKept, x, y, stats.sumT,
                                                stats.sumTT);
                    if (score > refinedScore ||
                        (score == refinedScore &&
                         (y < refinedY || (y == refinedY && x < refinedX)))) {
                        refinedScore = score;
                        refinedX = x;
                        refinedY = y;
                    }
                }
            }
            if (refinedScore < -1.5) continue;
            MatchResult candidate;
            candidate.score = refinedScore;
            candidate.leftX = refinedX;
            candidate.leftY = refinedY;
            candidate.scale = static_cast<double>(scaled->width) /
                              static_cast<double>(templ.width);
            candidate.centerX =
                candidate.leftX + static_cast<double>(scaled->width) / 2.0;
            candidate.centerY =
                candidate.leftY + static_cast<double>(scaled->height) / 2.0;
            candidate.found = candidate.score >= options.minimumScore;
            refined.push_back(candidate);
        }
    }
    // Coarse ranking can hide the real button: a smaller scale locks onto some
    // other bright mark and never revisits the native size at the right pixel.
    // One full-resolution pass at scale 1 uses only the kept chrome pixels.
    bool wantNative = hasMask(templ);
    if (wantNative) {
        wantNative = false;
        for (double scale : scales) {
            if (std::fabs(scale - 1.0) < 0.02) wantNative = true;
        }
    }
    if (wantNative && templ.width <= image.width && templ.height <= image.height) {
        const detail::TemplateStats stats = detail::templateStats(templ);
        const std::vector<detail::KeptSample> kept = detail::keptSamples(templ);
        if (stats.count >= 4 && !kept.empty()) {
            const int gridW = image.width - templ.width + 1;
            const int gridH = image.height - templ.height + 1;
            const long long work = static_cast<long long>(gridW) * gridH *
                                   static_cast<long long>(kept.size());
            const int step = work > 500000000LL ? 2 : 1;
            double best = -2;
            int bestX = 0;
            int bestY = 0;
            auto consider = [&](int x, int y, double score) {
                if (score > best ||
                    (score == best &&
                     (y < bestY || (y == bestY && x < bestX)))) {
                    best = score;
                    bestX = x;
                    bestY = y;
                }
            };
            for (int y = 0; y < gridH; y += step) {
                if (options.canContinue && !options.canContinue()) return {};
                for (int x = 0; x < gridW; x += step) {
                    consider(x, y,
                             detail::scoreKept(image, kept, x, y, stats.sumT,
                                               stats.sumTT));
                }
            }
            if (step > 1 && best > -1.5) {
                const int x0 = (std::max)(0, bestX - step);
                const int y0 = (std::max)(0, bestY - step);
                const int x1 = (std::min)(gridW - 1, bestX + step);
                const int y1 = (std::min)(gridH - 1, bestY + step);
                for (int y = y0; y <= y1; ++y) {
                    for (int x = x0; x <= x1; ++x) {
                        consider(x, y,
                                 detail::scoreKept(image, kept, x, y, stats.sumT,
                                                   stats.sumTT));
                    }
                }
            }
            if (best > -1.5) {
                MatchResult native;
                native.score = best;
                native.leftX = bestX;
                native.leftY = bestY;
                native.scale = 1;
                native.centerX =
                    static_cast<double>(bestX) + templ.width / 2.0;
                native.centerY =
                    static_cast<double>(bestY) + templ.height / 2.0;
                native.found = best >= options.minimumScore;
                refined.push_back(native);
            }
        }
    }
    if (refined.empty()) return result;
    result = refined.front();
    for (const MatchResult& candidate : refined) {
        if (candidate.score > result.score) result = candidate;
    }
    if (options.preferTopLeft && result.score >= options.minimumScore) {
        const double floor = result.score - 0.05;
        for (const MatchResult& candidate : refined) {
            if (candidate.score < options.minimumScore ||
                candidate.score < floor) {
                continue;
            }
            if (candidate.leftY < result.leftY ||
                (candidate.leftY == result.leftY &&
                 candidate.leftX < result.leftX)) {
                result = candidate;
            }
        }
    }
    result.found = result.score >= options.minimumScore;
    return result;
}

// Wide enough for the icon and its brackets, and at least the left 22% of
// the client. The origin stays x = 0 so the peak is already in frame space.
inline int sidebarStripWidth(int imageWidth, int templateWidth) {
    if (imageWidth < 1) return 0;
    const int fraction = imageWidth * 22 / 100;
    const int aroundIcon = templateWidth + templateWidth / 2;
    int strip = fraction > aroundIcon ? fraction : aroundIcon;
    if (strip < 160) strip = 160;
    if (strip > imageWidth || strip < 1) strip = imageWidth;
    return strip;
}

inline MatchResult matchControl(const GrayImage& image, const GrayImage& templ,
                                auto_items::InventoryControl control,
                                const MatchOptions& options = {}) {
    const ControlPolicy policy = policyFor(control);
    MatchOptions effective = options;
    effective.preferTopLeft = policy.preferTopLeft || options.preferTopLeft;
    const GrayImage* scene = &image;
    GrayImage stripStorage;
    if (policy.searchLeftStrip && image.width > 0 && image.height > 0) {
        const int strip = sidebarStripWidth(image.width, templ.width);
        if (strip > 0 && strip < image.width) {
            stripStorage = cropGray(image, 0, 0, strip, image.height);
            if (stripStorage.width >= 4 && stripStorage.height >= 4) {
                scene = &stripStorage;
            }
        }
    }
    MatchResult best;
    if (!policy.anchorOnly) {
        best = matchGray(*scene, templ, effective);
        if (best.found) return best;
    }
    if (policy.anchorW > 0 && policy.anchorH > 0) {
        const GrayImage anchor = cropGray(templ, policy.anchorX, policy.anchorY,
                                          policy.anchorW, policy.anchorH);
        if (anchor.width >= 4 && anchor.height >= 4) {
            MatchResult part = matchGray(*scene, anchor, effective);
            part.centerX = part.leftX + (static_cast<double>(templ.width) * 0.5 -
                                         policy.anchorX) *
                                            part.scale;
            part.centerY = part.leftY + (static_cast<double>(templ.height) * 0.5 -
                                         policy.anchorY) *
                                            part.scale;
            if (part.found || part.score > best.score) return part;
        }
    }
    return best;
}

inline MatchResult matchBgra(const std::uint8_t* image, int imageW, int imageH,
                             const std::uint8_t* templ, int templW, int templH,
                             const MatchOptions& options = {}) {
    return matchGray(grayFromBgra(image, imageW, imageH, imageW * 4),
                     grayFromBgra(templ, templW, templH, templW * 4), options);
}

// A confident peak wins. A miss uses the manual calibration for that control
// when one exists. Otherwise the click is refused.
inline ClickDecision decideClick(const MatchResult& match, int frameW, int frameH,
                                 int clientW, int clientH,
                                 const InventoryPoint& calibrated) {
    ClickDecision decision;
    if (match.found && frameW >= 64 && frameH >= 64 && clientW >= 64 &&
        clientH >= 64 && match.centerX >= -1 && match.centerY >= -1 &&
        match.centerX <= frameW && match.centerY <= frameH) {
        InventoryPoint point;
        point.set = true;
        point.x = std::clamp(match.centerX / static_cast<double>(frameW), 0.0,
                             0.999999);
        point.y = std::clamp(match.centerY / static_cast<double>(frameH), 0.0,
                             0.999999);
        const auto_items::ClientPixel pixel =
            auto_items::clientPixel(point, clientW, clientH);
        if (pixel.valid) {
            decision.kind = ClickKind::Match;
            decision.x = pixel.x;
            decision.y = pixel.y;
            return decision;
        }
    }
    const auto_items::ClientPixel fallback =
        auto_items::clientPixel(calibrated, clientW, clientH);
    if (fallback.valid) {
        decision.kind = ClickKind::Calibrated;
        decision.x = fallback.x;
        decision.y = fallback.y;
        return decision;
    }
    decision.kind = ClickKind::Stop;
    return decision;
}

}  // namespace inventory_match
