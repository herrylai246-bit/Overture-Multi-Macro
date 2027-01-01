#include "RobloxServerDetector.hpp"

#include <algorithm>
#include <chrono>
#include "../common/Http.hpp"
#include "../common/Json.hpp"

namespace {

constexpr int kMaxPages = 15;

std::vector<http::Header> authHeaders(const std::string& cookie) {
    return {
        {"Cookie", ".ROBLOSECURITY=" + cookie},
        {"User-Agent", "Mozilla/5.0"},
    };
}

http::Timeouts ownershipTimeouts() {
    http::Timeouts timeouts;
    timeouts.resolveMs = 4000;
    timeouts.connectMs = 4000;
    timeouts.sendMs = 4000;
    timeouts.receiveMs = 4000;
    return timeouts;
}

// Returns the logged-in account's userId, or 0 if the cookie is invalid.
// authFailure is set for HTTP 401/403. retryAfterSeconds is set for HTTP 429.
long long fetchAuthenticatedUserId(const std::string& cookie,
                                   const http::Timeouts& timeouts,
                                   bool& authFailure,
                                   int& retryAfterSeconds,
                                   std::string& detail) {
    authFailure = false;
    retryAfterSeconds = 0;
    http::Response res = http::get(
        "https://users.roblox.com/v1/users/authenticated", authHeaders(cookie),
        timeouts);
    if (res.status == 401 || res.status == 403) {
        authFailure = true;
        detail = "could not resolve authenticated user (HTTP " +
                 std::to_string(res.status) + ")";
        return 0;
    }
    if (res.status == 429) {
        retryAfterSeconds = res.retryAfterSeconds > 0 ? res.retryAfterSeconds : 2;
        detail = "authenticated user lookup limited (HTTP 429)";
        return 0;
    }
    if (!res.ok()) {
        detail = res.status == 0
                     ? "could not resolve authenticated user (no response)"
                     : "could not resolve authenticated user (HTTP " +
                           std::to_string(res.status) + ")";
        return 0;
    }

    json::Value root;
    if (!json::parse(res.body, root)) {
        detail = "authenticated user response was not valid JSON";
        return 0;
    }
    const long long userId = root["id"].as_int(0);
    if (userId <= 0) {
        detail = "could not resolve authenticated user (cookie expired?)";
        authFailure = true;
    }
    return userId;
}

bool entryMatchesJob(const json::Value& entry, const std::string& jobId) {
    if (entry["id"].as_string() == jobId) return true;
    const json::Value& servers = entry["servers"];
    if (!servers.is_array()) return false;
    for (size_t index = 0; index < servers.size(); ++index) {
        if (servers[index]["id"].as_string() == jobId) return true;
    }
    return false;
}

std::string ownerLabel(const json::Value& owner) {
    const std::string name = owner["name"].as_string();
    const std::string display = owner["displayName"].as_string();
    if (!display.empty() && !name.empty() && display != name) {
        return display + " (@" + name + ")";
    }
    if (!name.empty()) return "@" + name;
    return "userId " + std::to_string(owner["id"].as_int(0));
}

void checkPublicDirectory(const RobloxServerDetector::Query& query,
                          const http::Timeouts& timeouts,
                          RobloxServerDetector::Result& result) {
    using namespace std::chrono;
    using Type = RobloxServerDetector::Type;
    const auto directory = query.publicDirectory ? query.publicDirectory :
                           std::make_shared<RobloxServerDetector::PublicDirectory>();
    std::lock_guard<std::mutex> lock(directory->mutex);
    auto& scan = directory->places[query.placeId];
    for (const auto& page : scan.pages) {
        if (std::find(page.begin(), page.end(), query.jobId) != page.end()) {
            result.type = Type::PublicServer;
            return;
        }
    }
    const auto clockMs = [] {
        return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
    };
    const auto now = clockMs();
    if (now < scan.nextReadAtMs) {
        result.detail += scan.detail;
        result.retryAfterSeconds = static_cast<int>((scan.nextReadAtMs - now + 999) / 1000);
        return;
    }
    std::string url = "https://games.roblox.com/v1/games/" +
        http::urlEncode(query.placeId) + "/servers/Public?sortOrder=Asc&excludeFullGames=false&limit=100";
    if (!scan.cursor.empty()) url += "&cursor=" + http::urlEncode(scan.cursor);
    const http::Response res = http::get(url, {}, timeouts);
    json::Value root;
    int delaySeconds = 30;
    if (!res.ok() || !json::parse(res.body, root) || !root["data"].is_array()) {
        if (res.status == 400) scan.cursor.clear(); // an expired cursor cannot advance
        if (res.status == 429) delaySeconds = std::max(delaySeconds, res.retryAfterSeconds);
        scan.detail = " 公開伺服器清單查詢失敗（HTTP " + std::to_string(res.status) + "）。";
    } else {
        std::vector<std::string> ids;
        for (const auto& entry : root["data"].items()) {
            const auto id = entry["id"].as_string();
            if (!id.empty()) ids.push_back(id);
        }
        if (std::find(ids.begin(), ids.end(), query.jobId) != ids.end()) {
            result.type = Type::PublicServer;
        }
        scan.pages.push_back(std::move(ids));
        if (scan.pages.size() > 64) scan.pages.pop_front();
        const auto next = root["nextPageCursor"].as_string();
        scan.cursor = next == scan.cursor ? std::string() : next;
        if (!scan.cursor.empty()) delaySeconds = 5;
        scan.detail = scan.cursor.empty() ? " 公開伺服器清單已到最後一頁。" :
                                           " 公開伺服器清單仍在分頁查詢。";
    }
    scan.nextReadAtMs = clockMs() + static_cast<std::int64_t>(delaySeconds) * 1000;
    result.retryAfterSeconds = delaySeconds;
    result.detail += scan.detail;
}

} // namespace

