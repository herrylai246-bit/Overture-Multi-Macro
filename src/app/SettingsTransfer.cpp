#include "SettingsTransfer.hpp"

#include <fstream>
#include <sstream>

#include "../common/Http.hpp"
#include "../common/Json.hpp"

namespace settings_transfer {

namespace {

constexpr const char* kFormat = "OvertureMultiMacroSettings";
constexpr int kVersion = 1;

}  // namespace

bool exportFile(const std::string& path, const Config& config,
                const AccountStore& accounts, bool includeSecrets,
                std::string& error) {
    if (includeSecrets && config.hasRobloxCookie() &&
        config.robloxCookie().empty()) {
        error = "The saved Roblox cookie could not be decrypted.";
        return false;
    }
    if (includeSecrets) {
        for (const RobloxAccount& account : accounts.accounts()) {
            if (!account.protectedCookie.empty() && account.cookie().empty()) {
                error = "The saved cookie for account " + account.userId +
                        " could not be decrypted.";
                return false;
            }
            if (!account.protectedWebhookUrl.empty() &&
                account.webhookUrl().empty()) {
                error = "The saved Webhook for account " + account.userId +
                        " could not be decrypted.";
                return false;
            }
        }
    } else {
        for (const RobloxAccount& account : accounts.accounts()) {
            if (!account.protectedWebhookUrl.empty() &&
                account.webhookUrl().empty()) {
                error = "The saved Webhook for account " + account.userId +
                        " could not be decrypted.";
                return false;
            }
        }
    }

    json::Value root;
    root.set("format", kFormat);
    root.set("version", kVersion);
    root.set("includesSecrets", includeSecrets);
    root.set("settings", config.exportJson(includeSecrets));
    root.set("accounts", accounts.exportJson(includeSecrets));

    // The user can export plaintext credentials to an existing file with a
    // restricted ACL. Write that file directly to keep its security descriptor
    // and avoid creating a second plaintext copy with inherited permissions.
    std::ofstream output(http::toWide(path).c_str(), std::ios::binary | std::ios::trunc);
    if (!output) {
        error = "Could not open the export file for writing.";
        return false;
    }
    output << root.dump();
    output.close();
    if (!output) {
        error = "Could not write the export file.";
        return false;
    }
    return true;
}

bool importFile(const std::string& path, Config& config,
                AccountStore& accounts, std::string& error) {
    std::ifstream input(http::toWide(path).c_str(), std::ios::binary);
    if (!input) {
        error = "Could not open the import file.";
        return false;
    }
    std::stringstream contents;
    contents << input.rdbuf();

    json::Value root;
    if (!json::parse(contents.str(), root) || !root.is_object() ||
        root["format"].as_string() != kFormat ||
        root["version"].as_int() != kVersion) {
        error = "This is not a supported Overture Multi Macro export file.";
        return false;
    }

    const bool includeSecrets = root["includesSecrets"].as_bool(false);
    if (!root["settings"].is_object() || !root["accounts"].is_array()) {
        error = "The export file is missing settings or account data.";
        return false;
    }

    Config importedConfig = config;
    AccountStore importedAccounts = accounts;
    if (!importedConfig.importJson(root["settings"], includeSecrets) ||
        !importedAccounts.importJson(root["accounts"], includeSecrets)) {
        error = "The export file contains invalid settings or account data.";
        return false;
    }

    config = std::move(importedConfig);
    accounts = std::move(importedAccounts);
    return true;
}

}  // namespace settings_transfer
