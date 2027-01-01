#include "Config.hpp"
#include "../common/AtomicFile.hpp"
#include "../detection/sinister/SinisterHistory.hpp"

#include <windows.h>
#include <dpapi.h>
#include <shlobj.h>

#include <fstream>
#include <sstream>

#include "../automation/AutoItemsPolicy.hpp"
#include "../automation/InventoryLocator.hpp"
#include "../detection/BiomeCatalog.hpp"
#include "../common/Http.hpp"
#include "../common/Json.hpp"
#include "../common/Util.hpp"

namespace {

const char* kBase64Chars =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

std::string base64Encode(const std::vector<unsigned char>& data) {
    std::string out;
    size_t i = 0;
    while (i + 2 < data.size()) {
        unsigned v = (data[i] << 16) | (data[i + 1] << 8) | data[i + 2];
        out += kBase64Chars[(v >> 18) & 0x3F];
        out += kBase64Chars[(v >> 12) & 0x3F];
        out += kBase64Chars[(v >> 6) & 0x3F];
        out += kBase64Chars[v & 0x3F];
        i += 3;
    }
    if (i + 1 == data.size()) {
        unsigned v = data[i] << 16;
        out += kBase64Chars[(v >> 18) & 0x3F];
        out += kBase64Chars[(v >> 12) & 0x3F];
        out += "==";
    } else if (i + 2 == data.size()) {
        unsigned v = (data[i] << 16) | (data[i + 1] << 8);
        out += kBase64Chars[(v >> 18) & 0x3F];
        out += kBase64Chars[(v >> 12) & 0x3F];
        out += kBase64Chars[(v >> 6) & 0x3F];
        out += '=';
    }
    return out;
}

std::vector<unsigned char> base64Decode(const std::string& text) {
    auto valueOf = [](char c) -> int {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return c - 'a' + 26;
        if (c >= '0' && c <= '9') return c - '0' + 52;
        if (c == '+') return 62;
        if (c == '/') return 63;
        return -1;
    };
    std::vector<unsigned char> out;
    int buffer = 0;
    int bits = 0;
    for (char c : text) {
        int v = valueOf(c);
        if (v < 0) continue; // skips '=' padding and whitespace
        buffer = (buffer << 6) | v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<unsigned char>((buffer >> bits) & 0xFF));
        }
    }
    return out;
}

// DPAPI: ties the ciphertext to the current Windows user account, so the
// cookie file is useless if copied to another machine or user profile.
std::string dpapiProtect(const std::string& plain) {
    if (plain.empty()) return {};
    DATA_BLOB in{};
    in.pbData = reinterpret_cast<BYTE*>(const_cast<char*>(plain.data()));
    in.cbData = static_cast<DWORD>(plain.size());

    DATA_BLOB out{};
    if (!CryptProtectData(&in, L"OvertureMultiMacro Roblox cookie", nullptr,
                          nullptr, nullptr, 0, &out)) {
        return {};
    }
    std::vector<unsigned char> bytes(out.pbData, out.pbData + out.cbData);
    LocalFree(out.pbData);
    return base64Encode(bytes);
}

std::string dpapiUnprotect(const std::string& encoded) {
    if (encoded.empty()) return {};
    std::vector<unsigned char> bytes = base64Decode(encoded);
    if (bytes.empty()) return {};

    DATA_BLOB in{};
    in.pbData = bytes.data();
    in.cbData = static_cast<DWORD>(bytes.size());

    DATA_BLOB out{};
    if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, 0, &out)) {
        return {};
    }
    std::string plain(reinterpret_cast<char*>(out.pbData), out.cbData);
    LocalFree(out.pbData);
    return plain;
}

std::string appDataDir() {
    // %APPDATA% avoids depending on the KNOWNFOLDERID GUID symbols, which
    // require extra linkage under MinGW.
    wchar_t buf[MAX_PATH * 2];
    DWORD n = GetEnvironmentVariableW(L"APPDATA", buf, static_cast<DWORD>(std::size(buf)));
    if (n == 0 || n >= std::size(buf)) return {};
    return http::toUtf8(std::wstring(buf, n));
}

