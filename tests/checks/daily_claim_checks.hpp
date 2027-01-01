#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <vector>

#include "../../src/automation/DailyClaim.hpp"

template <typename Check>
void dailyClaimChecks(Check check, const std::uint8_t* claim, int claimW,
                      int claimH, const std::uint8_t* fg0, int fg0W, int fg0H,
                      const std::uint8_t* fg3, int fg3W, int fg3H,
                      const std::uint8_t* henry, int henryW, int henryH,
                      const std::uint8_t* closeGlyph, int closeW, int closeH,
                      const std::uint8_t* closeRef, int closeRefW,
                      int closeRefH, const std::uint8_t* claimed,
                      int claimedW, int claimedH) {
    check(daily_claim::kClaimMinimumScore == 0.75 &&
              daily_claim::kClaimUiWaitMs == 400,
          "claim score threshold is 0.75 and the wait is 400ms");
    const inventory_match::GrayImage templ =
        claim == nullptr
            ? inventory_match::GrayImage{}
            : inventory_match::grayFromBgra(claim, claimW, claimH, claimW * 4);
    check(inventory_match::hasMask(templ) && templ.width == 122 &&
              templ.height == 19,
          "claim template keeps the border and the word, and ignores fill");

    const daily_claim::ClaimClick tall =
        daily_claim::decideClaimClick(fg0, fg0W, fg0H, fg0W * 4, templ);
    check(tall.click && tall.score >= daily_claim::kClaimMinimumScore &&
              std::abs(tall.x - 400) <= 1 && std::abs(tall.y - 394) <= 1,
          "800x1360 claim click is the button center");

    const daily_claim::ClaimClick wide =
        daily_claim::decideClaimClick(fg3, fg3W, fg3H, fg3W * 4, templ);
    check(wide.click && wide.score >= daily_claim::kClaimMinimumScore &&
              std::abs(wide.x - 400) <= 1 && std::abs(wide.y - 352) <= 2,
          "800x599 claim click stays on the button");

    const daily_claim::ClaimClick scaled =
        daily_claim::decideClaimClick(henry, henryW, henryH, henryW * 4, templ);
    check(scaled.click && std::abs(scaled.x - 644) <= 2 &&
              std::abs(scaled.y - 386) <= 2,
          "a larger daily-rewards crop still clicks Claim");

    std::vector<std::uint8_t> cleared(fg0, fg0 + static_cast<size_t>(fg0W) * fg0H * 4);
    for (int y = 360; y < 430 && y < fg0H; ++y) {
        for (int x = 300; x < 500 && x < fg0W; ++x) {
            const size_t index = (static_cast<size_t>(y) * fg0W + x) * 4;
            cleared[index] = 0;
            cleared[index + 1] = 0;
            cleared[index + 2] = 0;
            cleared[index + 3] = 255;
        }
    }
    const daily_claim::ClaimClick missing = daily_claim::decideClaimClick(
        cleared.data(), fg0W, fg0H, fg0W * 4, templ);
    check(!missing.click, "a frame with the button removed is a skip");

    std::vector<std::uint8_t> shifted = cleared;
    for (int y = 0; y < 19; ++y) {
        const size_t target = (static_cast<size_t>(384 + y) * fg0W + 4) * 4;
        const size_t original =
            (static_cast<size_t>(384 + y) * fg0W + 339) * 4;
        std::copy_n(fg0 + original, static_cast<size_t>(122) * 4,
                    shifted.data() + target);
    }
    const daily_claim::ClaimClick offCenter = daily_claim::decideClaimClick(
        shifted.data(), fg0W, fg0H, fg0W * 4, templ);
    check(!offCenter.click, "a claim button away from center is a skip");

    const daily_claim::ClaimClick noTemplate = daily_claim::decideClaimClick(
        fg0, fg0W, fg0H, fg0W * 4, inventory_match::GrayImage{});
    check(!noTemplate.click, "a missing claim template is a skip");

    std::vector<std::uint8_t> tiny(64 * 64 * 4, 0);
    const daily_claim::ClaimClick small = daily_claim::decideClaimClick(
        tiny.data(), 32, 32, 32 * 4, templ);
    check(!small.click, "a tiny client is a skip");

    check(daily_claim::kCloseMinimumScore == 0.70,
          "close score threshold is 0.70");
    const inventory_match::GrayImage closeTempl =
        closeGlyph == nullptr
            ? inventory_match::GrayImage{}
            : inventory_match::grayFromBgra(closeGlyph, closeW, closeH,
                                            closeW * 4);
    check(inventory_match::hasMask(closeTempl) && closeTempl.width == 24 &&
              closeTempl.height == 23,
          "close template is the tight X");
    const daily_claim::ClaimClick closeHit = daily_claim::decideCloseClick(
        closeRef, closeRefW, closeRefH, closeRefW * 4, closeTempl);
    check(closeHit.click && closeHit.score >= daily_claim::kCloseMinimumScore &&
              std::abs(closeHit.x - 1256) <= 8 &&
              std::abs(closeHit.y - 36) <= 8,
          "the daily rewards reference clicks the close X");
    const auto tallClose = daily_claim::decideCloseClick(
        fg0, fg0W, fg0H, fg0W * 4, closeTempl);
    const auto shortClose = daily_claim::decideCloseClick(
        fg3, fg3W, fg3H, fg3W * 4, closeTempl);
    check(tallClose.click && std::abs(tallClose.x - 592) <= 2 &&
              std::abs(tallClose.y - 281) <= 2,
          "the tall Roblox capture targets the modal X over sidebar icons");
    check(shortClose.click && std::abs(shortClose.x - 592) <= 2 &&
              std::abs(shortClose.y - 240) <= 2,
          "the short Roblox capture targets the shifted modal X");
    std::vector<std::uint8_t> noModal(
        static_cast<size_t>(800) * 681 * 4, 0);
    for (int y = 0; y < closeH && closeGlyph; ++y) {
        std::copy_n(closeGlyph + static_cast<size_t>(y) * closeW * 4,
                    closeW * 4, noModal.data() + (100 + y) * 800 * 4 + 30 * 4);
    }
    const daily_claim::ClaimClick closeMiss = daily_claim::decideCloseClick(
        noModal.data(), 800, 681, 800 * 4, closeTempl);
    check(!closeMiss.click, "an X-shaped glyph without the modal is a skip");

    if (!claimed || !fg3 || fg3W != 800 || fg3H != 599 ||
        claimedW != 56 || claimedH != 12) return;
    const auto claimedTempl = inventory_match::grayFromBgra(
        claimed, claimedW, claimedH, claimedW * 4);
    using daily_claim::RewardAction;
    const auto assertClaimFirst = [&](const std::uint8_t* frame, int width,
                                      int height, const auto& expected) {
        const auto decision = daily_claim::decideRewardClick(
            frame, width, height, width * 4, templ, claimedTempl, closeTempl, false);
        check(decision.action == RewardAction::Claim &&
                  decision.target.x == expected.x && decision.target.y == expected.y,
              "the first action on the unclaimed fixture targets Claim at its center");
    };
    assertClaimFirst(fg0, fg0W, fg0H, tall);
    assertClaimFirst(fg3, fg3W, fg3H, wide);
    assertClaimFirst(henry, henryW, henryH, scaled);

    const auto decide = [&](const std::uint8_t* frame, bool claimSent) {
        return daily_claim::decideRewardClick(frame, fg3W, fg3H, fg3W * 4,
                                              templ, claimedTempl, closeTempl,
                                              claimSent);
    };
    const auto awaitingClaim = decide(fg3, true);
    check(awaitingClaim.action == RewardAction::Wait && awaitingClaim.modalVisible,
          "an already sent Claim cannot dismiss a still-unclaimed modal");

    std::vector<std::uint8_t> label(fg3, fg3 + static_cast<size_t>(fg3W) * fg3H * 4);
    for (int y = 0; y < claimedH; ++y) {
        for (int x = 0; x < claimedW; ++x) {
            const auto green = claimed[(static_cast<size_t>(y) * claimedW + x) * 4];
            auto* pixel = label.data() + ((347 + y) * fg3W + 372 + x) * 4;
            pixel[0] = 0;
            pixel[1] = green;
            pixel[2] = 0;
        }
    }
    const auto collected = decide(label.data(), false);
    check(collected.action == RewardAction::Close && collected.modalVisible &&
              std::abs(collected.target.x - 592) <= 2 &&
              std::abs(collected.target.y - 240) <= 2,
          "the Claimed! label permits closing a verified Daily Rewards modal");

    const auto unverified = daily_claim::decideRewardClick(
        label.data(), fg3W, fg3H, fg3W * 4, templ, {}, closeTempl, true);
    check(unverified.action == RewardAction::Wait && unverified.modalVisible,
          "a missing Claimed! template cannot authorize X");
}
