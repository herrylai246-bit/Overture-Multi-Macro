#pragma once

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <string>
#include <vector>

#include "../detection/BiomeCatalog.hpp"
#include "../app/Config.hpp"
#include "../common/Json.hpp"

// Scheduling and click plan for auto items. Account mode does not start or
// stop the loop. The GUI asks the two predicates below before it refuses a
// start or stops a running loop. Nothing in this plan presses hotbar digits.
namespace auto_items {

inline constexpr int kMaxQuantity = 99;
inline constexpr int kMinIntervalSeconds = 5;
inline constexpr int kMaxIntervalSeconds = 3600;
inline constexpr int kRetrySeconds = 30;
inline constexpr int kStrangeControllerIntervalSec = 20 * 60;
inline constexpr int kBiomeRandomizerIntervalSec = 35 * 60;
inline constexpr int kSearchClearBackspaces = 48;

// Virtual keys the inventory typer may use. Digits 1–9 are absent on purpose:
// item names are typed with Unicode input, not hotbar virtual keys.
inline constexpr unsigned short kInventoryKeyBackspace = 0x08;
inline constexpr unsigned short kInventoryKeyControl = 0x11;
inline constexpr unsigned short kInventoryKeySelectAll = static_cast<unsigned short>('A');

// Live Roblox needs a beat after each click. Search focus is longer than a
// plain doubling of the old 80ms, which returned before the field took keys.
inline constexpr int kPauseAfterOpenMs = 900;
inline constexpr int kPauseAfterItemsTabMs = 450;
inline constexpr int kPauseAfterSearchClickMs = 300;
inline constexpr int kPauseAfterSearchTextMs = 560;
inline constexpr int kPauseAfterSlotMs = 320;
inline constexpr int kPauseAfterUseMs = 640;

// Cursor travel is paced, not a single absolute jump. 1700 px/s is a step
// up from 1200. The old 280ms floor hid that on short hops, so the floor is
// 180ms. A long move caps at 700ms. Hold and settle stay, and title Play
// uses this same glide.
inline constexpr int kCursorPixelsPerSecond = 1700;
inline constexpr int kCursorMinTravelMs = 180;
inline constexpr int kCursorMaxTravelMs = 700;
inline constexpr int kCursorStepMs = 16;
inline constexpr int kCursorSettleMs = 120;
inline constexpr int kClickHoldMs = 150;

inline int cursorTravelMs(int distancePixels) {
    if (distancePixels < 0) distancePixels = 0;
    const int paced = static_cast<int>(
        (static_cast<long long>(distancePixels) * 1000) / kCursorPixelsPerSecond);
    if (paced < kCursorMinTravelMs) return kCursorMinTravelMs;
    if (paced > kCursorMaxTravelMs) return kCursorMaxTravelMs;
    return paced;
}

inline int cursorTravelSteps(int distancePixels) {
    const int steps = cursorTravelMs(distancePixels) / kCursorStepMs;
    return steps < 2 ? 2 : steps;
}

// Items-tab clicks on the calibrated 2560×1369 client. Open is the left
// sidebar's third icon (book + flask). The other five sit in the centered
// inventory panel. These fractions describe that window; proportionClick
// maps them onto other client sizes. firstSlot and Use belong to the Items
// tab; Gears has no Use.
inline constexpr double kViewportOpenX = 0.016;
inline constexpr double kViewportOpenY = 0.480;
inline constexpr double kViewportItemsTabX = 0.662;
inline constexpr double kViewportItemsTabY = 0.310;
inline constexpr double kViewportSearchX = 0.424;
inline constexpr double kViewportSearchY = 0.339;
inline constexpr double kViewportFirstSlotX = 0.436;
inline constexpr double kViewportFirstSlotY = 0.432;
inline constexpr double kViewportUseX = 0.355;
inline constexpr double kViewportUseY = 0.545;
inline constexpr double kViewportCloseX = 0.732;
inline constexpr double kViewportCloseY = 0.279;

// Calibration client. Truncating the fractions above on this size is the
// known-good click table (open 40,657 through close 1873,381).
inline constexpr int kReferenceClientWidth = 2560;
inline constexpr int kReferenceClientHeight = 1369;

// The panel aspect-fits this canvas, then stays centered. The calibration
// window is limited by its width, so the scale there is 1.
inline constexpr double kPanelReferenceWidth = 2560.0;
inline constexpr double kPanelReferenceHeight = 1280.0;

// Outer inventory chrome on the calibration capture, at scale 1.
// Centered on 2560×1369, the frame origin is (639, 332).
inline constexpr double kPanelWidthAtScale1 = 1282.0;
inline constexpr double kPanelHeightAtScale1 = 705.0;

// The sidebar scales independently of the centered inventory panel.
inline constexpr double kSidebarFullWidth = 1400.0;
inline constexpr double kOpenLeftInset = 10.0;

inline constexpr const char* kRunningStatus =
    "自動使用道具中。";
inline constexpr const char* kViewportMissStatus =
    "無法取得遊戲視窗的點擊位置，已略過本次操作。";

inline bool inventoryVirtualKeyAllowed(unsigned short virtualKey) {
    return virtualKey == kInventoryKeyBackspace ||
           virtualKey == kInventoryKeyControl ||
           virtualKey == kInventoryKeySelectAll;
}

struct ClientBiome {
    std::uint32_t processId = 0;
    std::string biome;
    std::string userId;
    std::string jobId;
    std::uint64_t sessionGeneration = 0;
};

// A Roblox process can join a new server without changing its PID or HWND.
// Biome updates alone are not session changes. Missing log information does
// not prove a change, but newly learned identity must invalidate an older
// queued click so Start and Daily Rewards can be checked again.
struct ClientSession {
    std::string userId;
    std::string jobId;
    std::uint64_t generation = 0;
};

enum class StartupCheck {
    RetryCapture,
    WaitForStart,
    ContinueToRewards,
};

// A failed or incomplete screenshot cannot establish that Start is absent.
// This only guards the initial title-screen check; inventory clicks continue
// to use calculated coordinates and do not require matched inventory UI.
inline StartupCheck startupCheck(bool captured, int width, int height,
                                  std::size_t pixelBytes, bool playVisible) {
    if (!captured || width < 64 || height < 64 || width > 16384 ||
        height > 16384 ||
        pixelBytes < static_cast<std::size_t>(width) * height * 4) {
        return StartupCheck::RetryCapture;
    }
    return playVisible ? StartupCheck::WaitForStart
                       : StartupCheck::ContinueToRewards;
}

inline ClientSession sessionForProcess(
    std::uint32_t processId, const std::vector<ClientBiome>& clients) {
    for (const ClientBiome& client : clients) {
        if (client.processId == processId) {
            return {client.userId, client.jobId, client.sessionGeneration};
        }
    }
    return {};
}

inline bool sessionChanged(const ClientSession& previous,
                            const ClientSession& current) {
    return (!current.userId.empty() && current.userId != previous.userId) ||
           (!current.jobId.empty() && current.jobId != previous.jobId) ||
           (current.generation != 0 && current.generation != previous.generation);
}

inline bool accountChanged(const ClientSession& previous,
                            const ClientSession& current) {
    return !previous.userId.empty() && !current.userId.empty() &&
           previous.userId != current.userId;
}

inline void rememberSession(ClientSession& previous,
                             const ClientSession& current) {
    if (!current.userId.empty()) previous.userId = current.userId;
    if (!current.jobId.empty()) previous.jobId = current.jobId;
    if (current.generation != 0) previous.generation = current.generation;
}

struct Target {
    std::uint32_t processId = 0;
    std::string biome;
    std::string userId;
};

struct DueUse {
    std::uint32_t processId = 0;
    int slotIndex = 0;
    std::string itemName;
    int quantity = 1;
    int requestedQuantity = 1;
    std::uint64_t rowId = 0;
};

struct UseStamp {
    std::uint32_t processId = 0;
    int slotIndex = 0;
    bool hasSuccess = false;
    bool hasMiss = false;
    std::int64_t lastSuccessMs = 0;
    std::int64_t lastMissMs = 0;
    std::uint64_t rowId = 0;
    std::string itemName;
    int landed = 0;
    std::int64_t lastLandedMs = 0;
};

enum class InventoryControl {
    Open,
    ItemsTab,
    Search,
    FirstSlot,
    Use,
    Close,
};

enum class InventoryActionKind {
    Click,
    ReplaceSearch,
    CommitItem,
};

struct InventoryAction {
    InventoryActionKind kind = InventoryActionKind::Click;
    InventoryControl control = InventoryControl::Open;
    std::string text;
    int slotIndex = -1;
    int pauseAfterMs = 0;
};

struct ItemRequest {
    std::string itemName;
    int quantity = 1;
    int slotIndex = 0;
};

struct ClientPixel {
    bool valid = false;
    int x = 0;
    int y = 0;
};

// Game content inside one Roblox client. The title bar is not part of it.
struct GameViewport {
    int originX = 0;
    int originY = 0;
    int width = 0;
    int height = 0;
    bool valid = false;
};

// Centered inventory frame. `scale` is 1 on the 2560×1369 calibration window.
struct InventoryPanel {
    double originX = 0;
    double originY = 0;
    double width = 0;
    double height = 0;
    double scale = 0;
    bool valid = false;
};

struct AccountSelectionLabel {
    bool all = true;
    std::vector<int> numbers;
};

// Both modes may start. This replaced the single-account-only start gate.
inline bool blockedByAccountMode(bool /*singleAccountMode*/) { return false; }

// Clicks use the size-aware map, so a saved layout does not block Start.
inline bool startBlockedByLayout(bool /*layoutReady*/) { return false; }

// Switching Multi <-> Single does not stop the loop. Rejoin and Anti-AFK
// share the input turn with this loop and are not decided here.
inline bool stoppedOnAccountModeChange(bool /*wasSingle*/, bool /*nowSingle*/) {
    return false;
}

inline bool biomesMatch(const std::string& wanted, const std::string& current) {
    if (wanted.empty()) return true;
    if (wanted.size() != current.size()) return false;
    for (size_t i = 0; i < wanted.size(); ++i) {
        const auto left = static_cast<unsigned char>(wanted[i]);
        const auto right = static_cast<unsigned char>(current[i]);
        if (std::tolower(left) != std::tolower(right)) return false;
    }
    return true;
}

// Empty selection matches every current biome, including one we have not
// named yet. A non-empty selection matches when any chosen name is the same
// weather, including wiki aliases such as SANDSTORM and SAND STORM.
inline bool biomesMatchAny(const std::vector<std::string>& wanted,
                           const std::string& current) {
    if (wanted.empty()) return true;
    const std::string currentName = BiomeCatalog::forName(current).name;
    for (const std::string& name : wanted) {
        const std::string wantedName = BiomeCatalog::forName(name).name;
        // biomesMatch treats a blank wanted name as "any". A blank entry in
        // an otherwise real selection must not widen the filter.
        if (wantedName.empty()) continue;
        if (biomesMatch(wantedName, currentName)) return true;
    }
    return false;
}

inline std::string trimCopy(const std::string& value) {
    size_t begin = 0;
    while (begin < value.size() &&
           std::isspace(static_cast<unsigned char>(value[begin])) != 0) {
        ++begin;
    }
    size_t end = value.size();
    while (end > begin &&
           std::isspace(static_cast<unsigned char>(value[end - 1])) != 0) {
        --end;
    }
    return value.substr(begin, end - begin);
}

inline std::string normalizeItemName(const std::string& name) {
    std::string trimmed = trimCopy(name);
    if (trimmed.size() > 80) trimmed.resize(80);
    return trimmed;
}

inline int normalizeQuantity(int quantity) {
    return std::clamp(quantity, 1, kMaxQuantity);
}

inline int normalizeInterval(int seconds) {
    return std::clamp(seconds, kMinIntervalSeconds, kMaxIntervalSeconds);
}

inline bool isAccountUserId(const std::string& userId) {
    if (userId.empty() || userId.size() > 20) return false;
    for (unsigned char ch : userId) {
        if (ch < '0' || ch > '9') return false;
    }
    return true;
}

inline void normalizeBiomeNames(std::vector<std::string>& names) {
    const std::vector<std::string> incoming = names;
    std::vector<std::string> kept;
    auto already = [&kept](const std::string& name) {
        for (const std::string& existing : kept) {
            if (biomesMatch(existing, name)) return true;
        }
        return false;
    };
    auto add = [&kept, &already](const std::string& name) {
        if (name.empty() || already(name)) return;
        kept.push_back(name);
    };
    for (const BiomeProfile& profile : BiomeCatalog::pickerProfiles()) {
        for (const std::string& raw : incoming) {
            const std::string canonical =
                BiomeCatalog::forName(trimCopy(raw)).name;
            if (canonical == profile.name) {
                add(profile.name);
                break;
            }
        }
    }
    for (const std::string& raw : incoming) {
        const std::string trimmed = trimCopy(raw);
        if (trimmed.empty()) continue;
        const std::string canonical = BiomeCatalog::forName(trimmed).name;
        bool known = false;
        for (const BiomeProfile& profile : BiomeCatalog::pickerProfiles()) {
            if (profile.name == canonical) {
                known = true;
                break;
            }
        }
        if (!known) add(canonical);
    }
    names.swap(kept);
}

inline void normalizeAccountUserIds(std::vector<std::string>& userIds) {
    std::vector<std::string> kept;
    for (const std::string& userId : userIds) {
        const std::string trimmed = trimCopy(userId);
        if (!isAccountUserId(trimmed)) continue;
        if (std::find(kept.begin(), kept.end(), trimmed) != kept.end()) continue;
        kept.push_back(trimmed);
    }
    userIds.swap(kept);
}

inline AutoItemSlot strangeControllerDefault() {
    AutoItemSlot slot;
    slot.itemName = "Strange Controller";
    slot.quantity = 1;
    slot.intervalSeconds = kStrangeControllerIntervalSec;
    return slot;
}

inline AutoItemSlot biomeRandomizerDefault() {
    AutoItemSlot slot;
    slot.itemName = "Biome Randomizer";
    slot.quantity = 1;
    slot.intervalSeconds = kBiomeRandomizerIntervalSec;
    return slot;
}

// Macro Start runs Auto Items when a row is switched on and has a name.
inline bool hasEnabledAutoItem(const std::vector<AutoItemSlot>& slots) {
    for (const AutoItemSlot& slot : slots) {
        if (!slot.enabled) continue;
        if (!normalizeItemName(slot.itemName).empty()) return true;
    }
    return false;
}

// A row is configured when the item name is real. Turned off still counts.
// A blank name is only a placeholder, even when its checkbox is on.
inline bool hasConfiguredAutoItem(const std::vector<AutoItemSlot>& slots) {
    for (const AutoItemSlot& slot : slots) {
        if (!normalizeItemName(slot.itemName).empty()) return true;
    }
    return false;
}

// The editor opens on Strange Controller and Biome Randomizer when nothing
// named is saved. Placeholders do not count. Named rows come back as saved,
// including blank rows that sit beside them. This does not write the file.
inline std::vector<AutoItemSlot> editorSlots(
    const std::vector<AutoItemSlot>& saved) {
    if (hasConfiguredAutoItem(saved)) return saved;
    return {strangeControllerDefault(), biomeRandomizerDefault()};
}

inline AutoItemSlot slotFromJson(const json::Value& value) {
    AutoItemSlot slot;
    if (!value.is_object()) return slot;
    slot.enabled = value["enabled"].as_bool(false);
    slot.itemName = normalizeItemName(value["itemName"].as_string());
    slot.quantity =
        normalizeQuantity(static_cast<int>(value["quantity"].as_int(1)));
    slot.intervalSeconds = normalizeInterval(
        static_cast<int>(value["intervalSeconds"].as_int(60)));
    // An explicit biomes array wins, even when it is empty. The old single
    // `biome` string is only the fallback for settings saved before the picker.
    if (value["biomes"].is_array()) {
        for (const json::Value& name : value["biomes"].items()) {
            if (!name.is_string()) continue;
            slot.biomes.push_back(name.as_string());
        }
    } else {
        const std::string legacy = trimCopy(value["biome"].as_string());
        if (!legacy.empty()) slot.biomes.push_back(legacy);
    }
    normalizeBiomeNames(slot.biomes);
    for (const json::Value& id : value["accounts"].items()) {
        if (!id.is_string()) continue;
        slot.accountUserIds.push_back(id.as_string());
    }
    normalizeAccountUserIds(slot.accountUserIds);
    return slot;
}

inline json::Value slotToJson(const AutoItemSlot& slot) {
    json::Value item;
    item.set("enabled", slot.enabled);
    item.set("itemName", slot.itemName);
    item.set("quantity", slot.quantity);
    item.set("intervalSeconds", slot.intervalSeconds);
    json::Value biomes(json::Array{});
    for (const std::string& name : slot.biomes) {
        biomes.push_back(json::Value(name));
    }
    item.set("biomes", std::move(biomes));
    // One selected weather stays readable in the old field. Any, or more
    // than one, cannot be represented there and stays blank.
    item.set("biome", slot.biomes.size() == 1 ? slot.biomes[0] : std::string());
    json::Value accounts(json::Array{});
    for (const std::string& userId : slot.accountUserIds) {
        accounts.push_back(json::Value(userId));
    }
    item.set("accounts", std::move(accounts));
    return item;
}

inline InventoryPoint readPoint(const json::Value& root, const char* key) {
    InventoryPoint point;
    const json::Value& value = root[key];
    if (!value.is_object()) return point;
    if (!value["x"].is_number() || !value["y"].is_number()) return point;
    const double x = value["x"].as_number();
    const double y = value["y"].as_number();
    if (x < 0 || y < 0 || x > 1 || y > 1) return point;
    point.set = true;
    point.x = x;
    point.y = y;
    return point;
}

inline void writePoint(json::Value& root, const char* key,
                       const InventoryPoint& point) {
    if (!point.set) return;
    json::Value value;
    value.set("x", point.x);
    value.set("y", point.y);
    root.set(key, std::move(value));
}

inline InventoryLayout layoutFromJson(const json::Value& value) {
    InventoryLayout layout;
    if (!value.is_object()) return layout;
    layout.open = readPoint(value, "open");
    layout.itemsTab = readPoint(value, "itemsTab");
    layout.search = readPoint(value, "search");
    layout.firstSlot = readPoint(value, "firstSlot");
    layout.use = readPoint(value, "use");
    layout.close = readPoint(value, "close");
    return layout;
}

inline json::Value layoutToJson(const InventoryLayout& layout) {
    json::Value root(json::Object{});
    writePoint(root, "open", layout.open);
    writePoint(root, "itemsTab", layout.itemsTab);
    writePoint(root, "search", layout.search);
    writePoint(root, "firstSlot", layout.firstSlot);
    writePoint(root, "use", layout.use);
    writePoint(root, "close", layout.close);
    return root;
}

inline bool layoutReady(const InventoryLayout& layout) {
    return layout.open.set && layout.itemsTab.set && layout.search.set &&
           layout.firstSlot.set && layout.use.set && layout.close.set;
}

inline const InventoryPoint& pointFor(const InventoryLayout& layout,
                                      InventoryControl control) {
    switch (control) {
        case InventoryControl::Open:
            return layout.open;
        case InventoryControl::ItemsTab:
            return layout.itemsTab;
        case InventoryControl::Search:
            return layout.search;
        case InventoryControl::FirstSlot:
            return layout.firstSlot;
        case InventoryControl::Use:
            return layout.use;
        case InventoryControl::Close:
            return layout.close;
    }
    return layout.open;
}

inline InventoryPoint normalizeClientPoint(int x, int y, int width, int height) {
    InventoryPoint point;
    if (width <= 0 || height <= 0) return point;
    if (x < 0 || y < 0 || x >= width || y >= height) return point;
    point.set = true;
    point.x = (static_cast<double>(x) + 0.5) / static_cast<double>(width);
    point.y = (static_cast<double>(y) + 0.5) / static_cast<double>(height);
    return point;
}

inline ClientPixel clientPixel(const InventoryPoint& point, int width, int height) {
    ClientPixel pixel;
    if (!point.set || width <= 0 || height <= 0) return pixel;
    int x = static_cast<int>(point.x * static_cast<double>(width));
    int y = static_cast<int>(point.y * static_cast<double>(height));
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x >= width) x = width - 1;
    if (y >= height) y = height - 1;
    pixel.valid = true;
    pixel.x = x;
    pixel.y = y;
    return pixel;
}

