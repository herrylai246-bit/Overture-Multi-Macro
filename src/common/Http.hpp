#pragma once
//
// Thin WinHTTP wrapper. WinHTTP ships with Windows, so the macro needs no
// bundled TLS/HTTP library and no external runtime.
//
#include <string>
#include <vector>
#include <map>

namespace http {

struct Response {
    // 0 means the request never completed (DNS/TLS/socket failure). Any other
    // value is the real HTTP status code.
    int status = 0;
    std::string body;
    // Parsed from the Retry-After response header when present (seconds).
    // Used for Discord 429 handling.
    int retryAfterSeconds = 0;
    std::map<std::string, std::string> headers;

    bool ok() const { return status >= 200 && status < 300; }
    std::string header(const std::string& name) const;
};

struct Header {
    std::string name;
    std::string value;
};

// WinHTTP resolve/connect/send/receive timeouts. Defaults match the historical
// global values. Ownership lookups pass a shorter set and leave other callers
// on the defaults.
struct Timeouts {
    int resolveMs = 10000;
    int connectMs = 10000;
    int sendMs = 15000;
    int receiveMs = 15000;
    bool allowRedirects = true;
    std::size_t maxResponseBytes = 8u * 1024u * 1024u;
};

Response get(const std::string& url, const std::vector<Header>& headers = {});
Response get(const std::string& url, const std::vector<Header>& headers,
             Timeouts timeouts);

Response post(const std::string& url, const std::string& body = {},
              const std::vector<Header>& headers = {});
Response post(const std::string& url, const std::string& body,
              const std::vector<Header>& headers, Timeouts timeouts);

Response postJson(const std::string& url, const std::string& jsonBody,
                  const std::vector<Header>& headers = {},
                  Timeouts timeouts = {});

// Sends one UTF-8 request over a WebSocket and returns the first complete UTF-8
// response. Used for Chrome/Edge DevTools Protocol login-cookie capture.
bool webSocketExchange(const std::string& webSocketUrl,
                       const std::string& request,
                       std::string& response);

// UTF-8 <-> UTF-16 helpers (WinHTTP and the Win32 file APIs are wide-char,
// while the rest of this program keeps everything in UTF-8).
std::wstring toWide(const std::string& utf8);
std::string toUtf8(const std::wstring& wide);

// Percent-encodes a value for use in a query string.
std::string urlEncode(const std::string& value);

} // namespace http
