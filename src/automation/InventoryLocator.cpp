#include "InventoryLocator.hpp"

#include <cstdint>
#include <string>
#include <vector>

#include "../common/Http.hpp"
#include "../capture/WindowCapture.hpp"

namespace inventory_locator {
namespace {

const char* kBase64Chars =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

std::string base64Encode(const std::uint8_t* data, size_t size) {
    std::string out;
    out.reserve(((size + 2) / 3) * 4);
    size_t i = 0;
    while (i + 2 < size) {
        const unsigned value = (static_cast<unsigned>(data[i]) << 16) |
                               (static_cast<unsigned>(data[i + 1]) << 8) |
                               static_cast<unsigned>(data[i + 2]);
        out += kBase64Chars[(value >> 18) & 0x3F];
        out += kBase64Chars[(value >> 12) & 0x3F];
        out += kBase64Chars[(value >> 6) & 0x3F];
        out += kBase64Chars[value & 0x3F];
        i += 3;
    }
    if (i + 1 == size) {
        const unsigned value = static_cast<unsigned>(data[i]) << 16;
        out += kBase64Chars[(value >> 18) & 0x3F];
        out += kBase64Chars[(value >> 12) & 0x3F];
        out += "==";
    } else if (i + 2 == size) {
        const unsigned value = (static_cast<unsigned>(data[i]) << 16) |
                               (static_cast<unsigned>(data[i + 1]) << 8);
        out += kBase64Chars[(value >> 18) & 0x3F];
        out += kBase64Chars[(value >> 12) & 0x3F];
        out += kBase64Chars[(value >> 6) & 0x3F];
        out += '=';
    }
    return out;
}

bool clientSize(HWND window, int& width, int& height) {
    RECT client{};
    if (!window || !GetClientRect(window, &client)) return false;
    width = client.right - client.left;
    height = client.bottom - client.top;
    return width >= 64 && height >= 64;
}

bool framePixelsMatch(const window_capture::Frame& frame) {
    if (frame.width < 64 || frame.height < 64) return false;
    const std::uint64_t bytes = static_cast<std::uint64_t>(frame.width) *
                                static_cast<std::uint64_t>(frame.height) * 4;
    return bytes == frame.pixels.size();
}

bool captureMatchingFrame(HWND window, int clientW, int clientH,
                          window_capture::Frame& frame) {
    DWORD processId = 0;
    GetWindowThreadProcessId(window, &processId);
    if (processId != 0) {
        window_capture::ProcessCaptureResult captured;
        // Ask for up to 1920x1080. The helper scales uniformly, so a smaller
        // image still maps 0–1 onto the client when the aspect matches.
        if (window_capture::captureProcessFrame(processId, window, captured,
                                                1200, 0, 1920, 1080) &&
            captured.state == window_capture::CaptureState::Live &&
            framePixelsMatch(captured.frame) &&
            aspectMatches(captured.frame.width, captured.frame.height, clientW,
                          clientH)) {
            frame = std::move(captured.frame);
            return true;
        }
    }
    window_capture::Frame gdi;
    if (window_capture::captureWindowFrame(window, gdi, false) &&
        framePixelsMatch(gdi) &&
        aspectMatches(gdi.width, gdi.height, clientW, clientH)) {
        frame = std::move(gdi);
        return true;
    }
    return false;
}

bool encodeLocateImage(const window_capture::Frame& frame,
                       std::string& imageBase64) {
    std::vector<std::uint8_t> encoded;
    if (!window_capture::encodeFrameJpeg(frame, encoded) &&
        !window_capture::encodeFramePng(frame, encoded)) {
        return false;
    }
    imageBase64 = base64Encode(encoded.data(), encoded.size());
    return canPostLocate(imageBase64, frame.width, frame.height);
}

}  // namespace

LocateFailure locateInventoryWindow(HWND window, const std::string& baseUrl,
                                    const std::string& apiKey,
                                    InventoryLayout& layout) {
    if (!window) return LocateFailure::NoWindow;
    const std::string url = locateEndpoint(baseUrl);
    if (url.empty()) return LocateFailure::BadUrl;

    int clientW = 0;
    int clientH = 0;
    if (!clientSize(window, clientW, clientH)) return LocateFailure::Capture;
    window_capture::Frame frame;
    if (!captureMatchingFrame(window, clientW, clientH, frame)) {
        return LocateFailure::Capture;
    }
    std::string image;
    if (!encodeLocateImage(frame, image)) return LocateFailure::Capture;

    // clientW/H are the encoded image size. The server normalizes against the
    // picture it decodes; the aspect check above is what keeps those 0–1
    // points on the Roblox client.
    const json::Value body =
        locateRequest(image, frame.width, frame.height);
    http::Timeouts timeouts;
    timeouts.resolveMs = 8000;
    timeouts.connectMs = 8000;
    timeouts.sendMs = 20000;
    timeouts.receiveMs = 20000;
    std::vector<http::Header> headers;
    for (const LocateHeader& header : locateHeaders(url, apiKey)) {
        headers.push_back(http::Header{header.name, header.value});
    }
    const http::Response response =
        http::postJson(url, body.dump(), headers, timeouts);
    return classifyHttp(response.status, response.body, layout);
}

}  // namespace inventory_locator