// The Roblox client from GetClientRect. The title bar is already outside that
// rect. Aspect ratio is not a letterbox: a filled 2560×1369 window is wider
// than 16:9 and still uses every client pixel.
inline GameViewport gameViewport(int clientW, int clientH) {
    GameViewport view;
    if (clientW < 64 || clientH < 64) return view;
    view.originX = 0;
    view.originY = 0;
    view.width = clientW;
    view.height = clientH;
    view.valid = true;
    return view;
}

inline InventoryPoint viewportProportion(InventoryControl control) {
    InventoryPoint point;
    point.set = true;
    switch (control) {
        case InventoryControl::Open:
            point.x = kViewportOpenX;
            point.y = kViewportOpenY;
            return point;
        case InventoryControl::ItemsTab:
            point.x = kViewportItemsTabX;
            point.y = kViewportItemsTabY;
            return point;
        case InventoryControl::Search:
            point.x = kViewportSearchX;
            point.y = kViewportSearchY;
            return point;
        case InventoryControl::FirstSlot:
            point.x = kViewportFirstSlotX;
            point.y = kViewportFirstSlotY;
            return point;
        case InventoryControl::Use:
            point.x = kViewportUseX;
            point.y = kViewportUseY;
            return point;
        case InventoryControl::Close:
            point.x = kViewportCloseX;
            point.y = kViewportCloseY;
            return point;
    }
    const InventoryControl unhandled = control;
    (void)unhandled;
    return {};
}

