#pragma once

#include <cmath>
#include <string>

#include "../../src/automation/InventoryLocator.hpp"

// Shared by the Windows suite and the standalone Linux driver.
template <typename Check>
void inventoryLocatorChecks(Check check) {
    check(std::string(inventory_locator::kDefaultBaseUrl) ==
              "https://macro.114514.hk/api",
          "the locator base is https://macro.114514.hk/api");
    check(inventory_locator::locateEndpoint(
              inventory_locator::kDefaultBaseUrl) ==
              "https://macro.114514.hk/api/locate-inventory",
          "the default endpoint is the base plus /locate-inventory");
    check(std::string(kInventoryLocatorDirectApiKey).empty() &&
              std::string(inventory_locator::kApiKey).empty(),
          "the default build ships no locator key");
    check(std::string(inventory_locator::kStatusWorking).find("自動定位") !=
              std::string::npos,
          "the working status names the locate action");

    check(std::string(inventory_locator::statusText(
              inventory_locator::LocateFailure::None)) ==
              "已套用自動定位的背包操作位置。",
          "a successful locate says the points were applied");
    const inventory_locator::LocateFailure failures[] = {
        inventory_locator::LocateFailure::NoWindow,
        inventory_locator::LocateFailure::Capture,
        inventory_locator::LocateFailure::BadUrl,
        inventory_locator::LocateFailure::RejectedKey,
        inventory_locator::LocateFailure::Http,
        inventory_locator::LocateFailure::Miss,
    };
    bool failureTextOk = true;
    for (const inventory_locator::LocateFailure failure : failures) {
        const std::string text = inventory_locator::statusText(failure);
        if (text != inventory_locator::kStatusFailed ||
            text.find("settings.json") != std::string::npos ||
            text.find("inventoryLocatorApiKey") != std::string::npos ||
            text.find("金鑰") != std::string::npos) {
            failureTextOk = false;
        }
    }
    check(failureTextOk &&
              std::string(inventory_locator::kStatusFailed) ==
                  "自動定位失敗。請使用「校準背包」。",
          "every locate failure tells the user to calibrate");

    const std::string proxy = inventory_locator::locateEndpoint(
        inventory_locator::kDefaultBaseUrl);
    const std::vector<inventory_locator::LocateHeader> proxyWithKey =
        inventory_locator::locateHeaders(proxy, "desk-test-key");
    const std::vector<inventory_locator::LocateHeader> proxyNoKey =
        inventory_locator::locateHeaders(inventory_locator::kDefaultBaseUrl, "");
    check(proxy == "https://macro.114514.hk/api/locate-inventory" &&
              proxyWithKey.empty() && proxyNoKey.empty(),
          "the proxy endpoint sends no X-Api-Key header");
    const std::string direct =
        std::string("http://") + kInventoryLocatorDirectHost + ":8792";
    const std::vector<inventory_locator::LocateHeader> directEmpty =
        inventory_locator::locateHeaders(direct, "");
    const std::vector<inventory_locator::LocateHeader> directKey =
        inventory_locator::locateHeaders(direct + "/locate-inventory",
                                        "  desk-test-key ");
    const std::vector<inventory_locator::LocateHeader> otherHost =
        inventory_locator::locateHeaders("http://10.0.0.8:8792/locate-inventory",
                                        "desk-test-key");
    check(directEmpty.empty() && otherHost.empty() && directKey.size() == 1 &&
              directKey[0].name == "X-Api-Key" &&
              directKey[0].value == "desk-test-key",
          "X-Api-Key is sent only for a direct-host override with a key");

    check(inventory_locator::normalizeBaseUrl("") ==
              inventory_locator::kDefaultBaseUrl,
          "a blank locator URL uses the public proxy");
    check(inventory_locator::normalizeBaseUrl(
              "  https://macro.114514.hk/api/  ") ==
              "https://macro.114514.hk/api",
          "a locator URL drops surrounding space and a trailing slash");
    check(inventory_locator::locateEndpoint(
              "http://10.0.0.8:8792/") ==
              "http://10.0.0.8:8792/locate-inventory",
          "the locate endpoint is the base plus /locate-inventory");
    check(inventory_locator::locateEndpoint(
              "https://example.test/locate-inventory") ==
              "https://example.test/locate-inventory",
          "a full locate URL is not doubled");
    check(inventory_locator::locateEndpoint("ftp://example.test").empty(),
          "a non-http locator URL is not called");
    check(inventory_locator::locateEndpoint("javascript:alert(1)").empty(),
          "a script locator URL is not called");

    check(inventory_locator::aspectMatches(960, 540, 1920, 1080),
          "a uniformly scaled capture matches the client");
    check(!inventory_locator::aspectMatches(800, 600, 1920, 1080),
          "a cropped capture is not applied to the client");
    check(!inventory_locator::aspectMatches(0, 540, 1920, 1080),
          "a zero-size capture is not a client image");

    check(inventory_locator::canPostLocate("qq==", 1280, 720),
          "a base64 image with a positive client size can be posted");
    check(!inventory_locator::canPostLocate("", 1280, 720),
          "an empty image is not posted");
    check(!inventory_locator::canPostLocate("qq==", 0, 720),
          "a zero client width is not posted");

    const json::Value request =
        inventory_locator::locateRequest("qq==", 1280, 720);
    const std::string requestJson = request.dump();
    check(request["image"].as_string() == "qq==" &&
              request["clientW"].as_int() == 1280 &&
              request["clientH"].as_int() == 720,
          "the locate body is image plus clientW and clientH");
    check(requestJson.find("clientW") != std::string::npos &&
              requestJson.find("apiKey") == std::string::npos &&
              requestJson.find("X-Api-Key") == std::string::npos,
          "the locate body does not carry the API key");

    const char* kHit = R"({
      "ok": true,
      "open": {"x": 0.50, "y": 0.25, "score": 0.91},
      "itemsTab": {"x": 0.31, "y": 0.18, "score": 0.88},
      "search": {"x": 0.52, "y": 0.18, "score": 0.90},
      "firstSlot": {"x": 0.22, "y": 0.34, "score": 0.86},
      "use": {"x": 0.70, "y": 0.62, "score": 0.84},
      "close": {"x": 0.93, "y": 0.12, "score": 0.95},
      "scores": {"open": 0.91, "itemsTab": 0.88, "search": 0.90,
                 "firstSlot": 0.86, "use": 0.84, "close": 0.95}
    })";
    InventoryLayout applied;
    applied.open.x = 0.2;
    applied.open.set = true;
    const inventory_locator::LocateFailure hit =
        inventory_locator::classifyHttp(200, kHit, applied);
    check(hit == inventory_locator::LocateFailure::None,
          "HTTP 200 with ok true applies the layout");
    check(auto_items::layoutReady(applied),
          "a locate hit fills every inventory point");
    check(std::fabs(applied.open.x - 0.50) < 1e-9 &&
              std::fabs(applied.open.y - 0.25) < 1e-9 &&
              std::fabs(applied.itemsTab.x - 0.31) < 1e-9 &&
              std::fabs(applied.search.y - 0.18) < 1e-9 &&
              std::fabs(applied.firstSlot.x - 0.22) < 1e-9 &&
              std::fabs(applied.use.x - 0.70) < 1e-9 &&
              std::fabs(applied.close.x - 0.93) < 1e-9,
          "locate points land on open, itemsTab, search, firstSlot, use, close");
    const auto_items::ClientPixel pixel =
        auto_items::clientPixel(applied.open, 1000, 800);
    check(pixel.valid && pixel.x == 500 && pixel.y == 200,
          "a locate point uses the same client pixel math as calibrate");
    const std::string stored = auto_items::layoutToJson(applied).dump();
    check(stored.find("\"open\"") != std::string::npos &&
              stored.find("\"itemsTab\"") != std::string::npos &&
              stored.find("\"search\"") != std::string::npos &&
              stored.find("\"firstSlot\"") != std::string::npos &&
              stored.find("\"use\"") != std::string::npos &&
              stored.find("\"close\"") != std::string::npos,
          "saved locate points keep the inventory point names");

    const char* kArrays = R"({
      "ok": true,
      "open": [0.10, 0.20],
      "itemsTab": [0.30, 0.20],
      "search": [0.40, 0.25],
      "firstSlot": [0.35, 0.40],
      "use": [0.50, 0.70],
      "close": [1, 0]
    })";
    InventoryLayout fromArrays;
    check(inventory_locator::classifyHttp(200, kArrays, fromArrays) ==
                  inventory_locator::LocateFailure::None &&
              std::fabs(fromArrays.open.x - 0.10) < 1e-9 &&
              std::fabs(fromArrays.close.y - 0.0) < 1e-9 &&
              fromArrays.close.x == 1,
          "locate points may be [x, y] pairs");

    const char* kNested = R"({
      "ok": true,
      "points": {
        "open": {"x": 0.11, "y": 0.82},
        "itemsTab": {"x": 0.31, "y": 0.18},
        "search": {"x": 0.52, "y": 0.18},
        "firstSlot": {"x": 0.22, "y": 0.34},
        "use": {"x": 0.70, "y": 0.62},
        "close": {"x": 0.93, "y": 0.12}
      }
    })";
    InventoryLayout nested;
    check(inventory_locator::classifyHttp(200, kNested, nested) ==
                  inventory_locator::LocateFailure::None &&
              std::fabs(nested.open.y - 0.82) < 1e-9,
          "locate points may sit under points");

    const char* kLayout = R"({
      "ok": true,
      "layout": {
        "open": {"x": 0.12, "y": 0.80},
        "itemsTab": {"x": 0.31, "y": 0.18},
        "search": {"x": 0.52, "y": 0.18},
        "firstSlot": {"x": 0.22, "y": 0.34},
        "use": {"x": 0.70, "y": 0.62},
        "close": {"x": 0.93, "y": 0.12}
      }
    })";
    InventoryLayout nestedLayout;
    check(inventory_locator::classifyHttp(200, kLayout, nestedLayout) ==
                  inventory_locator::LocateFailure::None &&
              std::fabs(nestedLayout.open.x - 0.12) < 1e-9 &&
              std::fabs(nestedLayout.open.y - 0.80) < 1e-9,
          "locate points may sit under layout");

    InventoryLayout previous;
    previous.open.set = true;
    previous.open.x = 0.2;
    previous.open.y = 0.3;
    previous.itemsTab = previous.open;
    previous.search = previous.open;
    previous.firstSlot = previous.open;
    previous.use = previous.open;
    previous.close = previous.open;
    const char* kMiss =
        R"({"ok":false,"error":"match below threshold: open@-1.000, itemsTab@-1.000, search@-1.000, firstSlot@-1.000, use@-1.000, close@-1.000","scores":{"open":-1.0,"itemsTab":-1.0,"search":-1.0,"firstSlot":-1.0,"use":-1.0,"close":-1.0}})";
    InventoryLayout kept = previous;
    const inventory_locator::LocateFailure miss =
        inventory_locator::classifyHttp(200, kMiss, kept);
    check(miss == inventory_locator::LocateFailure::Miss,
          "the live below-threshold payload is a miss");
    check(kept.open.set && std::fabs(kept.open.x - 0.2) < 1e-9 &&
              std::fabs(kept.close.y - 0.3) < 1e-9,
          "a miss does not replace the calibrated layout");

    const char* kFalseWithPoints = R"({
      "ok": false,
      "open": {"x": 0.5, "y": 0.5},
      "itemsTab": {"x": 0.5, "y": 0.5},
      "search": {"x": 0.5, "y": 0.5},
      "firstSlot": {"x": 0.5, "y": 0.5},
      "use": {"x": 0.5, "y": 0.5},
      "close": {"x": 0.5, "y": 0.5}
    })";
    InventoryLayout rejected = previous;
    check(inventory_locator::classifyHttp(200, kFalseWithPoints, rejected) ==
                  inventory_locator::LocateFailure::Miss &&
              std::fabs(rejected.open.x - 0.2) < 1e-9,
          "ok false does not apply coordinates");

    const inventory_locator::LocateDecision falseDecision =
        inventory_locator::decisionFromHttp(200, kFalseWithPoints);
    const InventoryLayout after =
        inventory_locator::layoutAfterLocate(previous, falseDecision);
    check(!falseDecision.apply && std::fabs(after.open.x - 0.2) < 1e-9,
          "layoutAfterLocate keeps the previous points when ok is false");

    InventoryLayout untouched = previous;
    check(inventory_locator::classifyHttp(200, "{\"ok\":true}", untouched) ==
                  inventory_locator::LocateFailure::Miss &&
              std::fabs(untouched.open.x - 0.2) < 1e-9,
          "ok true without six points is a miss");

    const char* kOutOfRange = R"({
      "ok": true,
      "open": {"x": 1.2, "y": 0.2},
      "itemsTab": {"x": 0.3, "y": 0.2},
      "search": {"x": 0.4, "y": 0.2},
      "firstSlot": {"x": 0.3, "y": 0.4},
      "use": {"x": 0.5, "y": 0.7},
      "close": {"x": 0.9, "y": 0.1}
    })";
    InventoryLayout ranged = previous;
    check(inventory_locator::classifyHttp(200, kOutOfRange, ranged) ==
                  inventory_locator::LocateFailure::Miss &&
              std::fabs(ranged.open.x - 0.2) < 1e-9,
          "a point outside 0-1 is not applied");

    InventoryLayout offline = previous;
    check(inventory_locator::classifyHttp(0, "", offline) ==
                  inventory_locator::LocateFailure::Http &&
              std::fabs(offline.open.x - 0.2) < 1e-9,
          "a dropped connection does not change the layout");
    check(inventory_locator::classifyHttp(
              401, R"({"detail":"unauthorized"})", offline) ==
              inventory_locator::LocateFailure::RejectedKey,
          "HTTP 401 is a rejected key");
    check(inventory_locator::classifyHttp(500, "nope", offline) ==
              inventory_locator::LocateFailure::Http,
          "HTTP 500 stays on the manual path");
    check(inventory_locator::classifyHttp(200, "{", offline) ==
              inventory_locator::LocateFailure::Miss,
          "malformed JSON is a miss");

    inventory_locator::LocatorSettings fresh;
    const inventory_locator::LocatorSettings loaded =
        inventory_locator::readLocatorSettings(json::Value(), fresh);
    check(loaded.baseUrl == inventory_locator::kDefaultBaseUrl,
          "missing settings keep the public proxy URL");

    json::Value storedSettings;
    check(json::parse(
              R"({"inventoryLocatorBaseUrl":" http://10.0.0.8:8792/ ","inventoryLocatorApiKey":" desk-test-key "})",
              storedSettings),
          "locator settings parse");
    const inventory_locator::LocatorSettings custom =
        inventory_locator::readLocatorSettings(storedSettings, fresh);
    check(custom.baseUrl == "http://10.0.0.8:8792",
          "a settings file can change the locator URL and cannot supply a key");

    inventory_locator::LocatorSettings existing = custom;
    json::Value safeBody;
    check(json::parse(R"({"inventoryLocatorBaseUrl":"https://other.test"})",
                      safeBody),
          "a settings object parses");
    const inventory_locator::LocatorSettings keptUrl =
        inventory_locator::readLocatorSettings(safeBody, existing);
    check(keptUrl.baseUrl == "https://other.test",
          "import replaces the locator URL");

    json::Value written;
    inventory_locator::writeLocatorSettings(written, existing);
    const std::string safeDump = written.dump();
    check(safeDump.find("inventoryLocatorBaseUrl") != std::string::npos &&
              written["inventoryLocatorBaseUrl"].as_string() ==
                  "http://10.0.0.8:8792" &&
              safeDump.find("inventoryLocatorApiKey") == std::string::npos &&
              safeDump.find("desk-test-key") == std::string::npos,
          "a save writes the URL and never writes a locator key");
}
