// End-to-end test for RobloxLogWatcher + Json + BiomeCatalog.
//
// Creates a synthetic Roblox log file (with example player and server IDs)
// after the watcher has started. This exercises the code
// path a fresh Roblox launch takes, and asserts the biome and join info are
// extracted correctly.
#include <windows.h>
#include <gdiplus.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <filesystem>
#include <future>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "../src/detection/BiomeCatalog.hpp"
#include "../src/detection/BiomeStats.hpp"
#include "../src/accounts/AccountLauncher.hpp"
#include "../src/accounts/LaunchPolicy.hpp"
#include "../src/accounts/AccountStore.hpp"
#include "../src/app/AppIdentity.hpp"
#include "../src/app/Diagnostics.hpp"
#include "../src/detection/eden/EdenObservation.hpp"
#include "../src/common/BoundedAlertQueue.hpp"
#include "../src/detection/eden/EdenAlertDelivery.hpp"
#include "../src/detection/eden/EdenVisualMatcher.hpp"
#include "../src/common/Json.hpp"
#include "../src/app/LogTranslation.hpp"
#include "../src/common/Http.hpp"
#include "../src/accounts/MultiInstanceGuard.hpp"
#include "../src/detection/OwnershipBiomeQueue.hpp"
#include "../src/discord/OwnershipDropAlert.hpp"
#include "../src/detection/sinister/SinisterBiomeClock.hpp"
#include "../src/common/Util.hpp"
#include "../src/detection/sinister/SinisterHistory.hpp"
#include "../src/roblox/MultiRobloxLogWatcher.hpp"
#include "../src/roblox/RobloxLogWatcher.hpp"
#include "../src/automation/RobloxInputCoordinator.hpp"
#include "../src/automation/RobloxInputGuard.hpp"
#include "../src/roblox/RobloxClientPrefs.hpp"
#include "../src/app/SettingsTransfer.hpp"
#include "../src/app/UpdateChecker.hpp"
#include "../src/capture/WgcProtocol.hpp"
#include "../src/capture/WgcFramePolicy.hpp"
#include "../src/capture/WgcCaptureClient.hpp"
#include "../src/capture/WindowCapture.hpp"
#include "checks/auto_items_policy_checks.hpp"
#include "checks/disconnect_rejoin_checks.hpp"
#include "checks/input_turn_checks.hpp"
#include "checks/inventory_locator_checks.hpp"
#include "checks/template_match_checks.hpp"
#include "TestEnvironment.hpp"
#include "checks/log_view_checks.hpp"
#include "checks/account_store_checks.hpp"
#include "checks/protection_settings_checks.hpp"
#include "checks/protection_policy_checks.hpp"
#include "checks/repeated_log_throttle_checks.hpp"
#include "checks/account_automation_gate_checks.hpp"