inline ClientPixel referenceClick(InventoryControl control) {
    return clientPixel(viewportProportion(control), kReferenceClientWidth,
                       kReferenceClientHeight);
}

// Largest scale that fits the 2560×1280 canvas in the client.
inline double panelScale(int clientW, int clientH) {
    const double widthScale =
        static_cast<double>(clientW) / kPanelReferenceWidth;
    const double heightScale =
        static_cast<double>(clientH) / kPanelReferenceHeight;
    return widthScale < heightScale ? widthScale : heightScale;
}

inline InventoryPanel inventoryPanel(int clientW, int clientH) {
    InventoryPanel panel;
    if (clientW < 64 || clientH < 64) return panel;
    panel.scale = panelScale(clientW, clientH);
    panel.width = kPanelWidthAtScale1 * panel.scale;
    panel.height = kPanelHeightAtScale1 * panel.scale;
    panel.originX =
        (static_cast<double>(clientW) - panel.width) / 2.0;
    panel.originY =
        (static_cast<double>(clientH) - panel.height) / 2.0;
    panel.valid = true;
    return panel;
}

inline double sidebarScale(int clientW) {
    return std::min(static_cast<double>(clientW) / kSidebarFullWidth, 1.0);
}

inline int truncClamp(double value, int size) {
    int pixel = static_cast<int>(value);
    if (pixel < 0) return 0;
    if (size <= 0) return 0;
    if (pixel >= size) return size - 1;
    return pixel;
}