HotkeyBinding readHotkeyBinding(const json::Value& value) {
    const double key = value["key"].as_number(-1);
    const double modifiers = value["modifiers"].as_number(-1);
    if (!(key >= 0 && key <= 0xFF && modifiers >= 0 &&
          modifiers <= hotkeys::kModifiers)) {
        return {};
    }
    const HotkeyBinding binding{static_cast<unsigned int>(key),
                                static_cast<unsigned int>(modifiers)};
    return binding.key == key && binding.modifiers == modifiers ? binding
                                                               : HotkeyBinding{};
}

HotkeySettings readHotkeys(const json::Value& value, HotkeySettings fallback) {
    const HotkeySettings settings{readHotkeyBinding(value["start"]),
                                  readHotkeyBinding(value["stop"])};
    return hotkeys::validSettings(settings) ? settings : fallback;
}

json::Value writeHotkeys(HotkeySettings settings) {
    const auto bindingJson = [](HotkeyBinding binding) {
        json::Value value;
        value.set("key", static_cast<int>(binding.key));
        value.set("modifiers", static_cast<int>(binding.modifiers));
        return value;
    };
    if (!hotkeys::validSettings(settings)) settings = {};
    json::Value value;
    value.set("start", bindingJson(settings.start));
    value.set("stop", bindingJson(settings.stop));
    return value;
}

} // namespace

std::string Config::configDir() {
    std::string base = appDataDir();
    if (base.empty()) return {};
    return base + "\\OvertureMultiMacro";
}

std::string Config::configPath() {
    std::string dir = configDir();
    if (dir.empty()) return {};
    return dir + "\\settings.json";
}

std::string Config::protectSecret(const std::string& plain) {
    return dpapiProtect(plain);
}

namespace {

void readSinisterDetectionSettings(const json::Value& root, Config& config) {
    const auto& legacy = root["sinisterDetectionEnabled"];
    config.sinisterSDetectionEnabled = root["sinisterSDetectionEnabled"].as_bool(
        legacy.as_bool(config.sinisterSDetectionEnabled));
    config.sinisterPDetectionEnabled = root["sinisterPDetectionEnabled"].as_bool(
        legacy.as_bool(config.sinisterPDetectionEnabled));
}

void writeSinisterDetectionSettings(json::Value& root, const Config& config) {
    root.set("sinisterSDetectionEnabled", config.sinisterSDetectionEnabled);
    root.set("sinisterPDetectionEnabled", config.sinisterPDetectionEnabled);
    // An older build only has one switch. Keep it off if either NPC was off.
    root.set("sinisterDetectionEnabled",
             config.sinisterSDetectionEnabled && config.sinisterPDetectionEnabled);
}

void readAutoItemSlots(const json::Value& root,
                       std::vector<AutoItemSlot>& slots) {
    slots.clear();
    for (const auto& value : root["autoItemSlots"].items()) {
        if (!value.is_object()) continue;
        slots.push_back(auto_items::slotFromJson(value));
    }
}

json::Value writeAutoItemSlots(const std::vector<AutoItemSlot>& slots) {
    json::Value array(json::Array{});
    for (const AutoItemSlot& slot : slots) {
        array.push_back(auto_items::slotToJson(slot));
    }
    return array;
}

}  // namespace

std::string Config::unprotectSecret(const std::string& encrypted) {
    return dpapiUnprotect(encrypted);
}

bool Config::load() {
    const std::string path = configPath();
    if (path.empty()) return false;

    std::ifstream in(http::toWide(path).c_str(), std::ios::binary);
    if (!in) return false;
    std::stringstream ss;
    ss << in.rdbuf();

    json::Value root;
    if (!json::parse(ss.str(), root) || !root.is_object()) return false;

    sinisterSDetectionEnabled = sinisterPDetectionEnabled = true;
    readPreferences(root, HotkeySettings{});
    encryptedCookie_ = root["robloxCookieProtected"].as_string();
    monitoredBiomes.clear();
    for (const auto& v : root["monitoredBiomes"].items()) {
        if (v.is_string()) monitoredBiomes.push_back(v.as_string());
    }
    return true;
}

