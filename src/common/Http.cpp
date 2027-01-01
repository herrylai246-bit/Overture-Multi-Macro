#include "Http.hpp"

#include <windows.h>
#include <winhttp.h>

#include <cstdlib>
#include <algorithm>
#include <memory>

namespace http {
namespace {

constexpr const wchar_t* kUserAgent = L"OvertureMultiMacro/1.0";

// RAII wrapper so early returns can't leak WinHTTP handles.
struct Handle {
    HINTERNET h = nullptr;
    Handle() = default;
    explicit Handle(HINTERNET handle) : h(handle) {}
    ~Handle() { if (h) WinHttpCloseHandle(h); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    explicit operator bool() const { return h != nullptr; }
};

struct ParsedUrl {
    std::wstring host;
    std::wstring path;
    INTERNET_PORT port = 0;
    bool https = false;
    bool valid = false;
};

ParsedUrl parseUrl(const std::string& url) {
    ParsedUrl out;
    std::wstring wurl = toWide(url);

    URL_COMPONENTS comp{};
    comp.dwStructSize = sizeof(comp);
    comp.dwHostNameLength = static_cast<DWORD>(-1);
    comp.dwUrlPathLength = static_cast<DWORD>(-1);
    comp.dwExtraInfoLength = static_cast<DWORD>(-1);
    comp.dwSchemeLength = static_cast<DWORD>(-1);

    if (!WinHttpCrackUrl(wurl.c_str(), 0, 0, &comp)) return out;

    out.host.assign(comp.lpszHostName, comp.dwHostNameLength);
    std::wstring path(comp.lpszUrlPath, comp.dwUrlPathLength);
    std::wstring extra(comp.lpszExtraInfo, comp.dwExtraInfoLength);
    out.path = path + extra;
    if (out.path.empty()) out.path = L"/";
    out.port = comp.nPort;
    out.https = (comp.nScheme == INTERNET_SCHEME_HTTPS);
    out.valid = true;
    return out;
}

std::wstring buildHeaderBlock(const std::vector<Header>& headers) {
    std::wstring out;
    for (const auto& h : headers) {
        out += toWide(h.name);
        out += L": ";
        out += toWide(h.value);
        out += L"\r\n";
    }
    return out;
}

int readRetryAfter(HINTERNET request) {
    wchar_t buf[64] = {};
    DWORD size = sizeof(buf);
    if (WinHttpQueryHeaders(request, WINHTTP_QUERY_RETRY_AFTER,
                            WINHTTP_HEADER_NAME_BY_INDEX, buf, &size,
                            WINHTTP_NO_HEADER_INDEX)) {
        return _wtoi(buf);
    }
    return 0;
}

std::string queryCustomHeader(HINTERNET request, const wchar_t* name) {
    DWORD size = 0;
    WinHttpQueryHeaders(request, WINHTTP_QUERY_CUSTOM, name, nullptr, &size,
                        WINHTTP_NO_HEADER_INDEX);
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || size == 0) return {};
    std::wstring value(size / sizeof(wchar_t), L'\0');
    if (!WinHttpQueryHeaders(request, WINHTTP_QUERY_CUSTOM, name, value.data(),
                             &size, WINHTTP_NO_HEADER_INDEX)) {
        return {};
    }
    while (!value.empty() && value.back() == L'\0') value.pop_back();
    return toUtf8(value);
}

Response request(const std::wstring& method, const std::string& url,
                 const std::string& body, const std::vector<Header>& headers,
                 const Timeouts& timeouts = {}) {
    Response res;

    ParsedUrl u = parseUrl(url);
    if (!u.valid || body.size() > MAXDWORD) return res;

    Handle session(WinHttpOpen(kUserAgent, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                               WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session) return res;

    // Keep timeouts tight; every caller runs on a polling loop and a hung
    // request would otherwise stall detection.
    WinHttpSetTimeouts(session.h, timeouts.resolveMs, timeouts.connectMs,
                       timeouts.sendMs, timeouts.receiveMs);

    Handle connect(WinHttpConnect(session.h, u.host.c_str(), u.port, 0));
    if (!connect) return res;

    DWORD flags = u.https ? WINHTTP_FLAG_SECURE : 0;
    Handle req(WinHttpOpenRequest(connect.h, method.c_str(), u.path.c_str(),
                                  nullptr, WINHTTP_NO_REFERER,
                                  WINHTTP_DEFAULT_ACCEPT_TYPES, flags));
    if (!req) return res;

    const bool authenticated = std::any_of(headers.begin(), headers.end(), [](const Header& h) {
        return !_stricmp(h.name.c_str(),"cookie") || !_stricmp(h.name.c_str(),"authorization");
    });
    if (!timeouts.allowRedirects || authenticated) {
        DWORD policy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
        if (!WinHttpSetOption(req.h, WINHTTP_OPTION_REDIRECT_POLICY, &policy, sizeof(policy)))
            return res;
    }
    std::wstring headerBlock = buildHeaderBlock(headers);
    const wchar_t* hdrs = headerBlock.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS
                                              : headerBlock.c_str();
    DWORD hdrLen = headerBlock.empty() ? 0 : static_cast<DWORD>(-1);

    BOOL sent = WinHttpSendRequest(
        req.h, hdrs, hdrLen,
        body.empty() ? WINHTTP_NO_REQUEST_DATA : const_cast<char*>(body.data()),
        static_cast<DWORD>(body.size()), static_cast<DWORD>(body.size()), 0);
    if (!sent) return res;

    if (!WinHttpReceiveResponse(req.h, nullptr)) return res;

    DWORD statusCode = 0;
    DWORD statusSize = sizeof(statusCode);
    if (WinHttpQueryHeaders(req.h,
                            WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &statusCode,
                            &statusSize, WINHTTP_NO_HEADER_INDEX)) {
        res.status = static_cast<int>(statusCode);
    }
    res.retryAfterSeconds = readRetryAfter(req.h);
    for (const auto& [key, wideName] :
         std::vector<std::pair<std::string, const wchar_t*>>{
             {"x-csrf-token", L"x-csrf-token"},
             {"rbx-authentication-ticket", L"rbx-authentication-ticket"}}) {
        std::string value = queryCustomHeader(req.h, wideName);
        if (!value.empty()) res.headers[key] = std::move(value);
    }

    // A failed read must not turn a partial body or a header into a
    // successful reply. Do not allocate a server-provided chunk size.
    char chunk[16384];
    for (;;) {
        DWORD read = 0;
        if (!WinHttpReadData(req.h, chunk, sizeof(chunk), &read)) return {};
        if (!read) break;
        if (read > timeouts.maxResponseBytes - res.body.size()) return {};
        res.body.append(chunk,read);
    }

    return res;
}

} // namespace

std::string Response::header(const std::string& name) const {
    std::string lower = name;
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char c) {
                       return static_cast<char>(std::tolower(c));
                   });
    auto it = headers.find(lower);
    return it == headers.end() ? std::string() : it->second;
}