// Left sidebar. The stack is centered vertically and the 10px inset stays put.
inline ClientPixel sidebarOpenClick(int clientW, int clientH) {
    ClientPixel pixel;
    const ClientPixel ref = referenceClick(InventoryControl::Open);
    if (!ref.valid) return pixel;
    const double side = sidebarScale(clientW);
    const double x = kOpenLeftInset +
                     (static_cast<double>(ref.x) - kOpenLeftInset) * side;
    const double y =
        static_cast<double>(clientH) / 2.0 +
        (static_cast<double>(ref.y) -
         static_cast<double>(kReferenceClientHeight) / 2.0) *
            side;
    pixel.valid = true;
    pixel.x = truncClamp(x, clientW);
    pixel.y = truncClamp(y, clientH);
    return pixel;
}

// Panel controls keep their calibration-window offset inside the centered
// frame, multiplied by the same scale that sizes the frame.
inline ClientPixel panelControlClick(InventoryControl control, int clientW,
                                     int clientH) {
    ClientPixel pixel;
    const InventoryPanel panel = inventoryPanel(clientW, clientH);
    const InventoryPanel refPanel =
        inventoryPanel(kReferenceClientWidth, kReferenceClientHeight);
    const ClientPixel ref = referenceClick(control);
    if (!panel.valid || !refPanel.valid || !ref.valid || refPanel.scale == 0) {
        return pixel;
    }
    const double localX = static_cast<double>(ref.x) - refPanel.originX;
    const double localY = static_cast<double>(ref.y) - refPanel.originY;
    const double scale = panel.scale / refPanel.scale;
    pixel.valid = true;
    pixel.x = truncClamp(panel.originX + localX * scale, clientW);
    pixel.y = truncClamp(panel.originY + localY * scale, clientH);
    return pixel;
}