void Config::readPreferences(const json::Value& root, const HotkeySettings& fallbackHotkeys) {
    webhookUrl = root["webhookUrl"].as_string();
    serverLink = root["serverLink"].as_string();
    rareBiomePingUserId = root["rareBiomePingUserId"].as_string();
    pingEveryoneOnRare = root["pingEveryoneOnRare"].as_bool(false);
    serverOwnershipCheckEnabled = root["serverOwnershipCheckEnabled"].as_bool(true);
    autoRejoinPrivateServerEnabled =
        root["autoRejoinPrivateServerEnabled"].as_bool(false);
    protection::normalizeFlags(serverOwnershipCheckEnabled,
                               autoRejoinPrivateServerEnabled);
    autoReconnectOnDisconnectEnabled =
        root["autoReconnectOnDisconnectEnabled"].as_bool(false);
    lockUserInputDuringPlayNavigation =
        root["lockUserInputDuringPlayNavigation"].as_bool(true);
    hotkeys = readHotkeys(root["hotkeys"], fallbackHotkeys);
    antiAfkEnabled = root["antiAfkEnabled"].as_bool(false);
    antiAfkIntervalSeconds = root["antiAfkIntervalSeconds"].as_int(240);
    antiAfkAction = root["antiAfkAction"].as_string("F15");
    // Older settings may contain a removed direction-key action. Fall back to
    // the safe foreground-only action instead of failing to load the config.
    if (antiAfkAction != "F15" && antiAfkAction != "Space") {
        antiAfkAction = "F15";
    }
    antiAfkStepDelaySeconds = root["antiAfkStepDelaySeconds"].as_int(1);
    antiAfkRoundIntervalSeconds =
        root["antiAfkRoundIntervalSeconds"].as_int(600);
    edenScanIntervalMs = root["edenScanIntervalMs"].as_int(500);
    edenPingUserId = root["edenPingUserId"].as_string();
    edenScreenshotEnabled =
        root["edenScreenshotEnabled"].as_bool(true);
    rareBiomeScreenshotEnabled =
        root["rareBiomeScreenshotEnabled"].as_bool(true);
    readSinisterDetectionSettings(root, *this);
    sinisterPingRoleId.clear();  // legacy sinisterPingRoleId ignored
    sinisterPingUserId = discordSnowflake(root["sinisterPingUserId"].as_string());
    singleAccountMode = root["singleAccountMode"].as_bool(false);

    readAutoItemSlots(root, autoItemSlots);
    inventoryLayout = auto_items::layoutFromJson(root["inventoryPoints"]);
    {
        inventory_locator::LocatorSettings current;
        current.baseUrl = inventoryLocatorBaseUrl;
        const inventory_locator::LocatorSettings loaded =
            inventory_locator::readLocatorSettings(root, current);
        inventoryLocatorBaseUrl = loaded.baseUrl;
    }
}

