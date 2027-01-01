#pragma once

#include "../../app/AppIdentity.hpp"
#include "../../common/Json.hpp"
#include "../../common/Util.hpp"

namespace eden_alert {

inline std::string payload(const std::string& pingUserId,
                           const std::string& source, bool screenshot) {
    json::Value embed;
    embed.set("title", "Eden Detected");
    embed.set("description", source.empty()
        ? "The Eden cutscene was confirmed."
        : "The Eden cutscene was confirmed from " + source + ".");
    embed.set("color", 0x9b59b6);
    if (screenshot) {
        json::Value image;
        image.set("url", "attachment://eden.png");
        embed.set("image", image);
    }
    json::Value footer;
    footer.set("text", AppIdentity::embedDisplayName());
    embed.set("footer", footer);
    embed.set("timestamp", util::isoTimestamp(util::nowSeconds()));
    json::Value embeds;
    embeds.push_back(embed);
    json::Value result;
    result.set("embeds", embeds);
    if (!pingUserId.empty()) {
        result.set("content", "<@" + pingUserId + ">");
        json::Value users;
        users.push_back(json::Value(pingUserId));
        json::Value allowed;
        allowed.set("users", users);
        result.set("allowed_mentions", allowed);
    }
    return result.dump();
}

} // namespace eden_alert