// Open stays on the left sidebar. Items, search, the first slot, Use, and
// close move with the centered inventory panel.
inline ClientPixel proportionClick(InventoryControl control, int clientW,
                                   int clientH) {
    if (clientW < 64 || clientH < 64) return {};
    switch (control) {
        case InventoryControl::Open:
            return sidebarOpenClick(clientW, clientH);
        case InventoryControl::ItemsTab:
        case InventoryControl::Search:
        case InventoryControl::FirstSlot:
        case InventoryControl::Use:
        case InventoryControl::Close:
            return panelControlClick(control, clientW, clientH);
    }
    const InventoryControl unhandled = control;
    (void)unhandled;
    return {};
}

inline ClientPixel inventoryClick(InventoryControl control, int clientW,
                                  int clientH, const InventoryLayout& layout) {
    if (clientW < 64 || clientH < 64) return {};
    if (layoutReady(layout)) {
        const ClientPixel calibrated = clientPixel(pointFor(layout, control),
                                                   clientW, clientH);
        if (calibrated.valid) return calibrated;
    }
    return proportionClick(control, clientW, clientH);
}

inline AccountSelectionLabel accountSelectionLabel(
    const std::vector<std::string>& selected,
    const std::vector<std::string>& ordered) {
    AccountSelectionLabel label;
    if (selected.empty()) {
        label.all = true;
        return label;
    }
    label.all = false;
    for (size_t i = 0; i < ordered.size(); ++i) {
        if (std::find(selected.begin(), selected.end(), ordered[i]) !=
            selected.end()) {
            label.numbers.push_back(static_cast<int>(i) + 1);
        }
    }
    return label;
}

