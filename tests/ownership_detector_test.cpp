#include "../src/roblox/RobloxServerDetector.hpp"

#include <cstdio>
#include <deque>

namespace {
using Type = RobloxServerDetector::Type;

struct ExpectedRequest {
    const char* path;
    bool authenticated;
    int status;
    const char* body;
};

std::deque<ExpectedRequest> requests;
int failures = 0;

void check(bool condition, const char* description) {
    if (condition) return;
    std::fprintf(stderr, "FAIL: %s\n", description);
    ++failures;
}

RobloxServerDetector::Result verify(RobloxServerDetector::Query query,
            std::initializer_list<ExpectedRequest> steps, Type expected,
            const char* description) {
    requests.assign(steps);
    const auto result = RobloxServerDetector::classify(query);
    check(result.type == expected, description);
    check(requests.empty(), "consumed all expected HTTP requests");
    return result;
}
} // namespace

http::Response http::get(const std::string& url,
                        const std::vector<Header>& headers, Timeouts) {
    check(!requests.empty(), "lookup made an unexpected HTTP request");
    if (requests.empty()) return {};
    const auto expected = requests.front();
    requests.pop_front();
    check(url.find(expected.path) != std::string::npos, "correct lookup path");
    bool authenticated = false;
    for (const auto& header : headers) {
        if (header.name == "Cookie") authenticated = true;
    }
    check(authenticated == expected.authenticated, "correct cookie scope");
    http::Response result;
    result.status = expected.status;
    result.body = expected.body;
    return result;
}

std::string http::urlEncode(const std::string& value) { return value; }

int main() {
    RobloxServerDetector::Query query;
    query.placeId = "1";
    query.jobId = "current-job";
    query.expectedUserId = "123";
    query.cachedUserId = 123;
    query.cookie = "test-only";
    query.maxPages = 2;
    const ExpectedRequest emptyPrivate{
        "/private-servers?cursor=", true, 200, R"({"data":[]})"};
    const ExpectedRequest otherPublic{
        "/servers/Public?", false, 200, R"({"data":[{"id":"different-job"}]})"};
    verify(query, {emptyPrivate}, Type::Unconfirmed,
           "a quick private list miss cannot prove wrong ownership");

    query.checkPublicServer = true;
    verify(query, {emptyPrivate, otherPublic}, Type::Unconfirmed,
           "missing from both lists cannot prove wrong ownership");
    verify(query,
           {{"/private-servers?cursor=", true, 200,
             R"({"data":[],"nextPageCursor":"later"})"},
            {"/private-servers?cursor=later", true, 200,
             R"({"data":[],"nextPageCursor":"unscanned"})"},
            {"/servers/Public?", false, 429, "{}"}},
           Type::Unconfirmed, "bounded pagination and rate limiting stay safe");
    verify(query,
           {{"/private-servers?cursor=", true, 200,
             R"({"data":[{"servers":[{"id":"current-job"}],"owner":{}}]})"},
            otherPublic},
           Type::Unconfirmed, "a matched job with no owner ID is inconclusive");
    verify(query,
           {{"/private-servers?cursor=", true, 200,
             R"({"data":[{"servers":[{"id":"current-job"}],"owner":{"id":123}}]})"}},
           Type::MyPrivateServer, "exact private job belongs to the account");
    verify(query,
           {{"/private-servers?cursor=", true, 200,
             R"({"data":[{"id":"current-job","owner":{"id":321}}]})"}},
           Type::OthersPrivateServer, "exact private job has a different owner");
    verify(query,
           {emptyPrivate, {"/servers/Public?", false, 200,
                           R"({"data":[{"id":"current-job"}]})"}},
           Type::PublicServer, "only an exact match proves the job is public");

    // The private endpoint can list the actual owner but omit the running
    // instance. A public-list match on a later page is still authoritative.
    const ExpectedRequest blankOwn{
        "/private-servers?cursor=", true, 200,
        R"({"data":[{"vipServerId":12345,"id":null,"owner":{"id":123}}]})"};
    const auto first = verify(query,
        {{"/private-servers?cursor=", true, 200, R"({"data":[],"nextPageCursor":"next"})"},
         {"/private-servers?cursor=next", true, 200,
          R"({"data":[{"servers":[{"id":"current-job"}],"owner":{"id":123}}]})"}},
        Type::MyPrivateServer, "the first full lookup sees a private job on the second page");
    check(first.privatePagesRead == 2, "diagnostics count successfully read private pages");
    query.publicDirectory = std::make_shared<RobloxServerDetector::PublicDirectory>();
    verify(query, {blankOwn, {"/servers/Public?", false, 200,
          R"({"data":[{"id":"unrelated"}],"nextPageCursor":"second-page"})"}},
          Type::Unconfirmed, "an owned VIP listing without an instance never verifies a new job");
    auto& scan = query.publicDirectory->places.at(query.placeId);
    verify(query, {blankOwn}, Type::Unconfirmed, "parallel accounts share page cooldown");
    scan.nextReadAtMs = 0;
    verify(query, {blankOwn, {"cursor=second-page", false, 429, "{}"}},
          Type::Unconfirmed, "rate limiting does not advance or reset the public scan");
    verify(query, {blankOwn}, Type::Unconfirmed, "respect public rate limit while rechecking private list");
    scan.nextReadAtMs = 0;
    verify(query, {blankOwn, {"cursor=second-page", false, 200,
          R"({"data":[{"id":"current-job"},{"id":"peer-job"}]})"}},
          Type::PublicServer, "second page identifies a public teleport destination");
    query.jobId = "peer-job";
    verify(query, {blankOwn}, Type::PublicServer, "another window reuses the positive public result");
    query.jobId = "vip-now-online";
    verify(query, {{"/private-servers?cursor=", true, 200,
          R"({"data":[{"id":"vip-now-online","owner":{"id":123}}]})"}},
          Type::MyPrivateServer, "a newly published owned job verifies immediately during public cooldown");
    verify(query, {{"/private-servers?cursor=", true, 200, R"({"errors":[]})"}},
          Type::CheckFailed, "a malformed private list cannot count as a successful lookup");
    query.cachedUserId = 0;
    verify(query,
           {{"/v1/users/authenticated", true, 200, R"({"id":321})"}},
           Type::CheckFailed, "a different account's cookie cannot verify the job");
    std::printf("Ownership detector tests: %d failures\n", failures);
    return failures == 0 ? 0 : 1;
}
