#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "HotkeySettings.hpp"
#include "../common/Json.hpp"
#include "../detection/ProtectionSettings.hpp"

// Persisted settings, stored in %APPDATA%\OvertureMultiMacro\settings.json.
//
// The Roblox cookie is NOT written in plain text: it is encrypted with the
// Windows Data Protection API (DPAPI) bound to the current user account, which
// is the desktop counterpart to the Android build's EncryptedSharedPreferences.

// One inventory point, as a fraction of the Roblox client (0–1). `set` is
// false until the user calibrates it. (0, 0) can be a real corner, so absence
// is not stored as a zero coordinate.
struct InventoryPoint {
    bool set = false;
    double x = 0;
    double y = 0;
};

// Legacy locator settings retained for older settings files and exports.
inline constexpr const char* kInventoryLocatorBaseUrl =
    "https://macro.114514.hk/api";
inline constexpr const char* kInventoryLocatorDirectHost =
    "192.0.2.99";
inline constexpr const char* kInventoryLocatorDirectApiKey = "";

// Manual calibration supplies saved click positions in Single mode.
struct InventoryLayout {
    InventoryPoint open;
    InventoryPoint itemsTab;
    InventoryPoint search;
    InventoryPoint firstSlot;
    InventoryPoint use;
    InventoryPoint close;
};

struct AutoItemSlot {
    bool enabled = false;
    std::string itemName;
    int quantity = 1;
    int intervalSeconds = 60;
    // Empty matches every weather. Otherwise canonical names from
    // BiomeCatalog::pickerProfiles(), compared to the client's current biome.
    std::vector<std::string> biomes;
    // Empty means every account. Otherwise Roblox user ids chosen from the
    // Accounts list. Single mode ignores this and uses its pinned window.
    std::vector<std::string> accountUserIds;
    std::uint64_t runtimeId = 0;  // Editor identity. Never serialized.
};

struct Config {
    std::string webhookUrl;
    std::string serverLink;

    // Biomes to report. Empty means "all known biomes".
    std::vector<std::string> monitoredBiomes;

    // Legacy settings retained for settings import and export compatibility.
    std::string rareBiomePingUserId;
    bool pingEveryoneOnRare = false;

    // Legacy keys for the exclusive protection::OwnershipMode selection.
    // PauseAccount blocks only a confirmed wrong-server account until its
    // own private server is verified. Missing identity/cookie never verifies.
    bool serverOwnershipCheckEnabled = true;
    bool autoRejoinPrivateServerEnabled = false;
    // Relaunches a saved account when its Roblox client exits unexpectedly.
    bool autoReconnectOnDisconnectEnabled = false;
    // Temporarily blocks physical input during Start and Daily Rewards.
    bool lockUserInputDuringPlayNavigation = true;
    HotkeySettings hotkeys;

    // Anti-AFK scheduling. Space briefly targets each Roblox client; F15
    // remains foreground-only and never steals focus.
    bool antiAfkEnabled = false;
    int antiAfkIntervalSeconds = 240;
    std::string antiAfkAction = "F15";
    int antiAfkStepDelaySeconds = 1;
    int antiAfkRoundIntervalSeconds = 600;

    // Eden is a screen-only cutscene and does not emit a Roblox log event.
    int edenScanIntervalMs = 500;
    std::string edenPingUserId;
    bool edenScreenshotEnabled = true;
    bool rareBiomeScreenshotEnabled = true;

    // Halloween / Sinister S. and P. Empty ping IDs send no mention.
    bool sinisterSDetectionEnabled = true;
    bool sinisterPDetectionEnabled = true;
    std::string sinisterPingRoleId;
    std::string sinisterPingUserId;
    // Single Account Mode. Off keeps the multi-account dashboard.
    bool singleAccountMode = false;
    std::vector<AutoItemSlot> autoItemSlots;
    InventoryLayout inventoryLayout;
    // Debug override of kInventoryLocatorBaseUrl. Not shown in the UI.
    std::string inventoryLocatorBaseUrl = kInventoryLocatorBaseUrl;


    bool load();
    bool save() const;
    json::Value exportJson(bool includeSecrets) const;
    bool importJson(const json::Value& root, bool includeSecrets);

    // Cookie accessors handle DPAPI encrypt/decrypt transparently.
    std::string robloxCookie() const;
    void setRobloxCookie(const std::string& cookie);
    void clearRobloxCookie();
    bool hasRobloxCookie() const { return !encryptedCookie_.empty(); }

    static std::string configDir();
    static std::string configPath();
    static std::string protectSecret(const std::string& plain);
    static std::string unprotectSecret(const std::string& encrypted);
    // Writes `contents` to a sibling temp file and swaps it into place, so a
    // crash / disk-full / sync-client lock mid-write cannot leave a truncated
    // settings or accounts file behind.
    static bool writeFileAtomically(const std::string& utf8Path,
                                    const std::string& contents);

    bool isBiomeMonitored(const std::string& biome) const;

private:
    void readPreferences(const json::Value& root, const HotkeySettings& fallbackHotkeys);
    json::Value preferencesJson() const;

    // DPAPI blob, base64-encoded for JSON storage.
    std::string encryptedCookie_;
};
