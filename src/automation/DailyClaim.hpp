#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

#include "../capture/TemplateMatch.hpp"

// Daily Rewards runs inside the account's Start turn, before item uses.
//
// assets/daily-rewards/claim.png is the green border and the word Claim
// from the 800-wide client. Fill is transparent, so a bright or dark modal
// still matches. Score must reach kClaimMinimumScore when the button is
// about that size. A larger button is the centered neon outline instead:
// a single fraction of the client misses it, and a scaled template of a
// re-rendered button does not hold 0.75.
namespace daily_claim {

inline constexpr double kClaimMinimumScore = 0.75;
inline constexpr int kClaimUiWaitMs = 400;
inline constexpr int kRewardProbeIntervalMs = 175;
inline constexpr int kRewardProbeAttempts = 9;
// Daily Rewards close X. assets/daily-rewards/close.png is the tight glyph.
// Multi-scale match, same idea as Claim. A miss is a skip.
inline constexpr double kCloseMinimumScore = 0.70;
inline constexpr double kClaimNativeScaleMin = 0.80;
inline constexpr double kClaimNativeScaleMax = 1.25;
inline constexpr int kClaimInteriorGreen = 40;

struct ClaimClick {
    bool click = false;
    int x = 0;
    int y = 0;
    double score = -1;
};

enum class RewardAction { Wait, Claim, Close };

struct RewardClick {
    RewardAction action = RewardAction::Wait;
    ClaimClick target;
    bool modalVisible = false;
};

namespace detail {

struct ClaimOutline {
    bool found = false;
    int left = 0;
    int top = 0;
    int width = 0;
    int height = 0;
    int centerX = 0;
    int centerY = 0;
};

inline bool neonGreen(const std::uint8_t* pixel) {
    const int blue = pixel[0];
    const int green = pixel[1];
    const int red = pixel[2];
    return green >= 150 && green > red + 45 && green > blue + 20;
}

struct GreenBar {
    int y = 0;
    int x0 = 0;
    int x1 = 0;
};

inline ClaimOutline findClaimOutline(const std::uint8_t* pixels, int width,
                                    int height, int strideBytes) {
    ClaimOutline none;
    if (pixels == nullptr || width < 64 || height < 64 ||
        strideBytes < width * 4) {
        return none;
    }
    std::vector<GreenBar> bars;
    const int minRun = 80;
    const int maxRun = width * 45 / 100;
    const int mid = width / 2;
    const int centerSlack = width * 15 / 100;
    for (int y = 0; y < height; ++y) {
        const std::uint8_t* row =
            pixels + static_cast<size_t>(y) * static_cast<size_t>(strideBytes);
        int run = 0;
        int start = 0;
        auto flush = [&](int xEnd) {
            if (run < minRun || run > maxRun) return;
            const int x0 = start;
            const int x1 = xEnd - 1;
            const int center = (x0 + x1) / 2;
            if (std::abs(center - mid) > centerSlack) return;
            bars.push_back(GreenBar{y, x0, x1});
        };
        for (int x = 0; x < width; ++x) {
            if (neonGreen(row + static_cast<size_t>(x) * 4)) {
                if (run == 0) start = x;
                ++run;
            } else {
                flush(x);
                run = 0;
            }
        }
        flush(width);
    }

    ClaimOutline best;
    int bestDistance = width;
    double bestAspectGap = 100;
    for (size_t i = 0; i < bars.size(); ++i) {
        for (size_t j = i + 1; j < bars.size(); ++j) {
            const int gap = bars[j].y - bars[i].y;
            if (gap > 110) break;
            if (gap < 14) continue;
            const int align = (std::max)(10, (bars[i].x1 - bars[i].x0) / 20);
            if (std::abs(bars[i].x0 - bars[j].x0) > align) continue;
            if (std::abs(bars[i].x1 - bars[j].x1) > align) continue;
            const int left = (std::min)(bars[i].x0, bars[j].x0);
            const int right = (std::max)(bars[i].x1, bars[j].x1);
            const int barWidth = right - left + 1;
            const double aspect =
                static_cast<double>(barWidth) / static_cast<double>(gap);
            if (aspect < 5.0 || aspect > 8.5) continue;
            const int centerX = static_cast<int>(std::lround((left + right) / 2.0));
            const int centerY = static_cast<int>(
                std::lround((bars[i].y + bars[j].y) / 2.0));
            const int distance = std::abs(centerX - mid);
            const double aspectGap = std::fabs(aspect - 6.7);
            if (best.found &&
                (distance > bestDistance ||
                 (distance == bestDistance && aspectGap >= bestAspectGap))) {
                continue;
            }
            best.found = true;
            best.left = left;
            best.top = bars[i].y;
            best.width = barWidth;
            best.height = bars[j].y - bars[i].y + 1;
            best.centerX = centerX;
            best.centerY = centerY;
            bestDistance = distance;
            bestAspectGap = aspectGap;
        }
    }
    return best;
}

inline int interiorGreen(const std::uint8_t* pixels, int strideBytes,
                         const ClaimOutline& outline) {
    int count = 0;
    const int y0 = outline.top + 2;
    const int y1 = outline.top + outline.height - 2;
    const int x0 = outline.left + 3;
    const int x1 = outline.left + outline.width - 3;
    for (int y = y0; y < y1; ++y) {
        const std::uint8_t* row =
            pixels + static_cast<size_t>(y) * static_cast<size_t>(strideBytes);
        for (int x = x0; x < x1; ++x) {
            if (neonGreen(row + static_cast<size_t>(x) * 4)) ++count;
        }
    }
    return count;
}

inline bool centerOnOutline(int x, int y, const ClaimOutline& outline) {
    return x >= outline.left - 6 && x < outline.left + outline.width + 6 &&
           y >= outline.top - 6 && y < outline.top + outline.height + 6;
}

inline inventory_match::MatchResult confirmOutline(
    const inventory_match::GrayImage& gray,
    const inventory_match::GrayImage& templ, const ClaimOutline& outline) {
    inventory_match::MatchResult missed;
    if (templ.width < 4 || outline.width < 4) return missed;
    const double scale =
        static_cast<double>(outline.width) / static_cast<double>(templ.width);
    if (!(scale > 0.2 && scale < 4.5)) return missed;
    const int scaledW =
        static_cast<int>(std::lround(static_cast<double>(templ.width) * scale));
    const int scaledH = static_cast<int>(
        std::lround(static_cast<double>(templ.height) * scale));
    constexpr int kPad = 10;
    int left = outline.left - kPad;
    int top = outline.top - kPad;
    int right = outline.left + (std::max)(outline.width, scaledW) + kPad;
    int bottom = outline.top + (std::max)(outline.height, scaledH) + kPad;
    if (left < 0) left = 0;
    if (top < 0) top = 0;
    if (right > gray.width) right = gray.width;
    if (bottom > gray.height) bottom = gray.height;
    const int cropW = right - left;
    const int cropH = bottom - top;
    if (cropW < scaledW || cropH < scaledH || scaledW < 4 || scaledH < 4) {
        return missed;
    }
    const inventory_match::GrayImage crop =
        inventory_match::cropGray(gray, left, top, cropW, cropH);
    inventory_match::MatchOptions options;
    options.minimumScore = kClaimMinimumScore;
    options.forceFactor = 1;
    options.scales = {scale};
    inventory_match::MatchResult match =
        inventory_match::matchGray(crop, templ, options);
    match.centerX += left;
    match.centerY += top;
    return match;
}

inline ClaimClick matchNativeBand(const inventory_match::GrayImage& gray,
                                  const inventory_match::GrayImage& templ) {
    ClaimClick click;
    const int left = gray.width / 4;
    const int right = gray.width * 3 / 4;
    const int top = gray.height * 8 / 100;
    const int bottom = gray.height * 82 / 100;
    if (right - left < templ.width || bottom - top < templ.height) return click;
    const inventory_match::GrayImage crop =
        inventory_match::cropGray(gray, left, top, right - left, bottom - top);
    inventory_match::MatchOptions options;
    options.minimumScore = kClaimMinimumScore;
    options.scales = {1.0};
    const inventory_match::MatchResult match =
        inventory_match::matchGray(crop, templ, options);
    if (!match.found || match.score < kClaimMinimumScore) return click;
    click.x = left + static_cast<int>(std::lround(match.centerX));
    click.y = top + static_cast<int>(std::lround(match.centerY));
    click.score = match.score;
    const int mid = gray.width / 2;
    if (std::abs(click.x - mid) > gray.width * 15 / 100) return ClaimClick{};
    click.click = true;
    return click;
}

struct ModalBorder {
    int y;
    int left;
    int right;
};

inline std::vector<ModalBorder> modalBorders(const std::uint8_t* bgra,
                                             int width, int height,
                                             int strideBytes) {
    std::vector<ModalBorder> borders;
    for (int y = 0; y < height; ++y) {
        const auto* row = bgra + static_cast<size_t>(y) * strideBytes;
        const auto isLightEdge = [row](int x) {
            const auto* pixel = row + static_cast<size_t>(x) * 4;
            const int low = (std::min)({pixel[0], pixel[1], pixel[2]});
            const int high = (std::max)({pixel[0], pixel[1], pixel[2]});
            return low >= 135 && high - low <= 46;
        };
        for (int x = 0; x < width;) {
            if (!isLightEdge(x)) {
                ++x;
                continue;
            }
            const int left = x;
            do { ++x; } while (x < width && isLightEdge(x));
            if (x - left >= (std::max)(64, width / 4) &&
                std::abs(left + x - width) <= width / 8) {
                borders.push_back({y, left, x});
            }
        }
    }
    return borders;
}

inline bool hasRewardRowBorder(const std::vector<ModalBorder>& borders,
                               const ModalBorder& header, double offset) {
    const int width = header.right - header.left;
    const int inset = width / 50;
    const int y = header.y + static_cast<int>(std::lround(width * offset));
    const int edgeSlack = (std::max)(2, width / 100);
    const int rowSlack = (std::max)(3, width / 70);
    return std::any_of(borders.begin(), borders.end(), [&](const auto& border) {
        return std::abs(border.y - y) <= rowSlack &&
               std::abs(border.left - header.left - inset) <= edgeSlack &&
               std::abs(border.right - header.right + inset) <= edgeSlack;
    });
}

}  // namespace detail

inline ClaimClick decideClaimClick(const std::uint8_t* bgra, int width,
                                   int height, int strideBytes,
                                   const inventory_match::GrayImage& templ) {
    ClaimClick none;
    if (bgra == nullptr || width < 64 || height < 64 || strideBytes < width * 4 ||
        templ.width < 4 || templ.height < 4) {
        return none;
    }
    const inventory_match::GrayImage gray =
        inventory_match::grayFromBgra(bgra, width, height, strideBytes);
    const detail::ClaimOutline outline =
        detail::findClaimOutline(bgra, width, height, strideBytes);
    if (outline.found) {
        const double scale = static_cast<double>(outline.width) /
                             static_cast<double>(templ.width);
        const inventory_match::MatchResult match =
            detail::confirmOutline(gray, templ, outline);
        const int matchX = static_cast<int>(std::lround(match.centerX));
        const int matchY = static_cast<int>(std::lround(match.centerY));
        if (match.score >= kClaimMinimumScore &&
            detail::centerOnOutline(matchX, matchY, outline)) {
            ClaimClick click;
            click.click = true;
            click.x = matchX;
            click.y = matchY;
            click.score = match.score;
            return click;
        }
        const bool nativeSize =
            scale >= kClaimNativeScaleMin && scale <= kClaimNativeScaleMax;
        if (!nativeSize && scale >= 0.60 && scale <= 4.0 &&
            detail::interiorGreen(bgra, strideBytes, outline) >=
                kClaimInteriorGreen) {
            ClaimClick click;
            click.click = true;
            click.x = outline.centerX;
            click.y = outline.centerY;
            click.score = match.score;
            return click;
        }
    }
    return detail::matchNativeBand(gray, templ);
}

// The Daily Rewards header and inset reward row scale together. Locate them
// before matching the X so bright marks elsewhere in the game cannot win.
inline ClaimClick decideCloseClick(const std::uint8_t* bgra, int width,
                                   int height, int strideBytes,
                                   const inventory_match::GrayImage& templ,
                                   bool* modalVisible = nullptr) {
    ClaimClick none;
    if (modalVisible) *modalVisible = false;
    if (bgra == nullptr || width < 64 || height < 64 || strideBytes < width * 4) {
        return none;
    }
    const bool canMatch = templ.width >= 4 && templ.height >= 4;
    const auto borders = detail::modalBorders(bgra, width, height, strideBytes);
    // Include the dark space between the strokes in the match. Matching only
    // the brightest pixels lets unrelated reflections look like the glyph.
    auto glyph = templ;
    if (inventory_match::hasMask(glyph)) {
        for (size_t i = 0; i < glyph.samples.size(); ++i) {
            if (!glyph.mask[i]) glyph.samples[i] = 0;
        }
        glyph.mask.clear();
    }
    ClaimClick best;
    for (size_t i = 0; i < borders.size(); ++i) {
        const auto& header = borders[i];
        const int panelWidth = header.right - header.left;
        const int edgeSlack = (std::max)(2, panelWidth / 200);
        for (size_t j = i + 1; j < borders.size(); ++j) {
            const auto& lower = borders[j];
            const int headerHeight = lower.y - header.y;
            if (headerHeight > panelWidth * 0.041) break;
            if (headerHeight < panelWidth * 0.029 ||
                std::abs(lower.left - header.left) > edgeSlack ||
                std::abs(lower.right - header.right) > edgeSlack) {
                continue;
            }
            if (!detail::hasRewardRowBorder(borders, header, 0.133) ||
                !detail::hasRewardRowBorder(borders, header, 0.266)) {
                continue;
            }
            if (modalVisible) *modalVisible = true;
            if (!canMatch) return none;

            const int expectedX = header.right -
                static_cast<int>(std::lround(panelWidth * 0.024));
            const int searchRadius = (std::max)(5, headerHeight / 2);
            const int left = expectedX - searchRadius;
            const int right = (std::min)(header.right - 1,
                                         expectedX + searchRadius + 1);
            const int top = header.y + 1;
            const auto* crop = bgra + static_cast<size_t>(top) * strideBytes +
                               static_cast<size_t>(left) * 4;
            const auto gray = inventory_match::grayFromBgra(
                crop, right - left, headerHeight - 1, strideBytes);
            const double scale = panelWidth / 1282.0;
            inventory_match::MatchOptions options;
            options.minimumScore = kCloseMinimumScore;
            options.forceFactor = 1;
            options.scales = {scale * 0.85, scale * 0.93, scale,
                              scale * 1.07, scale * 1.15};
            const auto match = inventory_match::matchGray(gray, glyph, options);
            if (!match.found || match.score <= best.score) continue;
            best = {true, left + static_cast<int>(std::lround(match.centerX)),
                    top + static_cast<int>(std::lround(match.centerY)),
                    match.score};
        }
    }
    return best;
}

inline bool hasClaimedLabel(const std::uint8_t* bgra, int strideBytes,
                            const detail::ClaimOutline& outline,
                            const inventory_match::GrayImage& templ) {
    if (templ.width < 4 || templ.height < 4 || !outline.found) return false;
    const int left = outline.left + outline.width / 6;
    const int top = outline.top + 1;
    inventory_match::GrayImage text;
    text.width = outline.width - 2 * (outline.width / 6);
    text.height = outline.height - 2;
    text.samples.resize(static_cast<size_t>(text.width) * text.height);
    // The crop asset isolates the green Claimed! strokes. Apply the same
    // extraction on the live button so scenery behind it cannot match.
    for (int y = 0; y < text.height; ++y) {
        const auto* row = bgra + static_cast<size_t>(top + y) * strideBytes + left * 4;
        for (int x = 0; x < text.width; ++x) {
            const auto* pixel = row + x * 4;
            const int green = pixel[1];
            if (green >= 30 && green >= pixel[2] + 16 && green >= pixel[0] + 12) {
                text.samples[static_cast<size_t>(y) * text.width + x] = green;
            }
        }
    }
    const double scale = outline.width / 122.0;
    inventory_match::MatchOptions options;
    options.minimumScore = 0.81;
    options.forceFactor = 1;
    options.scales = {scale * 0.92, scale * 0.94, scale,
                      scale * 1.04, scale * 1.08};
    const auto match = inventory_match::matchGray(text, templ, options);
    if (!match.found ||
        std::abs(left + match.centerX - outline.centerX) > outline.width / 16.0 ||
        std::abs(top + match.centerY - outline.centerY) > outline.height / 4.0) {
        return false;
    }
    if (match.score >= 0.88) return true;

    // Wider modals can render the same label with different antialiasing.
    // On a weaker whole-word match, require the aligned "ed!" suffix, which
    // is absent from the active Claim label.
    const int scaledW = static_cast<int>(std::lround(templ.width * match.scale));
    const int scaledH = static_cast<int>(std::lround(templ.height * match.scale));
    const auto scaled = inventory_match::detail::resizeGray(templ, scaledW, scaledH);
    const int suffixX = scaledW * 2 / 3;
    const int suffixW = scaledW - suffixX;
    const auto suffix = inventory_match::cropGray(scaled, suffixX, 0, suffixW, scaledH);
    const auto sample = inventory_match::cropGray(
        text, static_cast<int>(std::lround(match.leftX)) + suffixX,
        static_cast<int>(std::lround(match.leftY)), suffixW, scaledH);
    options.minimumScore = 0.80;
    options.scales = {1.0};
    return inventory_match::matchGray(sample, suffix, options).found;
}

inline RewardClick decideRewardClick(const std::uint8_t* bgra, int width,
                                     int height, int strideBytes,
                                     const inventory_match::GrayImage& claim,
                                     const inventory_match::GrayImage& claimed,
                                     const inventory_match::GrayImage& close,
                                     bool claimSent) {
    bool modalVisible = false;
    const auto closeTarget = decideCloseClick(bgra, width, height, strideBytes,
                                              close, &modalVisible);
    const auto outline = detail::findClaimOutline(bgra, width, height, strideBytes);
    if (modalVisible && hasClaimedLabel(bgra, strideBytes, outline, claimed)) {
        if (closeTarget.click) return {RewardAction::Close, closeTarget, true};
        return {RewardAction::Wait, {}, true};
    }
    if (!claimSent && (modalVisible || outline.found)) {
        const auto target = decideClaimClick(bgra, width, height, strideBytes, claim);
        if (target.click && (modalVisible || target.score >= kClaimMinimumScore)) {
            return {RewardAction::Claim, target, true};
        }
    }
    return {RewardAction::Wait, {}, modalVisible};
}

}  // namespace daily_claim

#if defined(_WIN32)
#include <functional>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace daily_claim {

// Wait for the modal to load, Claim once and close only a verified Claimed! modal.
void claimThenClose(HWND window, const std::function<bool()>& canSend,
                    const std::function<bool()>& shouldCancel);

// Before using calculated inventory coordinates, clear a Daily Rewards modal
// that was positively identified but left open during this client's Start turn.
bool retryPendingRewards(HWND window, const std::function<bool()>& canSend,
                         const std::function<bool()>& shouldCancel,
                         bool inspectUntracked = false);

}  // namespace daily_claim
#endif
