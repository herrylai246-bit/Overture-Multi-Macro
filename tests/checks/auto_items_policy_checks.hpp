#pragma once

#include <cmath>
#include <string>
#include <vector>

#include "../../src/automation/AutoItemsPolicy.hpp"
#include "../../src/detection/BiomeCatalog.hpp"
#include "../../src/common/Json.hpp"

// Shared by the Windows suite and the standalone Linux driver.
template <typename Check>
void autoItemsPolicyChecks(Check check) {
    check(!auto_items::blockedByAccountMode(false),
          "multi mode can start auto items");
    check(!auto_items::blockedByAccountMode(true),
          "single mode can start auto items");
    check(!auto_items::startBlockedByLayout(false) &&
              !auto_items::startBlockedByLayout(true),
          "auto items start without a saved backpack layout");

    check(!auto_items::stoppedOnAccountModeChange(false, true),
          "switching to single does not stop auto items");
    check(!auto_items::stoppedOnAccountModeChange(true, false),
          "switching to multi does not stop auto items");
    check(!auto_items::stoppedOnAccountModeChange(false, false),
          "staying on multi does not stop auto items");
    check(!auto_items::stoppedOnAccountModeChange(true, true),
          "staying on single does not stop auto items");

    check(auto_items::biomesMatch("", "RAINY"),
          "blank weather matches any biome");
    check(auto_items::biomesMatch("", ""),
          "blank weather matches an unknown biome");
    check(auto_items::biomesMatch("Windy", "WINDY"),
          "weather match ignores case");
    check(!auto_items::biomesMatch("WINDY", "RAINY"),
          "different weather does not match");
    check(!auto_items::biomesMatch("WINDY", ""),
          "filled weather does not match an empty biome");
    check(auto_items::biomesMatchAny({}, "RAINY"),
          "no selected weather matches any biome");
    check(auto_items::biomesMatchAny({}, ""),
          "no selected weather matches an unknown biome");
    check(auto_items::biomesMatchAny({"WINDY", "RAINY"}, "rainy"),
          "one of the selected weathers matches");
    check(!auto_items::biomesMatchAny({"WINDY", "RAINY"}, "HELL"),
          "a weather outside the selection does not match");
    check(!auto_items::biomesMatchAny({"WINDY"}, ""),
          "a selection does not match an empty biome");
    check(auto_items::biomesMatchAny({"SAND STORM"}, "SANDSTORM"),
          "a wiki alias matches the selected weather");
    check(!auto_items::biomesMatchAny({"", "WINDY"}, "HELL"),
          "a blank entry does not widen a real selection");

    check(auto_items::biomeForProcess(10, {}, "WINDY") == "WINDY",
          "with no clients every window uses the fallback biome");
    const std::vector<auto_items::ClientBiome> clients = {
        {10, "RAINY", ""},
        {20, "", ""},
    };
    check(auto_items::biomeForProcess(10, clients, "WINDY") == "RAINY",
          "a known client uses its own biome");
    check(auto_items::biomeForProcess(20, clients, "WINDY").empty(),
          "a known client with no weather stays empty");
    check(auto_items::biomeForProcess(99, clients, "WINDY").empty(),
          "an unknown window does not inherit another client's biome");

    {
        using auto_items::StartupCheck;
        constexpr std::size_t frameBytes = 800 * 600 * 4;
        check(auto_items::startupCheck(false, 800, 600, frameBytes, false) ==
                  StartupCheck::RetryCapture,
              "a failed initial capture cannot skip Start and reach items");
        check(auto_items::startupCheck(true, 800, 600, frameBytes - 1, false) ==
                  StartupCheck::RetryCapture &&
                  auto_items::startupCheck(true, 0, 0, 0, false) ==
                      StartupCheck::RetryCapture,
              "an incomplete initial frame remains eligible for capture retry");
        check(auto_items::startupCheck(true, 800, 600, frameBytes, true) ==
                  StartupCheck::WaitForStart,
              "a captured title screen waits for Start before rewards or items");
        check(auto_items::startupCheck(true, 800, 600, frameBytes, false) ==
                  StartupCheck::ContinueToRewards,
              "a recovered valid frame without Play proceeds to rewards without inventory matching");
    }

    {
        const auto_items::ClientSession first{"101", "server-a", 1};
        const auto_items::ClientSession hopped{"101", "server-b", 2};
        const auto_items::ClientSession resetLog{"101", "server-a", 2};
        const auto_items::ClientSession otherAccount{"202", "server-a", 1};
        const std::vector<auto_items::ClientBiome> sessions = {
            {10, "RAINY", "101", "server-a", 1},
            {20, "WINDY", "202", "server-b", 5},
        };
        check(!auto_items::sessionChanged(
                  first, auto_items::sessionForProcess(10, sessions)),
              "a biome update in the same session keeps its queued item step");
        check(auto_items::sessionChanged(first, hopped) &&
                  auto_items::sessionChanged(first, resetLog),
              "a same-PID server hop or log reset cancels old session input");
        check(auto_items::sessionChanged(first, otherAccount) &&
                  auto_items::accountChanged(first, otherAccount),
              "an account identity change invalidates both input and use history");
        check(!auto_items::accountChanged(first, hopped),
              "a server hop keeps the same account's landed uses and cooldown");
        check(auto_items::sessionChanged({}, first) &&
                  !auto_items::accountChanged({}, first),
              "first learned session identity rechecks Start without discarding uses");
        check(!auto_items::sessionChanged(first, {}) &&
                  !auto_items::sessionChanged(
                      first, auto_items::sessionForProcess(99, sessions)),
              "missing log context does not invent an account or server change");

        auto remembered = first;
        auto_items::rememberSession(remembered, {});
        check(!auto_items::sessionChanged(remembered, first),
              "a transient empty snapshot does not forget known session identity");
        auto_items::rememberSession(remembered, hopped);
        check(!auto_items::sessionChanged(remembered, hopped),
              "after checking the new session its remaining item work can resume");
        check(!auto_items::accountChanged(remembered, {"", "", 3}),
              "a log reset with no account yet does not discard known use history");
    }

    const AutoItemSlot strange = auto_items::strangeControllerDefault();
    const AutoItemSlot randomizer = auto_items::biomeRandomizerDefault();
    check(!strange.enabled && strange.itemName == "Strange Controller" &&
              strange.quantity == 1 &&
              strange.intervalSeconds == auto_items::kStrangeControllerIntervalSec &&
              strange.biomes.empty() && strange.accountUserIds.empty(),
          "Strange Controller defaults to 20 minutes for every account and weather");
    check(!randomizer.enabled && randomizer.itemName == "Biome Randomizer" &&
              randomizer.quantity == 1 && randomizer.biomes.empty() &&
              randomizer.intervalSeconds ==
                  auto_items::kBiomeRandomizerIntervalSec,
          "Biome Randomizer defaults to 35 minutes and any weather");
    check(auto_items::normalizeInterval(
              auto_items::kStrangeControllerIntervalSec) == 20 * 60,
          "the 20 minute reference is inside the interval clamp");
    check(auto_items::normalizeInterval(
              auto_items::kBiomeRandomizerIntervalSec) == 35 * 60,
          "the 35 minute reference is inside the interval clamp");
    check(auto_items::normalizeQuantity(0) == 1, "quantity below 1 becomes 1");
    check(auto_items::normalizeQuantity(100) == auto_items::kMaxQuantity,
          "quantity above 99 becomes 99");
    check(auto_items::normalizeItemName("  Biome Randomizer  ") ==
              "Biome Randomizer",
          "item names are trimmed");
    check(auto_items::normalizeItemName("   ").empty(),
          "a whitespace item name is empty");

    {
        AutoItemSlot placeholder;
        placeholder.enabled = false;
        placeholder.itemName = "   ";
        AutoItemSlot switchedOn = placeholder;
        switchedOn.enabled = true;
        check(!auto_items::hasConfiguredAutoItem({}) &&
                  !auto_items::hasConfiguredAutoItem(
                      {placeholder, switchedOn}),
              "empty and blank rows are not configured items");
        AutoItemSlot disabledNamed;
        disabledNamed.enabled = false;
        disabledNamed.itemName = "Luck Potion";
        AutoItemSlot enabledNamed = disabledNamed;
        enabledNamed.enabled = true;
        check(!auto_items::hasEnabledAutoItem({}) &&
                  !auto_items::hasEnabledAutoItem({placeholder, switchedOn}) &&
                  !auto_items::hasEnabledAutoItem({disabledNamed}) &&
                  auto_items::hasEnabledAutoItem({disabledNamed, enabledNamed}),
              "macro start runs only an enabled row with a name");
        const std::vector<AutoItemSlot> seeded =
            auto_items::editorSlots({placeholder, switchedOn});
        check(seeded.size() == 2 &&
                  seeded[0].itemName == strange.itemName &&
                  !seeded[0].enabled &&
                  seeded[0].intervalSeconds == strange.intervalSeconds &&
                  seeded[0].quantity == strange.quantity &&
                  seeded[1].itemName == randomizer.itemName &&
                  !seeded[1].enabled &&
                  seeded[1].intervalSeconds == randomizer.intervalSeconds,
              "blank placeholders open as Strange Controller and Biome Randomizer");
        const std::vector<AutoItemSlot> fromEmpty = auto_items::editorSlots({});
        check(fromEmpty.size() == 2 &&
                  fromEmpty[0].itemName == "Strange Controller" &&
                  fromEmpty[1].itemName == "Biome Randomizer",
              "an empty list opens as the two default items");
        AutoItemSlot namedOff;
        namedOff.enabled = false;
        namedOff.itemName = "Off Item";
        const std::vector<AutoItemSlot> kept =
            auto_items::editorSlots({namedOff, placeholder});
        check(kept.size() == 2 && kept[0].itemName == "Off Item" &&
                  !kept[0].enabled && kept[1].itemName == "   ",
              "a turned-off named row stays, and so do blank rows beside it");
    }

    check(!auto_items::inventoryVirtualKeyAllowed('1'),
          "hotbar digit 1 is not an inventory key");
    check(!auto_items::inventoryVirtualKeyAllowed('9'),
          "hotbar digit 9 is not an inventory key");
    check(!auto_items::inventoryVirtualKeyAllowed('0'),
          "digit 0 is not an inventory key");
    check(auto_items::inventoryVirtualKeyAllowed(
              auto_items::kInventoryKeyBackspace),
          "backspace may clear the search box");
    check(auto_items::inventoryVirtualKeyAllowed(
              auto_items::kInventoryKeyControl),
          "control may select the search text");
    check(auto_items::inventoryVirtualKeyAllowed(
              auto_items::kInventoryKeySelectAll),
          "A may select the search text");
    check(auto_items::kSearchClearBackspaces >=
              static_cast<int>(std::string("Biome Randomizer").size()),
          "search clear deletes a previous item name");

    AutoItemSlot windy = strange;
    windy.enabled = true;
    windy.intervalSeconds = 60;
    windy.biomes = {"WINDY"};
    windy.accountUserIds = {"1"};
    AutoItemSlot always = randomizer;
    always.enabled = true;
    always.intervalSeconds = 60;
    always.quantity = 2;
    always.accountUserIds.clear();
    AutoItemSlot off = always;
    off.enabled = false;
    off.itemName = "Off Item";
    AutoItemSlot nameless = always;
    nameless.itemName = "   ";
    AutoItemSlot subset = always;
    subset.itemName = "Subset Only";
    subset.accountUserIds = {"2"};
    AutoItemSlot extra = always;
    extra.itemName = "Fifth";
    std::vector<AutoItemSlot> slots = {windy, always, off, nameless, subset,
                                       extra};

    const std::vector<auto_items::Target> targets = {
        {10, "WINDY", "1"},
        {20, "RAINY", "2"},
        {30, "WINDY", ""},
        {10, "RAINY", "2"},
        {0, "WINDY", "1"},
    };
    const std::vector<auto_items::DueUse> due =
        auto_items::dueUses(slots, targets, {}, 0, false);

    auto count = [&](std::uint32_t processId, int slot, const char* name,
                     int quantity) {
        int matches = 0;
        for (const auto_items::DueUse& use : due) {
            if (use.processId == processId && use.slotIndex == slot &&
                use.itemName == name && use.quantity == quantity) {
                ++matches;
            }
        }
        return matches;
    };
    check(count(10, 0, "Strange Controller", 1) == 1,
          "the matching account and weather is due");
    check(count(20, 0, "Strange Controller", 1) == 0,
          "the wrong weather skips the slot");
    check(count(30, 0, "Strange Controller", 1) == 0,
          "an account filter skips a window with no user id");
    check(count(10, 1, "Biome Randomizer", 2) == 1,
          "an empty account list matches every window");
    check(count(20, 1, "Biome Randomizer", 2) == 1,
          "an empty account list matches the second account");
    check(count(30, 1, "Biome Randomizer", 2) == 1,
          "an empty account list matches an unmapped window");
    check(count(10, 2, "Off Item", 2) == 0, "disabled slots are never due");
    check(count(10, 3, "Biome Randomizer", 2) == 0,
          "a blank item name is never due");
    check(count(20, 4, "Subset Only", 2) == 1,
          "a row past the old four-slot cap is still due");
    check(count(10, 4, "Subset Only", 2) == 0,
          "an account subset on a later row still skips other accounts");
    check(count(30, 4, "Subset Only", 2) == 0,
          "an account subset on a later row skips a window with no user id");
    check(count(10, 5, "Fifth", 2) == 1,
          "another row past the old cap is due for the first window");
    check(count(20, 5, "Fifth", 2) == 1,
          "another row past the old cap is due for the second window");
    check(count(30, 5, "Fifth", 2) == 1,
          "an empty account list on a later row matches an unmapped window");
    check(count(0, 1, "Biome Randomizer", 2) == 0,
          "a zero process id is never a target");
    check(due.size() == 8, "duplicate process ids do not use twice");

    check(auto_items::selectSingleTarget(targets, 0, 0) == 0,
          "Single waits when multiple Roblox windows could be the target");
    check(auto_items::selectSingleTarget(targets, 0, 30) == 30,
          "Single selects the foreground Roblox window");
    check(auto_items::selectSingleTarget(targets, 30, 20) == 30,
          "Single sticks with its target when another Roblox window comes forward");
    check(auto_items::selectSingleTarget(targets, 99, 20) == 0,
          "a missing Single target does not silently switch to another account");
    check(auto_items::selectSingleTarget({targets[1]}, 0, 0) == 20,
          "Single can select the only available Roblox process");

    const std::vector<auto_items::Target> singleCandidates = {
        targets[4], targets[2], targets[0], targets[1],
    };
    const std::vector<auto_items::DueUse> single =
        auto_items::dueUses({windy, always}, singleCandidates, {}, 0, true);
    check(single.size() == 2 && single[0].processId == 30 &&
              single[0].itemName == "Strange Controller" &&
              single[1].processId == 30,
          "Single schedules only the selected window and ignores the account list");
    check(auto_items::dueUses({windy}, {targets[1], targets[0]}, {}, 0,
                              true).empty(),
          "Single does not switch targets to satisfy a row's weather filter");

    AutoItemSlot either = windy;
    either.itemName = "Either Weather";
    either.biomes = {"HELL", "RAINY"};
    either.accountUserIds.clear();
    const std::vector<auto_items::DueUse> eitherDue =
        auto_items::dueUses({either}, targets, {}, 0, false);
    int eitherRain = 0;
    int eitherWindy = 0;
    for (const auto_items::DueUse& use : eitherDue) {
        if (use.itemName != "Either Weather") continue;
        if (use.processId == 20) ++eitherRain;
        if (use.processId == 10 || use.processId == 30) ++eitherWindy;
    }
    check(eitherRain == 1 && eitherWindy == 0,
          "a weather selection matches only the chosen biomes");
    const std::vector<auto_items::Target> aliased = {{15, "SANDSTORM", "1"}};
    AutoItemSlot sand = either;
    sand.itemName = "Sand Item";
    sand.biomes = {"SAND STORM"};
    const std::vector<auto_items::DueUse> sandDue =
        auto_items::dueUses({sand}, aliased, {}, 0, true);
    check(sandDue.size() == 1 && sandDue[0].itemName == "Sand Item",
          "single mode matches a wiki alias of a selected weather");

    std::vector<auto_items::UseStamp> stamps;
    auto_items::noteSuccess(stamps, 10, 0, 1000);
    const std::vector<auto_items::Target> one = {{10, "WINDY", "1"}};
    const std::vector<AutoItemSlot> windyOnly = {windy};
    check(auto_items::dueUses(windyOnly, one, stamps, 1000 + 59999, false)
              .empty(),
          "a slot waits out its interval after a successful use");
    const std::vector<auto_items::DueUse> again =
        auto_items::dueUses(windyOnly, one, stamps, 1000 + 60000, false);
    check(again.size() == 1 && again[0].itemName == "Strange Controller" &&
              again[0].quantity == 1,
          "a slot is due again when the interval elapses");

    AutoItemSlot shortInterval = windy;
    shortInterval.intervalSeconds = 1;
    check(auto_items::dueUses({shortInterval}, one, stamps, 1000 + 4999, false)
              .empty(),
          "intervals shorter than five seconds are treated as five");
    check(auto_items::dueUses({shortInterval}, one, stamps, 1000 + 5000, false)
                  .size() == 1,
          "the five-second floor is due at five seconds");

    std::vector<auto_items::UseStamp> missed;
    auto_items::noteMiss(missed, 10, 0, 1000);
    check(auto_items::dueUses(windyOnly, one, missed, 1000 + 29999, false)
              .empty(),
          "a miss waits out the retry delay");
    check(auto_items::dueUses(windyOnly, one, missed,
                              1000 + auto_items::kRetrySeconds * 1000, false)
                  .size() == 1,
          "a miss is due again after the retry delay");

    std::vector<auto_items::UseStamp> recovered;
    auto_items::noteMiss(recovered, 10, 0, 20000);
    auto_items::noteSuccess(recovered, 10, 0, 30000);
    check(auto_items::dueUses({shortInterval}, one, recovered, 35000, false)
                  .size() == 1,
          "a successful use clears an earlier miss");

    AutoItemSlot tracked = windy;
    tracked.runtimeId = 71;
    tracked.quantity = 3;
    const auto trackedDue = auto_items::dueUses({tracked}, one, {}, 0, false);
    check(trackedDue.size() == 1 && trackedDue[0].rowId == tracked.runtimeId &&
              trackedDue[0].quantity == 3 && trackedDue[0].requestedQuantity == 3,
          "a scheduled batch captures the row identity and requested quantity");
    if (!trackedDue.empty()) {
        const auto_items::DueUse& batch = trackedDue[0];
        check(auto_items::dueUseStillEligible(tracked, batch, one[0], false),
              "unchanged enabled settings can execute the scheduled row");
        AutoItemSlot changed = tracked;
        changed.enabled = false;
        check(!auto_items::dueUseStillEligible(changed, batch, one[0], false),
              "turning a row off invalidates previously scheduled clicks");
        changed = tracked;
        changed.runtimeId = 72;
        check(!auto_items::dueUseStillEligible(changed, batch, one[0], false),
              "a different row with the same name cannot run stale clicks");
        changed = tracked;
        changed.itemName = "Luck Potion";
        check(!auto_items::dueUseStillEligible(changed, batch, one[0], false),
              "changing the item name invalidates its queued clicks");
        check(!auto_items::dueUseStillEligible(
                  tracked, batch, {10, "RAINY", "1"}, false) &&
                  !auto_items::dueUseStillEligible(
                      tracked, batch, {10, "WINDY", "2"}, false),
              "a queued click must still satisfy live weather and account filters");

        std::vector<auto_items::UseStamp> partial;
        auto_items::noteLandedUse(partial, batch, 1, 1000);
        auto_items::noteMiss(partial, batch, 2000);
        const auto retryAt = 2000 + auto_items::kRetrySeconds * 1000;
        check(auto_items::dueUses({tracked}, one, partial, retryAt - 1, false)
                  .empty(),
              "a partially completed batch waits before retrying");
        const auto retry =
            auto_items::dueUses({tracked}, one, partial, retryAt, false);
        check(retry.size() == 1 && retry[0].quantity == 2 &&
                  retry[0].requestedQuantity == 3,
              "after one of three clicks lands, the retry schedules only two");
        const auto moved = auto_items::dueUses({off, tracked}, one, partial,
                                               retryAt, false);
        check(moved.size() == 1 && moved[0].slotIndex == 1 &&
                  moved[0].quantity == 2,
              "moving a row preserves its own remaining quantity");
        changed = tracked;
        changed.runtimeId = 72;
        const auto replacement =
            auto_items::dueUses({changed}, one, partial, retryAt, false);
        check(replacement.size() == 1 && replacement[0].quantity == 3,
              "a replacement row does not inherit a previous row's clicks");

        changed = tracked;
        changed.enabled = false;
        check(auto_items::dueUses({changed}, one, partial, retryAt, false)
                  .empty(),
              "turning the row off suppresses the partial retry");
        const auto unaffected = auto_items::dueUses(
            {tracked}, {{20, "WINDY", "1"}}, partial, retryAt, false);
        check(unaffected.size() == 1 && unaffected[0].quantity == 3,
              "another Roblox process keeps its full requested quantity");
        if (!retry.empty()) {
            auto_items::noteLandedUse(partial, retry[0], 1, retryAt);
            const auto finalRetry =
                auto_items::dueUses({tracked}, one, partial, retryAt, false);
            check(finalRetry.size() == 1 && finalRetry[0].quantity == 1,
                  "a second interruption preserves both clicks already sent");
            auto_items::noteLandedUse(partial, retry[0], 2, retryAt + 1000);
            const auto nextAt = retryAt + 1000 + tracked.intervalSeconds * 1000;
            check(auto_items::dueUses({tracked}, one, partial, nextAt - 1,
                                      false).empty(),
                  "finishing the remaining clicks starts the normal cooldown");
            const auto next =
                auto_items::dueUses({tracked}, one, partial, nextAt, false);
            check(next.size() == 1 && next[0].quantity == 3,
                  "the next interval starts a fresh batch of the full quantity");
        }
    }

    const std::vector<std::string> ordered = {"10", "20", "30"};
    const auto allLabel =
        auto_items::accountSelectionLabel({}, ordered);
    check(allLabel.all &&
              auto_items::formatAccountSelection(allLabel) == "全部",
          "no account ids means all accounts");
    const auto subsetLabel =
        auto_items::accountSelectionLabel({"30", "10"}, ordered);
    check(!subsetLabel.all && subsetLabel.numbers.size() == 2 &&
              subsetLabel.numbers[0] == 1 && subsetLabel.numbers[1] == 3 &&
              auto_items::formatAccountSelection(subsetLabel) == "1,3",
          "account numbers follow the current account order");
    const auto missing =
        auto_items::accountSelectionLabel({"999"}, ordered);
    check(!missing.all && missing.numbers.empty() &&
              auto_items::formatAccountSelection(missing) == "沒有符合條件的帳戶",
          "a deleted account does not widen back to all");

    std::vector<std::string> ids = {" 20 ", "20", "x", "", "30"};
    auto_items::normalizeAccountUserIds(ids);
    check(ids.size() == 2 && ids[0] == "20" && ids[1] == "30",
          "account ids are trimmed, numeric, and unique");

    check(auto_items::formatBiomeSelection({}) == "任何",
          "no selected weather is shown as any");
    check(auto_items::formatBiomeSelection({"WINDY"}) == "WINDY",
          "one weather is shown by name");
    check(auto_items::formatBiomeSelection({"WINDY", "RAINY"}) == "WINDY, RAINY",
          "several weathers are shown in order");

    std::vector<std::string> wikiNames;
    for (const BiomeProfile& profile : BiomeCatalog::pickerProfiles()) {
        wikiNames.push_back(profile.name);
    }
    const size_t wikiCount = wikiNames.size();
    std::vector<std::string> scrambled = {"windy", "SANDSTORM", "windy"};
    scrambled.insert(scrambled.end(), wikiNames.begin(), wikiNames.end());
    auto_items::normalizeBiomeNames(scrambled);
    check(scrambled.size() == wikiCount, "the picker keeps the full wiki list");
    bool wikiOrder = scrambled.size() == wikiCount;
    for (size_t i = 0; i < scrambled.size() && i < wikiCount; ++i) {
        if (scrambled[i] != BiomeCatalog::pickerProfiles()[i].name) wikiOrder = false;
    }
    check(wikiOrder, "selected weathers follow the wiki picker order");
    std::vector<std::string> withUnknown = {"nope", "RAINY", "sandstorm"};
    auto_items::normalizeBiomeNames(withUnknown);
    check(withUnknown.size() == 3 && withUnknown[0] == "RAINY" &&
              withUnknown[1] == "SAND STORM" && withUnknown[2] == "nope",
          "unknown weather stays selected after the wiki names");

    json::Value legacy;
    check(json::parse(
              R"({"enabled":true,"keyDigit":4,"itemName":" Strange Controller ","quantity":0,"intervalSeconds":1,"biome":"WINDY","accounts":["20","20"," 30 "]})",
              legacy),
          "a slot payload parses");
    const AutoItemSlot loaded = auto_items::slotFromJson(legacy);
    check(loaded.enabled && loaded.itemName == "Strange Controller" &&
              loaded.quantity == 1 && loaded.intervalSeconds == 5 &&
              loaded.biomes.size() == 1 && loaded.biomes[0] == "WINDY" &&
              loaded.accountUserIds.size() == 2 &&
              loaded.accountUserIds[0] == "20" &&
              loaded.accountUserIds[1] == "30",
          "saved slots keep name, quantity, interval, weather, and accounts");
    const std::string dumped = auto_items::slotToJson(loaded).dump();
    check(dumped.find("keyDigit") == std::string::npos,
          "saved slots do not keep a hotbar digit");
    check(dumped.find("Strange Controller") != std::string::npos,
          "saved slots write the item name");
    check(dumped.find("\"biomes\":[\"WINDY\"]") != std::string::npos,
          "one selected weather is written as a list");

    json::Value picked;
    check(json::parse(
              R"({"biomes":["sandstorm","WINDY","WINDY","custom sky"],"biome":"HELL"})",
              picked),
          "a multi-weather payload parses");
    const AutoItemSlot pickedSlot = auto_items::slotFromJson(picked);
    check(pickedSlot.biomes.size() == 3 && pickedSlot.biomes[0] == "SAND STORM" &&
              pickedSlot.biomes[1] == "WINDY" &&
              pickedSlot.biomes[2] == "custom sky",
          "the biomes list wins over the legacy single weather");
    const std::string pickedDump = auto_items::slotToJson(pickedSlot).dump();
    check(pickedDump.find("SAND STORM") != std::string::npos &&
              pickedDump.find("WINDY") != std::string::npos &&
              pickedDump.find("custom sky") != std::string::npos &&
              pickedDump.find("\"biome\":\"\"") != std::string::npos,
          "several weathers stay in the list and clear the legacy field");

    json::Value cleared;
    check(json::parse(R"({"biomes":[],"biome":"HELL"})", cleared),
          "an explicit empty weather list parses");
    check(auto_items::slotFromJson(cleared).biomes.empty(),
          "an empty weather list stays any and ignores the legacy field");

    InventoryPoint corner =
        auto_items::normalizeClientPoint(100, 50, 1000, 500);
    const auto_items::ClientPixel pixel =
        auto_items::clientPixel(corner, 1000, 500);
    check(corner.set && pixel.valid && pixel.x == 100 && pixel.y == 50,
          "a calibrated point round-trips to the same client pixel");
    check(!auto_items::normalizeClientPoint(1000, 50, 1000, 500).set,
          "a cursor outside the client is not calibrated");
    InventoryPoint edge;
    edge.set = true;
    edge.x = 1;
    edge.y = 1;
    const auto_items::ClientPixel edgePixel =
        auto_items::clientPixel(edge, 1000, 500);
    check(edgePixel.valid && edgePixel.x == 999 && edgePixel.y == 499,
          "the far edge stays inside the client");

    json::Value points;
    check(json::parse(
              R"({"open":{"x":0.1,"y":0.2},"itemsTab":{"x":0.3,"y":0.2},"search":{"x":0.4,"y":0.25},"firstSlot":{"x":0.35,"y":0.4},"use":{"x":0.5,"y":0.7},"close":{"x":1,"y":0}})",
              points),
          "inventory points parse");
    const InventoryLayout layout = auto_items::layoutFromJson(points);
    check(auto_items::layoutReady(layout),
          "six inventory points are enough to run");
    json::Value missingClose = points;
    missingClose.set("close", json::Value());
    check(!auto_items::layoutReady(auto_items::layoutFromJson(missingClose)),
          "a missing close point is not ready");
    const auto use = auto_items::InventoryControl::Use;
    const auto calibratedUse = auto_items::inventoryClick(use, 1264, 681, layout);
    const auto calculatedUse = auto_items::inventoryClick(use, 1264, 681, {});
    const auto incompleteUse = auto_items::inventoryClick(
        use, 1264, 681, auto_items::layoutFromJson(missingClose));
    check(calibratedUse.valid && calibratedUse.x == 632 && calibratedUse.y == 476,
          "complete manual calibration supplies the Use click");
    check(calculatedUse.valid && calculatedUse.x == 448 && calculatedUse.y == 370 &&
              incompleteUse.x == calculatedUse.x && incompleteUse.y == calculatedUse.y,
          "uncalibrated or incomplete layouts use the calculated Use click");
    const InventoryLayout againLayout =
        auto_items::layoutFromJson(auto_items::layoutToJson(layout));
    check(againLayout.open.set && std::fabs(againLayout.open.x - 0.1) < 1e-9 &&
              std::fabs(againLayout.open.y - 0.2) < 1e-9 &&
              againLayout.close.set,
          "inventory points round-trip");

    const std::vector<auto_items::ItemRequest> requests = {
        {"Strange Controller", 1, 0},
        {"  Biome Randomizer ", 0, 1},
        {"   ", 4, 2},
    };
    const std::vector<auto_items::InventoryAction> plan =
        auto_items::inventorySessionPlan(requests);
    check(!auto_items::inventoryPlanPressesHotbar(plan),
          "the inventory plan has no hotbar press");

    size_t index = 0;
    auto click = [&](auto_items::InventoryControl control, int pause) {
        if (index >= plan.size()) return false;
        const auto_items::InventoryAction& action = plan[index++];
        return action.kind == auto_items::InventoryActionKind::Click &&
               action.control == control && action.pauseAfterMs == pause;
    };
    auto typed = [&](const char* text) {
        if (index >= plan.size()) return false;
        const auto_items::InventoryAction& action = plan[index++];
        return action.kind == auto_items::InventoryActionKind::ReplaceSearch &&
               action.text == text &&
               action.pauseAfterMs == auto_items::kPauseAfterSearchTextMs;
    };
    auto commit = [&](int slot) {
        if (index >= plan.size()) return false;
        const auto_items::InventoryAction& action = plan[index++];
        return action.kind == auto_items::InventoryActionKind::CommitItem &&
               action.slotIndex == slot;
    };
    check(auto_items::kPauseAfterOpenMs == 900, "open waits for the inventory panel");
    check(auto_items::kPauseAfterItemsTabMs == 450,
          "the items tab waits for its grid");
    check(auto_items::kPauseAfterSearchClickMs == 300,
          "search waits until the field has focus");
    check(auto_items::kPauseAfterSearchTextMs == 560,
          "typed search waits for results");
    check(auto_items::kPauseAfterSlotMs == 320, "the first slot waits for Use");
    check(auto_items::kPauseAfterUseMs == 640, "Use waits before the next click");
    check(auto_items::kClickHoldMs == 150, "the mouse button is held through the click");
    check(auto_items::kCursorSettleMs == 120,
          "the cursor settles before the button goes down");
    check(auto_items::kCursorPixelsPerSecond == 1700 &&
              auto_items::kCursorMinTravelMs == 180 &&
              auto_items::kCursorMaxTravelMs == 700,
          "cursor pace is 1700 px/s with a 180ms floor and a 700ms cap");
    check(auto_items::cursorTravelMs(0) == 180 &&
              auto_items::cursorTravelMs(600) == 352 &&
              auto_items::cursorTravelMs(4000) == 700,
          "cursor travel is paced and capped");
    check(auto_items::cursorTravelSteps(600) == 22 &&
              auto_items::cursorTravelSteps(80) >= 2,
          "a click moves in steps instead of one jump");
    check(click(auto_items::InventoryControl::Open, auto_items::kPauseAfterOpenMs),
          "the session opens inventory first");
    check(click(auto_items::InventoryControl::ItemsTab,
                auto_items::kPauseAfterItemsTabMs),
          "the session opens the items tab");
    check(click(auto_items::InventoryControl::Search,
                auto_items::kPauseAfterSearchClickMs),
          "the session clicks the search box");
    check(typed("Strange Controller"), "the session types the first item");
    check(click(auto_items::InventoryControl::FirstSlot,
                auto_items::kPauseAfterSlotMs),
          "the session clicks the first matching slot");
    check(click(auto_items::InventoryControl::Use, auto_items::kPauseAfterUseMs),
          "the session clicks Use");
    check(commit(0), "the first item counts only after Use");
    check(click(auto_items::InventoryControl::Search,
                auto_items::kPauseAfterSearchClickMs),
          "the next item clicks search again");
    check(typed("Biome Randomizer"), "a blank-padded name is typed trimmed");
    check(click(auto_items::InventoryControl::FirstSlot,
                auto_items::kPauseAfterSlotMs) &&
              click(auto_items::InventoryControl::Use,
                    auto_items::kPauseAfterUseMs),
          "quantity below 1 still uses the item once");
    check(commit(1), "the second item is committed");
    check(click(auto_items::InventoryControl::Close, 0) && index == plan.size(),
          "the session closes inventory once, and a blank name is skipped");

    const std::vector<auto_items::InventoryAction> oneUse =
        auto_items::inventoryItemPlan({"Strange Controller", 1, 3});
    int oneOpens = 0;
    int oneUses = 0;
    int oneCommits = 0;
    int oneCloses = 0;
    int oneCommitSlot = -1;
    for (const auto_items::InventoryAction& action : oneUse) {
        if (action.kind == auto_items::InventoryActionKind::Click &&
            action.control == auto_items::InventoryControl::Open) {
            ++oneOpens;
        }
        if (action.kind == auto_items::InventoryActionKind::Click &&
            action.control == auto_items::InventoryControl::Use) {
            ++oneUses;
        }
        if (action.kind == auto_items::InventoryActionKind::CommitItem) {
            ++oneCommits;
            oneCommitSlot = action.slotIndex;
        }
        if (action.kind == auto_items::InventoryActionKind::Click &&
            action.control == auto_items::InventoryControl::Close) {
            ++oneCloses;
        }
    }
    check(oneOpens == 1 && oneUses == 1 && oneCommits == 1 &&
              oneCommitSlot == 3 && oneCloses == 1 && !oneUse.empty() &&
              oneUse.front().control == auto_items::InventoryControl::Open &&
              oneUse.back().control == auto_items::InventoryControl::Close,
          "one Use is its own open, click, and close");
    const std::vector<auto_items::InventoryAction> nextUse =
        auto_items::inventoryItemPlan({"Biome Randomizer", 1, 4});
    check(!nextUse.empty() &&
              nextUse.front().kind == auto_items::InventoryActionKind::Click &&
              nextUse.front().control == auto_items::InventoryControl::Open,
          "the next Use starts its own step");

    const std::vector<auto_items::InventoryAction> many =
        auto_items::inventorySessionPlan({{"Strange Controller", 100, 0}});
    int uses = 0;
    for (const auto_items::InventoryAction& action : many) {
        if (action.kind == auto_items::InventoryActionKind::Click &&
            action.control == auto_items::InventoryControl::Use) {
            ++uses;
        }
    }
    check(uses == auto_items::kMaxQuantity,
          "one cycle uses at most 99 of an item");
    check(auto_items::inventorySessionPlan({{"  ", 2, 0}}).empty(),
          "an empty name does not open inventory");

    const auto openPoint =
        auto_items::viewportProportion(auto_items::InventoryControl::Open);
    const auto itemsPoint =
        auto_items::viewportProportion(auto_items::InventoryControl::ItemsTab);
    const auto searchPoint =
        auto_items::viewportProportion(auto_items::InventoryControl::Search);
    const auto slotPoint =
        auto_items::viewportProportion(auto_items::InventoryControl::FirstSlot);
    const auto usePoint =
        auto_items::viewportProportion(auto_items::InventoryControl::Use);
    const auto closePoint =
        auto_items::viewportProportion(auto_items::InventoryControl::Close);
    check(openPoint.set && std::fabs(openPoint.x - 0.016) < 1e-12 &&
              std::fabs(openPoint.y - 0.480) < 1e-12 && openPoint.x < 0.05,
          "open is the left-sidebar proportion");
    check(itemsPoint.set && std::fabs(itemsPoint.x - 0.662) < 1e-12 &&
              std::fabs(itemsPoint.y - 0.310) < 1e-12,
          "items tab uses the shared proportion");
    check(searchPoint.set && std::fabs(searchPoint.x - 0.424) < 1e-12 &&
              std::fabs(searchPoint.y - 0.339) < 1e-12,
          "search uses the field proportion");
    check(slotPoint.set && std::fabs(slotPoint.x - 0.436) < 1e-12 &&
              std::fabs(slotPoint.y - 0.432) < 1e-12,
          "first slot is the items-grid proportion");
    check(usePoint.set && std::fabs(usePoint.x - 0.355) < 1e-12 &&
              std::fabs(usePoint.y - 0.545) < 1e-12,
          "use is the items-detail proportion");
    check(closePoint.set && std::fabs(closePoint.x - 0.732) < 1e-12 &&
              std::fabs(closePoint.y - 0.279) < 1e-12,
          "close uses the shared proportion");

    const auto hd = auto_items::gameViewport(1920, 1080);
    const auto qhd = auto_items::gameViewport(2560, 1440);
    const auto verified = auto_items::gameViewport(2559, 1390);
    check(hd.valid && hd.originX == 0 && hd.originY == 0 && hd.width == 1920 &&
              hd.height == 1080 && qhd.valid && qhd.originX == 0 &&
              qhd.originY == 0 && qhd.width == 2560 && qhd.height == 1440,
          "1080p and 1440p clients are the whole viewport");
    check(verified.valid && verified.originX == 0 && verified.originY == 0 &&
              verified.width == 2559 && verified.height == 1390,
          "the verified client has no letterbox");

    struct ViewportSample {
        int width;
        int height;
        int openX;
        int openY;
        int itemsX;
        int itemsY;
        int searchX;
        int searchY;
        int slotX;
        int slotY;
        int useX;
        int useY;
        int closeX;
        int closeY;
    };
    // Pixels from the centered 2560×1280 panel fit, plus the left sidebar.
    // 2560×1369 is the calibration window and must stay on the known-good
    // clicks. The other rows are the live extremes and the common sizes.
    const ViewportSample samples[] = {
        {2560, 1369, 40, 657, 1694, 424, 1085, 464, 1116, 591, 908, 746, 1873,
         381},
        {2519, 599, 40, 272, 1453, 177, 1168, 196, 1182, 255, 1085, 328, 1537,
         157},
        {800, 599, 27, 283, 529, 218, 339, 230, 348, 270, 283, 318, 585, 204},
        {800, 1360, 27, 664, 529, 598, 339, 611, 348, 650, 283, 699, 585, 585},
        {1920, 1080, 40, 512, 1270, 344, 813, 374, 837, 469, 681, 586, 1404,
         312},
        {2560, 1440, 40, 692, 1694, 459, 1085, 499, 1116, 626, 908, 781, 1873,
         416},
        {2559, 1390, 40, 667, 1693, 434, 1084, 474, 1115, 601, 907, 756, 1872,
         391},
        {3440, 1440, 40, 692, 2185, 426, 1500, 471, 1535, 614, 1301, 789, 2387,
         378},
        {1080, 1920, 33, 938, 714, 850, 457, 866, 470, 920, 383, 985, 790, 831},
        {1264, 681, 37, 315, 836, 211, 535, 231, 551, 294, 448, 370, 924, 190},
    };
    bool pixelsMatch = true;
    for (const ViewportSample& sample : samples) {
        const auto_items::ClientPixel open = auto_items::proportionClick(
            auto_items::InventoryControl::Open, sample.width, sample.height);
        const auto_items::ClientPixel items = auto_items::proportionClick(
            auto_items::InventoryControl::ItemsTab, sample.width, sample.height);
        const auto_items::ClientPixel search = auto_items::proportionClick(
            auto_items::InventoryControl::Search, sample.width, sample.height);
        const auto_items::ClientPixel slot = auto_items::proportionClick(
            auto_items::InventoryControl::FirstSlot, sample.width,
            sample.height);
        const auto_items::ClientPixel use = auto_items::proportionClick(
            auto_items::InventoryControl::Use, sample.width, sample.height);
        const auto_items::ClientPixel close = auto_items::proportionClick(
            auto_items::InventoryControl::Close, sample.width, sample.height);
        pixelsMatch = pixelsMatch && open.valid && open.x == sample.openX &&
                      open.y == sample.openY && items.x == sample.itemsX &&
                      items.y == sample.itemsY && search.x == sample.searchX &&
                      search.y == sample.searchY && slot.x == sample.slotX &&
                      slot.y == sample.slotY && use.x == sample.useX &&
                      use.y == sample.useY && close.x == sample.closeX &&
                      close.y == sample.closeY;
    }
    check(pixelsMatch, "size-aware clicks land on the measured pixels");

    const auto livePanel = auto_items::inventoryPanel(2560, 1369);
    const auto live = auto_items::gameViewport(2560, 1369);
    const auto liveOpen = auto_items::proportionClick(
        auto_items::InventoryControl::Open, 2560, 1369);
    const auto liveClose = auto_items::proportionClick(
        auto_items::InventoryControl::Close, 2560, 1369);
    check(live.valid && live.originX == 0 && live.originY == 0 &&
              live.width == 2560 && live.height == 1369 && livePanel.valid &&
              std::fabs(livePanel.scale - 1.0) < 1e-12 &&
              std::fabs(livePanel.originX - 639.0) < 1e-9 &&
              std::fabs(livePanel.originY - 332.0) < 1e-9 &&
              std::fabs(livePanel.width - 1282.0) < 1e-9 &&
              std::fabs(livePanel.height - 705.0) < 1e-9 && liveOpen.valid &&
              liveOpen.x == 40 && liveOpen.y == 657 && liveClose.valid &&
              liveClose.x == 1873 && liveClose.y == 381,
          "a 2560x1369 client keeps the known-good clicks");

    const auto shortWide = auto_items::inventoryPanel(2519, 599);
    const auto shortClose = auto_items::proportionClick(
        auto_items::InventoryControl::Close, 2519, 599);
    check(shortWide.valid &&
              std::fabs(shortWide.originX + shortWide.width / 2.0 - 1259.5) <
                  1e-6 &&
              std::fabs(shortWide.originY + shortWide.height / 2.0 - 299.5) <
                  1e-6 &&
              shortClose.valid && shortClose.x == 1537 && shortClose.y == 157,
          "a short wide panel stays centered and the close click follows it");

    const auto narrow = auto_items::inventoryPanel(800, 599);
    const auto tallPanel = auto_items::inventoryPanel(800, 1360);
    check(narrow.valid && tallPanel.valid &&
              std::fabs(narrow.width - tallPanel.width) < 1e-9 &&
              std::fabs(narrow.height - tallPanel.height) < 1e-9 &&
              std::fabs(narrow.originX + narrow.width / 2.0 - 400.0) < 1e-6 &&
              std::fabs(tallPanel.originX + tallPanel.width / 2.0 - 400.0) <
                  1e-6,
          "two 800px-wide windows share one centered panel size");

    const auto wide = auto_items::gameViewport(3440, 1440);
    const auto wideOpen = auto_items::proportionClick(
        auto_items::InventoryControl::Open, 3440, 1440);
    check(wide.valid && wide.originX == 0 && wide.originY == 0 &&
              wide.width == 3440 && wide.height == 1440 && wideOpen.valid &&
              wideOpen.x == 40 && wideOpen.y == 692,
          "a wide client keeps the sidebar on the left inset");
    const auto tall = auto_items::gameViewport(1080, 1920);
    check(tall.valid && tall.originX == 0 && tall.originY == 0 &&
              tall.width == 1080 && tall.height == 1920,
          "a tall client uses the full client rect");
    check(!auto_items::gameViewport(32, 32).valid &&
              !auto_items::inventoryPanel(32, 32).valid &&
              !auto_items::proportionClick(auto_items::InventoryControl::Open, 32,
                                           32)
                   .valid &&
              !auto_items::proportionClick(auto_items::InventoryControl::Close,
                                           32, 32)
                   .valid,
          "a tiny client has no proportion click");
}
