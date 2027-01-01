#pragma once

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

#include <windows.h>

#include "WgcProtocol.hpp"
#include "WindowCapture.hpp"

namespace window_capture {

class WgcCaptureClient {
public:
    WgcCaptureClient() = default;
    ~WgcCaptureClient();

    WgcCaptureClient(const WgcCaptureClient&) = delete;
    WgcCaptureClient& operator=(const WgcCaptureClient&) = delete;

    // Omitted Live frames keep frame.width/height, but frame.pixels is empty.
    // Pass no omission flag after losing/resetting the caller's visual cache.
    bool capture(DWORD processId, HWND windowHint, ProcessCaptureResult& result,
                 std::uint32_t timeoutMs = 500, std::uint32_t extraFlags = 0,
                 std::uint32_t maxWidth = 0, std::uint32_t maxHeight = 0);
    bool available() const;
    void stop();

private:
    bool connectLocked();
    bool writeAllLocked(const void* data, std::size_t size);
    bool readAllLocked(void* data, std::size_t size,
                      std::uint32_t timeoutMs = 5000);
    void closeLocked();
    std::wstring helperPath() const;

    mutable std::mutex mutex_;
    HANDLE pipe_ = INVALID_HANDLE_VALUE;
    HANDLE helperProcess_ = nullptr;
    std::uint32_t nextRequestId_ = 1;
    std::wstring pipeName_;
};

WgcCaptureClient& wgcClient();

}  // namespace window_capture
