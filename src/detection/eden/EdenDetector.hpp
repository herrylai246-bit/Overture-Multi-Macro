#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

struct EdenDetectorSettings {
    int scanIntervalMs = 500;
    int cooldownSeconds = 60;
};

// Eden is rendered as a cutscene and does not appear in Roblox logs. This
// detector prefers the per-process WGC helper and falls back to a short
// foreground capture only when the background frame is stale or blank. It
// requires the distinctive dark background, white void-mouth graphic, and
// lower caption to match across multiple fresh frames before reporting it.
class EdenDetector {
public:
    using DebugCallback = std::function<void(const std::string&)>;
    // The third argument is a PNG of the frame that confirmed the match.
    // It is empty when that frame was not encoded.
    using DetectedCallback =
        std::function<void(const std::string&, HWND, const std::vector<std::uint8_t>&)>;

    ~EdenDetector();

    bool start(const EdenDetectorSettings& settings,
               DebugCallback onDebug,
               DetectedCallback onDetected);
    bool startDesktopTest(const EdenDetectorSettings& settings,
                          DebugCallback onDebug,
                          DetectedCallback onDetected);
    bool startSyntheticTest(const EdenDetectorSettings& settings,
                            DebugCallback onDebug,
                            DetectedCallback onDetected);
    void requestStop();
    void stop();
    bool running() const { return running_.load(); }

private:
    void run(EdenDetectorSettings settings,
             DebugCallback onDebug,
             DetectedCallback onDetected,
             bool desktopTest,
             bool syntheticTest);

    std::atomic<bool> running_{false};
    std::mutex mutex_;
    std::condition_variable wakeup_;
    bool stopRequested_ = false;
    std::thread worker_;
};
