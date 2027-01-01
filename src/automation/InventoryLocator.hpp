#pragma once

#include <cctype>
#include <cmath>
#include <string>
#include <vector>

#include "AutoItemsPolicy.hpp"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

// Optional remote one-shot. Auto Items normally matches the six templates
// on this PC and does not call this. A success still fills the same
// InventoryLayout 校準背包 stores, and a miss leaves that layout alone.
// The default proxy request sends no API key. A direct-host override may
// send kInventoryLocatorDirectApiKey.
namespace inventory_locator {

inline constexpr const char* kDefaultBaseUrl = kInventoryLocatorBaseUrl;
inline constexpr const char* kApiKey = ::kInventoryLocatorDirectApiKey;
inline constexpr const char* kStatusWorking = "正在自動定位背包…";
inline constexpr const char* kStatusFailed = "自動定位失敗。請使用「校準背包」。";

enum class LocateFailure {
    None,
    NoWindow,
    Capture,
    BadUrl,
    RejectedKey,
    Http,
    Miss,
};

struct LocateDecision {
    bool apply = false;
    InventoryLayout layout;
};

struct LocatorSettings {
    std::string baseUrl = kDefaultBaseUrl;
};

inline const char* statusText(LocateFailure failure) {
    switch (failure) {
        case LocateFailure::None:
            return "已套用自動定位的背包操作位置。";
        case LocateFailure::NoWindow:
        case LocateFailure::Capture:
        case LocateFailure::BadUrl:
        case LocateFailure::RejectedKey:
        case LocateFailure::Http:
        case LocateFailure::Miss:
            return kStatusFailed;
    }
    return kStatusFailed;
}

struct LocateHeader {
    std::string name;
    std::string value;
};

inline bool urlHostIs(const std::string& url, const char* host) {
    if (host == nullptr || host[0] == '\0') return false;
    const bool https = url.rfind("https://", 0) == 0;
    const bool http = url.rfind("http://", 0) == 0;
    if (!https && !http) return false;
    const size_t start = https ? 8 : 7;
    const size_t hostLen = std::char_traits<char>::length(host);
    if (url.size() < start + hostLen) return false;
    if (url.compare(start, hostLen, host) != 0) return false;
    if (url.size() == start + hostLen) return true;
    const char next = url[start + hostLen];
    return next == ':' || next == '/';
}

inline bool isDirectLocatorUrl(const std::string& url) {
    return urlHostIs(url, kInventoryLocatorDirectHost);
}

inline std::vector<LocateHeader> locateHeaders(const std::string& url,
                                              const std::string& apiKey) {
    if (!isDirectLocatorUrl(url)) return {};
    const std::string key = auto_items::trimCopy(apiKey);
    if (key.empty()) return {};
    return {LocateHeader{"X-Api-Key", key}};
}

inline std::string stripTrailingSlashes(std::string url) {
    while (url.size() > 1 && url.back() == '/') url.pop_back();
    return url;
}

inline bool isHttpUrl(const std::string& url) {
    const bool http = url.rfind("http://", 0) == 0;
    const bool https = url.rfind("https://", 0) == 0;
    if (!http && !https) return false;
    const size_t scheme = http ? 7 : 8;
    if (scheme >= url.size() || url[scheme] == '/') return false;
    for (size_t i = scheme; i < url.size(); ++i) {
        const unsigned char ch = static_cast<unsigned char>(url[i]);
        if (std::isspace(ch) != 0 || url[i] == '\\') return false;
    }
    return true;
}

inline std::string normalizeBaseUrl(const std::string& base) {
    const std::string trimmed = stripTrailingSlashes(auto_items::trimCopy(base));
    if (trimmed.empty()) return std::string(kDefaultBaseUrl);
    return trimmed;
}

inline std::string locateEndpoint(const std::string& base) {
    const std::string normalized = normalizeBaseUrl(base);
    const std::string path = "/locate-inventory";
    if (normalized.size() >= path.size() &&
        normalized.compare(normalized.size() - path.size(), path.size(),
                           path) == 0) {
        return isHttpUrl(normalized) ? normalized : std::string();
    }
    if (!isHttpUrl(normalized)) return {};
    return normalized + path;
}

inline bool aspectMatches(int imageW, int imageH, int clientW, int clientH) {
    if (imageW < 64 || imageH < 64 || clientW < 64 || clientH < 64) return false;
    const double image =
        static_cast<double>(imageW) / static_cast<double>(imageH);
    const double client =
        static_cast<double>(clientW) / static_cast<double>(clientH);
    return std::fabs(image - client) <= 0.02;
}

inline bool canPostLocate(const std::string& imageBase64, int clientW,
                          int clientH) {
    return !imageBase64.empty() && clientW >= 64 && clientH >= 64 &&
           clientW <= 16384 && clientH <= 16384 &&
           imageBase64.size() <= 24u * 1024u * 1024u;
}

inline json::Value locateRequest(const std::string& imageBase64, int clientW,
                                int clientH) {
    json::Value body;
    body.set("image", imageBase64);
    body.set("clientW", clientW);
    body.set("clientH", clientH);
    return body;
}

inline InventoryPoint readLocatePoint(const json::Value& value) {
    double x = 0;
    double y = 0;
    if (value.is_object()) {
        if (!value["x"].is_number() || !value["y"].is_number()) return {};
        x = value["x"].as_number();
        y = value["y"].as_number();
    } else if (value.is_array() && value.size() >= 2 && value[0].is_number() &&
               value[1].is_number()) {
        x = value[0].as_number();
        y = value[1].as_number();
    } else {
        return {};
    }
    if (!std::isfinite(x) || !std::isfinite(y)) return {};
    json::Value point;
    point.set("x", x);
    point.set("y", y);
    json::Value wrapped;
    wrapped.set("p", std::move(point));
    return auto_items::readPoint(wrapped, "p");
}

inline InventoryLayout readLocateLayout(const json::Value& value) {
    InventoryLayout layout;
    if (!value.is_object()) return layout;
    layout.open = readLocatePoint(value["open"]);
    layout.itemsTab = readLocatePoint(value["itemsTab"]);
    layout.search = readLocatePoint(value["search"]);
    layout.firstSlot = readLocatePoint(value["firstSlot"]);
    layout.use = readLocatePoint(value["use"]);
    layout.close = readLocatePoint(value["close"]);
    return layout;
}

inline LocateDecision decisionFromHttp(int status, const std::string& body) {
    LocateDecision decision;
    if (status < 200 || status >= 300) return decision;
    json::Value root;
    if (!json::parse(body, root) || !root.is_object()) return decision;
    const json::Value& ok = root["ok"];
    if (ok.type() != json::Type::Bool || !ok.as_bool()) return decision;
    InventoryLayout layout = readLocateLayout(root);
    if (!auto_items::layoutReady(layout) && root["points"].is_object()) {
        layout = readLocateLayout(root["points"]);
    }
    if (!auto_items::layoutReady(layout) && root["layout"].is_object()) {
        layout = readLocateLayout(root["layout"]);
    }
    if (!auto_items::layoutReady(layout)) return decision;
    decision.apply = true;
    decision.layout = layout;
    return decision;
}

inline LocateFailure classifyHttp(int status, const std::string& body,
                                 InventoryLayout& layout) {
    const LocateDecision decision = decisionFromHttp(status, body);
    if (decision.apply) {
        layout = decision.layout;
        return LocateFailure::None;
    }
    if (status == 401 || status == 403) return LocateFailure::RejectedKey;
    if (status < 200 || status >= 300) return LocateFailure::Http;
    return LocateFailure::Miss;
}

inline InventoryLayout layoutAfterLocate(const InventoryLayout& current,
                                        const LocateDecision& decision) {
    if (!decision.apply || !auto_items::layoutReady(decision.layout)) {
        return current;
    }
    return decision.layout;
}

inline LocatorSettings readLocatorSettings(const json::Value& root,
                                          LocatorSettings current) {
    if (current.baseUrl.empty()) current.baseUrl = kDefaultBaseUrl;
    if (root.is_object() && root["inventoryLocatorBaseUrl"].is_string()) {
        current.baseUrl =
            normalizeBaseUrl(root["inventoryLocatorBaseUrl"].as_string());
    } else {
        current.baseUrl = normalizeBaseUrl(current.baseUrl);
    }
    return current;
}

inline void writeLocatorSettings(json::Value& root,
                                const LocatorSettings& settings) {
    root.set("inventoryLocatorBaseUrl", normalizeBaseUrl(settings.baseUrl));
}

#if defined(_WIN32)
LocateFailure locateInventoryWindow(HWND window, const std::string& baseUrl,
                                    const std::string& apiKey,
                                    InventoryLayout& layout);
#endif

}  // namespace inventory_locator