inline std::string formatAccountSelection(const AccountSelectionLabel& label) {
    if (label.all) return "全部";
    if (label.numbers.empty()) return "沒有符合條件的帳戶";
    std::string text;
    for (int number : label.numbers) {
        if (!text.empty()) text += ",";
        text += std::to_string(number);
    }
    return text;
}

// Empty is the weather equivalent of 全部. Names are already in catalog order.
inline std::string formatBiomeSelection(const std::vector<std::string>& names) {
    if (names.empty()) return "任何";
    std::string text;
    for (const std::string& name : names) {
        if (!text.empty()) text += ", ";
        text += name;
    }
    return text;
}

// No known clients: every window uses the fallback (the dashboard biome).
// Once any client is known, a window uses that client's biome. An unknown
// window does not inherit some other client's weather.
inline std::string biomeForProcess(std::uint32_t processId,
                                   const std::vector<ClientBiome>& clients,
                                   const std::string& fallbackWhenNoClients) {
    if (clients.empty()) return fallbackWhenNoClients;
    for (const ClientBiome& client : clients) {
        if (client.processId == processId) return client.biome;
    }
    return {};
}

inline bool stampMatches(const UseStamp& stamp, std::uint32_t processId,
                         int slotIndex, std::uint64_t rowId) {
    return stamp.processId == processId && stamp.rowId == rowId &&
           (rowId != 0 || stamp.slotIndex == slotIndex);
}

inline const UseStamp* findStamp(const std::vector<UseStamp>& stamps,
                                 std::uint32_t processId, int slotIndex,
                                 std::uint64_t rowId = 0) {
    for (const UseStamp& stamp : stamps) {
        if (stampMatches(stamp, processId, slotIndex, rowId)) {
            return &stamp;
        }
    }
    return nullptr;
}

