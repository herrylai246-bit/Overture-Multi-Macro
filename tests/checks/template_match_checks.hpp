#pragma once

#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

#include "../../src/capture/TemplateMatch.hpp"

namespace template_match_checks_detail {

inline void paint(inventory_match::GrayImage& image,
                  const inventory_match::GrayImage& sprite, int originX,
                  int originY) {
    for (int y = 0; y < sprite.height; ++y) {
        for (int x = 0; x < sprite.width; ++x) {
            image.samples[static_cast<size_t>(originY + y) * image.width +
                          originX + x] =
                sprite.samples[static_cast<size_t>(y) * sprite.width + x];
        }
    }
}

inline inventory_match::GrayImage makePattern(int width, int height, int seed) {
    inventory_match::GrayImage image;
    image.width = width;
    image.height = height;
    image.samples.resize(static_cast<size_t>(width) * height);
    for (int i = 0; i < width * height; ++i) {
        image.samples[static_cast<size_t>(i)] =
            static_cast<double>((i * seed + 17) % 60) + 8;
    }
    return image;
}

}  // namespace template_match_checks_detail

// Shared by the Windows suite and the standalone Linux driver.
template <typename Check>
void templateMatchChecks(Check check) {
    inventory_match::ScoreGrid grid;
    grid.width = 20;
    grid.height = 20;
    grid.step = 1;
    grid.scores.assign(400, -1);
    grid.scores[3 * 20 + 2] = 0.96;
    grid.scores[14 * 20 + 8] = 0.99;
    const inventory_match::Peak upper =
        inventory_match::selectPeak(grid, 8, 8, true);
    const inventory_match::Peak strongest =
        inventory_match::selectPeak(grid, 8, 8, false);
    check(upper.valid && upper.x == 2 && upper.y == 3,
          "top-left preference keeps the first cell when both scores are close");
    check(strongest.valid && strongest.x == 8 && strongest.y == 14,
          "without top-left preference the stronger peak wins");

    inventory_match::GrayImage templ =
        template_match_checks_detail::makePattern(12, 10, 13);
    inventory_match::GrayImage image =
        template_match_checks_detail::makePattern(48, 36, 3);
    constexpr int kPasteX = 7;
    constexpr int kPasteY = 9;
    template_match_checks_detail::paint(image, templ, kPasteX, kPasteY);

    double bestBrute = -2;
    int bruteX = -1;
    int bruteY = -1;
    const int count = templ.width * templ.height;
    double sumT = 0;
    double sumTT = 0;
    for (double sample : templ.samples) {
        sumT += sample;
        sumTT += sample * sample;
    }
    const double denT = sumTT - (sumT * sumT) / static_cast<double>(count);
    for (int y = 0; y <= image.height - templ.height; ++y) {
        for (int x = 0; x <= image.width - templ.width; ++x) {
            double sumI = 0;
            double sumII = 0;
            double dot = 0;
            for (int row = 0; row < templ.height; ++row) {
                for (int col = 0; col < templ.width; ++col) {
                    const double sample =
                        image.samples[static_cast<size_t>(y + row) * image.width +
                                      x + col];
                    const double pattern =
                        templ.samples[static_cast<size_t>(row) * templ.width + col];
                    sumI += sample;
                    sumII += sample * sample;
                    dot += sample * pattern;
                }
            }
            const double num =
                dot - (sumI * sumT) / static_cast<double>(count);
            const double denI =
                sumII - (sumI * sumI) / static_cast<double>(count);
            const double score = (denT > 1e-8 && denI > 1e-8)
                                     ? num / std::sqrt(denT * denI)
                                     : 0;
            if (score > bestBrute) {
                bestBrute = score;
                bruteX = x;
                bruteY = y;
            }
        }
    }
    inventory_match::MatchOptions exact;
    exact.scales = {1};
    exact.forceFactor = 1;
    const inventory_match::MatchResult found =
        inventory_match::matchGray(image, templ, exact);
    check(found.found && found.leftX == bruteX && found.leftY == bruteY &&
              std::fabs(found.score - bestBrute) < 1e-6 && bruteX == kPasteX &&
              bruteY == kPasteY && found.score > 0.99,
          "TM_CCOEFF_NORMED lands on the pasted template");

    int scanChecks = 0;
    inventory_match::MatchOptions interrupted = exact;
    interrupted.canContinue = [&] { return ++scanChecks < 5; };
    check(!inventory_match::matchGray(image, templ, interrupted).found &&
              scanChecks == 5,
          "a cancelled scan does not return a partial click match");

    inventory_match::GrayImage flat = templ;
    for (double& sample : flat.samples) sample = 5;
    check(!inventory_match::matchGray(image, flat, exact).found,
          "a flat template is not a click");

    inventory_match::GrayImage bright = image;
    for (double& sample : bright.samples) sample += 40;
    const inventory_match::MatchResult shifted =
        inventory_match::matchGray(bright, templ, exact);
    check(shifted.found && shifted.leftX == kPasteX &&
              shifted.leftY == kPasteY && shifted.score > 0.99,
          "a brightness shift does not move the peak");

    const inventory_match::GrayImage doubled =
        inventory_match::detail::resizeGray(templ, templ.width * 2,
                                            templ.height * 2);
    inventory_match::GrayImage scaledCanvas =
        template_match_checks_detail::makePattern(70, 50, 9);
    template_match_checks_detail::paint(scaledCanvas, doubled, 11, 6);
    inventory_match::MatchOptions scaledOptions;
    scaledOptions.scales = {1.0, 2.0};
    scaledOptions.forceFactor = 1;
    const inventory_match::MatchResult scaled =
        inventory_match::matchGray(scaledCanvas, templ, scaledOptions);
    check(scaled.found && std::fabs(scaled.leftX - 11) <= 1 &&
              std::fabs(scaled.leftY - 6) <= 1 && scaled.score > 0.95,
          "a doubled control is found at the matching scale");

    inventory_match::MatchResult peak;
    peak.found = true;
    peak.score = 0.97;
    peak.centerX = 50;
    peak.centerY = 20;
    InventoryPoint saved;
    saved.set = true;
    saved.x = 0.1;
    saved.y = 0.1;
    const inventory_match::ClickDecision matched =
        inventory_match::decideClick(peak, 100, 80, 200, 160, saved);
    check(matched.kind == inventory_match::ClickKind::Match && matched.x == 100 &&
              matched.y == 40,
          "a live peak is mapped onto the client and ignores the saved point");

    inventory_match::MatchResult missed;
    const inventory_match::ClickDecision fallback =
        inventory_match::decideClick(missed, 100, 80, 100, 80, saved);
    check(fallback.kind == inventory_match::ClickKind::Calibrated &&
              fallback.x == 10 && fallback.y == 8,
          "a miss clicks the manual calibration for that control");
    InventoryPoint empty;
    const inventory_match::ClickDecision stopped =
        inventory_match::decideClick(missed, 100, 80, 100, 80, empty);
    check(stopped.kind == inventory_match::ClickKind::Stop,
          "a miss without calibration does not click");

    const std::string slotMiss = inventory_match::inventoryMissStatus(
        auto_items::InventoryControl::FirstSlot);
    check(slotMiss.find("找不到") != std::string::npos &&
              slotMiss.find("第一格") != std::string::npos &&
              slotMiss.find("校準背包") != std::string::npos,
          "a missed control tells the user to calibrate");
    check(std::string(inventory_match::kCaptureMissStatus).find("校準背包") !=
                  std::string::npos &&
              std::string(inventory_match::kTemplateMissStatus).find("範本") !=
                  std::string::npos,
          "capture and template failures stay on the calibrate fallback");

    const inventory_match::ControlPolicy slot =
        inventory_match::policyFor(auto_items::InventoryControl::FirstSlot);
    const inventory_match::ControlPolicy search =
        inventory_match::policyFor(auto_items::InventoryControl::Search);
    const inventory_match::ControlPolicy open =
        inventory_match::policyFor(auto_items::InventoryControl::Open);
    check(slot.preferTopLeft && !slot.anchorOnly &&
              std::string(slot.fileName) == "firstSlot.png",
          "the first slot matches corner brackets and prefers the upper cell");
    check(!search.anchorOnly && search.anchorW > 0 &&
              std::string(search.fileName) == "search.png",
          "search keeps a stable anchor for when the placeholder text changes");
    check(open.searchLeftStrip && !slot.searchLeftStrip &&
              !search.searchLeftStrip,
          "only the backpack icon is limited to the left sidebar");

    std::vector<std::uint8_t> blank(16 * 16 * 4, 0);
    const inventory_match::GrayImage captured =
        inventory_match::grayFromBgra(blank.data(), 16, 16, 64);
    check(captured.mask.empty(),
          "a capture with empty alpha is not treated as a masked template");
    std::vector<std::uint8_t> solid(16 * 16 * 4, 255);
    const inventory_match::GrayImage opaque =
        inventory_match::grayFromBgra(solid.data(), 16, 16, 64);
    check(opaque.mask.empty(), "an opaque image keeps every pixel");

    std::vector<std::uint8_t> authored(16 * 16 * 4, 0);
    auto putChrome = [&](int x, int y, int value) {
        const size_t pixel = (static_cast<size_t>(y) * 16 + x) * 4;
        authored[pixel] = static_cast<std::uint8_t>(value);
        authored[pixel + 1] = static_cast<std::uint8_t>(value);
        authored[pixel + 2] = static_cast<std::uint8_t>(value);
        authored[pixel + 3] = 255;
    };
    for (int x = 2; x < 8; ++x) {
        putChrome(x, 2, 255);
        putChrome(x, 3, 190);
    }
    for (int y = 4; y < 10; ++y) {
        putChrome(2, y, 255);
        putChrome(3, y, 170);
    }
    const inventory_match::GrayImage chrome =
        inventory_match::grayFromBgra(authored.data(), 16, 16, 64);
    int kept = 0;
    for (std::uint8_t bit : chrome.mask) kept += bit != 0 ? 1 : 0;
    check(kept > 12 && kept < 16 * 16,
          "transparent fill is left out of the template");

    auto sceneWithFill = [&](int fill) {
        std::vector<std::uint8_t> scene(16 * 16 * 4, 255);
        for (int y = 0; y < 16; ++y) {
            for (int x = 0; x < 16; ++x) {
                const size_t pixel = (static_cast<size_t>(y) * 16 + x) * 4;
                if (authored[pixel + 3] > 128) {
                    scene[pixel] = authored[pixel];
                    scene[pixel + 1] = authored[pixel + 1];
                    scene[pixel + 2] = authored[pixel + 2];
                } else {
                    scene[pixel] = static_cast<std::uint8_t>(fill);
                    scene[pixel + 1] = static_cast<std::uint8_t>(fill / 3);
                    scene[pixel + 2] = 20;
                }
                scene[pixel + 3] = 255;
            }
        }
        return inventory_match::grayFromBgra(scene.data(), 16, 16, 64);
    };
    inventory_match::MatchOptions exactFill;
    exactFill.scales = {1};
    exactFill.forceFactor = 1;
    const inventory_match::MatchResult greenHit =
        inventory_match::matchGray(sceneWithFill(180), chrome, exactFill);
    const inventory_match::MatchResult nightHit =
        inventory_match::matchGray(sceneWithFill(12), chrome, exactFill);
    check(greenHit.found && nightHit.found && greenHit.score > 0.95 &&
              nightHit.score > 0.95 && greenHit.leftX == 0 && nightHit.leftX == 0,
          "fill color is ignored when the template keeps only the white pixels");
}
