#pragma once
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "../detection/sinister/SinisterNpc.hpp"
namespace ownership_drop { struct Alert; }

// Discord webhook client, mirroring the Android macro's DiscordWebhookClient so
// both clients produce identical-looking embeds in the same channel.
class DiscordWebhook {
public:
    explicit DiscordWebhook(std::string webhookUrl) : url_(std::move(webhookUrl)) {}

    void setUrl(std::string url) { url_ = std::move(url); }
    bool hasUrl() const { return !url_.empty(); }

    // Polled during 429 / 5xx backoff. When it returns true, post() stops
    // sleeping and returns so a session stop is not stuck on Retry-After.
    void setAbandonCheck(std::function<bool()> abandon) {
        abandon_ = std::move(abandon);
    }

    bool sendTest();

    // Plain status line (start/stop/warnings).
    bool sendStatus(const std::string& message, int colorHex);
    bool sendOwnershipDrop(const ownership_drop::Alert& alert);
    bool sendEdenAlert(const std::string& pingUserId,
                       const std::string& source = {},
                       const std::vector<std::uint8_t>& screenshot = {});

    bool sendBiomeStarted(const std::string& biome, int colorHex,
                          const std::string& assetId, const std::string& serverLink,
                          int64_t uptimeSeconds, const std::string& account,
                          const std::string& pingUserId,
                          int64_t detectedAtEpochMs);
    bool sendBiomeStarted(const std::string& biome, int colorHex,
                          const std::string& assetId,
                          const std::string& serverLink,
                          int64_t uptimeSeconds, const std::string& account,
                          const std::string& pingUserId,
                          int64_t detectedAtEpochMs,
                          const std::vector<std::uint8_t>& screenshot);

    bool sendBiomeEnded(const std::string& biome, int colorHex,
                        int64_t uptimeSeconds, const std::string& account,
                        int64_t detectedAtEpochMs);

    // The NPC's biome lasted at least three minutes in a live session.
    // roleId and userId are Discord snowflakes. Both empty sends no mention.
    // The compass thumbnail is the embedded res/sinister-thumb.png asset.
    bool sendSinisterInferred(SinisterNpc npc, const std::string& account,
                             const std::string& serverLink,
                             int64_t biomeStartedAtEpochMs,
                             const std::string& pingRoleId,
                             const std::string& pingUserId);
    // The biome ended, or the session died after an inference.
    // sessionLost means the client left, crashed, disconnected, or the log
    // stalled.
    bool sendSinisterCleared(SinisterNpc npc, const std::string& account,
                            const std::string& serverLink,
                            bool sessionLost);

    bool sendSessionSummary(int64_t totalUptimeSeconds,
                            const std::map<std::string, int>& biomeCounts);

    // Resolves a Roblox userId to "DisplayName (@username)" for the Account
    // field. Cached, since it is called on every biome change.
    static std::string resolveAccountLabel(const std::string& userId);

private:
    // POSTs with retry on 429/5xx, honouring Retry-After.
    bool post(const std::string& payload, bool sessionSummary = false);
    bool postMultipart(const std::string& payload,
                       const std::vector<std::uint8_t>& screenshot,
                       const std::string& filename);

    bool waitForRetry(int seconds, int maxSeconds = 8) const;

    std::string url_;
    std::function<bool()> abandon_;
};