inline UseStamp& stampFor(std::vector<UseStamp>& stamps, std::uint32_t processId,
                          int slotIndex, std::uint64_t rowId = 0) {
    for (UseStamp& stamp : stamps) {
        if (stampMatches(stamp, processId, slotIndex, rowId)) {
            return stamp;
        }
    }
    UseStamp stamp;
    stamp.processId = processId;
    stamp.slotIndex = slotIndex;
    stamp.rowId = rowId;
    stamps.push_back(stamp);
    return stamps.back();
}

inline void noteSuccess(std::vector<UseStamp>& stamps, std::uint32_t processId,
                        int slotIndex, std::int64_t sentMs) {
    UseStamp& stamp = stampFor(stamps, processId, slotIndex);
    stamp.hasSuccess = true;
    stamp.lastSuccessMs = sentMs;
    stamp.hasMiss = false;
    stamp.landed = 0;
}

inline void noteMiss(std::vector<UseStamp>& stamps, std::uint32_t processId,
                     int slotIndex, std::int64_t sentMs) {
    UseStamp& stamp = stampFor(stamps, processId, slotIndex);
    stamp.hasMiss = true;
    stamp.lastMissMs = sentMs;
}

inline bool accountSelected(const AutoItemSlot& slot, const Target& target,
                            bool singleAccountMode) {
    if (singleAccountMode) return true;
    if (slot.accountUserIds.empty()) return true;
    if (target.userId.empty()) return false;
    return std::find(slot.accountUserIds.begin(), slot.accountUserIds.end(),
                     target.userId) != slot.accountUserIds.end();
}

inline bool dueUseStillEligible(const AutoItemSlot& slot, const DueUse& use,
                                const Target& target, bool singleAccountMode) {
    return slot.enabled && slot.runtimeId == use.rowId &&
           target.processId == use.processId &&
           normalizeItemName(slot.itemName) == use.itemName &&
           biomesMatchAny(slot.biomes, target.biome) &&
           accountSelected(slot, target, singleAccountMode);
}

inline std::uint32_t selectSingleTarget(const std::vector<Target>& targets,
                                        std::uint32_t pinnedProcessId,
                                        std::uint32_t foregroundProcessId) {
    const std::uint32_t preferred =
        pinnedProcessId != 0 ? pinnedProcessId : foregroundProcessId;
    std::uint32_t soleProcessId = 0;
    bool multiple = false;
    for (const Target& target : targets) {
        if (target.processId == 0) continue;
        if (target.processId == preferred) return preferred;
        if (soleProcessId == 0) soleProcessId = target.processId;
        else if (target.processId != soleProcessId) multiple = true;
    }
    return pinnedProcessId != 0 || multiple ? 0 : soleProcessId;
}

inline UseStamp& stampForUse(std::vector<UseStamp>& stamps, const DueUse& use) {
    UseStamp& stamp = stampFor(stamps, use.processId, use.slotIndex, use.rowId);
    if (stamp.itemName != use.itemName) {
        stamp = {};
        stamp.processId = use.processId;
        stamp.slotIndex = use.slotIndex;
        stamp.rowId = use.rowId;
        stamp.itemName = use.itemName;
    }
    return stamp;
}

inline void noteLandedUse(std::vector<UseStamp>& stamps, const DueUse& use,
                          int landedInBatch, std::int64_t sentMs) {
    UseStamp& stamp = stampForUse(stamps, use);
    stamp.landed = use.requestedQuantity - use.quantity + landedInBatch;
    stamp.lastLandedMs = sentMs;
    stamp.hasMiss = false;
    if (stamp.landed >= use.requestedQuantity) {
        stamp.hasSuccess = true;
        stamp.lastSuccessMs = sentMs;
        stamp.landed = 0;
    }
}

inline void noteMiss(std::vector<UseStamp>& stamps, const DueUse& use,
                     std::int64_t sentMs) {
    UseStamp& stamp = stampForUse(stamps, use);
    stamp.hasMiss = true;
    stamp.lastMissMs = sentMs;
}