json::Value Config::preferencesJson() const {
    json::Value root;
    root.set("webhookUrl", webhookUrl);
    root.set("serverLink", serverLink);
    root.set("rareBiomePingUserId", rareBiomePingUserId);
    root.set("pingEveryoneOnRare", pingEveryoneOnRare);
    const auto ownershipMode = protection::modeFromFlags(
        serverOwnershipCheckEnabled, autoRejoinPrivateServerEnabled);
    root.set("serverOwnershipCheckEnabled",
             ownershipMode == protection::OwnershipMode::PauseAccount);
    root.set("autoRejoinPrivateServerEnabled",
             ownershipMode == protection::OwnershipMode::Rejoin);
    root.set("autoReconnectOnDisconnectEnabled",
             autoReconnectOnDisconnectEnabled);
    root.set("lockUserInputDuringPlayNavigation",
             lockUserInputDuringPlayNavigation);
    root.set("hotkeys", writeHotkeys(hotkeys));
    root.set("antiAfkEnabled", antiAfkEnabled);
    root.set("antiAfkIntervalSeconds", antiAfkIntervalSeconds);
    root.set("antiAfkAction", antiAfkAction);
    root.set("antiAfkStepDelaySeconds", antiAfkStepDelaySeconds);
    root.set("antiAfkRoundIntervalSeconds", antiAfkRoundIntervalSeconds);
    root.set("edenScanIntervalMs", edenScanIntervalMs);
    root.set("edenPingUserId", edenPingUserId);
    root.set("edenScreenshotEnabled", edenScreenshotEnabled);
    root.set("rareBiomeScreenshotEnabled", rareBiomeScreenshotEnabled);
    writeSinisterDetectionSettings(root, *this);
    root.set("sinisterPingRoleId", sinisterPingRoleId);
    root.set("sinisterPingUserId", sinisterPingUserId);
    root.set("singleAccountMode", singleAccountMode);
    root.set("autoItemSlots", writeAutoItemSlots(autoItemSlots));
    root.set("inventoryPoints", auto_items::layoutToJson(inventoryLayout));
    {
        inventory_locator::LocatorSettings locator;
        locator.baseUrl = inventoryLocatorBaseUrl;
        inventory_locator::writeLocatorSettings(root, locator);
    }

    json::Value biomes(json::Array{});
    for (const auto& biome : monitoredBiomes) {
        biomes.push_back(json::Value(biome));
    }
    root.set("monitoredBiomes", biomes);
    return root;
}

json::Value Config::exportJson(bool includeSecrets) const {
    auto root = preferencesJson();
    if (includeSecrets) root.set("robloxCookie", robloxCookie());
    return root;
}

bool Config::importJson(const json::Value& root, bool includeSecrets) {
    if (!root.is_object()) return false;

    const std::string action = root["antiAfkAction"].as_string("F15");
    const bool legacyDirectionAction =
        action == "W" || action == "A" || action == "S" || action == "D";
    if (action != "F15" && action != "Space" && !legacyDirectionAction) {
        return false;
    }

    std::vector<std::string> importedBiomes;
    for (const auto& value : root["monitoredBiomes"].items()) {
        if (!value.is_string()) return false;
        importedBiomes.push_back(value.as_string());
    }

    // Validate and protect incoming credentials before replacing any settings.
    std::string protectedCookie;
    if (includeSecrets) {
        const auto cookie = root["robloxCookie"].as_string();
        if (!cookie.empty()) {
            protectedCookie = protectSecret(util::trim(cookie));
            if (protectedCookie.empty()) return false;
        }
    }
    readPreferences(root, hotkeys);
    monitoredBiomes = std::move(importedBiomes);
    if (includeSecrets) encryptedCookie_ = std::move(protectedCookie);
    return true;
}

bool Config::save() const {
    const std::string dir = configDir();
    const std::string path = configPath();
    if (dir.empty() || path.empty()) return false;

    CreateDirectoryW(http::toWide(dir).c_str(), nullptr);

    auto root = preferencesJson();
    root.set("robloxCookieProtected", encryptedCookie_);
    return writeFileAtomically(path, root.dump());
}

bool Config::writeFileAtomically(const std::string& utf8Path,
                                 const std::string& contents) {
    return atomic_file::write(http::toWide(utf8Path), contents);
}

std::string Config::robloxCookie() const { return dpapiUnprotect(encryptedCookie_); }

void Config::setRobloxCookie(const std::string& cookie) {
    encryptedCookie_ = dpapiProtect(util::trim(cookie));
}

void Config::clearRobloxCookie() { encryptedCookie_.clear(); }

bool Config::isBiomeMonitored(const std::string& biome) const {
    if (monitoredBiomes.empty()) return true;
    const BiomeProfile profile = BiomeCatalog::forName(biome);
    for (const auto& b : monitoredBiomes) {
        if (BiomeCatalog::forName(b).name == profile.name) return true;
    }
    return false;
}