std::wstring toWide(const std::string& utf8) {
    if (utf8.empty()) return std::wstring();
    int len = MultiByteToWideChar(CP_UTF8, 0, utf8.data(),
                                 static_cast<int>(utf8.size()), nullptr, 0);
    std::wstring out(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()),
                        out.data(), len);
    return out;
}

std::string toUtf8(const std::wstring& wide) {
    if (wide.empty()) return std::string();
    int len = WideCharToMultiByte(CP_UTF8, 0, wide.data(),
                                  static_cast<int>(wide.size()), nullptr, 0,
                                  nullptr, nullptr);
    std::string out(static_cast<size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
                        out.data(), len, nullptr, nullptr);
    return out;
}

std::string urlEncode(const std::string& value) {
    static const char* kHex = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : value) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
            out += static_cast<char>(c);
        } else {
            out += '%';
            out += kHex[c >> 4];
            out += kHex[c & 0x0F];
        }
    }
    return out;
}

Response get(const std::string& url, const std::vector<Header>& headers) {
    return request(L"GET", url, std::string(), headers);
}

Response get(const std::string& url, const std::vector<Header>& headers,
             Timeouts timeouts) {
    return request(L"GET", url, std::string(), headers, timeouts);
}

Response post(const std::string& url, const std::string& body,
              const std::vector<Header>& headers) {
    return request(L"POST", url, body, headers);
}

