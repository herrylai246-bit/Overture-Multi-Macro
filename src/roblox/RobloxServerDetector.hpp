#pragma once
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "../common/Http.hpp"

// Decides whether the Roblox server the player is currently in belongs to the
// logged-in account.
//
// Ported from the Android macro's RobloxServerDetector, which itself came from
// the PC "sols_rng_server_detector.py". Ownership is determined authoritatively
// through Roblox's private-servers API rather than by trusting `referral_page`:
// that field proved unreliable on Android (a private server joined via a share
// link reports "DeepLink"), so it is not used as the deciding signal here
// either.
class RobloxServerDetector {
public:
    enum class Type {
        // Confirmed: this is the logged-in account's own private server.
        MyPrivateServer,
        // A private server owned by somebody else.
        OthersPrivateServer,
        // Confirmed: the exact instance appears in the public server list.
        PublicServer,
        // No positive match. A missing list entry is not evidence of a wrong
        // server and must not cause the client to be closed.
        Unconfirmed,
        // The check could not be completed (expired cookie, network failure).
        // Callers should keep running rather than stopping on a transient error.
        CheckFailed,
    };

    struct Result {
        Type type = Type::CheckFailed;
        std::string ownerLabel;
        std::string detail;
        long long userId = 0;
        int retryAfterSeconds = 0;
        bool authFailure = false;
        int privatePagesRead = 0;
    };

    // Shared only for the duration of one detection run. A page fetched for
    // one account can identify a peer without repeating the public request.
    struct PublicDirectory {
        struct Scan {
            std::string cursor;
            std::deque<std::vector<std::string>> pages;
            std::int64_t nextReadAtMs = 0;
            std::string detail;
        };
        std::mutex mutex;
        std::map<std::string, Scan> places;
    };

    struct Query {
        std::string placeId;
        std::string jobId;
        std::string cookie;
        std::string expectedUserId;
        long long cachedUserId = 0;
        int maxPages = 15;
        bool checkPublicServer = false;
        std::shared_ptr<PublicDirectory> publicDirectory;
        std::function<bool()> cancelled;
    };

    static Result classify(const Query& query);
    static Result classify(const std::string& placeId, const std::string& jobId,
                           const std::string& cookie);
};