RobloxServerDetector::Result RobloxServerDetector::classify(
    const std::string& placeId, const std::string& jobId,
    const std::string& cookie) {
    Query query;
    query.placeId = placeId;
    query.jobId = jobId;
    query.cookie = cookie;
    query.maxPages = kMaxPages;
    query.checkPublicServer = true;
    return classify(query);
}

RobloxServerDetector::Result RobloxServerDetector::classify(const Query& query) {
    Result result;
    const http::Timeouts timeouts = ownershipTimeouts();
    if (query.placeId.empty() || query.jobId.empty() || query.cookie.empty()) {
        result.type = Type::CheckFailed;
        result.detail = "missing placeId/jobId/cookie";
        return result;
    }

    long long myUserId = query.cachedUserId;
    if (myUserId <= 0) {
        myUserId = fetchAuthenticatedUserId(query.cookie, timeouts,
                                            result.authFailure,
                                            result.retryAfterSeconds,
                                            result.detail);
        if (myUserId <= 0) {
            result.type = Type::CheckFailed;
            if (result.detail.empty()) {
                result.detail =
                    "could not resolve authenticated user (cookie expired?)";
            }
            return result;
        }
    }
    result.userId = myUserId;
    if (!query.expectedUserId.empty() &&
        std::to_string(myUserId) != query.expectedUserId) {
        result.detail = "saved cookie belongs to a different Roblox account";
        result.authFailure = true;
        return result;
    }

    const int pageLimit = query.maxPages < 1 ? 1
                          : query.maxPages > kMaxPages ? kMaxPages
                                                       : query.maxPages;
    std::string cursor;
    bool ownEntryWithoutJob = false;
    for (int page = 0; page < pageLimit; ++page) {
        if (query.cancelled && query.cancelled()) {
            result.detail = "ownership lookup cancelled";
            return result;
        }
        const std::string url =
            "https://games.roblox.com/v1/games/" + http::urlEncode(query.placeId) +
            "/private-servers?cursor=" + http::urlEncode(cursor) +
            "&sortOrder=Desc&excludeFullGames=false";

        http::Response res = http::get(url, authHeaders(query.cookie), timeouts);
        if (res.status == 401 || res.status == 403) {
            result.type = Type::CheckFailed;
            result.authFailure = true;
            result.userId = 0;
            result.detail = "private-servers query failed (HTTP " +
                            std::to_string(res.status) + ")";
            return result;
        }
        if (res.status == 429) {
            result.type = Type::CheckFailed;
            result.retryAfterSeconds =
                res.retryAfterSeconds > 0 ? res.retryAfterSeconds : 2;
            result.detail = "private-servers query limited (HTTP 429)";
            return result;
        }
        if (!res.ok()) {
            result.type = Type::CheckFailed;
            result.detail = res.status == 0
                                ? "private-servers query failed (no response)"
                                : "private-servers query failed (HTTP " +
                                      std::to_string(res.status) + ")";
            return result;
        }

        json::Value root;
        if (!json::parse(res.body, root) || !root["data"].is_array()) {
            result.type = Type::CheckFailed;
            result.detail = "private-servers response was missing a valid server list";
            return result;
        }

        ++result.privatePagesRead;
        for (const auto& entry : root["data"].items()) {
            const json::Value& owner = entry["owner"];
            const long long ownerId = owner["id"].as_int(0);
            if (ownerId <= 0) continue;
            if (ownerId == myUserId && entry["id"].as_string().empty() && entry["servers"].size() == 0) {
                ownEntryWithoutJob = true;
            }
            if (!entryMatchesJob(entry, query.jobId)) continue;
            result.ownerLabel = ownerLabel(owner);
            result.type = ownerId == myUserId ? Type::MyPrivateServer
                                              : Type::OthersPrivateServer;
            return result;
        }

        cursor = root["nextPageCursor"].as_string();
        if (cursor.empty()) break;
    }

    result.type = Type::Unconfirmed;
    result.detail = ownEntryWithoutJob ? "Roblox 已列出本帳戶的私服，但未提供該私服的實例 ID。" :
                                        "已查閱的私服清單未列出目前的實例 ID。";
    if (query.checkPublicServer) checkPublicDirectory(query, timeouts, result);
    return result;
}
