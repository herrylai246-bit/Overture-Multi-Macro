#include "AccountStore.hpp"

#include <windows.h>

#include <algorithm>
#include <fstream>
#include <sstream>

#include "../app/Config.hpp"
#include "../common/Http.hpp"
#include "../common/Json.hpp"
#include "../common/Util.hpp"

std::string RobloxAccount::label() const {
    if (!displayName.empty() && displayName != username) {
        return displayName + " (@" + username + ")";
    }
    if (!username.empty()) return "@" + username;
    return "userId " + userId;
}

std::string RobloxAccount::cookie() const {
    return Config::unprotectSecret(protectedCookie);
}

void RobloxAccount::setCookie(const std::string& value) {
    protectedCookie = Config::protectSecret(util::trim(value));
}

std::string RobloxAccount::webhookUrl() const {
    return Config::unprotectSecret(protectedWebhookUrl);
}

void RobloxAccount::setWebhookUrl(const std::string& value) {
    protectedWebhookUrl = Config::protectSecret(util::trim(value));
}

std::string AccountStore::path() {
    return Config::configDir() + "\\accounts.json";
}

bool AccountStore::load() {
    accounts_.clear();
    std::ifstream input(http::toWide(path()).c_str(), std::ios::binary);
    if (!input) return false;

    std::stringstream contents;
    contents << input.rdbuf();
    json::Value root;
    if (!json::parse(contents.str(), root) || !root.is_object()) return false;

    for (const json::Value& value : root["accounts"].items()) {
        RobloxAccount account;
        account.userId = value["userId"].as_string();
        account.username = value["username"].as_string();
        account.displayName = value["displayName"].as_string();
        account.privateServerLink =
            value["privateServerLink"].as_string();
        account.protectedCookie = value["protectedCookie"].as_string();
        account.protectedWebhookUrl =
            value["protectedWebhookUrl"].as_string();
        account.enabled = value["enabled"].as_bool(true);
        if (!account.userId.empty()) {
            accounts_.push_back(std::move(account));
        }
    }
    return true;
}

bool AccountStore::save() const {
    const std::string directory = Config::configDir();
    CreateDirectoryW(http::toWide(directory).c_str(), nullptr);

    json::Value array(json::Array{});
    for (const RobloxAccount& account : accounts_) {
        json::Value value;
        value.set("userId", account.userId);
        value.set("username", account.username);
        value.set("displayName", account.displayName);
        value.set("privateServerLink", account.privateServerLink);
        value.set("protectedCookie", account.protectedCookie);
        value.set("protectedWebhookUrl", account.protectedWebhookUrl);
        value.set("enabled", account.enabled);
        array.push_back(value);
    }
    json::Value root;
    root.set("accounts", array);

    return Config::writeFileAtomically(path(), root.dump());
}

json::Value AccountStore::exportJson(bool includeSecrets) const {
    json::Value array(json::Array{});
    for (const RobloxAccount& account : accounts_) {
        json::Value value;
        value.set("userId", account.userId);
        value.set("username", account.username);
        value.set("displayName", account.displayName);
        value.set("privateServerLink", account.privateServerLink);
        value.set("enabled", account.enabled);
        const std::string webhookUrl = account.webhookUrl();
        if (!webhookUrl.empty()) value.set("webhookUrl", webhookUrl);
        if (includeSecrets) value.set("cookie", account.cookie());
        array.push_back(value);
    }
    return array;
}

bool AccountStore::importJson(const json::Value& root, bool includeSecrets) {
    if (!root.is_array()) return false;

    std::vector<RobloxAccount> imported;
    for (const auto& value : root.items()) {
        if (!value.is_object()) return false;
        RobloxAccount account;
        account.userId = value["userId"].as_string();
        account.username = value["username"].as_string();
        account.displayName = value["displayName"].as_string();
        account.privateServerLink = value["privateServerLink"].as_string();
        account.enabled = value["enabled"].as_bool(true);
        if (account.userId.empty()) return false;

        if (includeSecrets) {
            const std::string cookie = value["cookie"].as_string();
            if (cookie.empty()) return false;
            account.setCookie(cookie);
            if (account.protectedCookie.empty()) return false;
        } else {
            const RobloxAccount* existing = findByUserId(account.userId);
            if (existing) {
                account.protectedCookie = existing->protectedCookie;
                account.protectedWebhookUrl = existing->protectedWebhookUrl;
            }
        }
        if (value["webhookUrl"].is_string()) {
            account.setWebhookUrl(value["webhookUrl"].as_string());
        }
        imported.push_back(std::move(account));
    }
    accounts_ = std::move(imported);
    return true;
}

RobloxAccount* AccountStore::findByUserId(const std::string& userId) {
    auto it = std::find_if(accounts_.begin(), accounts_.end(),
                           [&](const RobloxAccount& account) {
                               return account.userId == userId;
                           });
    return it == accounts_.end() ? nullptr : &*it;
}

const RobloxAccount* AccountStore::findByUserId(
    const std::string& userId) const {
    auto it = std::find_if(accounts_.begin(), accounts_.end(),
                           [&](const RobloxAccount& account) {
                               return account.userId == userId;
                           });
    return it == accounts_.end() ? nullptr : &*it;
}

void AccountStore::addOrUpdate(RobloxAccount account) {
    if (RobloxAccount* existing = findByUserId(account.userId)) {
        // Keep the old per-account link when browser login refreshes a cookie.
        if (account.privateServerLink.empty()) {
            account.privateServerLink = existing->privateServerLink;
        }
        if (account.protectedWebhookUrl.empty()) {
            account.protectedWebhookUrl = existing->protectedWebhookUrl;
        }
        *existing = std::move(account);
    } else {
        accounts_.push_back(std::move(account));
    }
}

bool AccountStore::removeByUserId(const std::string& userId) {
    const size_t oldSize = accounts_.size();
    accounts_.erase(
        std::remove_if(accounts_.begin(), accounts_.end(),
                       [&](const RobloxAccount& account) {
                           return account.userId == userId;
                       }),
        accounts_.end());
    return accounts_.size() != oldSize;
}

bool AccountStore::applyResolvedPrivateServerLinkIfUnchanged(
    const std::string& userId, const std::string& originalLink,
    const std::string& resolvedLink) {
    if (userId.empty() || resolvedLink.empty()) return false;
    RobloxAccount* account = findByUserId(userId);
    if (!account || account->privateServerLink != originalLink ||
        account->privateServerLink == resolvedLink) {
        return false;
    }
    account->privateServerLink = resolvedLink;
    return true;
}