Response post(const std::string& url, const std::string& body,
              const std::vector<Header>& headers, Timeouts timeouts) {
    return request(L"POST", url, body, headers, timeouts);
}

Response postJson(const std::string& url, const std::string& jsonBody,
                  const std::vector<Header>& headers, Timeouts timeouts) {
    std::vector<Header> all = headers;
    all.push_back({"Content-Type", "application/json; charset=utf-8"});
    return request(L"POST", url, jsonBody, all, timeouts);
}

bool webSocketExchange(const std::string& webSocketUrl,
                       const std::string& message,
                       std::string& response) {
    response.clear();
    std::string parseable = webSocketUrl;
    if (parseable.rfind("ws://", 0) == 0) {
        parseable.replace(0, 5, "http://");
    } else if (parseable.rfind("wss://", 0) == 0) {
        parseable.replace(0, 6, "https://");
    }
    ParsedUrl url = parseUrl(parseable);
    if (!url.valid) return false;

    Handle session(WinHttpOpen(kUserAgent, WINHTTP_ACCESS_TYPE_NO_PROXY,
                               WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS,
                               0));
    if (!session) return false;
    WinHttpSetTimeouts(session.h, 5000, 5000, 5000, 5000);

    Handle connect(WinHttpConnect(session.h, url.host.c_str(), url.port, 0));
    if (!connect) return false;

    const DWORD flags = url.https ? WINHTTP_FLAG_SECURE : 0;
    Handle upgradeRequest(WinHttpOpenRequest(
        connect.h, L"GET", url.path.c_str(), nullptr, WINHTTP_NO_REFERER,
        WINHTTP_DEFAULT_ACCEPT_TYPES, flags));
    if (!upgradeRequest) return false;

    if (!WinHttpSetOption(upgradeRequest.h,
                          WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, nullptr, 0)) {
        return false;
    }
    if (!WinHttpSendRequest(upgradeRequest.h, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                            WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(upgradeRequest.h, nullptr)) {
        return false;
    }

    HINTERNET socket =
        WinHttpWebSocketCompleteUpgrade(upgradeRequest.h, 0);
    if (!socket) return false;
    Handle socketHandle(socket);

    if (WinHttpWebSocketSend(
            socket, WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE,
            const_cast<char*>(message.data()),
            static_cast<DWORD>(message.size())) != NO_ERROR) {
        return false;
    }

    char buffer[16384];
    std::string received;
    constexpr std::size_t limit = 4u * 1024u * 1024u;
    for (;;) {
        DWORD read = 0;
        WINHTTP_WEB_SOCKET_BUFFER_TYPE type{};
        const DWORD error = WinHttpWebSocketReceive(
            socket, buffer, sizeof(buffer), &read, &type);
        if (error != NO_ERROR || read > limit - received.size() ||
            (type != WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE &&
             type != WINHTTP_WEB_SOCKET_UTF8_FRAGMENT_BUFFER_TYPE)) return false;
        received.append(buffer, read);
        if (type == WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE) break;
    }
    WinHttpWebSocketClose(socket, WINHTTP_WEB_SOCKET_SUCCESS_CLOSE_STATUS,
                          nullptr, 0);
    response.swap(received);
    return true;
}

} // namespace http