namespace {

int g_failures = 0;

LRESULT CALLBACK fakeRobloxWindowProcedure(HWND window, UINT message,
                                           WPARAM wParam, LPARAM lParam) {
    if (message == WM_CLOSE) {
        DestroyWindow(window);
        return 0;
    }
    if (message == WM_DESTROY) {
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

int runFakeRobloxClient() {
    FreeConsole();
    WNDCLASSW windowClass{};
    windowClass.lpfnWndProc = fakeRobloxWindowProcedure;
    windowClass.hInstance = GetModuleHandleW(nullptr);
    windowClass.lpszClassName = L"OvertureFakeRobloxClient";
    RegisterClassW(&windowClass);

    HWND window = CreateWindowExW(
        0, windowClass.lpszClassName, L"Fake Roblox Client",
        WS_OVERLAPPEDWINDOW, 100, 100, 640, 360, nullptr, nullptr,
        windowClass.hInstance, nullptr);
    if (!window) return 2;
    // Scheduling/shutdown fixtures need a process and HWND, not desktop focus.
    ShowWindow(window, SW_HIDE);

    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    return 0;
}

void check(bool cond, const std::string& what);

int64_t processCreationFileTimeForTest(HANDLE process) {
    FILETIME created{};
    FILETIME exited{};
    FILETIME kernel{};
    FILETIME user{};
    if (!GetProcessTimes(process, &created, &exited, &kernel, &user)) {
        return 0;
    }
    ULARGE_INTEGER value{};
    value.LowPart = created.dwLowDateTime;
    value.HighPart = created.dwHighDateTime;
    return static_cast<int64_t>(value.QuadPart);
}

void testStartAndDailyRewardsTurn(DWORD processId);
void testGlobalInputCancellation(DWORD processId);
void testAutoItemRowDisable(DWORD processId);

void testExactRobloxClientClose() {
    std::printf("\nExact Roblox client shutdown\n");

    wchar_t modulePath[MAX_PATH]{};
    wchar_t tempDirectory[MAX_PATH]{};
    if (GetModuleFileNameW(nullptr, modulePath, ARRAYSIZE(modulePath)) == 0 ||
        GetTempPathW(ARRAYSIZE(tempDirectory), tempDirectory) == 0) {
        check(false, "gets paths for the shutdown regression fixture");
        return;
    }

    const std::wstring temporaryDirectory =
        std::wstring(tempDirectory) + L"OvertureTest-" +
        std::to_wstring(GetCurrentProcessId()) + L"-" +
        std::to_wstring(GetTickCount());
    CreateDirectoryW(temporaryDirectory.c_str(), nullptr);
    const std::wstring temporaryName =
        temporaryDirectory + L"\\RobloxPlayerBeta.exe";
    DeleteFileW(temporaryName.c_str());
    if (!CopyFileW(modulePath, temporaryName.c_str(), TRUE)) {
        check(false, "copies the test runner as a fake Roblox executable");
        RemoveDirectoryW(temporaryDirectory.c_str());
        return;
    }

    const auto startFake = [&](PROCESS_INFORMATION& process) {
        std::wstring commandLine =
            L"\"" + temporaryName + L"\" --fake-roblox-client";
        STARTUPINFOW startupInfo{};
        startupInfo.cb = sizeof(startupInfo);
        return CreateProcessW(temporaryName.c_str(), commandLine.data(), nullptr,
                              nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr,
                              &startupInfo, &process);
    };
    PROCESS_INFORMATION processInfo{};
    if (!startFake(processInfo)) {
        check(false, "starts the fake Roblox client");
        DeleteFileW(temporaryName.c_str());
        RemoveDirectoryW(temporaryDirectory.c_str());
        return;
    }
    PROCESS_INFORMATION peer{};
    check(startFake(peer) != FALSE, "starts a second fake Roblox client");

    const int64_t creationFileTime =
        processCreationFileTimeForTest(processInfo.hProcess);
    check(creationFileTime != 0,
          "reads the fake Roblox process creation identity");
    Sleep(250);
    check(AccountLauncher::isRobloxClientRunning(processInfo.dwProcessId,
                                                 creationFileTime),
          "treats the live fake RobloxPlayerBeta as still running");
    testStartAndDailyRewardsTurn(processInfo.dwProcessId);
    testGlobalInputCancellation(processInfo.dwProcessId);
    testAutoItemRowDisable(processInfo.dwProcessId);
    if (peer.hProcess && creationFileTime != 0) {
        accountAutomationCoordinatorChecks(
            [](bool ok, const char* what) { check(ok, what); },
            processInfo.dwProcessId, creationFileTime, peer.dwProcessId,
            processCreationFileTimeForTest(peer.hProcess));
    }

    int cancellationChecks = 0;
    check(!AccountLauncher::closeRobloxClient(
              processInfo.dwProcessId, creationFileTime,
              [&] { return ++cancellationChecks >= 2; }) &&
              WaitForSingleObject(processInfo.hProcess, 0) == WAIT_TIMEOUT,
          "cancelling a close skips force-termination");

    check(!AccountLauncher::closeRobloxClient(
              processInfo.dwProcessId, creationFileTime + 1),
          "refuses to close a reused PID with the wrong creation identity");
    check(WaitForSingleObject(processInfo.hProcess, 0) == WAIT_TIMEOUT,
          "keeps the client alive after an identity mismatch");
    check(AccountLauncher::closeRobloxClient(processInfo.dwProcessId,
                                             creationFileTime),
          "closes and confirms the exact Roblox client");
    check(WaitForSingleObject(processInfo.hProcess, 2000) == WAIT_OBJECT_0,
          "replacement launch can wait on a fully exited old client");
    if (peer.hProcess) {
        check(WaitForSingleObject(peer.hProcess, 0) == WAIT_TIMEOUT,
              "the other Roblox client remains open");
        TerminateProcess(peer.hProcess, 0);
        WaitForSingleObject(peer.hProcess, 2000);
        CloseHandle(peer.hThread);
        CloseHandle(peer.hProcess);
    }
    check(AccountLauncher::closeRobloxClient(processInfo.dwProcessId,
                                             creationFileTime),
          "treats an already-exited PID as successfully closed");
    if (WaitForSingleObject(processInfo.hProcess, 0) != WAIT_OBJECT_0) {
        TerminateProcess(processInfo.hProcess, 1);
        WaitForSingleObject(processInfo.hProcess, 2000);
    }

    CloseHandle(processInfo.hThread);
    CloseHandle(processInfo.hProcess);
    DeleteFileW(temporaryName.c_str());
    RemoveDirectoryW(temporaryDirectory.c_str());
}

void testPhysicalInputGuard() {
    std::printf("\nPhysical input guard\n");

    ScopedUserInputBlock guard;
    check(guard.active(),
          "installs keyboard and mouse protection without elevation");

    INPUT keys[2]{};
    keys[0].type = INPUT_KEYBOARD;
    keys[0].ki.wVk = VK_F24;
    keys[1] = keys[0];
    keys[1].ki.dwFlags = KEYEVENTF_KEYUP;
    check(SendInput(2, keys, sizeof(INPUT)) == 2,
          "allows coordinator-injected input through the physical-input guard");
}

void check(bool cond, const std::string& what) {
    std::printf("  [%s] %s\n", cond ? "PASS" : "FAIL", what.c_str());
    if (!cond) ++g_failures;
}

void checkEq(const std::string& actual, const std::string& expected,
             const std::string& what) {
    if (actual == expected) {
        std::printf("  [PASS] %s\n", what.c_str());
    } else {
        std::printf("  [FAIL] %s (got \"%s\", expected \"%s\")\n", what.c_str(),
                    actual.c_str(), expected.c_str());
        ++g_failures;
    }
}

std::wstring logDir() {
    wchar_t buf[1024];
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, 1024);
    if (n == 0) return {};
    return std::wstring(buf, n) + L"\\Roblox\\logs";
}

void testAutoItemsPolicy() {
    std::printf("\nAuto items policy\n");
    autoItemsPolicyChecks([](bool ok, const char* what) { check(ok, what); });
    inventoryLocatorChecks([](bool ok, const char* what) { check(ok, what); });
    templateMatchChecks([](bool ok, const char* what) { check(ok, what); });
}

void testStartAndDailyRewardsTurn(DWORD processId) {
    std::printf("\nStart and Daily Rewards input turn\n");
    using namespace std::chrono_literals;
    std::vector<std::string> actions;
    std::promise<void> itemsStarted;
    std::promise<void> secondStarted;
    std::promise<void> finishSecond;
    std::promise<bool> finished;
    auto itemsReady = itemsStarted.get_future();
    auto secondReady = secondStarted.get_future();
    auto finishSecondReady = finishSecond.get_future();
    auto completed = finished.get_future();
    bool itemInterrupted = false;
    RobloxInputCoordinator coordinator;
    InputTask firstItems;
    firstItems.kind = InputTaskKind::AutoItem;
    firstItems.processId = processId;
    firstItems.action = [&](const InputTaskContext& context) {
        if (itemInterrupted) {
            actions.push_back("items 1 resumed");
            return true;
        }
        actions.push_back("items 1 started");
        itemsStarted.set_value();
        const auto deadline = std::chrono::steady_clock::now() + 2s;
        while (!context.preempted() && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(1ms);
        }
        itemInterrupted = context.preempted();
        return !itemInterrupted;
    };
    coordinator.submit(std::move(firstItems));
    check(itemsReady.wait_for(2s) == std::future_status::ready,
          "account 1 begins using items");

    InputTask secondStart;
    secondStart.kind = InputTaskKind::AutoRejoinPlay;
    secondStart.processId = processId;
    secondStart.action = [&](const InputTaskContext& context) {
        actions.push_back("start 2");
        secondStarted.set_value();
        if (finishSecondReady.wait_for(2s) != std::future_status::ready) return false;
        if (context.preempted()) return false;
        actions.push_back("claim 2");
        actions.push_back("close 2");
        return true;
    };
    coordinator.submit(std::move(secondStart));
    check(secondReady.wait_for(2s) == std::future_status::ready,
          "account 2 Start preempts the item step");

    InputTask thirdStart;
    thirdStart.kind = InputTaskKind::AutoRejoinPlay;
    thirdStart.processId = processId;
    thirdStart.action = [&](const InputTaskContext&) {
        actions.push_back("start 3");
        actions.push_back("daily 3");
        return true;
    };
    coordinator.submit(std::move(thirdStart));
    InputTask secondItems;
    secondItems.kind = InputTaskKind::AutoItem;
    secondItems.processId = processId;
    secondItems.action = [&](const InputTaskContext&) {
        actions.push_back("items 2 started");
        return true;
    };
    secondItems.onComplete = [&](bool success) { finished.set_value(success); };
    coordinator.submit(std::move(secondItems));
    finishSecond.set_value();
    const bool ready = completed.wait_for(2s) == std::future_status::ready;
    check(ready && completed.get() && actions == std::vector<std::string>{
              "items 1 started", "start 2", "claim 2", "close 2", "start 3",
              "daily 3", "items 1 resumed", "items 2 started"},
          "daily checks stay with each Start and account 1 resumes before account 2");
}

void testDisconnectLogDetection();

void testGlobalInputCancellation(DWORD processId) {
    std::printf("\nStop all queued input\n");
    using namespace std::chrono_literals;
    std::promise<void> activeStarted;
    std::promise<bool> activeFinished;
    std::promise<bool> queuedFinished;
    auto started = activeStarted.get_future();
    auto activeResult = activeFinished.get_future();
    auto queuedResult = queuedFinished.get_future();
    RobloxInputCoordinator coordinator;

    InputTask start;
    start.kind = InputTaskKind::AutoRejoinPlay;
    start.processId = processId;
    start.action = [&](const InputTaskContext& context) {
        activeStarted.set_value();
        const auto deadline = std::chrono::steady_clock::now() + 2s;
        while (!context.cancelled() && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(1ms);
        }
        return !context.cancelled();
    };
    start.onComplete = [&](bool success) { activeFinished.set_value(success); };
    coordinator.submit(std::move(start));
    check(started.wait_for(2s) == std::future_status::ready,
          "a Start turn is active before Stop");

    InputTask items;
    items.kind = InputTaskKind::AutoItem;
    items.processId = processId;
    items.action = [](const InputTaskContext&) { return true; };
    items.onComplete = [&](bool success) { queuedFinished.set_value(success); };
    coordinator.submit(std::move(items));
    coordinator.cancelAll();
    check(activeResult.wait_for(2s) == std::future_status::ready &&
              !activeResult.get(), "Stop cancels the active Start turn");
    check(queuedResult.wait_for(2s) == std::future_status::ready &&
              !queuedResult.get(), "Stop skips queued item clicks");
}

void testAutoItemRowDisable(DWORD processId) {
    std::printf("\nDisable a queued Auto Items row\n");
    using namespace std::chrono_literals;
    AutoItemSlot first = auto_items::strangeControllerDefault();
    first.enabled = true;
    first.runtimeId = 1;
    AutoItemSlot second = auto_items::biomeRandomizerDefault();
    second.enabled = true;
    second.runtimeId = 2;
    std::mutex settingsMutex;
    std::vector<AutoItemSlot> currentSlots = {first, second};
    const auto_items::Target target{processId, "WINDY", ""};
    const auto due = auto_items::dueUses(currentSlots, {target}, {}, 0, false);
    check(due.size() == 2, "both rows are due before disabling one");
    if (due.size() != 2) return;

    std::promise<void> startEntered;
    std::promise<void> releaseStart;
    std::promise<bool> disabledFinished;
    std::promise<bool> enabledFinished;
    auto startReady = startEntered.get_future();
    auto startReleased = releaseStart.get_future();
    auto disabledResult = disabledFinished.get_future();
    auto enabledResult = enabledFinished.get_future();
    bool disabledRan = false;
    bool enabledRan = false;
    RobloxInputCoordinator coordinator;

    InputTask start;
    start.kind = InputTaskKind::AutoRejoinPlay;
    start.processId = processId;
    start.action = [&](const InputTaskContext&) {
        startEntered.set_value();
        return startReleased.wait_for(2s) == std::future_status::ready;
    };
    coordinator.submit(std::move(start));
    const bool ready = startReady.wait_for(2s) == std::future_status::ready;
    check(ready, "Start holds the input queue while both item rows are waiting");
    if (!ready) {
        releaseStart.set_value();
        return;
    }

    const auto queueItem = [&](const auto_items::DueUse& use, bool& ran,
                               std::promise<bool>& completed) {
        InputTask task;
        task.kind = InputTaskKind::AutoItem;
        task.processId = processId;
        task.externalCancel = [&, use] {
            const std::lock_guard<std::mutex> lock(settingsMutex);
            return !auto_items::dueUseStillEligible(
                currentSlots[use.slotIndex], use, target, false);
        };
        task.action = [&ran](const InputTaskContext&) {
            ran = true;
            return true;
        };
        task.onComplete = [&completed](bool success) {
            completed.set_value(success);
        };
        coordinator.submit(std::move(task));
    };
    queueItem(due[0], disabledRan, disabledFinished);
    queueItem(due[1], enabledRan, enabledFinished);
    {
        const std::lock_guard<std::mutex> lock(settingsMutex);
        currentSlots[0].enabled = false;
    }
    releaseStart.set_value();
    check(disabledResult.wait_for(2s) == std::future_status::ready &&
              !disabledResult.get() && !disabledRan,
          "the disabled row's queued input is skipped");
    check(enabledResult.wait_for(2s) == std::future_status::ready &&
              enabledResult.get() && enabledRan,
          "another enabled row still runs after the disabled row is skipped");
}

void testMacroFlow() {
    testDisconnectLogDetection();
    testExactRobloxClientClose();
    const auto report = [](bool ok, const char* what) { check(ok, what); };
    disconnectRejoinChecks(report);
    inputTurnChecks(report);
    accountStoreResolvedLinkChecks(report);
    protectionSettingsChecks(report);
    protectionPolicyChecks(report);
    repeatedLogThrottleChecks(report);
    accountAutomationGateChecks(report);
}

void testJson() {
    std::printf("\nJSON parser\n");

    json::Value v;
    const std::string rpc =
        R"({"command":"SetRichPresence","data":{"state":"In Main Menu",)"
        R"("smallImage":{"hoverText":"Sol's RNG","assetId":131696044450077},)"
        R"("largeImage":{"hoverText":"NORMAL","assetId":80690294537387}}})";

    check(json::parse(rpc, v), "parses a real BloxstrapRPC payload");
    checkEq(v["data"]["smallImage"]["hoverText"].as_string(), "Sol's RNG",
            "reads nested smallImage.hoverText");
    checkEq(v["data"]["largeImage"]["hoverText"].as_string(), "NORMAL",
            "reads nested largeImage.hoverText");
    check(v["data"]["largeImage"]["assetId"].as_int() == 80690294537387LL,
          "reads a large integer assetId without precision loss");
    check(v["nope"]["deeper"].as_string().empty(), "missing keys return empty");

    // Roblox display names are frequently non-ASCII.
    json::Value u;
    check(json::parse(R"({"displayName":"\u5929\u6c23"})", u), "parses \\u escapes");
    checkEq(u["displayName"].as_string(), "\xE5\xA4\xA9\xE6\xB0\xA3",
            "decodes \\u escapes to UTF-8");

    json::Value e;
    check(json::parse(R"({"x":"\ud83d\ude00"})", e), "parses surrogate pairs");
    checkEq(e["x"].as_string(), "\xF0\x9F\x98\x80", "decodes surrogate pair to UTF-8");

    json::Value out;
    out.set("color", 0xBFFF00);
    out.set("text", "quote\" and \\ backslash");
    const std::string dumped = out.dump();
    check(dumped.find("\"color\":" + std::to_string(0xBFFF00)) != std::string::npos,
          "serialises integers without a decimal point");
    check(dumped.find(".") == std::string::npos ||
              dumped.find("\"color\":12582656.") == std::string::npos,
          "integer color has no trailing decimal");
    check(dumped.find("\\\"") != std::string::npos, "escapes quotes on output");

    json::Value roundTrip;
    check(json::parse(dumped, roundTrip), "output round-trips through the parser");
    checkEq(roundTrip["text"].as_string(), "quote\" and \\ backslash",
            "round-trip preserves the original string");
}

void testBiomeCatalog() {
    std::printf("\nBiome catalog\n");
    const char* expected[] = {
        "CORRUPTION", "HEAVEN",        "HELL",         "LOST FOREST",
        "NORMAL",     "NULL",          "RAINY",        "SAND STORM",
        "SINGULARITY", "SNOWY",        "STARFALL",     "THE RADIANT FOREST",
        "WINDY",      "CYBERSPACE",    "DREAMSPACE",   "GLITCHED",
        "AURORA",     "BLAZING SUN",   "BLOOD RAIN",   "EGGLAND",
        "GRAVEYARD",  "INCINERATOR",   "PUMPKIN MOON",
    };
    constexpr size_t kBiomeCount = 13;
    constexpr size_t kRareCount = 3;
    constexpr size_t kEventCount = 7;
    constexpr size_t kExpectedCount = sizeof(expected) / sizeof(expected[0]);
    static_assert(kExpectedCount == kBiomeCount + kRareCount + kEventCount,
                  "expected catalog rows");
    const auto& profiles = BiomeCatalog::profiles();
    const auto& picker = BiomeCatalog::pickerProfiles();
    check(profiles.size() == kExpectedCount,
          "catalog contains normal, rare, and event biomes");
    check(picker.data() == profiles.data() && picker.size() == profiles.size(),
          "biome picker reuses the catalog vector");
    check(BiomeCatalog::defaultBiomeNames().size() == profiles.size(),
          "default monitor list is the full catalog");
    const size_t rows =
        profiles.size() < kExpectedCount ? profiles.size() : kExpectedCount;
    for (size_t i = 0; i < rows; ++i) {
        const std::string label = std::string("row ") + expected[i];
        check(profiles[i].name == expected[i], label);
        const BiomeKind kind = i < kBiomeCount              ? BiomeKind::Biome
                               : i < kBiomeCount + kRareCount ? BiomeKind::Rare
                                                              : BiomeKind::Event;
        check(profiles[i].kind == kind, expected[i] + std::string(" kind"));
        check(profiles[i].rare == (kind == BiomeKind::Rare),
              expected[i] + std::string(" rare flag"));
        checkEq(BiomeCatalog::forName(expected[i]).name, expected[i],
                expected[i] + std::string(" round-trips"));
    }

    checkEq(BiomeCatalog::forName("normal").name, "NORMAL",
            "lookup is case-insensitive");
    checkEq(BiomeCatalog::forName("SANDSTORM").name, "SAND STORM",
            "SANDSTORM aliases to the canonical SAND STORM");
    checkEq(BiomeCatalog::forName("sand storm").name, "SAND STORM",
            "spaced sand storm resolves to SAND STORM");
    checkEq(BiomeCatalog::forName("lostforest").name, "LOST FOREST",
            "LOSTFOREST aliases to LOST FOREST");
    checkEq(BiomeCatalog::forName("Radiant Forest").name, "THE RADIANT FOREST",
            "RADIANT FOREST aliases to THE RADIANT FOREST");
    checkEq(BiomeCatalog::forName("bloodrain").name, "BLOOD RAIN",
            "BLOODRAIN aliases to BLOOD RAIN");
    checkEq(BiomeCatalog::forName("BlazingSun").name, "BLAZING SUN",
            "BLAZINGSUN aliases to BLAZING SUN");
    checkEq(BiomeCatalog::forName("pumpkinmoon").name, "PUMPKIN MOON",
            "PUMPKINMOON aliases to PUMPKIN MOON");
    check(BiomeCatalog::forName("GLITCHED").rare, "GLITCHED is flagged rare");
    std::vector<std::string> massMentions;
    for (const auto& profile : profiles) {
        if (profile.pingEveryone) massMentions.push_back(profile.name);
    }
    check(massMentions == std::vector<std::string>{"CYBERSPACE", "DREAMSPACE", "GLITCHED"},
          "only the three documented biomes can mention everyone");
    const auto radiant = BiomeCatalog::forName("Radiant Forest");
    check(radiant.kind == BiomeKind::Biome && !radiant.rare &&
              !radiant.pingEveryone,
          "Radiant Forest uses normal alerts without a Discord mass mention");
    check(BiomeCatalog::forName("EGGLAND").kind == BiomeKind::Event &&
              !BiomeCatalog::forName("EGGLAND").rare,
          "EGGLAND is an event biome and does not ping as rare");
    check(!BiomeCatalog::forName("NORMAL").rare, "NORMAL is not rare");
    checkEq(BiomeCatalog::forName("BRAND NEW BIOME").name, "BRAND NEW BIOME",
            "unknown biomes pass through instead of being dropped");

    const char* excluded[] = {
        "DAYTIME",
        "NIGHTTIME",
        "TIME",
        "THE HYPERSPACE REALM",
        "ABNORMALITY",
        "THE NULL'S EXISTENCE",
        "THE CITADEL OF ORDERS",
        "THE RED FULL MOON",
    };
    for (const char* name : excluded) {
        bool listed = false;
        for (const BiomeProfile& profile : profiles) {
            if (profile.name == name) listed = true;
        }
        check(!listed, std::string(name) + " is not a weather/picker row");
    }
}

void testCaptureProtocol() {
    std::printf("\nBackground capture protocol\n");
    check(sizeof(wgc::MessageHeader) == 16 &&
              sizeof(wgc::CaptureRequest) == 28 &&
              sizeof(wgc::CaptureResponse) == 68,
          "keeps the fixed named-pipe message layouts");
    check((wgc::kCaptureFlagOmitUnchangedPixels & wgc::kCaptureFlagNoCursor) ==
              0,
          "unchanged-pixel omit is a new flag, not a layout change");

    window_capture::Frame frame;
    frame.width = 640;
    frame.height = 360;
    frame.pixels.assign(static_cast<size_t>(frame.width) * frame.height * 4,
                        0);
    for (int y = 240; y < 310; ++y) {
        for (int x = 0; x < 260; ++x) {
            const size_t offset =
                (static_cast<size_t>(y) * frame.width + x) * 4;
            frame.pixels[offset] = 30;
            frame.pixels[offset + 1] = 220;
            frame.pixels[offset + 2] = 30;
            frame.pixels[offset + 3] = 255;
        }
    }
    check(window_capture::playButtonTextVisible(frame),
          "recognises a synthetic green Play button frame");
    window_capture::Frame wide;
    wide.width = 2554;
    wide.height = frame.height;
    wide.pixels.resize(static_cast<size_t>(wide.width) * wide.height * 4);
    for (int y = 0; y < frame.height; ++y) {
        std::copy_n(frame.pixels.data() + static_cast<size_t>(y) * frame.width * 4,
                    frame.width * 4,
                    wide.pixels.data() + static_cast<size_t>(y) * wide.width * 4);
    }
    const auto widePlay = window_capture::playButtonCenter(wide);
    check(widePlay && widePlay->x == 129 && widePlay->y == 274,
          "finds the same Play center when only the viewport width increases");
    frame.pixels.assign(static_cast<size_t>(frame.width) * frame.height * 4,
                        0);
    check(!window_capture::playButtonTextVisible(frame),
          "does not report Play when a frame contains no green button");

    window_capture::ProcessCaptureResult result;
    check(!window_capture::captureProcessFrame(0, nullptr, result) &&
              result.state == window_capture::CaptureState::Unavailable,
          "invalid process capture requests remain explicitly unavailable");
}

void testWatcher() {
    std::printf("\nLog watcher (end-to-end)\n");

    const std::wstring dir = logDir();
    if (dir.empty()) {
        std::printf("  [SKIP] LOCALAPPDATA not set\n");
        return;
    }
    CreateDirectoryW(dir.c_str(), nullptr);

    const std::wstring testPath =
        dir + L"\\ZZTEST_OvertureMacro_0.735.0_Player_TEST0_last.log";
    DeleteFileW(testPath.c_str());

    std::vector<BiomeEvent> seen;
    RobloxLogWatcher watcher;
    watcher.start([&seen](const BiomeEvent& ev) { seen.push_back(ev); });

    // The watcher only adopts logs created after start(), so create it now.
    std::this_thread::sleep_for(std::chrono::milliseconds(1100));

    {
        std::ofstream f(testPath.c_str(), std::ios::binary);
        f << "2026-08-19T12:07:34.119Z,2.119288,5130,6 [FLog::Output] ! Joining game "
             "'11111111-1111-4111-8111-111111111111' place 15532962292 at 192.0.2.10\n";
        f << "2026-08-19T12:07:34.119Z,2.119288,5130,6 [FLog::GameJoinLoadTime] Report "
             "game_join_loadtime: placeid:15532962292, join_time:1.25, "
             "universeid:5361032378, referral_page:RequestPrivateGame, "
             "sid:33333333-3333-4333-8333-333333333333, clienttime:1787141254.30, "
             "userid:1111111111, \n";
        f << "2026-08-19T12:07:38.386Z,6.386573,5dc0,6,Info [FLog::CreatorOutput] "
             "[BloxstrapRPC] {\"command\":\"SetRichPresence\",\"data\":{\"state\":\"In "
             "Main Menu\",\"smallImage\":{\"hoverText\":\"Sol's "
             "RNG\",\"assetId\":131696044450077},\"largeImage\":{\"hoverText\":\"NORMAL\","
             "\"assetId\":80690294537387}}}\n";
    }

    for (int i = 0; i < 60; ++i) {
        watcher.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        if (!seen.empty() && watcher.joinInfo().complete()) break;
    }

    check(watcher.hasLogFile(), "adopts a log file created after start()");
    check(!seen.empty(), "detects a biome from a real BloxstrapRPC line");
    if (!seen.empty()) {
        checkEq(seen.front().biome, "NORMAL", "extracts the biome name");
        checkEq(seen.front().assetId, "80690294537387", "extracts the assetId");
        checkEq(seen.front().userId, "1111111111", "attaches the userId from join info");
    }

    const JoinInfo& join = watcher.joinInfo();
    checkEq(join.jobId, "11111111-1111-4111-8111-111111111111", "extracts the jobId");
    checkEq(join.placeId, "15532962292", "extracts the placeId");
    checkEq(join.referralPage, "RequestPrivateGame", "extracts referral_page");
    check(join.complete(), "join info is complete");

    // A repeated biome must not re-fire.
    const size_t before = seen.size();
    {
        std::ofstream f(testPath.c_str(), std::ios::binary | std::ios::app);
        f << "2026-08-19T12:07:39.493Z,7.4,6214,6,Info [FLog::CreatorOutput] "
             "[BloxstrapRPC] {\"command\":\"SetRichPresence\",\"data\":{\"state\":\"In "
             "Main Menu\",\"smallImage\":{\"hoverText\":\"Sol's "
             "RNG\",\"assetId\":1},\"largeImage\":{\"hoverText\":\"NORMAL\","
             "\"assetId\":2}}}\n";
    }
    for (int i = 0; i < 10; ++i) {
        watcher.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    check(seen.size() == before, "does not re-fire for an unchanged biome");

    // Other games must be ignored; a real biome change must fire once.
    {
        std::ofstream f(testPath.c_str(), std::ios::binary | std::ios::app);
        f << "2026-08-19T12:07:41.000Z,9.0,6214,6,Info [FLog::CreatorOutput] "
             "[BloxstrapRPC] {\"command\":\"SetRichPresence\",\"data\":{\"state\":\"x\","
             "\"smallImage\":{\"hoverText\":\"Some Other Game\",\"assetId\":1},"
             "\"largeImage\":{\"hoverText\":\"HELL\",\"assetId\":2}}}\n";
        f << "2026-08-19T12:07:42.000Z,10.0,6214,6,Info [FLog::CreatorOutput] "
             "[BloxstrapRPC] {\"command\":\"SetRichPresence\",\"data\":{\"state\":\"x\","
             "\"smallImage\":{\"hoverText\":\"Sol's RNG\",\"assetId\":1},"
             "\"largeImage\":{\"hoverText\":\"GLITCHED\",\"assetId\":3}}}\n";
    }
    for (int i = 0; i < 20; ++i) {
        watcher.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        if (seen.size() > before) break;
    }
    check(seen.size() == before + 1, "ignores other games and fires once for GLITCHED");
    if (seen.size() > before) {
        checkEq(seen.back().biome, "GLITCHED", "extracts the changed biome");
    }

    watcher.stop();
    DeleteFileW(testPath.c_str());
}

void testVersionIdentities() {
    std::printf("\nVersion identities\n");
    checkEq(AppIdentity::kVersion, "v1.1.0", "release version is v1.1.0");
    checkEq(AppIdentity::embedDisplayName(), AppIdentity::displayName(),
            "Discord embed version stays in sync with the release");
    check(AppIdentity::kUpdateCode == 14, "update code is 14");
    checkEq(AppIdentity::displayName(),
            std::string(AppIdentity::kName) + " v1.1.0",
            "release identity is v1.1.0");
    checkEq(AppIdentity::embedDisplayName(),
            std::string(AppIdentity::kName) + " v1.1.0",
            "Discord embed identity matches the release");
}

void testStaleLogIgnored() {
    std::printf("\nStale-log guard\n");

    const std::wstring dir = logDir();
    if (dir.empty()) {
        std::printf("  [SKIP] LOCALAPPDATA not set\n");
        return;
    }

    // Content that already exists before start() must not be replayed. This is
    // the desktop equivalent of the Android stale-logcat-buffer bug, where old
    // join info made the ownership check stop detection against the wrong server.
    const std::wstring stalePath =
        dir + L"\\ZZTEST_OvertureMacro_stale_Player_TEST1_last.log";
    {
        std::ofstream f(stalePath.c_str(), std::ios::binary);
        f << "2026-08-19T10:00:00.000Z,1.0,1,6 [FLog::Output] ! Joining game "
             "'aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee' place 99999 at 1.2.3.4\n";
        f << "2026-08-19T10:00:00.000Z,1.0,1,6,Info [FLog::CreatorOutput] "
             "[BloxstrapRPC] {\"command\":\"SetRichPresence\",\"data\":{\"state\":\"x\","
             "\"smallImage\":{\"hoverText\":\"Sol's RNG\",\"assetId\":1},"
             "\"largeImage\":{\"hoverText\":\"HELL\",\"assetId\":2}}}\n";
    }
    // Give the file an unambiguously older creation time than the watcher start.
    std::this_thread::sleep_for(std::chrono::milliseconds(1100));

    std::vector<BiomeEvent> seen;
    RobloxLogWatcher watcher;
    watcher.start([&seen](const BiomeEvent& ev) { seen.push_back(ev); });
    for (int i = 0; i < 15; ++i) {
        watcher.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    watcher.stop();

    check(seen.empty(), "pre-existing log content is not replayed");
    check(watcher.joinInfo().jobId != "aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee",
          "stale join info is not picked up");

    DeleteFileW(stalePath.c_str());
}

void writeClientLog(const std::wstring& path, const std::string& jobId,
                    const std::string& userId, const std::string& biome,
                    const std::string& assetId) {
    std::ofstream f(path.c_str(), std::ios::binary);
    f << "2026-08-19T12:07:34.119Z,2.1,1,6 [FLog::Output] ! Joining game '"
      << jobId << "' place 15532962292 at 10.0.0.1\n";
    f << "2026-08-19T12:07:34.119Z,2.1,1,6 [FLog::GameJoinLoadTime] Report "
         "game_join_loadtime: placeid:15532962292, join_time:1.0, "
         "universeid:5361032378, referral_page:RequestPrivateGame, "
         "sid:test, clienttime:1.0, userid:"
      << userId << ", \n";
    f << "2026-08-19T12:07:38.386Z,6.3,1,6,Info [FLog::CreatorOutput] "
         "[BloxstrapRPC] {\"command\":\"SetRichPresence\",\"data\":{\"state\":\"x\","
         "\"smallImage\":{\"hoverText\":\"Sol's RNG\",\"assetId\":1},"
         "\"largeImage\":{\"hoverText\":\""
      << biome << "\",\"assetId\":" << assetId << "}}}\n";
}

void appendClientSession(const std::wstring& path, const std::string& jobId,
                         const std::string& userId, const std::string& biome,
                         const std::string& assetId) {
    std::ofstream f(path.c_str(), std::ios::binary | std::ios::app);
    f << "2026-08-19T12:08:34.119Z,62.1,1,6 [FLog::Output] ! Joining game '"
      << jobId << "' place 15532962292 at 10.0.0.1\n";
    f << "2026-08-19T12:08:34.119Z,62.1,1,6 [FLog::GameJoinLoadTime] Report "
         "game_join_loadtime: placeid:15532962292, join_time:1.0, "
         "universeid:5361032378, referral_page:RequestPrivateGame, "
         "sid:test, clienttime:1.0, userid:"
      << userId << ", \n";
    f << "2026-08-19T12:08:38.386Z,66.3,1,6,Info [FLog::CreatorOutput] "
         "[BloxstrapRPC] {\"command\":\"SetRichPresence\",\"data\":{\"state\":\"x\","
         "\"smallImage\":{\"hoverText\":\"Sol's RNG\",\"assetId\":1},"
         "\"largeImage\":{\"hoverText\":\""
      << biome << "\",\"assetId\":" << assetId << "}}}\n";
}

void testMultiWatcher() {
    std::printf("\nMulti-client watcher\n");
    const std::wstring dir = logDir();
    if (dir.empty()) {
        std::printf("  [SKIP] LOCALAPPDATA not set\n");
        return;
    }

    const std::wstring pathA =
        dir + L"\\ZZTEST_Multi_Player_ACCOUNT_A_last.log";
    const std::wstring pathB =
        dir + L"\\ZZTEST_Multi_Player_ACCOUNT_B_last.log";
    DeleteFileW(pathA.c_str());
    DeleteFileW(pathB.c_str());

    struct Seen {
        std::string userId;
        std::string biome;
        std::wstring path;
    };
    std::vector<Seen> seen;

    MultiRobloxLogWatcher watcher;
    watcher.start([&seen](const RobloxClientInfo& client,
                          const BiomeEvent& event) {
        seen.push_back({event.userId, event.biome, client.logPath});
    });

    std::this_thread::sleep_for(std::chrono::milliseconds(1100));
    writeClientLog(pathA, "aaaaaaaa-1111-2222-3333-aaaaaaaaaaaa",
                   "111111111", "RAINY", "101");
    writeClientLog(pathB, "bbbbbbbb-1111-2222-3333-bbbbbbbbbbbb",
                   "222222222", "GLITCHED", "202");

    for (int i = 0; i < 80 && seen.size() < 2; ++i) {
        watcher.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    bool sawA = false;
    bool sawB = false;
    for (const Seen& event : seen) {
        if (event.userId == "111111111" && event.biome == "RAINY" &&
            event.path == pathA) {
            sawA = true;
        }
        if (event.userId == "222222222" && event.biome == "GLITCHED" &&
            event.path == pathB) {
            sawB = true;
        }
    }
    check(sawA, "client A keeps its own userId and RAINY biome");
    check(sawB, "client B keeps its own userId and GLITCHED biome");
    check(watcher.clientCount() >= 2, "tracks at least two clients concurrently");

    std::map<std::string, JoinInfo> joins;
    for (const RobloxClientInfo& client : watcher.clients()) {
        if (client.logPath == pathA) joins["A"] = client.join;
        if (client.logPath == pathB) joins["B"] = client.join;
    }
    checkEq(joins["A"].userId, "111111111",
            "client A join state is isolated");
    checkEq(joins["B"].userId, "222222222",
            "client B join state is isolated");
    check(joins["A"].jobId != joins["B"].jobId,
          "clients retain different server job IDs");

    const std::wstring crashPath =
        dir + L"\\ZZTEST_Multi_Player_ACCOUNT_C_CrashHandler_last.log";
    const std::wstring trayPath =
        dir + L"\\ZZTEST_Multi_Player_ACCOUNT_TRAY_last.log";
    DeleteFileW(crashPath.c_str());
    DeleteFileW(trayPath.c_str());
    {
        std::ofstream crash(crashPath.c_str(), std::ios::binary);
        crash << "[FLog::CrashpadHandlerLog] Crashpad handler logging initialized\n";
        std::ofstream tray(trayPath.c_str(), std::ios::binary);
        tray << "[FLog::RobloxStarter] Starting module: Logging\n";
        tray << "[FLog::Systray] Systray initialized in sync mode\n";
        // Roblox 0.742 tray logs are larger than the old 2 KB starter cap.
        tray << std::string(3000, 'x') << "\n";
    }
    for (int i = 0; i < 5; ++i) {
        watcher.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    bool sawCrash = false;
    bool sawTray = false;
    for (const RobloxClientInfo& client : watcher.clients()) {
        if (client.logPath == crashPath) sawCrash = true;
        if (client.logPath == trayPath) sawTray = true;
    }
    check(!sawCrash, "crash-handler logs are not treated as a game client");
    check(!sawTray, "oversized tray logs are not treated as a game client");

    watcher.stop();
    DeleteFileW(pathA.c_str());
    DeleteFileW(pathB.c_str());
    DeleteFileW(crashPath.c_str());
    DeleteFileW(trayPath.c_str());
}

void testFourClientLifecycleSimulation() {
    std::printf("\nBeta 1 four-client lifecycle simulation\n");
    const std::wstring dir = logDir();
    if (dir.empty()) {
        std::printf("  [SKIP] LOCALAPPDATA not set\n");
        return;
    }

    constexpr int kClientCount = 4;
    constexpr int kReconnectCycles = 12;
    const std::string biomes[] = {"RAINY", "SNOWY", "WINDY",
                                  "HEAVEN", "SAND STORM", "GLITCHED"};
    std::vector<std::wstring> paths;
    for (int index = 0; index < kClientCount; ++index) {
        const std::wstring path =
            dir + L"\\ZZTEST_Simulation_Player_ACCOUNT_" +
            std::to_wstring(index) + L"_last.log";
        DeleteFileW(path.c_str());
        paths.push_back(path);
    }

    struct Seen {
        std::wstring path;
        std::string userId;
        std::string jobId;
        std::string biome;
    };
    std::vector<Seen> seen;
    std::vector<std::wstring> added;
    std::vector<std::wstring> removed;
    std::vector<std::string> currentUsers;
    std::vector<std::vector<std::string>> allowedUsers(kClientCount);
    for (int index = 0; index < kClientCount; ++index) {
        currentUsers.push_back("70000000" + std::to_string(index));
        allowedUsers[index].push_back(currentUsers.back());
    }

    MultiRobloxLogWatcher watcher;
    watcher.start(
        [&seen](const RobloxClientInfo& client, const BiomeEvent& event) {
            seen.push_back(
                {client.logPath, event.userId, client.join.jobId, event.biome});
        },
        [&added](const RobloxClientInfo& client) {
            added.push_back(client.logPath);
        },
        [&removed](const RobloxClientInfo& client) {
            removed.push_back(client.logPath);
        });

    std::this_thread::sleep_for(std::chrono::milliseconds(1100));
    for (int index = 0; index < kClientCount; ++index) {
        writeClientLog(paths[index], "10000000-0000-0000-0000-" +
                                         std::to_string(index),
                       currentUsers[index], biomes[index], "700");
    }

    auto eventCountFor = [&seen](const std::wstring& path) {
        size_t count = 0;
        for (const Seen& event : seen) {
            if (event.path == path) ++count;
        }
        return count;
    };
    auto pathCount = [](const std::vector<std::wstring>& values,
                        const std::wstring& path) {
        size_t count = 0;
        for (const std::wstring& value : values) {
            if (value == path) ++count;
        }
        return count;
    };

    auto allInitialEventsSeen = [&] {
        for (const std::wstring& path : paths) {
            if (eventCountFor(path) == 0) return false;
        }
        return true;
    };
    for (int attempt = 0; attempt < 60 && !allInitialEventsSeen();
         ++attempt) {
        watcher.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    for (const std::wstring& path : paths) {
        check(eventCountFor(path) >= 1,
              "attaches every simulated client and reads its first biome");
    }
    check(pathCount(added, paths[0]) >= 1 &&
              pathCount(added, paths[1]) >= 1 &&
              pathCount(added, paths[2]) >= 1 &&
              pathCount(added, paths[3]) >= 1,
          "reports all four simulated client attachments");

    for (int cycle = 0; cycle < kReconnectCycles; ++cycle) {
        for (int index = 0; index < kClientCount; ++index) {
            const std::string jobId =
                "20000000-0000-0000-0000-" + std::to_string(index) + "-" +
                std::to_string(cycle);
            const std::string biome =
                biomes[(index + cycle + 1) %
                       (sizeof(biomes) / sizeof(biomes[0]))];
            appendClientSession(paths[index], jobId, currentUsers[index],
                                biome, "710");
        }
        watcher.poll();
    }
    for (const std::wstring& path : paths) {
        check(eventCountFor(path) >= static_cast<size_t>(kReconnectCycles + 1),
              "keeps detecting repeated same-file reconnect sessions");
    }

    const size_t beforeTruncation = eventCountFor(paths[1]);
    {
        std::ofstream truncate(paths[1].c_str(),
                               std::ios::binary | std::ios::trunc);
        check(static_cast<bool>(truncate), "truncates one simulated client log");
    }
    watcher.poll();
    currentUsers[1] = "80000001";
    allowedUsers[1].push_back(currentUsers[1]);
    writeClientLog(paths[1], "30000000-0000-0000-0000-1", currentUsers[1],
                   "NORMAL", "720");
    for (int attempt = 0;
         attempt < 30 && eventCountFor(paths[1]) < beforeTruncation + 1;
         ++attempt) {
        watcher.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    check(eventCountFor(paths[1]) == beforeTruncation + 1,
          "recovers one client after in-place truncation");

    const size_t beforeReplacement = eventCountFor(paths[2]);
    const auto retired = paths[2] + L".retired";
    check(MoveFileExW(paths[2].c_str(), retired.c_str(), MOVEFILE_WRITE_THROUGH) != FALSE,
          "removes one simulated log before path replacement");
    std::this_thread::sleep_for(std::chrono::milliseconds(1100));
    currentUsers[2] = "80000002";
    allowedUsers[2].push_back(currentUsers[2]);
    writeClientLog(paths[2], "40000000-0000-0000-0000-2", currentUsers[2],
                   "SNOWY", "730");
    for (int attempt = 0;
         attempt < 60 && eventCountFor(paths[2]) < beforeReplacement + 1;
         ++attempt) {
        watcher.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    check(eventCountFor(paths[2]) == beforeReplacement + 1,
          "reattaches a client after log-path replacement");
    check(pathCount(removed, paths[2]) == 1 &&
              pathCount(added, paths[2]) >= 2,
          "reports removal and replacement attachment for the churned client");

    appendClientSession(paths[2], "50000000-0000-0000-0000-2",
                        currentUsers[2], "RAINY", "731");
    watcher.poll();
    check(eventCountFor(paths[2]) == beforeReplacement + 2,
          "continues detecting the replacement client after reattachment");

    bool isolated = true;
    for (const Seen& event : seen) {
        for (int index = 0; index < kClientCount; ++index) {
            if (event.path != paths[index]) continue;
            bool knownUser = false;
            for (const std::string& userId : allowedUsers[index]) {
                if (event.userId == userId) {
                    knownUser = true;
                    break;
                }
            }
            if (!knownUser || event.jobId.empty()) isolated = false;
            break;
        }
    }
    check(isolated, "keeps user and job metadata isolated across all clients");

    std::vector<RobloxClientInfo> clients = watcher.clients();
    bool finalStateCorrect = true;
    for (int index = 0; index < kClientCount; ++index) {
        size_t matches = 0;
        for (const RobloxClientInfo& client : clients) {
            if (client.logPath != paths[index]) continue;
            ++matches;
            if (client.join.userId != currentUsers[index] ||
                client.join.jobId.empty()) {
                finalStateCorrect = false;
            }
        }
        if (matches != 1) finalStateCorrect = false;
    }
    check(finalStateCorrect,
          "leaves exactly one current client state for each simulated account");

    watcher.stop();
    DeleteFileW(retired.c_str());
    for (const std::wstring& path : paths) DeleteFileW(path.c_str());
}

void testJobChangeResetsSession() {
    std::printf("\nJob change session reset\n");
    const std::wstring dir = logDir();
    if (dir.empty()) {
        std::printf("  [SKIP] LOCALAPPDATA not set\n");
        return;
    }

    const std::wstring path =
        dir + L"\\ZZTEST_JobChange_Player_ACCOUNT_last.log";
    DeleteFileW(path.c_str());
    writeClientLog(path, "11111111-2222-3333-4444-555555555555", "888888888",
                   "RAINY", "601");

    std::vector<BiomeEvent> seen;
    RobloxLogWatcher watcher;
    check(watcher.startFile(
              path, true,
              [&seen](const BiomeEvent& event) { seen.push_back(event); }),
          "opens a log for job transition testing");
    for (int i = 0; i < 30 && seen.empty(); ++i) {
        watcher.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    const uint64_t firstGeneration = watcher.sessionGeneration();

    appendClientSession(path, "aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee",
                        "999999999", "RAINY", "602");
    for (int i = 0; i < 30 && seen.size() < 2; ++i) {
        watcher.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }

    check(seen.size() == 2 && seen.front().biome == "RAINY" &&
              seen.back().biome == "RAINY",
          "does not suppress the first biome of a new server job");
    check(watcher.sessionGeneration() > firstGeneration,
          "increments the session generation after a new job");
    checkEq(watcher.joinInfo().userId, "999999999",
            "new job metadata replaces the previous userId");

    watcher.stop();
    DeleteFileW(path.c_str());
}

void testClientRemovalAndLogReplacement() {
    std::printf("\nClient removal and log replacement\n");
    const std::wstring dir = logDir();
    if (dir.empty()) {
        std::printf("  [SKIP] LOCALAPPDATA not set\n");
        return;
    }

    const std::wstring path =
        dir + L"\\ZZTEST_Replacement_Player_ACCOUNT_last.log";
    DeleteFileW(path.c_str());

    std::vector<std::string> seenBiomes;
    std::vector<std::wstring> added;
    std::vector<std::wstring> removed;
    MultiRobloxLogWatcher watcher;
    watcher.start(
        [&seenBiomes](const RobloxClientInfo&, const BiomeEvent& event) {
            seenBiomes.push_back(event.biome);
        },
        [&added](const RobloxClientInfo& client) {
            added.push_back(client.logPath);
        },
        [&removed](const RobloxClientInfo& client) {
            removed.push_back(client.logPath);
        });

    std::this_thread::sleep_for(std::chrono::milliseconds(1100));
    writeClientLog(path, "11111111-2222-3333-4444-555555555555", "444444444",
                   "RAINY", "401");
    for (int i = 0; i < 60 && seenBiomes.empty(); ++i) {
        watcher.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    check(seenBiomes.size() == 1 && seenBiomes.front() == "RAINY",
          "tracks the first session before replacement");

    const auto retired = path + L".retired";
    check(MoveFileExW(path.c_str(), retired.c_str(), MOVEFILE_WRITE_THROUGH) != FALSE, "moves the old simulated log");
    std::this_thread::sleep_for(std::chrono::milliseconds(1100));
    writeClientLog(path, "aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee", "555555555",
                   "SNOWY", "402");
    for (int i = 0; i < 80 && seenBiomes.size() < 2; ++i) {
        watcher.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    check(seenBiomes.size() == 2 && seenBiomes.back() == "SNOWY",
          "rebinds when a Roblox log path is replaced");
    size_t pathAdded = 0;
    for (const std::wstring& addedPath : added) {
        if (addedPath == path) ++pathAdded;
    }
    size_t pathRemoved = 0;
    for (const std::wstring& removedPath : removed) {
        if (removedPath == path) ++pathRemoved;
    }
    check(pathAdded == 2 && pathRemoved == 1,
          "reports one client removal and one replacement attachment");
    bool replacementStillTracked = false;
    for (const RobloxClientInfo& client : watcher.clients()) {
        if (client.logPath == path) {
            replacementStillTracked = true;
            checkEq(client.join.userId, "555555555",
                "replacement client does not retain the old userId");
        }
    }
    check(replacementStillTracked, "keeps the replacement client attached");

    watcher.stop();
    DeleteFileW(retired.c_str());
    DeleteFileW(path.c_str());
}

bool restampLogCreationTime(const std::wstring& path, int64_t deltaTicks) {
    HANDLE handle = CreateFileW(
        path.c_str(), FILE_WRITE_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return false;
    FILETIME created{};
    FILETIME accessed{};
    FILETIME written{};
    if (!GetFileTime(handle, &created, &accessed, &written)) {
        CloseHandle(handle);
        return false;
    }
    ULARGE_INTEGER value{};
    value.LowPart = created.dwLowDateTime;
    value.HighPart = created.dwHighDateTime;
    value.QuadPart += static_cast<ULONGLONG>(deltaTicks);
    created.dwLowDateTime = value.LowPart;
    created.dwHighDateTime = value.HighPart;
    const BOOL ok = SetFileTime(handle, &created, nullptr, nullptr);
    CloseHandle(handle);
    return ok != FALSE;
}

void testLogFileIdentityMatching() {
    std::printf("\nLog file identity matching\n");
    const std::wstring dir = logDir();
    if (dir.empty()) {
        std::printf("  [SKIP] LOCALAPPDATA not set\n");
        return;
    }

    const std::wstring path =
        dir + L"\\ZZTEST_Identity_Player_MATCH_last.log";
    DeleteFileW(path.c_str());
    writeClientLog(path, "11111111-2222-3333-4444-555555555555", "888888888",
                   "WINDY", "601");

    RobloxLogWatcher watcher;
    check(watcher.startFile(path, false, [](const BiomeEvent&) {}),
          "opens a ZZTEST Player log for identity matching");

    RobloxLogFile discovered{};
    for (const RobloxLogFile& file : RobloxLogWatcher::discoverPlayerLogs()) {
        if (file.path == path) {
            discovered = file;
            break;
        }
    }
    check(!discovered.path.empty(), "discovers the tailed ZZTEST Player log");
    check(watcher.matchesFile(discovered),
          "discovered file matches the open watcher");

    RobloxLogFile unknownIdentity = discovered;
    unknownIdentity.createdFileTime += 20000000;
    unknownIdentity.fileIndex = 0;
    unknownIdentity.volumeSerialNumber = 0;
    check(watcher.matchesFile(unknownIdentity),
          "unknown NTFS identity still matches the same path");

    RobloxLogFile differentIndex = discovered;
    differentIndex.fileIndex =
        discovered.fileIndex == 0 ? 1 : discovered.fileIndex + 1;
    differentIndex.volumeSerialNumber =
        discovered.volumeSerialNumber == 0 ? 1
                                           : discovered.volumeSerialNumber;
    check(!watcher.matchesFile(differentIndex),
          "a different known fileIndex does not match");

    watcher.stop();
    DeleteFileW(path.c_str());
}

void testRestampedLogDoesNotCycle() {
    std::printf("\nRestamped log does not cycle\n");
    const std::wstring dir = logDir();
    if (dir.empty()) {
        std::printf("  [SKIP] LOCALAPPDATA not set\n");
        return;
    }

    const std::wstring path =
        dir + L"\\ZZTEST_Restamp_Player_ACCOUNT_last.log";
    DeleteFileW(path.c_str());

    std::vector<std::wstring> added;
    std::vector<std::wstring> removed;
    MultiRobloxLogWatcher watcher;
    watcher.start(
        [](const RobloxClientInfo&, const BiomeEvent&) {},
        [&added](const RobloxClientInfo& client) {
            added.push_back(client.logPath);
        },
        [&removed](const RobloxClientInfo& client) {
            removed.push_back(client.logPath);
        });

    std::this_thread::sleep_for(std::chrono::milliseconds(1100));
    writeClientLog(path, "aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee", "999999999",
                   "SNOWY", "602");
    for (int i = 0; i < 60; ++i) {
        watcher.poll();
        bool attached = false;
        for (const std::wstring& addedPath : added) {
            if (addedPath == path) attached = true;
        }
        if (attached) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    size_t addedForPath = 0;
    for (const std::wstring& addedPath : added) {
        if (addedPath == path) ++addedForPath;
    }
    size_t removedForPath = 0;
    for (const std::wstring& removedPath : removed) {
        if (removedPath == path) ++removedForPath;
    }
    check(addedForPath == 1 && removedForPath == 0,
          "attaches the restamp fixture once");
    check(restampLogCreationTime(path, 20000000),
          "restamps the log creation time with SetFileTime");

    for (int i = 0; i < 30; ++i) {
        watcher.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    addedForPath = 0;
    for (const std::wstring& addedPath : added) {
        if (addedPath == path) ++addedForPath;
    }
    removedForPath = 0;
    for (const std::wstring& removedPath : removed) {
        if (removedPath == path) ++removedForPath;
    }
    check(addedForPath == 1 && removedForPath == 0,
          "SetFileTime restamp does not spam added/removed");

    watcher.stop();
    DeleteFileW(path.c_str());
}

void testLogTruncationResetsSession() {
    std::printf("\nLog truncation session reset\n");
    const std::wstring dir = logDir();
    if (dir.empty()) {
        std::printf("  [SKIP] LOCALAPPDATA not set\n");
        return;
    }

    const std::wstring path =
        dir + L"\\ZZTEST_Truncation_Player_ACCOUNT_last.log";
    DeleteFileW(path.c_str());
    writeClientLog(path, "11111111-2222-3333-4444-555555555555", "666666666",
                   "GLITCHED", "501");

    std::vector<BiomeEvent> seen;
    RobloxLogWatcher watcher;
    check(watcher.startFile(
              path, true,
              [&seen](const BiomeEvent& event) { seen.push_back(event); }),
          "opens a fixed log for truncation testing");
    for (int i = 0; i < 30 && seen.empty(); ++i) {
        watcher.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    check(seen.size() == 1 && watcher.joinInfo().userId == "666666666",
          "reads the initial session");
    const uint64_t firstGeneration = watcher.sessionGeneration();

    {
        std::ofstream f(path.c_str(), std::ios::binary | std::ios::app);
        f << std::string(4096, 'x') << "\n";
    }
    watcher.poll();

    writeClientLog(path, "aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee", "777777777",
                   "NORMAL", "502");
    for (int i = 0; i < 30 && seen.size() < 2; ++i) {
        watcher.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }

    check(seen.size() == 2 && seen.back().biome == "NORMAL",
          "detects the first biome after in-place log truncation");
    check(watcher.sessionGeneration() > firstGeneration,
          "increments the session generation after truncation");
    checkEq(watcher.joinInfo().userId, "777777777",
            "clears stale join metadata after truncation");

    watcher.stop();
    DeleteFileW(path.c_str());
}

#include "log_recovery_checks.hpp"

void testExistingClientJoinBootstrap() {
    std::printf("\nExisting-client join bootstrap\n");
    const std::wstring dir = logDir();
    if (dir.empty()) {
        std::printf("  [SKIP] LOCALAPPDATA not set\n");
        return;
    }

    const std::wstring path =
        dir + L"\\ZZTEST_Existing_Player_BOOTSTRAP_last.log";
    DeleteFileW(path.c_str());
    writeClientLog(path, "cccccccc-1111-2222-3333-cccccccccccc",
                   "333333333", "NORMAL", "303");
    std::this_thread::sleep_for(std::chrono::milliseconds(1100));

    std::vector<BiomeEvent> seen;
    MultiRobloxLogWatcher watcher;
    watcher.start([&seen](const RobloxClientInfo&, const BiomeEvent& event) {
        seen.push_back(event);
    });

    for (int i = 0; i < 15; ++i) {
        watcher.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    check(seen.empty(), "existing biome is not replayed");

    bool joinBootstrapped = false;
    for (const RobloxClientInfo& client : watcher.clients()) {
        if (client.logPath == path &&
            client.join.userId == "333333333" &&
            client.join.jobId == "cccccccc-1111-2222-3333-cccccccccccc") {
            joinBootstrapped = true;
        }
    }
    check(joinBootstrapped,
          "existing client join info is available for ownership checks");

    {
        std::ofstream f(path.c_str(), std::ios::binary | std::ios::app);
        f << "2026-08-19T12:08:38.386Z,66.3,1,6,Info [FLog::CreatorOutput] "
             "[BloxstrapRPC] {\"command\":\"SetRichPresence\",\"data\":{\"state\":\"x\","
             "\"smallImage\":{\"hoverText\":\"Sol's RNG\",\"assetId\":1},"
             "\"largeImage\":{\"hoverText\":\"RAINY\",\"assetId\":304}}}\n";
    }

    for (int i = 0; i < 30 && seen.empty(); ++i) {
        watcher.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    check(seen.size() == 1 && seen.front().biome == "RAINY" &&
              seen.front().userId == "333333333",
          "new biome after startup is detected with the bootstrapped join");

    watcher.stop();
    DeleteFileW(path.c_str());
}

void testDisconnectLogDetection() {
    std::printf("\nDisconnect log detection\n");
    const std::wstring dir = logDir();
    if (dir.empty()) {
        std::printf("  [SKIP] LOCALAPPDATA not set\n");
        return;
    }
    CreateDirectoryW(dir.c_str(), nullptr);

    const auto pollFor = [](RobloxLogWatcher& watcher,
                            std::vector<DisconnectEvent>& seen, size_t want) {
        for (int i = 0; i < 30 && seen.size() < want; ++i) {
            watcher.poll();
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    };

    {
        const std::wstring path =
            dir + L"\\ZZTEST_Disconnect_267_Player_TEST_last.log";
        DeleteFileW(path.c_str());
        {
            std::ofstream f(path.c_str(), std::ios::binary);
            f << "2026-09-04T18:00:00.000Z,1.0,1,6 [FLog::Output] start\n";
        }
        std::vector<DisconnectEvent> seen;
        RobloxLogWatcher watcher;
        check(watcher.startFile(
                  path, true, [](const BiomeEvent&) {},
                  [&seen](const DisconnectEvent& event) {
                      seen.push_back(event);
                  }),
              "opens a log for 267 kick detection");
        {
            std::ofstream f(path.c_str(), std::ios::binary | std::ios::app);
            f << "2026-09-04T18:00:01.000Z,2.0,1,7 [FLog::Network] "
                 "Disconnect reason received: 267\n";
            f << "2026-09-04T18:00:01.010Z,2.0,1,7 [FLog::Network] Client has "
                 "been disconnected with reason: [Auto Rejoin]: Rejoining... "
                 "[Attempt #3] (Error Code: 267)\n";
        }
        pollFor(watcher, seen, 1);
        check(seen.size() == 1, "recognises a 267 Auto Rejoin kick once");
        if (!seen.empty()) {
            check(seen.front().reasonCode == 267,
                  "records LuaKick reason code 267");
        }
        watcher.stop();
        DeleteFileW(path.c_str());
    }

    {
        const std::wstring path =
            dir + L"\\ZZTEST_Disconnect_ASAP_Player_TEST_last.log";
        DeleteFileW(path.c_str());
        {
            std::ofstream f(path.c_str(), std::ios::binary);
            f << "2026-09-04T18:00:00.000Z,1.0,1,6 [FLog::Output] start\n";
        }
        std::vector<DisconnectEvent> seen;
        RobloxLogWatcher watcher;
        check(watcher.startFile(
                  path, true, [](const BiomeEvent&) {},
                  [&seen](const DisconnectEvent& event) {
                      seen.push_back(event);
                  }),
              "opens a log for ASAP disconnect filtering");
        {
            std::ofstream f(path.c_str(), std::ios::binary | std::ios::app);
            f << "2026-09-04T18:00:01.000Z,2.0,1,7 [FLog::Network] "
                 "Connection lost\n";
            f << "2026-09-04T18:00:01.000Z,2.0,1,7 [FLog::Network] "
                 "Connection lost: connectMode: Disconnect ASAP, timeMS:141103, "
                 "connectionTime 2262\n";
        }
        pollFor(watcher, seen, 1);
        check(seen.empty(),
              "does not treat Connection lost / Disconnect ASAP as a kick");
        watcher.stop();
        DeleteFileW(path.c_str());
    }

    {
        const std::wstring path =
            dir + L"\\ZZTEST_Disconnect_273_Player_TEST_last.log";
        DeleteFileW(path.c_str());
        {
            std::ofstream f(path.c_str(), std::ios::binary);
            f << "2026-09-04T18:00:00.000Z,1.0,1,6 [FLog::Output] start\n";
        }
        std::vector<DisconnectEvent> seen;
        RobloxLogWatcher watcher;
        check(watcher.startFile(
                  path, true, [](const BiomeEvent&) {},
                  [&seen](const DisconnectEvent& event) {
                      seen.push_back(event);
                  }),
              "opens a log for 273 take-over detection");
        {
            std::ofstream f(path.c_str(), std::ios::binary | std::ios::app);
            f << "2026-09-04T18:31:18.686Z,108.6,1,7 [FLog::Network] "
                 "Disconnect reason received: 273\n";
            f << "2026-09-04T18:31:18.716Z,108.7,1,7 [FLog::Network] Client "
                 "has been disconnected with reason: Disconnected from game, "
                 "possibly due to game joined from another device\n";
        }
        pollFor(watcher, seen, 2);
        check(seen.size() == 1,
              "recognises a 273 same-account take-over once");
        if (!seen.empty()) {
            check(seen.front().reasonCode == 273,
                  "records evicted / another-device reason code 273");
        }
        watcher.stop();
        DeleteFileW(path.c_str());
    }

    {
        const std::wstring path =
            dir + L"\\ZZTEST_Disconnect_273Text_Player_TEST_last.log";
        DeleteFileW(path.c_str());
        {
            std::ofstream f(path.c_str(), std::ios::binary);
            f << "2026-09-04T18:00:00.000Z,1.0,1,6 [FLog::Output] start\n";
        }
        std::vector<DisconnectEvent> seen;
        RobloxLogWatcher watcher;
        check(watcher.startFile(
                  path, true, [](const BiomeEvent&) {},
                  [&seen](const DisconnectEvent& event) {
                      seen.push_back(event);
                  }),
              "opens a log for 273 take-over text detection");
        {
            std::ofstream f(path.c_str(), std::ios::binary | std::ios::app);
            f << "2026-09-04T18:31:18.716Z,108.7,1,7 [FLog::Network] Client "
                 "has been disconnected with reason: Same account launched "
                 "experience from different device. Reconnect if you prefer "
                 "to use this device. (Error Code: 273)\n";
        }
        pollFor(watcher, seen, 1);
        check(seen.size() == 1,
              "recognises take-over text without a preceding 273 code");
        if (!seen.empty()) {
            check(seen.front().reasonCode == 273,
                  "records take-over text as reason code 273");
        }
        watcher.stop();
        DeleteFileW(path.c_str());
    }
}

void testMultiInstanceGuard() {
    std::printf("\nMulti-instance guard\n");

    MultiInstanceGuard first;
    if (first.enable()) {
        MultiInstanceGuard second;
        check(first.active(), "first manager owns the macro-only guard");
        check(!second.enable(), "second owner is rejected");
        check(second.alreadyExisted(),
              "second guard reports that the macro guard already existed");
        second.disable();
        check(first.active(),
              "closing second handle does not release first macro guard");
    } else {
        // A real Roblox client may already be open while tests run. Detecting
        // that state is the expected behaviour; do not kill the user's client
        // just to make the exclusive-ownership branch testable.
        check(first.alreadyExisted(),
              "detects an existing macro guard owner");
        std::printf("  [SKIP] exclusive ownership branch (another macro is running)\n");
    }
    if (first.active() && first.enableRobloxMultiInstance()) {
        bool held = false;
        for (int attempt = 0; attempt < 20 && !held; ++attempt) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            held = first.robloxMultiInstanceHeld();
        }
        if (held) {
            check(true, "experimental Roblox singleton mutex can be held");
        } else {
            std::printf(
                "  [SKIP] singleton mutex is currently owned by another process\n");
        }
        first.disableRobloxMultiInstance();
        check(!first.robloxMultiInstanceEnabled(),
              "experimental singleton mutex mode releases cleanly");
    }
    first.disable();
}

void testAccountStorageAndLinks() {
    using launch_policy::Request;
    check(launch_policy::isBloxstrap(L"C:\\custom path\\BLOXSTRAP.exe") &&
          !launch_policy::isBloxstrap(L"C:\\Bloxstrap\\RobloxPlayerBeta.exe") &&
          !launch_policy::isBloxstrap(L""),
          "recognizes the configured Bloxstrap handler by executable, not the directory name");
    for (int status : {401, 403}) {
        LaunchResult result;
        result.requiresUserAction = launch_policy::accessDenied(status);
        check(!result.canRetry(), "a Roblox authentication or permission denial stops account retries");
        const auto share = launch_policy::requestError(Request::shareLink, status);
        const auto ticket = launch_policy::requestError(Request::loginTicket, status);
        check(share != ticket && share.find(std::to_string(status)) != std::string::npos &&
              ticket.find(std::to_string(status)) != std::string::npos,
              "share-link and login-ticket failures identify the operation and HTTP status");
    }
    for (int status : {0, 429, 500, 503}) {
        LaunchResult result;
        result.requiresUserAction = launch_policy::accessDenied(status);
        check(result.canRetry(), "transient network and server failures retain bounded retries");
    }
    LaunchResult active;
    active.clientLeftOpen = true;
    check(!active.canRetry(), "a live client is never duplicated by the launch retry loop");
    std::printf("\nAccount credentials and private links\n");

    RobloxAccount account;
    account.userId = "1111111111";
    account.username = "example_player";
    account.displayName = "Example";
    account.setCookie("secret-cookie-test-value");
    account.setWebhookUrl("https://discord.test/account-webhook");
    check(!account.protectedCookie.empty(),
          "DPAPI produces an encrypted account cookie");
    check(account.protectedCookie != "secret-cookie-test-value",
          "encrypted account record does not contain plaintext cookie");
    checkEq(account.cookie(), "secret-cookie-test-value",
            "DPAPI account cookie decrypts for current Windows user");
    checkEq(account.label(), "Example (@example_player)",
            "account label includes display name and username");
    check(account.protectedWebhookUrl !=
              "https://discord.test/account-webhook" &&
              account.webhookUrl() == "https://discord.test/account-webhook",
          "per-account webhook is encrypted and decrypts for this Windows user");

    AccountStore accountStore;
    account.privateServerLink = "https://roblox.test/account-private";
    accountStore.addOrUpdate(account);
    RobloxAccount refreshedAccount;
    refreshedAccount.userId = account.userId;
    refreshedAccount.username = account.username;
    refreshedAccount.displayName = account.displayName;
    refreshedAccount.setCookie("refreshed-cookie");
    accountStore.addOrUpdate(refreshedAccount);
    check(accountStore.accounts().size() == 1 &&
              accountStore.accounts()[0].privateServerLink ==
                  "https://roblox.test/account-private" &&
              accountStore.accounts()[0].webhookUrl() ==
                  "https://discord.test/account-webhook",
          "account refresh preserves the private link and Webhook override");

    std::string placeId;
    std::string linkCode;
    check(AccountLauncher::parseDirectPrivateServerLink(
              "https://www.roblox.com/games/15532962292/Sols-RNG"
              "?privateServerLinkCode=ABC_def-123",
              placeId, linkCode),
          "parses direct private-server link");
    checkEq(placeId, "15532962292", "extracts account place ID");
    checkEq(linkCode, "ABC_def-123", "extracts account private link code");
    check(!AccountLauncher::parseDirectPrivateServerLink(
              "https://www.roblox.com/games/15532962292/Sols-RNG", placeId,
              linkCode),
          "rejects a normal game URL without a private code");
    std::string shareCode;
    check(AccountLauncher::parseSharePrivateServerLink(
              "https://www.roblox.com/share?code=ShareCode99&type=Server",
              shareCode),
          "parses roblox.com/share private-server links");
    checkEq(shareCode, "ShareCode99", "extracts share link code");
    check(AccountLauncher::looksLikePrivateServerLink(
              "https://www.roblox.com/share?code=ShareCode99&type=Server"),
          "share links count as private-server links");
    std::string linkError;
    check(!AccountLauncher::looksLikePrivateServerLink(
              "https://example.com/not-roblox", &linkError) &&
              !linkError.empty(),
          "rejects unrelated URLs with a Chinese error");
    checkEq(AccountLauncher::canonicalPrivateServerUrl("15532962292",
                                                       "ABC_def-123"),
            "https://www.roblox.com/games/15532962292/"
            "game?privateServerLinkCode=ABC_def-123",
            "canonicalises placeId + linkCode to a direct games URL");
}

void testHotkeySettings() {
    std::printf("\nHotkey settings\n");
    Config config;
    const HotkeySettings defaults{{VK_F1, 0}, {VK_F2, 0}};
    check(config.hotkeys == defaults, "the default shortcuts are F1 and F2");
    check(!hotkeys::validBinding({VK_F12, 0}) &&
              !hotkeys::validBinding({VK_F15, 0}) &&
              !hotkeys::validBinding({'A', hotkeys::kCtrl}) &&
              !hotkeys::validBinding({'Q', hotkeys::kShift}) &&
              !hotkeys::validBinding({VK_F8, MOD_WIN}),
          "reserved or unsafe shortcut choices are rejected");
    const HotkeySettings custom{{'Q', hotkeys::kCtrl | hotkeys::kShift},
                                {VK_F8, hotkeys::kAlt}};
    check(hotkeys::validSettings(custom) &&
              !hotkeys::validSettings({custom.start, custom.start}),
          "modified shortcuts are accepted and duplicates are rejected");

    config.hotkeys = custom;
    const json::Value exported = config.exportJson(false);
    Config imported;
    check(imported.importJson(exported, false) && imported.hotkeys == custom,
          "settings export and import round-trip both shortcuts");
    check(imported.importJson(json::Object{}, false) && imported.hotkeys == custom,
          "an old settings export preserves current shortcuts");

    json::Value duplicate = exported;
    json::Value duplicatedBindings = exported["hotkeys"];
    duplicatedBindings.set("stop", duplicatedBindings["start"]);
    duplicate.set("hotkeys", duplicatedBindings);
    check(imported.importJson(duplicate, false) && imported.hotkeys == custom,
          "duplicate imported shortcuts preserve current bindings");

    json::Value malformed;
    check(json::parse(R"({"hotkeys":{"start":{"key":112.5,"modifiers":0},"stop":{"key":113,"modifiers":0}}})",
                      malformed) && imported.importJson(malformed, false) &&
              imported.hotkeys == custom,
          "fractional imported virtual keys preserve current bindings");
}

void testSettingsFileWrites() {
    const auto dir = std::filesystem::temp_directory_path() / "atomic-writes";
    std::filesystem::create_directory(dir);
    const auto file = dir / L"設定.json";
    const auto path = file.u8string();
    const auto read = [](const std::filesystem::path& target) {
        std::ifstream in(target, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), {});
    };
    auto oldTemp = file;
    oldTemp += L".tmp";
    std::ofstream(oldTemp) << "unrelated";
    check(Config::writeFileAtomically(path, "previous"), "creates settings at a Unicode path");
    HANDLE locked = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    check(locked != INVALID_HANDLE_VALUE, "opens existing settings without delete sharing");
    if (locked != INVALID_HANDLE_VALUE) {
        check(!Config::writeFileAtomically(path, "replacement"), "reports a locked destination");
        CloseHandle(locked);
    }
    check(read(file) == "previous", "a failed replacement preserves the original settings");

    std::promise<void> start;
    auto ready = start.get_future().share();
    std::vector<std::future<bool>> writers;
    constexpr size_t size = 1024 * 1024 + 23;
    for (const char mark : {'A', 'B', 'C', 'D'}) {
        writers.push_back(std::async(std::launch::async, [ready, path, mark] {
            const std::string bytes(size, mark);
            ready.wait();
            return Config::writeFileAtomically(path, bytes);
        }));
    }
    start.set_value();
    for (auto& writer : writers) check(writer.get(), "concurrent settings writer completes");
    const auto saved = read(file);
    check(saved.size() == size && saved.front() >= 'A' && saved.front() <= 'D' &&
          saved.find_first_not_of(saved.front()) == std::string::npos,
          "the destination contains one complete writer's data");
    check(read(oldTemp) == "unrelated", "writers never truncate another sibling temporary file");
    check(Config::writeFileAtomically(path, "") && read(file).empty(), "empty data replaces the previous file");
    check(std::distance(std::filesystem::directory_iterator(dir), std::filesystem::directory_iterator{}) == 2,
          "success and failure leave no new temporary files");
}

void testSinisterSettings() {
    std::printf("\nSinister settings migration\n");
    const std::string path = Config::configPath();
    CreateDirectoryW(http::toWide(Config::configDir()).c_str(), nullptr);
    Config config;
    check(Config::writeFileAtomically(path, R"({"sinisterDetectionEnabled":false})") &&
              config.load() && !config.sinisterSDetectionEnabled && !config.sinisterPDetectionEnabled,
          "a disabled legacy switch keeps both NPCs disabled");

    config.sinisterPDetectionEnabled = true;
    Config reloaded;
    check(config.save() && reloaded.load() && !reloaded.sinisterSDetectionEnabled &&
              reloaded.sinisterPDetectionEnabled,
          "saving and reloading preserves independent switches");
    std::ifstream savedSettings(http::toWide(path).c_str(), std::ios::binary);
    const std::string diskBytes(std::istreambuf_iterator<char>{savedSettings}, {});
    savedSettings.close();
    json::Value disk;
    auto expected = config.exportJson(false);
    expected.set("robloxCookieProtected", "");
    check(json::parse(diskBytes, disk) && disk.dump() == expected.dump(),
          "disk settings and exported preferences share every preference field");
    check(localizeUserFacingLog(L"sent Space to account 42") == L"已對帳戶送出空白鍵 42" &&
          localizeUserFacingLog(L"fixture") == L"fixture",
          "log translation preserves account identifiers and unknown text");

    Config imported;
    imported.sinisterPDetectionEnabled = false;
    check(imported.importJson(reloaded.exportJson(false), false) &&
              !imported.sinisterSDetectionEnabled && imported.sinisterPDetectionEnabled,
          "the explicit NPC settings win over the legacy value when imported");

    json::Value legacy(json::Object{});
    legacy.set("sinisterDetectionEnabled", true);
    check(imported.importJson(legacy, false) && imported.sinisterSDetectionEnabled &&
              imported.sinisterPDetectionEnabled,
          "an enabled legacy export enables both NPCs");
    DeleteFileW(http::toWide(path).c_str());
}

void testSettingsTransfer() {
    std::printf("\nSettings export/import\n");

    wchar_t tempDir[MAX_PATH]{};
    const DWORD length = GetTempPathW(MAX_PATH, tempDir);
    if (length == 0 || length >= MAX_PATH) {
        std::printf("  [SKIP] temp directory unavailable\n");
        return;
    }
    const std::wstring safePath =
        std::wstring(tempDir) + L"OvertureMacro_safe_test.json";
    const std::wstring allPath =
        std::wstring(tempDir) + L"OvertureMacro_all_test.json";
    DeleteFileW(safePath.c_str());
    DeleteFileW(allPath.c_str());

    Config sourceConfig;
    sourceConfig.webhookUrl = "https://discord.test/webhook";
    sourceConfig.edenPingUserId = "123456789";
    sourceConfig.rareBiomeScreenshotEnabled = false;
    sourceConfig.lockUserInputDuringPlayNavigation = false;
    sourceConfig.autoReconnectOnDisconnectEnabled = true;
    sourceConfig.setRobloxCookie("config-transfer-cookie");

    AccountStore sourceAccounts;
    RobloxAccount sourceAccount;
    sourceAccount.userId = "987654321";
    sourceAccount.username = "transfer-user";
    sourceAccount.displayName = "Transfer User";
    sourceAccount.privateServerLink = "https://roblox.test/private";
    sourceAccount.setCookie("account-transfer-cookie");
    sourceAccount.setWebhookUrl("https://discord.test/account-transfer-webhook");
    sourceAccounts.accounts().push_back(sourceAccount);

    std::string error;
    check(settings_transfer::exportFile(
              http::toUtf8(safePath), sourceConfig, sourceAccounts, false,
              error),
          "exports preferences and account metadata");

    Config safeConfig;
    AccountStore safeAccounts;
    check(settings_transfer::importFile(http::toUtf8(safePath), safeConfig,
                                        safeAccounts, error),
          "imports preferences and account metadata");
    checkEq(safeConfig.webhookUrl, sourceConfig.webhookUrl,
            "safe import restores webhook URL");
    check(!safeConfig.lockUserInputDuringPlayNavigation,
          "safe import restores the navigation input-lock preference");
    check(safeConfig.autoReconnectOnDisconnectEnabled,
          "safe import restores the disconnect reconnect preference");
    check(safeConfig.robloxCookie().empty(),
          "safe import excludes the config cookie");
    check(safeAccounts.accounts().size() == 1 &&
              safeAccounts.accounts()[0].privateServerLink ==
                  sourceAccount.privateServerLink &&
              safeAccounts.accounts()[0].cookie().empty(),
          "safe import restores account metadata without cookie");
    check(safeAccounts.accounts().size() == 1 &&
             safeAccounts.accounts()[0].webhookUrl() ==
                 "https://discord.test/account-transfer-webhook",
          "safe import restores the per-account webhook override");

    json::Value legacyConfig = sourceConfig.exportJson(false);
    legacyConfig.set("antiAfkAction", "W");
    Config migratedConfig;
    check(migratedConfig.importJson(legacyConfig, false),
          "imports legacy direction-key Anti-AFK setting");
    checkEq(migratedConfig.antiAfkAction, "F15",
            "legacy direction-key Anti-AFK setting falls back to F15");

    check(settings_transfer::exportFile(
              http::toUtf8(allPath), sourceConfig, sourceAccounts, true, error),
          "exports all settings and credentials");
    Config allConfig;
    AccountStore allAccounts;
    check(settings_transfer::importFile(http::toUtf8(allPath), allConfig,
                                        allAccounts, error),
          "imports all settings and credentials");
    checkEq(allConfig.robloxCookie(), "config-transfer-cookie",
            "full import restores config cookie");
    check(!allConfig.lockUserInputDuringPlayNavigation,
          "full import restores the navigation input-lock preference");
    check(allConfig.autoReconnectOnDisconnectEnabled,
          "full import restores the disconnect reconnect preference");
    check(allAccounts.accounts().size() == 1 &&
              allAccounts.accounts()[0].cookie() == "account-transfer-cookie",
          "full import restores account cookie");
    check(allAccounts.accounts().size() == 1 &&
             allAccounts.accounts()[0].webhookUrl() ==
                 "https://discord.test/account-transfer-webhook",
          "full import restores the per-account webhook override");

    DeleteFileW(safePath.c_str());
    DeleteFileW(allPath.c_str());
}

void testSafeDiagnostics() {
    std::printf("\nSafe diagnostics export\n");

    wchar_t tempDir[MAX_PATH]{};
    const DWORD length = GetTempPathW(MAX_PATH, tempDir);
    if (length == 0 || length >= MAX_PATH) {
        std::printf("  [SKIP] temp directory unavailable\n");
        return;
    }
    const std::wstring path =
        std::wstring(tempDir) + L"OvertureMacro_diagnostics_test.json";
    DeleteFileW(path.c_str());

    Config config;
    config.webhookUrl = "https://discord.test/api/webhooks/secret";
    config.serverOwnershipCheckEnabled = true;
    config.autoReconnectOnDisconnectEnabled = true;
    config.setRobloxCookie("diagnostic-config-cookie");

    AccountStore accounts;
    RobloxAccount account;
    account.userId = "123456789";
    account.username = "diagnostic-user";
    account.displayName = "Diagnostic User";
    account.privateServerLink = "https://roblox.test/private-secret";
    account.setCookie("diagnostic-account-cookie");
    account.setWebhookUrl("https://discord.test/diagnostic-account-webhook");
    accounts.accounts().push_back(account);

    DetectionSnapshot snapshot;
    snapshot.capturedAtMs = 1234;
    snapshot.monitoredClients = 1;
    snapshot.verifiedAccounts = 1;
    snapshot.pausedAccounts = 1;
    snapshot.latestBiome = "RAINY";
    snapshot.latestError = "[ERROR] HTTPS://discord.test/runtime-error-secret";
    DetectionClientSnapshot client;
    client.client.logName = "Player_123_last.log";
    client.client.processId = 4321;
    client.client.join.userId = account.userId;
    client.client.join.jobId = "job-diagnostic";
    client.client.join.placeId = "15532962292";
    client.client.currentBiome = "RAINY";
    client.accountLabel = account.label();
    client.status = "Verified";
    client.automationPaused = true;
    client.lastError = "[ERROR] .ROBLOSECURITY=client-error-secret HTTP://roblox.test/client-url-secret";
    snapshot.clients.push_back(client);

    const std::string stampedLog = diagnostics::timestampLog("[INFO] diagnostic message");
    check(stampedLog.size() > 23 && stampedLog[0] == '[' &&
              stampedLog.substr(20, 3) == "Z] " &&
              stampedLog.substr(23) == "[INFO] diagnostic message",
          "diagnostic lines receive a UTC timestamp before export");
    std::vector<std::string> recentLogs(250, "[INFO] earlier diagnostic line");
    recentLogs.push_back(stampedLog);
    recentLogs.push_back("[ERROR] .ROBLOSECURITY=diagnostic-log-cookie; .ROBLOSECURITY=second-log-secret");
    recentLogs.push_back("[ERROR] request https://discord.test/api/webhooks/log-url-secret and http://roblox.test/private-log-secret");
    std::string error;
    check(diagnostics::exportSafeFile(
              http::toUtf8(path), config, accounts, snapshot, recentLogs, error, 17),
          "exports a safe diagnostic report");

    std::ifstream input(path.c_str(), std::ios::binary);
    std::stringstream contents;
    contents << input.rdbuf();
    const std::string report = contents.str();
    check(report.find("diagnostic-config-cookie") == std::string::npos &&
              report.find("diagnostic-account-cookie") == std::string::npos &&
              report.find("discord.test/api/webhooks/secret") ==
                  std::string::npos &&
              report.find("diagnostic-account-webhook") == std::string::npos &&
              report.find("roblox.test/private-secret") == std::string::npos &&
              report.find("diagnostic-log-cookie") == std::string::npos &&
              report.find("second-log-secret") == std::string::npos &&
              report.find("log-url-secret") == std::string::npos &&
              report.find("private-log-secret") == std::string::npos &&
              report.find("runtime-error-secret") == std::string::npos &&
              report.find("client-error-secret") == std::string::npos &&
              report.find("client-url-secret") == std::string::npos,
          "diagnostic report excludes cookies, webhook URLs, and private links");

    json::Value parsed;
    check(json::parse(report, parsed) && parsed["windows"].is_object() &&
              parsed["runtime"]["clients"].is_array() &&
              parsed["runtime"]["clients"][0]["jobId"].as_string() ==
                  "job-diagnostic",
          "diagnostic report contains platform and process/job mapping");
    check(parsed["settings"]["autoReconnectOnDisconnectEnabled"].as_bool(false),
          "diagnostic report records disconnect reconnect preference");
    check(parsed["recentLogs"].size() == recentLogs.size() &&
              parsed["recentLogs"][250].as_string() == stampedLog &&
              parsed["logHistory"]["discardedLines"].as_string() == "17",
          "exports more than 200 lines with original receipt timestamps and loss count");
    check(parsed["settingsScope"].as_string() == "export_time_snapshot_not_historical_state" &&
              parsed["runtime"]["pausedAccounts"].as_int() == 1 &&
              parsed["runtime"]["clients"][0]["automationPaused"].as_bool(),
          "diagnostics distinguish current settings from history and include account pauses");
    check(report.find("<redacted>") != std::string::npos,
          "diagnostic log redaction is applied");

    input.close();
    recentLogs.assign(diagnostics::kMaxRecentLogLines + 7, stampedLog);
    check(diagnostics::exportSafeFile(http::toUtf8(path), config, accounts, snapshot,
                                     recentLogs, error, 17),
          "exports a diagnostic history exceeding the bounded capacity");
    std::ifstream cappedInput(path.c_str(), std::ios::binary);
    std::stringstream cappedContents;
    cappedContents << cappedInput.rdbuf();
    json::Value capped;
    check(json::parse(cappedContents.str(), capped) &&
              capped["recentLogs"].size() == diagnostics::kMaxRecentLogLines &&
              capped["logHistory"]["discardedLines"].as_string() == "24",
          "diagnostic retention stays bounded and counts both buffer and export truncation");
    cappedInput.close();

    DeleteFileW(path.c_str());
}

void testUpdateManifest() {
    std::printf("\nWindows update manifest\n");

    json::Value root;
    root.set("platform", "windows");
    root.set("build_number", 2);
    root.set("version_name", "v0.2.0-beta.2");
    root.set("download_url",
             "https://macro.114514.hk/"
             "api/download/update.zip");
    root.set("sha256", std::string(64, 'a'));
    root.set("size", 123456);
    root.set("prerelease", true);

    updater::UpdateInfo update;
    std::string error;
    check(updater::parseManifest(root, update, error),
          "accepts a complete trusted Windows update manifest");
    check(update.updateCode == 2 && update.versionName == "v0.2.0-beta.2" &&
              update.sha256 == std::string(64, 'a'),
          "reads Windows update code, version, and digest");

    root.set("download_url", "http://untrusted.example/update.zip");
    error.clear();
    check(!updater::parseManifest(root, update, error),
          "rejects an untrusted update download URL");

    root = json::Value();
    root.set("build_number", 2);
    root.set("version_name", "v0.2.0-beta.2");
    root.set(
        "download_url",
        "https://macro.114514.hk/"
        "api/download/update.zip");
    root.set("sha256", std::string(64, 'a'));
    root.set("size", 123456);
    error.clear();
    check(!updater::parseManifest(root, update, error) &&
              error.find("outdated") != std::string::npos,
          "explains when the live server still uses the old Android contract");

    root.set("platform", "windows");
    root.set(
        "download_url",
        "https://macro.114514.hk/"
        "api/download/update.zip");
    root.set("sha256", "not-a-sha256-digest");
    error.clear();
    check(!updater::parseManifest(root, update, error),
          "rejects a manifest without a valid SHA-256 digest");
}

void testUpdaterLaunchFlags() {
    std::printf("\nUpdater process flags\n");
    const unsigned long flags = updater::updaterProcessCreationFlags();
    check((flags & CREATE_NO_WINDOW) != 0,
          "hides the PowerShell console while updating");
    check((flags & DETACHED_PROCESS) == 0,
          "does not use DETACHED_PROCESS, which skips Update.ps1");
    check((flags & CREATE_NEW_PROCESS_GROUP) != 0,
          "starts the helper in a new process group so it outlives the exe");
}

void testEdenRoundRobinObservationGap() {
    std::printf("\nEden time-based confirmation and fair deadlines\n");
    for (int interval : {250, 300, 400, 500, 1000}) {
        eden::ObservationState state;
        bool confirmed = false;
        unsigned long long confirmedAt = 0;
        for (unsigned long long now = 0; now <= 5000; now += interval) {
            const auto counts = eden::recordObservation(state, true, now, 3000);
            const bool result = eden::temporalConfirmationReached(
                state, now, counts.first, counts.second);
            if (now < 1500) check(!result, "never confirms before 1.5s of evidence");
            if (result) {
                confirmed = true;
                confirmedAt = now;
                break;
            }
        }
        check(confirmed, "fast and slow scan cadences can both confirm");
        check(confirmedAt <= static_cast<unsigned long long>(std::max(1500 + interval, interval * 4)),
              "confirmation latency obeys both time and sample requirements");
    }
    eden::ObservationState mixed;
    for (int i = 0; i < 7; ++i) {
        eden::recordObservation(mixed, i != 1 && i != 2, i * 250, 1500);
    }
    auto counts = eden::countObservations(mixed);
    check(!eden::temporalConfirmationReached(mixed, 1500, counts.first, counts.second),
          "five matches out of seven do not meet the 80 percent gate");
    mixed = {};
    for (int i = 0; i < 5; ++i) {
        eden::recordObservation(mixed, i != 4, i * 400, 1500);
    }
    check(!eden::temporalConfirmationReached(mixed, 1600, 4, 5),
          "the current known frame must also match");
    const auto repeated = eden::recordObservation(mixed, true, 1600, 1500);
    check(repeated.second == 5, "duplicate timestamps are not extra evidence");
    const auto stale = eden::recordObservation(mixed, true, 4000, 1500);
    check(stale.second == 1, "a stale capture gap clears old confirmation evidence");
    for (int i = 1; i <= 1000; ++i) {
        eden::recordObservation(mixed, true, 4000 + i * 250, 1500);
    }
    check(mixed.recent.size() <= 7, "time-window storage remains bounded");

    check(eden::scheduledScanIntervalMs(500, 4) == 500,
          "four clients each target 500ms, not a 2000ms round trip");
    check(eden::scheduledScanIntervalMs(500, 20) == 1000,
          "many clients respect the total work budget");
    check(eden::scheduledScanIntervalMs(1000, 4, true) == 400,
          "candidate clients get faster follow-up scans");
    check(eden::nextScanDeadline(1000, 1120, 500) == 1500,
          "capture work is included in the requested interval");
    check(eden::nextScanDeadline(1000, 1800, 500) == 1801,
          "an overrun does not enqueue catch-up scans");
    std::vector<unsigned long long> due(8, 0);
    std::vector<int> visited(8, 0);
    for (unsigned long long now = 0; now < 3000; now += eden::kMinimumTickMs) {
        const auto next = eden::nextDueSource(due, now);
        if (next == due.size()) continue;
        ++visited[next];
        due[next] = eden::nextScanDeadline(now, now + 10,
            eden::scheduledScanIntervalMs(500, 8, next == 0));
    }
    check(*std::min_element(visited.begin(), visited.end()) >= 5,
          "a fast candidate cannot starve the other seven clients");
    eden::VisualEvidence evidence{true, true, 123, 10, 1000, 960, 540};
    check(evidence.canReuse(123, 11, 1200, 960, 540),
          "fresh identical delivered content reuses its verdict");
    check(!evidence.canReuse(124, 11, 1200, 960, 540),
          "another consumer's image cannot reuse the detector verdict");
    check(!evidence.canReuse(123, 10, 1000, 960, 540),
          "replayed frames cannot become new observations");
    check(!evidence.canReuse(123, 1, 1200, 960, 540),
          "helper restarts invalidate cached frame identity");
    check(!evidence.canReuse(123, 11, 1200, 540, 960),
          "resize invalidates cached frame geometry");
}

bool legacyEdenVisual(const window_capture::Frame& frame) {
    const double dark = eden::darkRatio(frame);
    const double mouth = eden::whiteRatio(frame, .20, .18, .80, .72);
    const double upper = eden::whiteRatio(frame, .20, .20, .80, .54);
    const double lower = eden::whiteRatio(frame, .20, .50, .80, .86);
    const double center = eden::darkRatioRegion(frame, .30, .30, .70, .75);
    const double hud = eden::whiteRatio(frame, 0, 0, 1, .18) +
                       eden::whiteRatio(frame, 0, .86, 1, 1);
    const double subtitle = eden::whiteRatio(frame, .15, .70, .85, .92);
    const double menu = eden::whiteRatio(frame, .10, .14, .90, .84);
    return !(dark >= .985 && mouth < .04) && dark >= .85 && mouth >= .08 &&
           upper >= .03 && lower >= .03 && center >= .45 && hud <= .20 &&
           subtitle >= .002 && menu <= .30;
}

window_capture::Frame edenVisualFixture(int width, int height) {
    window_capture::Frame frame;
    frame.width = width;
    frame.height = height;
    frame.pixels.resize(static_cast<size_t>(width) * height * 4, 0);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const double nx = static_cast<double>(x) / width;
            const double ny = static_cast<double>(y) / height;
            const bool tooth = nx >= .3 && nx < .7 &&
                ((ny >= .3 && ny < .35) || (ny >= .6 && ny < .65));
            const bool caption = nx >= .4 && nx < .6 && ny >= .78 && ny < .81;
            const size_t offset = (static_cast<size_t>(y) * width + x) * 4;
            for (int c = 0; c < 3; ++c) frame.pixels[offset + c] = tooth || caption ? 255 : 0;
            frame.pixels[offset + 3] = 255;
        }
    }
    return frame;
}

void testEdenVisualCascade() {
    std::printf("\nEden visual cascade (unchanged thresholds)\n");
    std::string metrics;
    bool parity = true;
    std::uint32_t seed = 17;
    for (const auto size : {std::pair<int, int>{320, 180}, {321, 181}, {960, 540}}) {
        auto frame = edenVisualFixture(size.first, size.second);
        check(eden::matchesVisual(frame, metrics), "two-band synthetic fixture still passes");
        for (int variant = 0; variant < 40; ++variant) {
            for (size_t p = 0; p < frame.pixels.size(); p += 4) {
                seed = seed * 1664525u + 1013904223u;
                if ((seed >> 24) > static_cast<unsigned>(variant * 6)) continue;
                const auto value = static_cast<std::uint8_t>(seed >> 16);
                frame.pixels[p] = frame.pixels[p + 1] = frame.pixels[p + 2] = value;
            }
            parity = parity && (eden::matchesVisual(frame, metrics) == legacyEdenVisual(frame));
        }
        std::fill(frame.pixels.begin(), frame.pixels.end(), 0);
        check(!eden::matchesVisual(frame, metrics), "black loading frame is not Eden");
        std::fill(frame.pixels.begin(), frame.pixels.end(), 255);
        check(!eden::matchesVisual(frame, metrics), "bright gameplay is rejected by the cheap gate");
    }
    check(parity, "optimized and legacy classifiers agree on 120 deterministic variants");
    check(!eden::matchesVisual({}, metrics), "empty captures are rejected safely");
    auto broken = edenVisualFixture(320, 180);
    broken.pixels.pop_back();
    check(!eden::matchesVisual(broken, metrics), "truncated pixel buffers are rejected safely");

    auto ordinary = edenVisualFixture(960, 540);
    std::fill(ordinary.pixels.begin(), ordinary.pixels.end(), 90);
    volatile int matches = 0;
    const auto before = std::chrono::steady_clock::now();
    for (int i = 0; i < 100; ++i) matches += legacyEdenVisual(ordinary);
    const auto between = std::chrono::steady_clock::now();
    for (int i = 0; i < 100; ++i) matches += eden::matchesVisual(ordinary, metrics);
    const auto after = std::chrono::steady_clock::now();
    check(matches == 0, "both benchmark paths reject ordinary frames");
    std::printf("  Visual-only benchmark, 100 ordinary 960x540 frames: legacy=%lldus, cascade=%lldus\n",
        static_cast<long long>(std::chrono::duration_cast<std::chrono::microseconds>(between - before).count()),
        static_cast<long long>(std::chrono::duration_cast<std::chrono::microseconds>(after - between).count()));
}
void testAllTimeBiomeStats() {
    std::printf("\nAll-time biome stats\n");
    wchar_t tempDir[MAX_PATH]{};
    const DWORD length = GetTempPathW(MAX_PATH, tempDir);
    if (length == 0 || length >= MAX_PATH) {
        std::printf("  [SKIP] temp directory unavailable\n");
        return;
    }
    const std::wstring widePath =
        std::wstring(tempDir) + L"OvertureMacro_biome_stats_test.json";
    DeleteFileW(widePath.c_str());
    const std::string path = http::toUtf8(widePath);
    check(biome_stats::add("WINDY", 2, path),
          "writes all-time counts without cookies");
    check(biome_stats::add("NORMAL", 1, path), "appends another biome");
    const auto loaded = biome_stats::load(path);
    check(loaded.count("WINDY") == 1 && loaded.at("WINDY") == 2 &&
              loaded.at("NORMAL") == 1,
          "all-time counts survive reload");
    check(biome_stats::reset(path) && biome_stats::load(path).empty(),
          "reset clears persisted counts");
    DeleteFileW(widePath.c_str());
}

void testEdenReferenceImage() {
    std::printf("\nEden stored reference image\n");
    Gdiplus::GdiplusStartupInput input;
    ULONG_PTR token = 0;
    if (Gdiplus::GdiplusStartup(&token, &input, nullptr) != Gdiplus::Ok) {
        check(false, "initializes reference-image decoder");
        return;
    }
    {
        Gdiplus::Bitmap reference(L"test-assets\\eden-reference.png");
        if (reference.GetLastStatus() != Gdiplus::Ok) {
            check(false, "loads the existing Eden reference PNG");
        } else {
            for (const int width : {640, 960}) {
                const int height = std::max(64, static_cast<int>(
                    static_cast<double>(width) * reference.GetHeight() / reference.GetWidth()));
                Gdiplus::Bitmap scaled(width, height, PixelFormat32bppARGB);
                {
                    Gdiplus::Graphics graphics(&scaled);
                    graphics.DrawImage(&reference, 0, 0, width, height);
                }
                Gdiplus::Rect rect(0, 0, width, height);
                Gdiplus::BitmapData data{};
                if (scaled.LockBits(&rect, Gdiplus::ImageLockModeRead,
                                    PixelFormat32bppARGB, &data) != Gdiplus::Ok) {
                    check(false, "reads reference-image pixels");
                    continue;
                }
                window_capture::Frame frame{width, height, {}};
                frame.pixels.resize(static_cast<size_t>(width) * height * 4);
                for (int y = 0; y < height; ++y) {
                    const auto* row = static_cast<const std::uint8_t*>(data.Scan0) +
                                      static_cast<ptrdiff_t>(y) * data.Stride;
                    std::copy_n(row, static_cast<size_t>(width) * 4,
                                frame.pixels.data() + static_cast<size_t>(y) * width * 4);
                }
                scaled.UnlockBits(&data);
                std::string metrics;
                check(eden::matchesVisual(frame, metrics),
                      "stored Eden reference passes at " + std::to_string(width) + "px");
                check(eden::matchesVisual(frame, metrics) == legacyEdenVisual(frame),
                      "stored reference preserves the original classifier verdict");
                for (std::uint32_t generation : {0u, 1u}) {
                    auto ticked = frame;
                    eden::applyPresentTick(ticked, generation);
                    check(eden::matchesVisual(ticked, metrics),
                          "present tick keeps the stored reference at " +
                              std::to_string(width) + "px");
                }
            }
        }
    }
    Gdiplus::GdiplusShutdown(token);
}

void testWgcDeliveredFramePolicy() {
    std::printf("\nWGC delivered-frame identity and freshness\n");
    using namespace wgc::policy;
    Representation shape{100, 100, 400, 960, 540, wgc::kCaptureFlagNoCursor};
    std::vector<std::uint8_t> a(40000, 10);
    auto b = a;
    b[7] = 11;
    check(!exactPixels(shape, b.data(), b.size(), shape, a.data(), a.size()) &&
          !exactPixels(shape, b.data(), b.size(), shape, a.data(), a.size()),
          "A delivered then B,B captured still requires delivering B");
    check(exactPixels(shape, b.data(), b.size(), shape, b.data(), b.size()),
          "only an identical delivered B can omit its pixels");
    check(contentHash(shape, a.data(), a.size()) != contentHash(shape, b.data(), b.size()),
          "alpha and formerly unsampled bytes affect content identity");
    auto resized = shape;
    resized.width = 50;
    resized.height = 200;
    resized.stride = 200;
    check(!exactPixels(resized, a.data(), a.size(), shape, a.data(), a.size()),
          "equal byte counts with different geometry are not identical frames");
    resized = shape;
    resized.maxWidth = 640;
    check(!exactPixels(resized, a.data(), a.size(), shape, a.data(), a.size()),
          "a changed screenshot representation forces full pixels");
    resized = shape;
    resized.flags ^= wgc::kCaptureFlagNoCursor;
    check(!exactPixels(resized, a.data(), a.size(), shape, a.data(), a.size()),
          "changed capture options cannot reuse a delivered baseline");
    check(!exactPixels(shape, nullptr, a.size(), shape, a.data(), a.size()),
          "missing pixels are never proof of equality");
    check(validBgraSize(960, 540, 3840) &&
          !validBgraSize(960, 540, 3839) &&
          !validBgraSize(0x80000000u, 10, 0),
          "BGRA size checks reject malformed strides and overflow");
    check(freshUndelivered(2, 1, 10000000, 15000000),
          "recent undelivered frames can be returned immediately");
    check(!freshUndelivered(2, 2, 10000000, 15000000),
          "already consumed frames cannot become fresh again");
    check(!freshUndelivered(2, 1, 10000000, 20000001) &&
          !freshUndelivered(2, 1, 15000000, 10000000),
          "expired and future-dated frames are rejected");
    check(nextUnchangedCount(true, 0xffffffffu) == 0xffffffffu &&
          nextUnchangedCount(false, 9) == 0,
          "unchanged counters saturate and reset on a real change");
}

void testEdenAlertQueue() {
    std::printf("\nBounded asynchronous Eden alerts\n");
    BoundedAlertQueue queue(2);
    std::promise<void> entered;
    auto started = entered.get_future();
    std::promise<void> release;
    auto released = release.get_future().share();
    std::atomic<int> executed{0};
    std::atomic<bool> cancelled{false};
    check(queue.start(), "starts one owned alert worker");
    check(queue.enqueue([&](const std::atomic<bool>& stopping) {
        ++executed;
        entered.set_value();
        released.wait();
        cancelled.store(stopping.load());
    }) == BoundedAlertQueue::EnqueueResult::Accepted, "accepts first alert");
    check(started.wait_for(std::chrono::seconds(5)) == std::future_status::ready,
          "slow alert starts independently of producer");
    for (int i = 0; i < 2; ++i) {
        check(queue.enqueue([&](const std::atomic<bool>&) { ++executed; }) ==
                  BoundedAlertQueue::EnqueueResult::Accepted,
              "producer can enqueue while delivery blocks");
    }
    check(queue.enqueue([](const std::atomic<bool>&) {}) ==
              BoundedAlertQueue::EnqueueResult::Full,
          "queue admits at most two pending alerts behind the active one");
    check(queue.requestStop() == 2, "stopping discards rather than drains backlog");
    release.set_value();
    queue.join();
    check(executed.load() == 1 && cancelled.load(), "active task observes cancellation");
    check(queue.enqueue([](const std::atomic<bool>&) {}) ==
              BoundedAlertQueue::EnqueueResult::Stopped,
          "stopped sessions reject late callbacks");
    check(queue.start(), "a new Eden session can restart the worker");
    std::promise<void> restarted;
    auto done = restarted.get_future();
    queue.enqueue([&](const std::atomic<bool>&) { restarted.set_value(); });
    check(done.wait_for(std::chrono::seconds(5)) == std::future_status::ready,
          "new session does not inherit stopped state");
    queue.requestStop();
    queue.join();

    std::vector<std::uint8_t> png{1};
    check(!window_capture::encodeFramePng({}, png) && png.empty(),
          "invalid screenshot buffers are rejected and clear previous output");
    const auto fixture = edenVisualFixture(320, 180);
    check(window_capture::encodeFramePng(fixture, png) && png.size() >= 8 &&
              png[0] == 0x89 && png[1] == 'P' && png[2] == 'N' && png[3] == 'G',
          "already captured frames encode to PNG without taking focus");
    json::Value body;
    check(json::parse(eden_alert::payload("123", "", true), body) &&
              body["embeds"][0]["image"]["url"].as_string() == "attachment://eden.png" &&
              body["allowed_mentions"]["users"][0].as_string() == "123",
          "bounded delivery preserves screenshot attachments and explicit mentions");
    check(eden_alert::postOnce("http://invalid.example/", "{}", L"application/json") == 0,
          "Eden delivery rejects plaintext URLs without network I/O");
    const std::atomic<bool> stopping{true};
    check(eden_alert::postBounded("https://invalid.example/", "{}", L"application/json",
                                  stopping) == 0,
          "cancelled deliveries do not start network work");
    const std::atomic<bool> stillRunning{false};
    check(eden_alert::postBounded("https://invalid.example/", "{}", L"application/json",
                                 stillRunning, [] { return true; }) == 0,
          "an account protection pause cancels Eden delivery before network work");
}

struct EdenCaptureFixture {
    window_capture::Frame frame = edenVisualFixture(320, 180);
    std::atomic<bool> ordinary{false};
};

LRESULT CALLBACK edenCaptureTestWindow(HWND window, UINT message,
                                       WPARAM wParam, LPARAM lParam) {
    if (message == WM_NCCREATE) {
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(
            reinterpret_cast<CREATESTRUCTW*>(lParam)->lpCreateParams));
    }
    if (message == WM_APP + 70) {
        InvalidateRect(window, nullptr, FALSE);
        UpdateWindow(window);
        return 0;
    }
    if (message == WM_PAINT) {
        PAINTSTRUCT paint{};
        HDC dc = BeginPaint(window, &paint);
        auto* fixture = reinterpret_cast<EdenCaptureFixture*>(
            GetWindowLongPtrW(window, GWLP_USERDATA));
        if (fixture) {
            if (fixture->ordinary.load()) {
                RECT rect{};
                GetClientRect(window, &rect);
                HBRUSH brush = CreateSolidBrush(RGB(90, 90, 90));
                FillRect(dc, &rect, brush);
                DeleteObject(brush);
            } else {
                BITMAPINFO bitmap{};
                bitmap.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
                bitmap.bmiHeader.biWidth = 320;
                bitmap.bmiHeader.biHeight = -180;
                bitmap.bmiHeader.biPlanes = 1;
                bitmap.bmiHeader.biBitCount = 32;
                StretchDIBits(dc, 0, 0, 320, 180, 0, 0, 320, 180,
                              fixture->frame.pixels.data(), &bitmap,
                              DIB_RGB_COLORS, SRCCOPY);
            }
        }
        EndPaint(window, &paint);
        return 0;
    }
    if (message == WM_DESTROY) {
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

void testLiveEdenCapture() {
    std::printf("\nOwned-window WGC capture integration (no game/input/webhook)\n");
    EdenCaptureFixture fixture;
    std::promise<HWND> created;
    auto ready = created.get_future();
    std::thread ui([&] {
        WNDCLASSW cls{};
        cls.lpfnWndProc = edenCaptureTestWindow;
        cls.hInstance = GetModuleHandleW(nullptr);
        cls.lpszClassName = L"OvertureEdenCaptureRegression";
        RegisterClassW(&cls);
        HWND window = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
            cls.lpszClassName, L"Eden capture regression", WS_POPUP,
            50, 50, 320, 180, nullptr, nullptr, cls.hInstance, &fixture);
        if (window) {
            ShowWindow(window, SW_SHOWNOACTIVATE);
            UpdateWindow(window);
        }
        created.set_value(window);
        if (!window) return;
        MSG message{};
        while (GetMessageW(&message, nullptr, 0, 0) > 0) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    });
    HWND window = ready.get();
    check(window != nullptr, "creates only the test-owned capture window");
    if (window) {
        window_capture::WgcCaptureClient client;
        bool positive = false;
        bool changed = false;
        std::uint64_t firstHash = 0;
        std::string metrics;
        for (int phase = 0; phase < 2; ++phase) {
            fixture.ordinary.store(phase != 0);
            for (int attempt = 0; attempt < 8; ++attempt) {
                PostMessageW(window, WM_APP + 70, 0, 0);
                Sleep(80);
                window_capture::ProcessCaptureResult result;
                if (!client.capture(GetCurrentProcessId(), window, result, 500) ||
                    result.state != window_capture::CaptureState::Live || !result.fresh) {
                    std::printf("  capture state=%d hr=0x%08x\n",
                        static_cast<int>(result.state), static_cast<unsigned>(result.hresult));
                    continue;
                }
                const bool match = eden::matchesVisual(result.frame, metrics);
                if (phase == 0 && match) {
                    positive = true;
                    firstHash = result.contentHash;
                    break;
                }
                if (phase == 1 && !match && result.contentHash != firstHash) {
                    changed = true;
                    break;
                }
            }
        }
        check(positive, "actual helper readback recognizes the owned Eden fixture");
        check(changed, "actual helper delivers the subsequent non-Eden scene");
        client.stop();
        PostMessageW(window, WM_CLOSE, 0, 0);
    }
    ui.join();
}

void testRobloxClientPrefs() {
    std::printf("\nRoblox client launch preferences\n");

    wchar_t tempDirectory[MAX_PATH]{};
    if (GetTempPathW(ARRAYSIZE(tempDirectory), tempDirectory) == 0) {
        check(false, "resolves a temp directory for prefs fixtures");
        return;
    }
    const std::wstring directory =
        std::wstring(tempDirectory) + L"OverturePrefs-" +
        std::to_wstring(GetCurrentProcessId());
    CreateDirectoryW(directory.c_str(), nullptr);
    const std::wstring highPath =
        directory + L"\\GlobalBasicSettings_high.xml";
    const std::wstring stubPath =
        directory + L"\\GlobalBasicSettings_stub.xml";

    {
        std::ofstream out(highPath.c_str(), std::ios::binary);
        out << R"(<?xml version="1.0" encoding="UTF-8"?>
<roblox version="4">
	<External>null</External>
	<External>nil</External>
	<Item class="UserGameSettings" referent="RBX1">
		<Properties>
			<bool name="Fullscreen">true</bool>
			<bool name="StartMaximized">true</bool>
			<int name="GraphicsQualityLevel">21</int>
			<token name="SavedQualityLevel">10</token>
		</Properties>
	</Item>
	<Item class="RenderSettings" referent="RBX2">
		<Properties>
			<token name="QualityLevel">10</token>
		</Properties>
	</Item>
</roblox>
)";
    }
    {
        std::ofstream out(stubPath.c_str(), std::ios::binary);
        out << R"(<roblox version="4">
	<External>null</External>
	<External>nil</External>
</roblox>
)";
    }

    check(roblox_client_prefs::applyLaunchPreferencesToFile(highPath),
          "patches an existing high-quality fullscreen settings file");
    std::ifstream highIn(highPath.c_str(), std::ios::binary);
    std::stringstream highBuf;
    highBuf << highIn.rdbuf();
    const std::string highXml = highBuf.str();
    check(highXml.find("<bool name=\"Fullscreen\">false</bool>") !=
              std::string::npos,
          "forces Fullscreen=false");
    check(highXml.find("<bool name=\"StartMaximized\">false</bool>") !=
              std::string::npos,
          "forces StartMaximized=false");
    check(highXml.find("<int name=\"GraphicsQualityLevel\">1</int>") !=
              std::string::npos,
          "forces GraphicsQualityLevel=1");
    check(highXml.find("<token name=\"SavedQualityLevel\">1</token>") !=
              std::string::npos,
          "forces SavedQualityLevel=1");
    check(highXml.find("<token name=\"QualityLevel\">1</token>") !=
              std::string::npos,
          "forces RenderSettings QualityLevel=1 when present");
    check(highXml.find("Fullscreen\">true") == std::string::npos,
          "does not leave Fullscreen=true behind");

    check(roblox_client_prefs::applyLaunchPreferencesToFile(stubPath),
          "rebuilds a Roblox reset stub into launch preferences");
    std::ifstream stubIn(stubPath.c_str(), std::ios::binary);
    std::stringstream stubBuf;
    stubBuf << stubIn.rdbuf();
    const std::string stubXml = stubBuf.str();
    check(stubXml.find("UserGameSettings") != std::string::npos &&
              stubXml.find("<bool name=\"Fullscreen\">false</bool>") !=
                  std::string::npos &&
              stubXml.find("<int name=\"GraphicsQualityLevel\">1</int>") !=
                  std::string::npos,
          "stub patch writes windowed low-quality UserGameSettings");

    DeleteFileW(highPath.c_str());
    DeleteFileW(stubPath.c_str());
    RemoveDirectoryW(directory.c_str());
}

void testOwnershipQueue() {
    {
        OwnershipBiomeQueue held;
        ownership_drop::Alert alert;
        alert.account = "Fixture"; alert.userId = "42"; alert.jobId = "new-job";
        alert.placeId = "123"; alert.reportedAtMs = 41000; alert.nextAttemptMs = 45000;
        alert.lookup = "HTTP 429";
        for (size_t i = 0; i <= OwnershipBiomeQueue::kMaxEvents; ++i) {
            BiomeEvent biome;
            biome.biome = i == 0 ? "RAINY" : i == 1 ? "SNOWY" : "weather-" + std::to_string(i);
            biome.detectedAtEpochMs = i < 2 ? 10000 : 40000;
            alert.evicted += held.enqueue(i == 0 ? "old-job" : "new-job", biome, &alert.events);
        }
        held.expire(alert.reportedAtMs, &alert.events);
        alert.remaining = held.size();
        check(alert.events.size() == 2 && alert.evicted == 1 &&
              alert.events[0].event.biome == "RAINY" && alert.events[1].event.biome == "SNOWY",
              "ownership alert retains only the evicted and expired weather in order");
        json::Value body;
        check(json::parse(ownership_drop::payload(alert), body), "ownership alert is a Discord JSON payload");
        const auto& fields = body["embeds"][0]["fields"];
        const auto timeline = fields[2]["value"].as_string();
        check(timeline.find("RAINY") != std::string::npos && timeline.find("SNOWY") != std::string::npos &&
              timeline.find("old-job") != std::string::npos && timeline.find("<t:10:T>") != std::string::npos &&
              timeline.find("31 秒") != std::string::npos, "warning identifies actual event jobs, times and ages");
        check(fields[0]["value"].as_string().find("30 秒：1 筆") != std::string::npos &&
              fields[0]["value"].as_string().find("最早的 1 筆") != std::string::npos &&
              fields[4]["value"].as_string() == "HTTP 429" &&
              fields[5]["value"].as_string().find("<t:45:T>") != std::string::npos,
              "warning distinguishes expiration from overflow and keeps lookup and retry details");
        check(body["content"].is_null() && body["allowed_mentions"]["parse"].is_array() &&
              body["allowed_mentions"]["parse"].size() == 0, "ownership warnings never ping");
        alert.events.clear(); alert.evicted = 0;
        held.discard("new-job", &alert.events);
        alert.server = ownership_drop::Server::publicServer;
        const auto publicWarning = ownership_drop::payload(alert);
        alert.server = ownership_drop::Server::otherPrivate;
        check(publicWarning.find("公開伺服器") != std::string::npos &&
              ownership_drop::payload(alert).find("其他帳戶的私人伺服器") != std::string::npos &&
              publicWarning.find("另有 26 筆") != std::string::npos && held.size() == 0,
              "confirmed server kinds and overflow preview totals are accurate");
    }
    std::printf("\nOwnership biome queue\n");
    OwnershipBiomeQueue queue;
    BiomeEvent early;
    early.biome = "Rainy";
    early.detectedAtEpochMs = 1000;
    check(queue.enqueue("", early) == 0, "holds an event before a job id exists");
    check(queue.bindEmpty("job-a"), "binds an empty job id to the first job");
    check(queue.events.front().jobId == "job-a", "empty job id is now the first job");

    BiomeEvent other;
    other.biome = "Hell";
    other.detectedAtEpochMs = 1500;
    check(queue.enqueue("job-b", other) == 0, "keeps a second job queued");
    check(!queue.bindEmpty("job-c"), "does not bind an empty id onto another job");

    const std::vector<BiomeEvent> released = queue.release("job-a");
    check(released.size() == 1 && released[0].biome == "Rainy",
          "releases only the verified job");
    check(queue.size() == 1 && queue.events.front().jobId == "job-b",
          "leaves the other job queued in order");

    OwnershipBiomeQueue aging;
    BiomeEvent stale;
    stale.biome = "Windy";
    stale.detectedAtEpochMs = 1000;
    aging.enqueue("job-a", stale);
    BiomeEvent fresh;
    fresh.biome = "Normal";
    fresh.detectedAtEpochMs = 20000;
    aging.enqueue("job-a", fresh);
    check(aging.expire(1000 + OwnershipBiomeQueue::kMaxAgeMs) == 1,
          "drops an event 30 seconds after it was detected");
    check(aging.size() == 1 && aging.events.front().event.biome == "Normal",
          "keeps a biome that is still inside 30 seconds");

    OwnershipBiomeQueue capped;
    int evicted = 0;
    for (int i = 0; i < 33; ++i) {
        BiomeEvent event;
        event.biome = "Biome" + std::to_string(i);
        event.detectedAtEpochMs = 5000 + i;
        evicted = capped.enqueue("job", event);
    }
    check(evicted == 1, "cap eviction counts as a drop");
    check(capped.size() == static_cast<int>(OwnershipBiomeQueue::kMaxEvents),
          "queue stays capped at 32");
    check(capped.events.front().event.biome == "Biome1", "evicts the oldest event");

    check(OwnershipLookupPolicy::checkFailedBackoffMs(1) == 2000,
          "the first failed lookup waits 2 seconds");
    check(OwnershipLookupPolicy::checkFailedBackoffMs(2) == 4000,
          "the second failed lookup waits 4 seconds");
    check(OwnershipLookupPolicy::checkFailedBackoffMs(3) == 8000,
          "later failed lookups wait 8 seconds");
    check(OwnershipLookupPolicy::checkFailedBackoffMs(9) == 8000,
          "failed-lookup backoff stays at 8 seconds");
    check(OwnershipLookupPolicy::pageLimit(false) == 1,
          "an ordinary retry reads page 1");
    check(OwnershipLookupPolicy::pageLimit(true) == 15,
          "the last attempt inside the grace reads every page");
    check(OwnershipLookupPolicy::shouldDeepScan(1000, 1000, false, 0, true),
          "first lookup of a newly identified job immediately scans all allowed pages");
    check(!OwnershipLookupPolicy::shouldDeepScan(0, 0, false, 0, true),
          "no initial scan without an identified session");
    check(!OwnershipLookupPolicy::shouldDeepScan(0, 30000, false),
          "does not deep-scan before the server has come back as not listed");
    check(!OwnershipLookupPolicy::shouldDeepScan(1000, 20000, false),
          "stays on page 1 during the 30 second grace");
    check(OwnershipLookupPolicy::shouldDeepScan(1000, 31000, false),
          "deep-scans once the 30 second grace ends");
    check(!OwnershipLookupPolicy::shouldDeepScan(1000, 40000, true),
          "does not repeat the deep scan");
}

SinisterWatchProof liveProof(int64_t lastLineAtMs) {
    SinisterWatchProof proof;
    proof.processAlive = true;
    proof.inGame = true;
    proof.lastLineAtMs = lastLineAtMs;
    return proof;
}

void testSinisterGraveyard() {
    std::printf("\nSinister Graveyard duration\n");
    check(sinisterNpcForBiome("GRAVEYARD") == SinisterNpc::S,
          "GRAVEYARD is the graveyard biome");
    check(sinisterNpcForBiome(" graveyard ") == SinisterNpc::S,
          "graveyard match ignores case and spaces");
    check(sinisterNpcForBiome("GLITCHED") == SinisterNpc::None,
          "other biomes are not graveyard");

    const int64_t start = 1'000'000;
    const int64_t inferAt = start + SinisterBiomeClock::kInferAfterMs;
    SinisterBiomeClock clock;
    clock.observeStart(start);
    const SinisterWatchProof fresh = liveProof(inferAt);
    check(SinisterBiomeClock::sessionIsLive(inferAt, start, fresh),
          "a live process with a fresh log can be Sinister");
    check(clock.tick(inferAt - 1, true) ==
              SinisterBiomeClock::Decision::None,
          "does not infer before 3 minutes");
    check(!clock.active, "still waiting inside the window");
    check(clock.tick(inferAt, true) == SinisterBiomeClock::Decision::Infer,
          "infers Sinister once Graveyard has lasted 3 minutes");
    check(clock.active, "Sinister stays up while Graveyard continues");
    check(clock.tick(inferAt + 10000, true) ==
              SinisterBiomeClock::Decision::None,
          "does not infer Sinister twice for the same Graveyard");

    SinisterWatchProof quiet = liveProof(start);
    check(!SinisterBiomeClock::sessionIsLive(inferAt, start, quiet),
          "three minutes without a new log line is not a live session");
    check(SinisterBiomeClock::sessionBlock(inferAt, start, quiet) ==
              SinisterBiomeClock::LiveBlock::LogSilent,
          "a tail that never moved after Graveyard is the stall gate");
    // 2026-11-02: A9DE0's Player log kept growing (longest gap 1s) through
    // the 3-minute mark. The check ran ~4s late because the detection thread
    // had been inside a 90s Play hunt and had not read the file. Once that
    // tail is read, the same stretch is live and must infer.
    const int64_t resume = inferAt + 4000;
    SinisterWatchProof caughtUp = liveProof(resume - 1000);
    check(SinisterBiomeClock::sessionBlock(resume, start, caughtUp) ==
              SinisterBiomeClock::LiveBlock::None,
          "a log line from the last second is still a live Graveyard");
    SinisterBiomeClock delayed;
    delayed.observeStart(start);
    check(delayed.tick(resume, true) ==
              SinisterBiomeClock::Decision::Infer,
          "a moving log still infers when the 3-minute check runs a few seconds late");
    SinisterWatchProof unread = liveProof(start + 30 * 1000);
    check(SinisterBiomeClock::sessionBlock(
              start + 90 * 1000, start, unread) ==
              SinisterBiomeClock::LiveBlock::LogSilent,
          "ninety seconds without a read is a stalled tail, not a late check");

    // Seven sessions share the detection thread. This client's file was
    // current when it was read; the next 30s were the other six logs and
    // their process checks. That gap is not silence, and the stretch still
    // infers. A file that was already quiet at the moment we read it does
    // not.
    SinisterWatchProof sharedThread = liveProof(inferAt);
    sharedThread.tailReadAtMs = inferAt;
    const int64_t afterPeers = inferAt + 30 * 1000;
    check(SinisterBiomeClock::sessionBlock(afterPeers, start, sharedThread) ==
              SinisterBiomeClock::LiveBlock::None,
          "servicing the other sessions after this read is not a stalled tail");
    SinisterBiomeClock manyClients;
    manyClients.observeStart(start);
    check(manyClients.tick(afterPeers, true) ==
              SinisterBiomeClock::Decision::Infer,
          "a live Graveyard still infers after the other sessions are serviced");
    SinisterWatchProof quietAtRead = liveProof(start);
    quietAtRead.tailReadAtMs = inferAt;
    check(SinisterBiomeClock::sessionBlock(inferAt, start, quietAtRead) ==
              SinisterBiomeClock::LiveBlock::LogSilent,
          "a tail that was already quiet when its own file was read stays a stall");
    SinisterBiomeClock earlyGap;
    earlyGap.observeStart(start);
    check(earlyGap.tick(start + 60 * 1000, false) ==
              SinisterBiomeClock::Decision::None,
          "a gap before 3 minutes does not fire or cancel the watch");
    check(earlyGap.startedAtMs == start,
          "the Graveyard start survives a gap inside the window");
    check(earlyGap.tick(inferAt, true) ==
              SinisterBiomeClock::Decision::Infer,
          "a live session at 3 minutes still infers after an earlier gap");

    // Leave or a new Player log ends the stretch even before 3 minutes.
    // Noise on the fresh log must not finish the old timer. A duplicate
    // Graveyard line inside the new stretch does not move its start.
    SinisterBiomeClock leftEarly;
    leftEarly.observeStart(start);
    check(leftEarly.endStretch() == SinisterBiomeClock::Decision::Suppressed,
          "leave or disconnect before 3 minutes ends the Graveyard watch");
    check(leftEarly.startedAtMs == 0,
          "a leave before 3 minutes drops the timer");
    check(leftEarly.tick(inferAt, true) == SinisterBiomeClock::Decision::None,
          "noise after a leave cannot finish the old stretch");
    const int64_t rejoinedAt = start + 2 * 60 * 1000;
    leftEarly.observeStart(rejoinedAt);
    check(leftEarly.startedAtMs == rejoinedAt,
          "the fresh log's Graveyard observation starts a new stretch");
    check(leftEarly.tick(inferAt, true) == SinisterBiomeClock::Decision::None,
          "the old 3-minute mark does not infer after a new Player log");
    check(leftEarly.tick(rejoinedAt + SinisterBiomeClock::kInferAfterMs,
                         true) == SinisterBiomeClock::Decision::Infer,
          "the fresh log infers only after its own 3 live minutes");
    leftEarly.observeStart(rejoinedAt + 30 * 1000);
    check(leftEarly.startedAtMs == rejoinedAt,
          "a duplicate Graveyard line in the same stretch does not reset the timer");
    check(!SinisterBiomeClock::newerPlayerLogEndsStretch(100, 100),
          "the current Player log does not end its own stretch");
    check(SinisterBiomeClock::newerPlayerLogEndsStretch(100, 200),
          "a newer Player log ends the older Graveyard stretch");
    check(!SinisterBiomeClock::newerPlayerLogEndsStretch(0, 200),
          "an unknown file time does not end a stretch");

    SinisterBiomeClock stalled;
    stalled.observeStart(start);
    check(stalled.tick(inferAt, false) ==
              SinisterBiomeClock::Decision::Suppressed,
          "a stalled or closed client does not become Sinister");
    check(!stalled.active && stalled.startedAtMs == 0,
          "a suppressed stretch cannot be inferred later from dead time");
    check(stalled.tick(inferAt + 1000, true) ==
              SinisterBiomeClock::Decision::None,
          "a later healthy tick does not revive a suppressed stretch");

    SinisterWatchProof left = liveProof(inferAt);
    left.processAlive = false;
    check(!SinisterBiomeClock::sessionIsLive(inferAt, start, left),
          "a dead process is not Sinister");
    SinisterWatchProof menu = liveProof(inferAt);
    menu.inGame = false;
    check(!SinisterBiomeClock::sessionIsLive(inferAt, start, menu),
          "leaving the server is not Sinister");
    SinisterWatchProof kicked = liveProof(inferAt);
    kicked.disconnectAtMs = start + 1000;
    check(!SinisterBiomeClock::sessionIsLive(inferAt, start, kicked),
          "a disconnect during Graveyard is not Sinister");
    SinisterWatchProof earlierKick = liveProof(inferAt);
    earlierKick.disconnectAtMs = start - 1000;
    check(SinisterBiomeClock::sessionIsLive(inferAt, start, earlierKick),
          "a disconnect from before this Graveyard does not block it");

    SinisterBiomeClock inferred;
    inferred.observeStart(start);
    check(inferred.tick(inferAt, true) ==
              SinisterBiomeClock::Decision::Infer,
          "arms a Sinister hold before the session dies");
    check(inferred.tick(inferAt + 50000, false) ==
              SinisterBiomeClock::Decision::Clear,
          "clears an existing Sinister hold when the session dies");
    check(!inferred.active, "a cleared hold is no longer Sinister");

    SinisterBiomeClock ended;
    ended.observeStart(start);
    check(ended.tick(inferAt, true) == SinisterBiomeClock::Decision::Infer,
          "infers before Graveyard changes");
    check(ended.observeEnd(), "ending Graveyard clears an active Sinister hold");
    SinisterBiomeClock normalNight;
    normalNight.observeStart(start);
    check(normalNight.tick(start + 60 * 1000, true) ==
              SinisterBiomeClock::Decision::None,
          "one minute of Graveyard is still nighttime");
    check(!normalNight.observeEnd(),
          "ending Graveyard before 3 minutes is not Sinister");

    SinisterBiomeClock repeat;
    repeat.observeStart(start);
    repeat.observeStart(start + 60000);
    check(repeat.startedAtMs == start,
          "a second Graveyard line does not reset the timer");
}

void testSinisterPumpkinMoon() {
    std::printf("\nSinister P. in Pumpkin Moon\n");
    const int64_t start = 1000000;
    const int64_t threshold = SinisterBiomeClock::kInferAfterMs;
    const auto pumpkin = sinisterNpcForBiome("Pumpkinmoon");
    check(pumpkin == SinisterNpc::P &&
              sinisterNpcForBiome("PUMPKIN MOON") == pumpkin,
          "both Pumpkin Moon spellings identify Sinister P.");

    SinisterBiomeClock clock;
    clock.observeBiome(pumpkin, start);
    clock.observeBiome(pumpkin, start + 30000);
    check(clock.tick(start + threshold - 1, true) == SinisterBiomeClock::Decision::None,
          "normal Pumpkin Moon does not infer before three minutes");
    check(clock.tick(start + threshold, true) == SinisterBiomeClock::Decision::Infer &&
              clock.npc == SinisterNpc::P,
          "a continuing live Pumpkin Moon infers P once at its original threshold");
    check(clock.tick(start + threshold + 1, true) == SinisterBiomeClock::Decision::None,
          "Pumpkin Moon emits only one start per stretch");

    const int64_t graveyardAt = start + threshold + 1000;
    check(clock.observeBiome(SinisterNpc::S, graveyardAt) == SinisterNpc::P,
          "switching to Graveyard clears the P observation by name");
    check(clock.tick(graveyardAt, true) == SinisterBiomeClock::Decision::None &&
              clock.startedAtMs == graveyardAt,
          "Graveyard starts its own timer after Pumpkin Moon");
    check(clock.tick(graveyardAt + threshold, true) == SinisterBiomeClock::Decision::Infer &&
              clock.npc == SinisterNpc::S,
          "Graveyard still infers S after its own three minutes");

    SinisterBiomeClock disconnected;
    disconnected.observeBiome(pumpkin, start);
    check(disconnected.endStretch() == SinisterBiomeClock::Decision::Suppressed &&
              disconnected.tick(start + threshold, true) == SinisterBiomeClock::Decision::None,
          "a disconnected Pumpkin Moon cannot infer on later log noise");
}

void testSinisterProofFromPlayerTimestamp() {
    std::printf("\nSinister proof from Player log lines\n");
    const std::wstring livePath = L"sinister-proof-player.log";
    const std::wstring leavePath = L"sinister-proof-leave.log";
    const std::wstring freshPath = L"sinister-proof-fresh.log";
    DeleteFileW(livePath.c_str());
    DeleteFileW(leavePath.c_str());
    DeleteFileW(freshPath.c_str());

    const std::string graveyardLine =
        "2026-11-01T17:33:26.745Z,1523.7,1,6,Info [FLog::CreatorOutput] "
        "[BloxstrapRPC] {\"command\":\"SetRichPresence\",\"data\":{\"state\":\"x\","
        "\"smallImage\":{\"hoverText\":\"Sol's RNG\",\"assetId\":1},"
        "\"largeImage\":{\"hoverText\":\"GRAVEYARD\",\"assetId\":2}}}\n";
    const std::string duplicateLine =
        "2026-11-01T17:34:00.000Z,1557.0,1,6,Info [FLog::CreatorOutput] "
        "[BloxstrapRPC] {\"command\":\"SetRichPresence\",\"data\":{\"state\":\"x\","
        "\"smallImage\":{\"hoverText\":\"Sol's RNG\",\"assetId\":1},"
        "\"largeImage\":{\"hoverText\":\"GRAVEYARD\",\"assetId\":2}}}\n";
    const std::string noiseLine =
        "2026-11-01T17:36:29.855Z,1706.8,1,6,Info [FLog::WndProcessCheck] "
        "waitForNewPlayerProcess\n";
    const std::string surfaceLine =
        "2026-11-01T17:36:29.900Z,1706.9,1,6 [FLog::SingleSurfaceApp] "
        "setStage: (stage:UGCGame)\n";

    {
        std::ofstream file(livePath.c_str(), std::ios::binary);
        file << "2026-11-01T17:01:03.597Z,1.0,1,6 [FLog::Output] ! Joining game "
                "'22222222-2222-4222-8222-222222222222' place 15532962292 at 10.0.0.1\n";
        file << "2026-11-01T17:01:03.597Z,1.0,1,6 [FLog::GameJoinLoadTime] Report "
                "game_join_loadtime: placeid:15532962292, join_time:1.25, "
                "universeid:5361032378, referral_page:RequestPrivateGame, "
                "sid:test, clienttime:1, userid:2222222222, \n";
        file << graveyardLine;
        file << duplicateLine;
        file << noiseLine;
        file << surfaceLine;
    }

    std::vector<BiomeEvent> seen;
    int disconnects = 0;
    RobloxLogWatcher watcher;
    check(watcher.startFile(
              livePath, true,
              [&seen](const BiomeEvent& event) { seen.push_back(event); },
              [&disconnects](const DisconnectEvent&) { ++disconnects; }),
          "opens a Graveyard log whose tail is only noise");
    watcher.poll();

    const int64_t graveyardAt = robloxLogLineEpochMs(graveyardLine);
    const int64_t noiseAt = robloxLogLineEpochMs(surfaceLine);
    check(graveyardAt > 0 && noiseAt > graveyardAt, "parses Player log prefixes");
    check(watcher.joinInfo().complete(), "the join line still completes the server");
    check(seen.size() == 1 && seen[0].biome == "GRAVEYARD",
          "a duplicate Graveyard RPC does not fire again");
    if (!seen.empty()) {
        check(seen[0].detectedAtEpochMs == graveyardAt,
              "Graveyard starts at the line's write time");
    }
    check(watcher.lastLineAtMs() == noiseAt,
          "WndProcessCheck and SingleSurfaceApp noise count as the log moving");
    int64_t skew = watcher.lastPolledAtMs() - watcher.lastLineAtMs();
    if (skew < 0) skew = -skew;
    check(skew > 2000,
          "reading the line now does not stamp lastLineAtMs with the read time");
    check(disconnects == 0, "noise is not a disconnect");

    SinisterWatchProof proof;
    proof.processAlive = true;
    proof.inGame = watcher.joinInfo().complete();
    proof.lastLineAtMs = watcher.lastLineAtMs();
    proof.tailReadAtMs = noiseAt + 200;
    check(SinisterBiomeClock::sessionIsLive(noiseAt + 30000, graveyardAt, proof),
          "noise that was fresh at read time keeps Graveyard live");
    SinisterBiomeClock clock;
    clock.observeStart(graveyardAt);
    check(clock.tick(noiseAt, true) == SinisterBiomeClock::Decision::Infer,
          "a continuous live Graveyard infers from noise after 3 minutes");

    {
        std::ofstream file(freshPath.c_str(), std::ios::binary);
        file << "2026-11-01T17:40:00.000Z,1.0,1,6 [FLog::Output] ! Joining game "
                "'aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee' place 15532962292 at 10.0.0.1\n";
        file << "2026-11-01T17:40:00.000Z,1.0,1,6 [FLog::GameJoinLoadTime] Report "
                "game_join_loadtime: placeid:15532962292, join_time:1.0, "
                "universeid:1, referral_page:RequestPrivateGame, sid:test, "
                "clienttime:1, userid:2222222222, \n";
        file << "2026-11-01T17:40:01.000Z,2.0,1,6,Info [FLog::CreatorOutput] "
                "[BloxstrapRPC] {\"command\":\"SetRichPresence\",\"data\":{\"state\":\"x\","
                "\"smallImage\":{\"hoverText\":\"Sol's RNG\",\"assetId\":1},"
                "\"largeImage\":{\"hoverText\":\"GRAVEYARD\",\"assetId\":2}}}\n";
        file << "2026-11-01T17:40:02.000Z,3.0,1,6,Info [FLog::WndProcessCheck] "
                "waitForNewPlayerProcess\n";
    }
    seen.clear();
    check(watcher.startFile(
              freshPath, true,
              [&seen](const BiomeEvent& event) { seen.push_back(event); }),
          "opens the rejoin Player log");
    watcher.poll();
    check(seen.size() == 1 && seen[0].biome == "GRAVEYARD",
          "the fresh log observes Graveyard again even though the biome name matches");
    const int64_t freshAt = seen.empty() ? 0 : seen[0].detectedAtEpochMs;
    // Same clock the old file had been feeding. A new Player log ends it.
    // A duplicate observeStart, without that end, would keep graveyardAt and
    // infer at noiseAt.
    SinisterBiomeClock carried;
    carried.observeStart(graveyardAt);
    check(carried.endStretch() == SinisterBiomeClock::Decision::Suppressed,
          "a new Player log ends the previous Graveyard stretch");
    carried.observeStart(freshAt);
    check(carried.startedAtMs == freshAt,
          "the fresh log's Graveyard line starts a new timer");
    check(carried.tick(noiseAt, true) == SinisterBiomeClock::Decision::None,
          "the fresh log does not inherit the previous 3-minute timer");
    check(carried.tick(freshAt + SinisterBiomeClock::kInferAfterMs, true) ==
              SinisterBiomeClock::Decision::Infer,
          "the fresh log infers after its own 3 live minutes");

    {
        std::ofstream file(leavePath.c_str(), std::ios::binary);
        file << "2026-11-01T17:01:03.597Z,1.0,1,6 [FLog::Output] ! Joining game "
                "'22222222-2222-4222-8222-222222222222' place 15532962292 at 10.0.0.1\n";
        file << "2026-11-01T17:01:03.597Z,1.0,1,6 [FLog::GameJoinLoadTime] Report "
                "game_join_loadtime: placeid:15532962292, join_time:1.25, "
                "universeid:1, referral_page:RequestPrivateGame, sid:test, "
                "clienttime:1, userid:2222222222, \n";
        file << graveyardLine;
        file << "2026-11-01T17:34:10.000Z,1570.0,1,6 [FLog::SingleSurfaceApp] "
                "leaveUGCGameInternal\n";
        file << noiseLine;
    }
    disconnects = 0;
    RobloxLogWatcher leaving;
    check(leaving.startFile(
              leavePath, true, [](const BiomeEvent&) {},
              [&disconnects](const DisconnectEvent&) { ++disconnects; }),
          "opens a log that leaves before 3 minutes");
    leaving.poll();
    const int64_t leaveAt = robloxLogLineEpochMs(
        "2026-11-01T17:34:10.000Z,1570.0,1,6 [FLog::SingleSurfaceApp] "
        "leaveUGCGameInternal\n");
    check(disconnects == 0, "leaveUGC does not start disconnect reconnect");
    check(leaving.lastDisconnect().atMs == leaveAt,
          "leaveUGC ends the Graveyard for Sinister");
    check(leaving.lastLineAtMs() == robloxLogLineEpochMs(noiseLine),
          "noise after leaveUGC is still a log line, not a reason to infer");
    SinisterWatchProof leftProof;
    leftProof.processAlive = true;
    leftProof.inGame = true;
    leftProof.lastLineAtMs = leaving.lastLineAtMs();
    leftProof.tailReadAtMs = leaving.lastLineAtMs() + 200;
    leftProof.disconnectAtMs = leaving.lastDisconnect().atMs;
    check(SinisterBiomeClock::sessionBlock(noiseAt, graveyardAt, leftProof) ==
              SinisterBiomeClock::LiveBlock::Disconnect,
          "leaveUGC blocks Infer even while noise is still being written");

    watcher.stop();
    leaving.stop();
    DeleteFileW(livePath.c_str());
    DeleteFileW(leavePath.c_str());
    DeleteFileW(freshPath.c_str());
}

void testSinisterHistoryAndPing() {
    std::printf("\nSinister history and Discord ping\n");
    const SinisterPing both = sinisterPing("<@&111>", "<@222>");
    check(both.content == "<@222> <@&111>",
          "user mention is sent with the role mention");
    check(both.userIds.size() == 1 && both.userIds[0] == "222",
          "user snowflake is kept");
    check(both.roleIds.size() == 1 && both.roleIds[0] == "111",
          "role snowflake is kept");
    const SinisterPing none = sinisterPing("", "not-an-id");
    check(none.content.empty(), "a ping with no digits is omitted");

    const auto historyFile = std::filesystem::temp_directory_path() / "sinister-history-test.json";
    const std::string path = historyFile.u8string();
    DeleteFileW(http::toWide(path).c_str());
    check(sinister_history::clear(path), "history file can be cleared");
    SinisterSighting sighting;
    sighting.atEpochMs = 1700000000000;
    sighting.account = "Alice";
    sighting.userId = "42";
    sighting.jobId = "job-1";
    sighting.placeId = "15532962292";
    check(sinister_history::append(sighting, path), "history append writes");
    const std::vector<SinisterSighting> loaded = sinister_history::load(path);
    check(loaded.size() == 1, "history reloads one sighting");
    check(!loaded.empty() && loaded[0].account == "Alice",
          "history keeps the account");
    check(!loaded.empty() && loaded[0].jobId == "job-1",
          "history keeps the job id");
    {
        std::ofstream legacy(historyFile, std::ios::binary | std::ios::trunc);
        legacy << R"({"entries":[{"atEpochMs":1700000000000,"account":"Alice","jobId":"job-1"}]})";
    }
    sighting.atEpochMs += 1000;
    sighting.npc = SinisterNpc::P;
    check(sinister_history::append(sighting, path), "history appends Sinister P.");
    const auto mixed = sinister_history::load(path);
    check(mixed.size() == 2 && mixed[0].npc == SinisterNpc::P &&
              mixed[1].npc == SinisterNpc::S,
          "history keeps P distinct and reads legacy records as S");
    check(sinister_history::clear(path), "clear removes the sightings");
    check(sinister_history::load(path).empty(), "cleared history stays empty");
    DeleteFileW(http::toWide(path).c_str());
}

} // namespace

int main(int argc, char** argv) {
    if (argc == 2 &&
        std::strcmp(argv[1], "--fake-roblox-client") == 0) {
        return runFakeRobloxClient();
    }

    SetConsoleOutputCP(CP_UTF8);
    std::printf("Overture Multi Macro - tests\n");
    TestEnvironment testEnvironment;

    if (argc == 2 && std::strcmp(argv[1], "--desktop-integration") == 0) {
        testMultiInstanceGuard();
        testPhysicalInputGuard();
        std::printf("\nDesktop integration tests: %d failures\n", g_failures);
        return g_failures == 0 ? 0 : 1;
    }

    if (argc == 2 && std::strcmp(argv[1], "--macro-flow") == 0) {
        testMacroFlow();
        testBiomeCatalog();
        testOwnershipQueue();
        testAutoItemsPolicy();
        testHotkeySettings();
        std::printf("\nMacro flow tests: %d failures\n", g_failures);
        return g_failures == 0 ? 0 : 1;
    }

    if (argc == 2 && std::strcmp(argv[1], "--eden-capture") == 0) {
        testLiveEdenCapture();
        std::printf("\nEden capture tests: %d failures\n", g_failures);
        return g_failures == 0 ? 0 : 1;
    }
    if (argc == 2 && std::strcmp(argv[1], "--eden") == 0) {
        testCaptureProtocol();
        testEdenRoundRobinObservationGap();
        testEdenVisualCascade();
        testEdenReferenceImage();
        testWgcDeliveredFramePolicy();
        testEdenAlertQueue();
        std::printf("\nEden tests: %d failures\n", g_failures);
        return g_failures == 0 ? 0 : 1;
    }
    testJson();
    testVersionIdentities();
    logViewChecks(check);
    testBiomeCatalog();
    testCaptureProtocol();
    testWatcher();
    testOwnershipQueue();
    testSinisterGraveyard();
    testSinisterPumpkinMoon();
    testSinisterProofFromPlayerTimestamp();
    testSinisterHistoryAndPing();
    testStaleLogIgnored();
    testMultiWatcher();
    testFourClientLifecycleSimulation();
    testJobChangeResetsSession();
    testClientRemovalAndLogReplacement();
    testLogFileIdentityMatching();
    testRestampedLogDoesNotCycle();
    testLogTruncationResetsSession();
    testLogRewriteBetweenPolls();
    testExistingClientJoinBootstrap();
    testMacroFlow();
    testAccountStorageAndLinks();
    testHotkeySettings();
    testSinisterSettings();
    testSettingsFileWrites();
    testSettingsTransfer();
    testSafeDiagnostics();
    testUpdateManifest();
    testUpdaterLaunchFlags();
    testEdenRoundRobinObservationGap();
    testEdenVisualCascade();
    if (argc == 2 && std::strcmp(argv[1], "--code-only") == 0) {
        std::puts("Code-only suite: the external Eden reference image is omitted.");
    } else {
        testEdenReferenceImage();
    }
    testWgcDeliveredFramePolicy();
    testEdenAlertQueue();
    testAllTimeBiomeStats();
    testRobloxClientPrefs();
    testAutoItemsPolicy();
    window_capture::ensureBundledCaptureFiles();

    std::printf("\n%s (%d failure%s)\n",
                g_failures == 0 ? "ALL TESTS PASSED" : "TESTS FAILED", g_failures,
                g_failures == 1 ? "" : "s");
    return g_failures == 0 ? 0 : 1;
}
