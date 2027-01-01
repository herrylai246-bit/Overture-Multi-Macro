#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winhttp.h>

#include <atomic>
#include <algorithm>
#include <cmath>
#include <cwchar>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "EdenAlertPayload.hpp"
#include "../../common/Http.hpp"
#include "../../common/Json.hpp"
#include "../../common/Util.hpp"

namespace eden_alert {

struct InternetHandle {
    HINTERNET value = nullptr;
    explicit InternetHandle(HINTERNET handle) : value(handle) {}
    ~InternetHandle() { if (value) WinHttpCloseHandle(value); }
    InternetHandle(const InternetHandle&) = delete;
    InternetHandle& operator=(const InternetHandle&) = delete;
};

struct RequestState {
    std::atomic<unsigned> references{1};
    std::atomic<DWORD> status{0};
    HANDLE completed = nullptr;
    std::string body;
    std::wstring headers;

    RequestState(const std::string& requestBody, const std::wstring& type)
        : body(requestBody), headers(L"Content-Type: " + type + L"\r\n") {
        completed = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    }
    ~RequestState() { if (completed) CloseHandle(completed); }

    void release() {
        if (references.fetch_sub(1) == 1) delete this;
    }
    bool await(DWORD expected, ULONGLONG deadline) {
        const ULONGLONG now = GetTickCount64();
        if (now >= deadline) return false;
        return WaitForSingleObject(completed,
                                   static_cast<DWORD>(deadline - now)) ==
                   WAIT_OBJECT_0 &&
               status.load() == expected;
    }
};

inline void CALLBACK requestStatus(HINTERNET, DWORD_PTR context, DWORD status,
                                   LPVOID, DWORD) {
    auto* state = reinterpret_cast<RequestState*>(context);
    if (!state) return;
    if (status == WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING) {
        // This final notification owns the request's reference. After a
        // timeout, buffers/events survive until WinHTTP has actually retired
        // its callbacks; none of this state references the GUI or queue.
        state->release();
    } else if (status == WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE ||
               status == WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE ||
               status == WINHTTP_CALLBACK_STATUS_REQUEST_ERROR) {
        state->status.store(status);
        SetEvent(state->completed);
    }
}

// Eden's owned queue cannot use DiscordWebhook's Retry-After sleeps (which
// have no upper bound). Send once, with a 10-second absolute I/O deadline, no
// redirects, authentication retries, or response-body drain. WinHTTP phase
// timeouts alone do not reliably bound a stalled TLS handshake.
inline unsigned long postOnce(const std::string& url, const std::string& body,
                              const std::wstring& contentType,
                              DWORD* retryAfterMs = nullptr,
                              ULONGLONG deadline = 0) {
    if (deadline == 0) deadline = GetTickCount64() + 10000;
    if (retryAfterMs) *retryAfterMs = 2000;
    if (url.size() > 8192 || body.size() > 64u * 1024u * 1024u) return 0;
    const std::wstring wideUrl = http::toWide(url);
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    parts.dwHostNameLength = static_cast<DWORD>(-1);
    parts.dwUrlPathLength = static_cast<DWORD>(-1);
    parts.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(wideUrl.c_str(), 0, 0, &parts) ||
        parts.nScheme != INTERNET_SCHEME_HTTPS ||
        parts.dwHostNameLength == 0) {
        return 0;
    }
    const std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
    std::wstring path(parts.lpszUrlPath, parts.dwUrlPathLength);
    if (parts.dwExtraInfoLength) {
        path.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);
    }
    if (path.empty()) path = L"/";

    InternetHandle session(WinHttpOpen(
        L"Overture-Eden-Alert/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, WINHTTP_FLAG_ASYNC));
    if (!session.value ||
        !WinHttpSetTimeouts(session.value, 5000, 5000, 5000, 5000)) return 0;
    DWORD retries = 0;
    if (!WinHttpSetOption(session.value, WINHTTP_OPTION_CONNECT_RETRIES,
                          &retries, sizeof(retries))) return 0;
    InternetHandle connection(
        WinHttpConnect(session.value, host.c_str(), parts.nPort, 0));
    if (!connection.value) return 0;
    const auto releaseState = [](RequestState* state) { state->release(); };
    std::unique_ptr<RequestState, decltype(releaseState)> state(
        new RequestState(body, contentType), releaseState);
    if (!state->completed) return 0;
    // Declare the request after its state owner: close the handle first on
    // every return, then release the worker's reference.
    InternetHandle request(WinHttpOpenRequest(
        connection.value, L"POST", path.c_str(), nullptr, WINHTTP_NO_REFERER,
        WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE));
    if (!request.value) return 0;
    DWORD_PTR context = reinterpret_cast<DWORD_PTR>(state.get());
    if (!WinHttpSetOption(request.value, WINHTTP_OPTION_CONTEXT_VALUE,
                          &context, sizeof(context))) return 0;
    state->references.fetch_add(1);
    if (WinHttpSetStatusCallback(
            request.value, requestStatus,
            WINHTTP_CALLBACK_FLAG_SENDREQUEST_COMPLETE |
                WINHTTP_CALLBACK_FLAG_HEADERS_AVAILABLE |
                WINHTTP_CALLBACK_FLAG_REQUEST_ERROR |
                WINHTTP_CALLBACK_FLAG_HANDLES,
            0) == WINHTTP_INVALID_STATUS_CALLBACK) {
        state->release();
        return 0;
    }
    DWORD disabled = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_AUTHENTICATION;
    DWORD responseTimeoutMs = 5000;
    if (!WinHttpSetOption(request.value, WINHTTP_OPTION_DISABLE_FEATURE,
                          &disabled, sizeof(disabled)) ||
        !WinHttpSetOption(request.value, WINHTTP_OPTION_RECEIVE_RESPONSE_TIMEOUT,
                          &responseTimeoutMs, sizeof(responseTimeoutMs))) {
        return 0;
    }
    if (!WinHttpSendRequest(
            request.value, state->headers.c_str(), static_cast<DWORD>(-1),
            state->body.empty() ? WINHTTP_NO_REQUEST_DATA : state->body.data(),
            static_cast<DWORD>(state->body.size()),
            static_cast<DWORD>(state->body.size()), context) ||
        !state->await(WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE, deadline) ||
        !WinHttpReceiveResponse(request.value, nullptr) ||
        !state->await(WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE, deadline)) {
        return 0;
    }
    DWORD status = 0;
    DWORD size = sizeof(status);
    if (!WinHttpQueryHeaders(
            request.value, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
            WINHTTP_HEADER_NAME_BY_INDEX, &status, &size,
            WINHTTP_NO_HEADER_INDEX)) return 0;
    if (status == 429 && retryAfterMs) {
        wchar_t value[64]{};
        DWORD bytes = sizeof(value);
        if (WinHttpQueryHeaders(request.value, WINHTTP_QUERY_RETRY_AFTER,
                                WINHTTP_HEADER_NAME_BY_INDEX, value, &bytes,
                                WINHTTP_NO_HEADER_INDEX)) {
            wchar_t* end = nullptr;
            const double seconds = std::wcstod(value, &end);
            if (end != value && *end == L'\0' && std::isfinite(seconds) && seconds >= 0) {
                *retryAfterMs = static_cast<DWORD>(
                    std::clamp(seconds * 1000, 250.0, 10000.0));
            }
        }
    }
    return status;
}

inline unsigned long postBounded(const std::string& url, const std::string& body,
                                 const std::wstring& contentType,
                                 const std::atomic<bool>& stopping,
                                 const std::function<bool()>& externalCancel = {}) {
    const auto cancelled = [&] { return stopping.load() || (externalCancel && externalCancel()); };
    const ULONGLONG deadline = GetTickCount64() + 10000;
    unsigned long status = 0;
    for (int attempt = 0; attempt < 3 && !cancelled(); ++attempt) {
        DWORD retryAfterMs = 2000;
        status = postOnce(url, body, contentType, &retryAfterMs, deadline);
        if (status != 429 || attempt == 2) return status;
        // Only explicit rate-limit rejections are safe to replay. Ambiguous
        // network failures might already have posted the alert.
        const ULONGLONG retryAt = GetTickCount64() + retryAfterMs;
        if (retryAt >= deadline) return status;
        while (!cancelled() && GetTickCount64() < retryAt) Sleep(25);
    }
    return status;
}

inline unsigned long sendBounded(
    const std::string& url, const std::string& pingUserId,
    const std::string& source, const std::vector<std::uint8_t>& screenshot,
    const std::atomic<bool>& stopping,
    const std::function<bool()>& externalCancel = {}) {
    const std::string jsonBody = payload(pingUserId, source, !screenshot.empty());
    if (screenshot.empty()) {
        return postBounded(url, jsonBody, L"application/json", stopping, externalCancel);
    }
    const std::string boundary =
        "----OvertureEden" + std::to_string(GetTickCount64());
    std::string body = "--" + boundary +
        "\r\nContent-Disposition: form-data; name=\"payload_json\""
        "\r\nContent-Type: application/json\r\n\r\n" + jsonBody +
        "\r\n--" + boundary +
        "\r\nContent-Disposition: form-data; name=\"files[0]\"; "
        "filename=\"eden.png\"\r\nContent-Type: image/png\r\n\r\n";
    body.append(reinterpret_cast<const char*>(screenshot.data()),
                screenshot.size());
    body += "\r\n--" + boundary + "--\r\n";
    return postBounded(url, body,
                       L"multipart/form-data; boundary=" + http::toWide(boundary),
                       stopping, externalCancel);
}

}  // namespace eden_alert
