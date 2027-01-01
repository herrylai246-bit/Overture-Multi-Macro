#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace window_capture {

struct Frame {
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> pixels;
};

struct Screenshot {
    std::string filename;
    std::vector<std::uint8_t> png;
};

// Encode an already captured BGRA frame without touching its source window.
bool encodeFramePng(const Frame& frame, std::vector<std::uint8_t>& png);
bool encodeFrameJpeg(const Frame& frame, std::vector<std::uint8_t>& jpeg);

std::vector<HWND> robloxWindows();
HWND likelyRobloxWindow();
std::int64_t processCreationFileTime(DWORD processId);
// Largest visible game window owned by this process. When
// expectedCreationFileTime is non-zero, a reused PID is rejected.
HWND robloxWindowForProcess(DWORD processId,
                            int64_t expectedCreationFileTime = 0);
HWND robloxWindowForProcess(DWORD processId, const std::vector<HWND>& windows,
                            bool allowMinimized = false);

enum class CaptureState {
    Live,
    Stale,
    Blank,
    Unavailable,
    Minimized,
    Closed,
};

struct ProcessCaptureResult {
    CaptureState state = CaptureState::Unavailable;
    std::int32_t hresult = 0;
    std::uint64_t window = 0;
    std::uint64_t frameId = 0;
    std::uint64_t qpc = 0;
    std::uint64_t contentHash = 0;
    std::uint32_t blackPermille = 0;
    std::uint32_t unchangedCount = 0;
    bool fresh = false;
    bool unchanged = false;
    Frame frame;
};

// Captures a specific process in the background through the optional
// OvertureCaptureHelper.exe. The result distinguishes capture failure from a
// valid non-Eden frame.
bool captureProcessFrame(DWORD processId, HWND windowHint,
                         ProcessCaptureResult& result,
                         std::uint32_t timeoutMs = 500,
                         std::uint32_t extraFlags = 0,
                         std::uint32_t maxWidth = 0,
                         std::uint32_t maxHeight = 0);
bool backgroundCaptureAvailable();
// Writes OvertureCaptureHelper.exe (and the Eden reference PNG) next to the
// running exe when the updater could not copy them. Safe to call repeatedly.
void ensureBundledCaptureFiles();

// Legacy foreground/GDI fallback. `cropLetterbox` drops a near-white border.
// Pass false when matched pixels must stay in client coordinates.
bool captureWindowFrame(HWND window, Frame& frame, bool foreground,
                        bool cropLetterbox = true);
bool captureDesktopFrame(Frame& frame);
// Captures only the on-screen client rectangle of the current foreground
// window. Fails if it moves, resizes, or loses focus during capture.
bool captureVisibleClientFrame(HWND window, Frame& frame);
bool captureForegroundDesktopFrame(HWND window, Frame& frame);

// Captures a window as PNG. When maximize is true, the original placement and
// foreground window are restored before this function returns.
bool captureWindowPng(HWND window, std::vector<std::uint8_t>& png,
                      bool maximize);

// Detects the rendered green Play label/button in Sol's RNG's title screen.
// This is intentionally local and does not depend on an OCR installation.
bool playButtonTextVisible(HWND window);
bool playButtonTextVisible(const Frame& frame);
std::optional<POINT> playButtonCenter(const Frame& frame);

}  // namespace window_capture
