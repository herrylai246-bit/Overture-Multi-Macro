#pragma once

#include "../app/AppIdentity.hpp"
#include "../common/Json.hpp"
#include "../common/Util.hpp"
#include "../detection/OwnershipBiomeQueue.hpp"

namespace ownership_drop {

enum class Server { unconfirmed, publicServer, otherPrivate };

struct Alert {
    OwnershipBiomeQueue::Removed events;
    Server server = Server::unconfirmed;
    size_t evicted = 0;
    std::string account, userId, placeId, jobId;
    std::string lookup;
    int remaining = 0;
    int64_t reportedAtMs = 0;
    int64_t nextAttemptMs = 0;
};

// Bound by bytes as well as Discord's character limit, keeping UTF-8 intact.
inline std::string shortened(std::string value, size_t limit) {
    if (value.size() <= limit) return value;
    size_t end = limit - 3;
    while (end && (static_cast<unsigned char>(value[end]) & 0xc0) == 0x80) --end;
    return value.substr(0, end) + "…";
}

inline std::string payload(const Alert& alert) {
    json::Value embed, fields;
    const auto count = alert.events.size();
    embed.set("title", "⚠ 略過 " + std::to_string(count) + " 則天氣通知");
    embed.set("color", 0xe0a800);
    auto field = [&](const char* name, std::string value) {
        json::Value f;
        f.set("name", name);
        f.set("value", shortened(std::move(value), 1000));
        fields.push_back(std::move(f));
    };
    std::string reason;
    if (alert.server == Server::publicServer) reason = "已確認目前是公開伺服器。";
    else if (alert.server == Server::otherPrivate) reason = "已確認目前是其他帳戶的私人伺服器。";
    else {
        if (count > alert.evicted)
            reason = "等候私服驗證滿 " + std::to_string(OwnershipBiomeQueue::kMaxAgeMs / 1000) +
                     " 秒：" + std::to_string(count - alert.evicted) + " 筆";
        if (alert.evicted) {
            if (!reason.empty()) reason += "\n";
            reason += "等候佇列已滿（上限 " + std::to_string(OwnershipBiomeQueue::kMaxEvents) +
                      " 筆），移除最早的 " + std::to_string(alert.evicted) + " 筆";
        }
    }
    field("略過原因", reason);
    field("帳戶", alert.account + (alert.userId.empty() ? "（未取得帳戶 ID）" : " · `" + alert.userId + "`"));
    std::string timeline;
    constexpr size_t preview = 5;
    for (size_t i = 0; i < count && i < preview; ++i) {
        const auto& held = alert.events[i];
        if (i) timeline += "\n";
        const auto& name = held.event.biome;
        // New in-game names may be Unicode; URLs and formatting are not names.
        const bool printable = !name.empty() && name.find_first_of("\r\n\t/:@<>`|=") == name.npos;
        timeline += printable ? shortened(name, 64) : "未知天氣";
        if (alert.evicted && count > alert.evicted)
            timeline += i < alert.evicted ? "（佇列已滿）" : "（逾時）";
        const auto at = held.event.detectedAtEpochMs;
        if (at > 0) {
            timeline += " · <t:" + std::to_string(at / 1000) + ":T>";
            if (alert.reportedAtMs >= at)
                timeline += " · " + std::to_string((alert.reportedAtMs - at) / 1000) + " 秒後略過";
        }
        if (held.jobId.empty()) timeline += " · 當時未取得 JobId";
        else if (held.jobId != alert.jobId) timeline += " · JobId `" + shortened(held.jobId, 50) + "`";
    }
    if (count > preview) timeline += "\n另有 " + std::to_string(count - preview) + " 筆";
    field("天氣與偵測時間", timeline);
    field("目前連線", "PlaceId `" + (alert.placeId.empty() ? "未知" : alert.placeId) +
                      "` · JobId `" + (alert.jobId.empty() ? "未知" : alert.jobId) + "`");
    field("私服驗證", alert.lookup);
    std::string next = "佇列剩餘 " + std::to_string(alert.remaining) + " 筆";
    if (alert.nextAttemptMs > alert.reportedAtMs)
        next += " · 預計重試 <t:" + std::to_string(alert.nextAttemptMs / 1000) + ":T>";
    field("佇列狀態", next);
    embed.set("fields", std::move(fields));
    json::Value footer;
    footer.set("text", AppIdentity::embedDisplayName());
    embed.set("footer", std::move(footer));
    embed.set("timestamp", util::isoTimestamp(alert.reportedAtMs / 1000));
    json::Value embeds, body, mentions;
    embeds.push_back(std::move(embed));
    body.set("embeds", std::move(embeds));
    mentions.set("parse", json::Value(json::Array{}));
    body.set("allowed_mentions", std::move(mentions));
    return body.dump();
}
} // namespace ownership_drop