// One use per process and slot. The first target wins when a process id
// appears twice. Every saved row is eligible. A miss retries after
// kRetrySeconds and retains landed clicks. A completed batch waits
// intervalSeconds. Single receives a pinned target and never uses a second one.
inline std::vector<DueUse> dueUses(const std::vector<AutoItemSlot>& slots,
                                   const std::vector<Target>& targets,
                                   const std::vector<UseStamp>& stamps,
                                   std::int64_t nowMs,
                                   bool singleAccountMode) {
    std::vector<Target> unique;
    unique.reserve(targets.size());
    for (const Target& target : targets) {
        if (target.processId == 0) continue;
        bool seen = false;
        for (const Target& kept : unique) {
            if (kept.processId == target.processId) {
                seen = true;
                break;
            }
        }
        if (!seen) unique.push_back(target);
        if (singleAccountMode) break;
    }

    std::vector<DueUse> due;
    for (const Target& target : unique) {
        for (size_t slotIndex = 0; slotIndex < slots.size(); ++slotIndex) {
            const AutoItemSlot& slot = slots[slotIndex];
            if (!slot.enabled) continue;
            const std::string name = normalizeItemName(slot.itemName);
            if (name.empty()) continue;
            if (!biomesMatchAny(slot.biomes, target.biome)) continue;
            if (!accountSelected(slot, target, singleAccountMode)) continue;
            const int seconds = normalizeInterval(slot.intervalSeconds);
            const std::int64_t intervalMs =
                static_cast<std::int64_t>(seconds) * 1000;
            const std::int64_t retryMs =
                static_cast<std::int64_t>(kRetrySeconds) * 1000;
            const UseStamp* stamp = findStamp(stamps, target.processId,
                                              static_cast<int>(slotIndex),
                                              slot.runtimeId);
            if (stamp && !stamp->itemName.empty() && stamp->itemName != name) {
                stamp = nullptr;
            }
            if (stamp != nullptr && stamp->hasSuccess &&
                nowMs - stamp->lastSuccessMs < intervalMs) {
                continue;
            }
            if (stamp != nullptr && stamp->hasMiss &&
                nowMs - stamp->lastMissMs < retryMs) {
                continue;
            }
            const int requested = normalizeQuantity(slot.quantity);
            int landed = stamp ? stamp->landed : 0;
            if (landed >= requested) {
                if (nowMs - stamp->lastLandedMs < intervalMs) continue;
                landed = 0;
            }
            DueUse use;
            use.processId = target.processId;
            use.slotIndex = static_cast<int>(slotIndex);
            use.itemName = name;
            use.quantity = requested - landed;
            use.requestedQuantity = requested;
            use.rowId = slot.runtimeId;
            due.push_back(use);
        }
    }
    return due;
}

inline bool inventoryPlanPressesHotbar(
    const std::vector<InventoryAction>& plan) {
    for (const InventoryAction& action : plan) {
        switch (action.kind) {
            case InventoryActionKind::Click:
            case InventoryActionKind::ReplaceSearch:
            case InventoryActionKind::CommitItem:
                break;
            default: {
                const InventoryActionKind unhandled = action.kind;
                (void)unhandled;
                return true;
            }
        }
    }
    return false;
}

// Open inventory, Items tab, then for each named item: search, click the
// first slot, and Use `quantity` times. Close once. A blank name is skipped.
// An empty result does not open inventory. The live queue does not run this
// whole list as one step; each Use calls inventoryItemPlan with quantity 1.
inline std::vector<InventoryAction> inventorySessionPlan(
    const std::vector<ItemRequest>& items) {
    std::vector<ItemRequest> usable;
    for (const ItemRequest& item : items) {
        ItemRequest copy = item;
        copy.itemName = normalizeItemName(copy.itemName);
        copy.quantity = normalizeQuantity(copy.quantity);
        if (copy.itemName.empty()) continue;
        usable.push_back(std::move(copy));
    }
    std::vector<InventoryAction> plan;
    if (usable.empty()) return plan;

    auto click = [&plan](InventoryControl control, int pauseMs) {
        InventoryAction action;
        action.kind = InventoryActionKind::Click;
        action.control = control;
        action.pauseAfterMs = pauseMs;
        plan.push_back(action);
    };
    click(InventoryControl::Open, kPauseAfterOpenMs);
    click(InventoryControl::ItemsTab, kPauseAfterItemsTabMs);
    for (const ItemRequest& item : usable) {
        click(InventoryControl::Search, kPauseAfterSearchClickMs);
        InventoryAction typed;
        typed.kind = InventoryActionKind::ReplaceSearch;
        typed.control = InventoryControl::Search;
        typed.text = item.itemName;
        typed.pauseAfterMs = kPauseAfterSearchTextMs;
        plan.push_back(typed);
        for (int used = 0; used < item.quantity; ++used) {
            click(InventoryControl::FirstSlot, kPauseAfterSlotMs);
            click(InventoryControl::Use, kPauseAfterUseMs);
        }
        InventoryAction commit;
        commit.kind = InventoryActionKind::CommitItem;
        commit.slotIndex = item.slotIndex;
        plan.push_back(commit);
    }
    click(InventoryControl::Close, 0);
    return plan;
}

// One due row: open, Items tab, search, Use `quantity` times, close.
// The live queue passes quantity 1, so each Use click is its own step.
inline std::vector<InventoryAction> inventoryItemPlan(const ItemRequest& item) {
    return inventorySessionPlan({item});
}

}  // namespace auto_items
