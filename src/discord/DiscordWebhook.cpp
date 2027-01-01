#include "DiscordWebhook.hpp"
#include "OwnershipDropAlert.hpp"
#include "../detection/eden/EdenAlertPayload.hpp"
#include "../detection/sinister/SinisterHistory.hpp"

#include <windows.h>

#include <algorithm>
#include <thread>
#include <unordered_map>
#include <vector>

#include "../../res/embedded_payloads.hpp"

#include "../app/AppIdentity.hpp"
#include "../detection/BiomeCatalog.hpp"
#include "../common/Http.hpp"
#include "../common/Json.hpp"
#include "../common/Util.hpp"

namespace {

// Resolves a Roblox asset id to a thumbnail URL for the embed. Returns empty on
// failure; the embed is still sent, just without a thumbnail.
std::string resolveAssetThumbnail(const std::string& assetId) {
    if (assetId.empty()) return {};
    const std::string url =
        "https://thumbnails.roblox.com/v1/assets?assetIds=" + http::urlEncode(assetId) +
        "&returnPolicy=PlaceHolder&size=150x150&format=Png";
    http::Response res = http::get(url);
    if (!res.ok()) return {};

    json::Value root;
    if (!json::parse(res.body, root)) return {};
    const json::Value& data = root["data"];
    if (!data.is_array() || data.size() == 0) return {};
    return data[0]["imageUrl"].as_string();
}

std::vector<std::uint8_t> sinisterThumbPng() {
    HRSRC resource = FindResourceW(nullptr, MAKEINTRESOURCEW(IDR_SINISTER_THUMB),
                                   MAKEINTRESOURCEW(10));
    if (!resource) return {};
    const DWORD size = SizeofResource(nullptr, resource);
    HGLOBAL loaded = LoadResource(nullptr, resource);
    const auto* bytes = loaded
                            ? static_cast<const std::uint8_t*>(LockResource(loaded))
                            : nullptr;
    if (!bytes || size < 8) return {};
    return std::vector<std::uint8_t>(bytes, bytes + size);
}

json::Value makeField(const std::string& name, const std::string& value, bool inlineField) {
    json::Value f;
    f.set("name", name);
    f.set("value", value);
    f.set("inline", inlineField);
    return f;
}

} // namespace

