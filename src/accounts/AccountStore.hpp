#pragma once

#include <string>
#include <vector>

#include "../common/Json.hpp"

struct RobloxAccount {
    std::string userId;
    std::string username;
    std::string displayName;
    std::string privateServerLink;
    std::string protectedCookie;
    std::string protectedWebhookUrl;
    bool enabled = true;

    std::string label() const;
    std::string cookie() const;
    void setCookie(const std::string& value);
    std::string webhookUrl() const;
    void setWebhookUrl(const std::string& value);
};

class AccountStore {
public:
    bool load();
    bool save() const;
    json::Value exportJson(bool includeSecrets) const;
    bool importJson(const json::Value& root, bool includeSecrets);

    const std::vector<RobloxAccount>& accounts() const { return accounts_; }
    std::vector<RobloxAccount>& accounts() { return accounts_; }

    RobloxAccount* findByUserId(const std::string& userId);
    const RobloxAccount* findByUserId(const std::string& userId) const;

    void addOrUpdate(RobloxAccount account);
    bool removeByUserId(const std::string& userId);

    // A launch may resolve a share link after the user has edited or imported
    // newer settings. Apply that result only while its original link is current.
    // Returns true for an in-memory change; the caller owns persistence/UI.
    bool applyResolvedPrivateServerLinkIfUnchanged(
        const std::string& userId, const std::string& originalLink,
        const std::string& resolvedLink);

    static std::string path();

private:
    std::vector<RobloxAccount> accounts_;
};