bool DiscordWebhook::waitForRetry(int seconds, int maxSeconds) const {
    int capped = seconds;
    if (capped < 1) capped = 1;
    if (capped > maxSeconds) capped = maxSeconds;
    const int slices = capped * 10;
    for (int i = 0; i < slices; ++i) {
        if (abandon_ && abandon_()) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    return !(abandon_ && abandon_());
}

bool DiscordWebhook::post(const std::string& payload, bool sessionSummary) {
    if (url_.empty()) return false;

    const int maxAttempts = sessionSummary ? 2 : 3;
    const int retryCap = sessionSummary ? 2 : 8;
    const http::Timeouts timeouts = sessionSummary ? http::Timeouts{1500, 1500, 2000, 2000}
                                                   : http::Timeouts{};
    for (int attempt = 0; attempt < maxAttempts; ++attempt) {
        if (abandon_ && abandon_()) return false;
        http::Response res = http::postJson(url_, payload, {}, timeouts);
        if (res.ok()) return true;
        if (sessionSummary && attempt + 1 == maxAttempts) break;

        if (res.status == 429) {
            int wait = res.retryAfterSeconds > 0 ? res.retryAfterSeconds : 2;
            if (sessionSummary && wait > retryCap) return false;
            if (!waitForRetry(wait, retryCap)) return false;
            continue;
        }
        // Retry transient server-side failures and connection errors only.
        if (res.status == 0 || (res.status >= 500 && res.status < 600)) {
            if (!waitForRetry(attempt + 1, retryCap)) return false;
            continue;
        }
        util::log("Discord webhook failed with HTTP " + std::to_string(res.status));
        return false;
    }
    util::log("Discord webhook failed after retries");
    return false;
}

bool DiscordWebhook::postMultipart(
    const std::string& payload, const std::vector<std::uint8_t>& screenshot,
    const std::string& filename) {
    if (url_.empty() || screenshot.empty()) return false;

    const std::string boundary =
        "----OvertureMultiMacro" + std::to_string(util::nowMs());
    std::string body;
    body.reserve(payload.size() + screenshot.size() + 512);
    body += "--" + boundary + "\r\n";
    body += "Content-Disposition: form-data; name=\"payload_json\"\r\n";
    body += "Content-Type: application/json\r\n\r\n";
    body += payload;
    body += "\r\n--" + boundary + "\r\n";
    body += "Content-Disposition: form-data; name=\"files[0]\"; filename=\"" +
            filename + "\"\r\n";
    body += "Content-Type: image/png\r\n\r\n";
    body.append(reinterpret_cast<const char*>(screenshot.data()),
                screenshot.size());
    body += "\r\n--" + boundary + "--\r\n";

    constexpr int kMaxAttempts = 3;
    for (int attempt = 0; attempt < kMaxAttempts; ++attempt) {
        if (abandon_ && abandon_()) return false;
        http::Response res = http::post(
            url_, body,
            {{"Content-Type", "multipart/form-data; boundary=" + boundary}});
        if (res.ok()) return true;
        if (res.status == 429) {
            const int wait =
                res.retryAfterSeconds > 0 ? res.retryAfterSeconds : 2;
            if (!waitForRetry(wait)) return false;
            continue;
        }
        if (res.status == 0 || (res.status >= 500 && res.status < 600)) {
            if (!waitForRetry(attempt + 1)) return false;
            continue;
        }
        util::log("Discord multipart webhook failed with HTTP " +
                  std::to_string(res.status));
        return false;
    }
    util::log("Discord multipart webhook failed after retries");
    return false;
}

bool DiscordWebhook::sendTest() {
    json::Value embed;
    embed.set("title", "\xE2\x9C\x85 Webhook Test");
    embed.set("description", AppIdentity::embedDisplayName() +
                               " connected to this webhook successfully!");
    embed.set("color", 0x28a745);
    json::Value footer;
    footer.set("text", AppIdentity::embedDisplayName());
    embed.set("footer", footer);

    json::Value embeds;
    embeds.push_back(embed);
    json::Value payload;
    payload.set("embeds", embeds);
    return post(payload.dump());
}

bool DiscordWebhook::sendStatus(const std::string& message, int colorHex) {
    json::Value embed;
    embed.set("description", message);
    embed.set("color", colorHex);

    json::Value embeds;
    embeds.push_back(embed);
    json::Value payload;
    payload.set("embeds", embeds);
    return post(payload.dump());
}

bool DiscordWebhook::sendOwnershipDrop(const ownership_drop::Alert& alert) {
    return post(ownership_drop::payload(alert));
}

bool DiscordWebhook::sendEdenAlert(
    const std::string& pingUserId, const std::string& source,
    const std::vector<std::uint8_t>& screenshot) {
    const auto body = eden_alert::payload(pingUserId, source, !screenshot.empty());
    return screenshot.empty() ? post(body)
                              : postMultipart(body, screenshot,
                                              "eden.png");
}

bool DiscordWebhook::sendBiomeStarted(const std::string& biome, int colorHex,
                                      const std::string& assetId,
                                      const std::string& serverLink,
                                      int64_t uptimeSeconds,
                                      const std::string& account,
                                      const std::string& pingUserId,
                                      int64_t detectedAtEpochMs) {
    return sendBiomeStarted(biome, colorHex, assetId, serverLink, uptimeSeconds,
                            account, pingUserId,
                            detectedAtEpochMs, {});
}

bool DiscordWebhook::sendBiomeStarted(
    const std::string& biome, int colorHex, const std::string& assetId,
    const std::string& serverLink, int64_t uptimeSeconds,
    const std::string& account,
    const std::string& pingUserId, int64_t detectedAtEpochMs,
    const std::vector<std::uint8_t>& screenshot) {
    const int64_t now = detectedAtEpochMs > 0 ? detectedAtEpochMs / 1000
                                              : util::nowSeconds();

    json::Value embed;
    embed.set("title", "Biome Started - " + biome);
    embed.set("color", colorHex);

    json::Value fields;
    if (!account.empty()) fields.push_back(makeField("Account", account, false));
    if (uptimeSeconds > 0) {
        fields.push_back(makeField("Uptime", util::formatUptime(uptimeSeconds), true));
    }
    fields.push_back(makeField("Started", "<t:" + std::to_string(now) + ":R>", true));
    if (!serverLink.empty()) {
        fields.push_back(makeField("Server", "[Join Server](" + serverLink + ")", false));
    }
    embed.set("fields", fields);

    const std::string thumb = resolveAssetThumbnail(assetId);
    if (!thumb.empty()) {
        json::Value t;
        t.set("url", thumb);
        embed.set("thumbnail", t);
    }
    if (!screenshot.empty()) {
        json::Value image;
        image.set("url", "attachment://rare-biome.png");
        embed.set("image", image);
    }

    json::Value footer;
    footer.set("text", AppIdentity::embedDisplayName());
    embed.set("footer", footer);
    embed.set("timestamp", util::isoTimestamp(now));

    json::Value embeds;
    embeds.push_back(embed);
    json::Value payload;
    payload.set("embeds", embeds);

    // Mentions are opt-in and explicitly scoped, so a webhook can't be used to
    // mass-ping unintentionally.
    json::Value allowed;
    json::Array parse;
    if (BiomeCatalog::forName(biome).pingEveryone) {
        payload.set("content", "@everyone");
        parse.emplace_back("everyone");
    } else if (!pingUserId.empty()) {
        payload.set("content", "<@" + pingUserId + ">");
        json::Value users;
        users.push_back(json::Value(pingUserId));
        allowed.set("users", users);
    }
    allowed.set("parse", std::move(parse));
    payload.set("allowed_mentions", std::move(allowed));

    return screenshot.empty() ? post(payload.dump())
                              : postMultipart(payload.dump(), screenshot,
                                              "rare-biome.png");
}

bool DiscordWebhook::sendBiomeEnded(const std::string& biome, int colorHex,
                                    int64_t uptimeSeconds,
                                    const std::string& account,
                                    int64_t detectedAtEpochMs) {
    const int64_t now = detectedAtEpochMs > 0 ? detectedAtEpochMs / 1000
                                              : util::nowSeconds();

    json::Value embed;
    embed.set("title", "Biome Ended - " + biome);
    embed.set("color", colorHex);

    json::Value fields;
    if (!account.empty()) fields.push_back(makeField("Account", account, false));
    if (uptimeSeconds > 0) {
        fields.push_back(makeField("Uptime", util::formatUptime(uptimeSeconds), true));
    }
    embed.set("fields", fields);

    json::Value footer;
    footer.set("text", AppIdentity::embedDisplayName());
    embed.set("footer", footer);
    embed.set("timestamp", util::isoTimestamp(now));

    json::Value embeds;
    embeds.push_back(embed);
    json::Value payload;
    payload.set("embeds", embeds);
    return post(payload.dump());
}

bool DiscordWebhook::sendSinisterInferred(
    SinisterNpc npc, const std::string& account, const std::string& serverLink,
    int64_t biomeStartedAtEpochMs, const std::string& pingRoleId,
    const std::string& pingUserId) {
    const int64_t started = biomeStartedAtEpochMs > 0
                                ? biomeStartedAtEpochMs / 1000
                                : util::nowSeconds();
    const std::string npcName = sinisterNpcName(npc);
    const std::string biome = sinisterNpcBiome(npc);

    json::Value embed;
    embed.set("title", "NPC Detected - " + npcName);
    embed.set("description",
              biome + " is still active after 3 minutes and the Roblox "
              "session is still live. " + npcName + " is inferred to be present.");
    embed.set("color", npc == SinisterNpc::P ? 0xFF8C00 : 0x6C757D);

    json::Value fields;
    if (!account.empty()) fields.push_back(makeField("Account", account, false));
    fields.push_back(
        makeField("Started", "<t:" + std::to_string(started) + ":R>", true));
    if (!serverLink.empty()) {
        fields.push_back(
            makeField("Server", "[Join Server](" + serverLink + ")", false));
    }
    embed.set("fields", fields);
    const std::vector<std::uint8_t> thumbPng =
        npc == SinisterNpc::S ? sinisterThumbPng() : std::vector<std::uint8_t>{};
    if (!thumbPng.empty()) {
        json::Value thumb;
        thumb.set("url", "attachment://sinister-thumb.png");
        embed.set("thumbnail", thumb);
    }

    json::Value footer;
    footer.set("text", AppIdentity::embedDisplayName());
    embed.set("footer", footer);
    embed.set("timestamp", util::isoTimestamp(started));

    json::Value embeds;
    embeds.push_back(embed);
    json::Value payload;
    payload.set("embeds", embeds);
    const SinisterPing ping = sinisterPing(pingRoleId, pingUserId);
    if (!ping.content.empty()) {
        payload.set("content", ping.content);
        json::Value allowed;
        json::Value parse(json::Array{});
        allowed.set("parse", std::move(parse));
        if (!ping.userIds.empty()) {
            json::Value users(json::Array{});
            for (const std::string& id : ping.userIds) {
                users.push_back(json::Value(id));
            }
            allowed.set("users", std::move(users));
        }
        if (!ping.roleIds.empty()) {
            json::Value roles(json::Array{});
            for (const std::string& id : ping.roleIds) {
                roles.push_back(json::Value(id));
            }
            allowed.set("roles", std::move(roles));
        }
        payload.set("allowed_mentions", std::move(allowed));
    }
    if (!thumbPng.empty()) {
        return postMultipart(payload.dump(), thumbPng, "sinister-thumb.png");
    }
    return post(payload.dump());
}

bool DiscordWebhook::sendSinisterCleared(SinisterNpc npc, const std::string& account,
                                        const std::string& serverLink,
                                        bool sessionLost) {
    const std::string npcName = sinisterNpcName(npc);
    const std::string biome = sinisterNpcBiome(npc);
    json::Value embed;
    embed.set("title", npcName + " cleared");
    embed.set("description",
              sessionLost
                  ? "Observation ended after Roblox left, disconnected, or its log stopped."
                  : biome + " ended, so the " + npcName + " hold is over.");
    embed.set("color", 0x6c757d);

    json::Value fields;
    if (!account.empty()) fields.push_back(makeField("Account", account, true));
    if (!serverLink.empty()) {
        fields.push_back(
            makeField("Server", "[Join Server](" + serverLink + ")", false));
    }
    embed.set("fields", fields);

    json::Value footer;
    footer.set("text", AppIdentity::embedDisplayName());
    embed.set("footer", footer);
    embed.set("timestamp", util::isoTimestamp(util::nowSeconds()));

    json::Value embeds;
    embeds.push_back(embed);
    json::Value payload;
    payload.set("embeds", embeds);
    return post(payload.dump());
}

bool DiscordWebhook::sendSessionSummary(int64_t totalUptimeSeconds,
                                        const std::map<std::string, int>& biomeCounts) {
    std::string biomeText;
    if (biomeCounts.empty()) {
        biomeText = "_None detected_";
    } else {
        // Highest count first, matching the Android summary ordering.
        std::vector<std::pair<std::string, int>> sorted(biomeCounts.begin(), biomeCounts.end());
        std::sort(sorted.begin(), sorted.end(),
                  [](const auto& a, const auto& b) { return a.second > b.second; });
        for (const auto& kv : sorted) {
            if (!biomeText.empty()) biomeText += "\n";
            biomeText += "**" + kv.first + "** x " + std::to_string(kv.second);
        }
    }
    if (biomeText.size() > 1000) biomeText.resize(1000);

    json::Value embed;
    embed.set("title", "\xF0\x9F\x93\x8A Session Summary");
    embed.set("color", 0x6c757d);

    json::Value fields;
    fields.push_back(makeField("Total Uptime", util::formatUptime(totalUptimeSeconds), false));
    fields.push_back(makeField("Biomes", biomeText, false));
    embed.set("fields", fields);

    json::Value footer;
    footer.set("text", AppIdentity::embedDisplayName());
    embed.set("footer", footer);
    embed.set("timestamp", util::isoTimestamp(util::nowSeconds()));

    json::Value embeds;
    embeds.push_back(embed);
    json::Value payload;
    payload.set("embeds", embeds);
    return post(payload.dump(), true);
}

std::string DiscordWebhook::resolveAccountLabel(const std::string& userId) {
    if (userId.empty()) return {};

    static std::unordered_map<std::string, std::string> cache;
    auto it = cache.find(userId);
    if (it != cache.end()) return it->second;

    http::Response res =
        http::get("https://users.roblox.com/v1/users/" + http::urlEncode(userId));
    if (!res.ok()) return {};

    json::Value root;
    if (!json::parse(res.body, root)) return {};

    const std::string name = root["name"].as_string();
    if (name.empty()) return {};
    const std::string display = root["displayName"].as_string();

    std::string label = (!display.empty() && display != name)
                            ? display + " (@" + name + ")"
                            : "@" + name;
    cache[userId] = label;
    return label;
}
