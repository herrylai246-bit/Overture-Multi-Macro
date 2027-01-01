#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "DailyClaim.hpp"

#include <objidl.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include <gdiplus.h>

#include "../../res/embedded_payloads.hpp"
#include "CursorClick.hpp"
#include "../capture/WindowCapture.hpp"

namespace daily_claim {
namespace {

bool gdiplusReady() {
    static const bool ready = [] {
        Gdiplus::GdiplusStartupInput input;
        static ULONG_PTR token = 0;
        return Gdiplus::GdiplusStartup(&token, &input, nullptr) == Gdiplus::Ok;
    }();
    return ready;
}

bool bitmapToBgra(Gdiplus::Bitmap& bitmap, std::vector<std::uint8_t>& pixels,
                  int& width, int& height) {
    if (bitmap.GetLastStatus() != Gdiplus::Ok) return false;
    width = static_cast<int>(bitmap.GetWidth());
    height = static_cast<int>(bitmap.GetHeight());
    if (width < 4 || height < 4 || width > 4096 || height > 4096) return false;
    Gdiplus::Rect rectangle(0, 0, width, height);
    Gdiplus::BitmapData data{};
    if (bitmap.LockBits(&rectangle, Gdiplus::ImageLockModeRead,
                        PixelFormat32bppARGB, &data) != Gdiplus::Ok) {
        return false;
    }
    pixels.resize(static_cast<size_t>(width) * static_cast<size_t>(height) * 4);
    const int stride = data.Stride;
    const int absoluteStride = std::abs(stride);
    for (int y = 0; y < height; ++y) {
        const auto* source =
            static_cast<const std::uint8_t*>(data.Scan0) +
            static_cast<size_t>(stride >= 0 ? y : height - 1 - y) *
                static_cast<size_t>(absoluteStride);
        std::copy_n(source, static_cast<size_t>(width) * 4,
                    pixels.data() + static_cast<size_t>(y) * width * 4);
    }
    bitmap.UnlockBits(&data);
    return true;
}

bool loadFileBgra(const std::wstring& path, std::vector<std::uint8_t>& pixels,
                  int& width, int& height) {
    if (path.empty()) return false;
    const DWORD attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES ||
        (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        return false;
    }
    Gdiplus::Bitmap bitmap(path.c_str());
    return bitmapToBgra(bitmap, pixels, width, height);
}

bool loadResourceBgra(std::vector<std::uint8_t>& pixels, int& width,
                      int& height, int resourceId) {
    HRSRC resource =
        FindResourceW(nullptr, MAKEINTRESOURCEW(resourceId),
                      MAKEINTRESOURCEW(10));
    if (!resource) return false;
    const DWORD size = SizeofResource(nullptr, resource);
    HGLOBAL loaded = LoadResource(nullptr, resource);
    const void* bytes = loaded ? LockResource(loaded) : nullptr;
    if (!bytes || size < 8) return false;

    HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, size);
    if (!memory) return false;
    void* destination = GlobalLock(memory);
    if (!destination) {
        GlobalFree(memory);
        return false;
    }
    std::copy_n(static_cast<const std::uint8_t*>(bytes), size,
                static_cast<std::uint8_t*>(destination));
    GlobalUnlock(memory);

    IStream* stream = nullptr;
    if (CreateStreamOnHGlobal(memory, TRUE, &stream) != S_OK || !stream) {
        GlobalFree(memory);
        return false;
    }
    bool decoded = false;
    {
        Gdiplus::Bitmap bitmap(stream);
        decoded = bitmapToBgra(bitmap, pixels, width, height);
    }
    stream->Release();
    return decoded;
}

std::wstring moduleDirectory() {
#ifdef OVERTURE_SINGLE_FILE
    return {}; // Only the embedded templates belong to this build.
#else
    wchar_t executable[MAX_PATH * 2]{};
    const DWORD capacity =
        static_cast<DWORD>(sizeof(executable) / sizeof(executable[0]));
    const DWORD length = GetModuleFileNameW(nullptr, executable, capacity);
    if (length == 0 || length >= capacity) return {};
    std::filesystem::path path(std::wstring(executable, length));
    path.remove_filename();
    return path.wstring();
#endif
}

inventory_match::GrayImage loadTemplate(const wchar_t* fileName, int resourceId) {
    if (!gdiplusReady()) return {};
    std::wstring path;
    const std::wstring directory = moduleDirectory();
    if (!directory.empty()) {
        path = (std::filesystem::path(directory) / L"assets" /
                L"daily-rewards" / fileName).wstring();
    }
    std::vector<std::uint8_t> pixels;
    int width = 0;
    int height = 0;
    if (!loadFileBgra(path, pixels, width, height) &&
        !loadResourceBgra(pixels, width, height, resourceId)) return {};
    return inventory_match::grayFromBgra(pixels.data(), width, height, width * 4);
}

bool frameLooksBlank(const window_capture::Frame& frame) {
    if (frame.width < 64 || frame.height < 64) return true;
    const size_t count = static_cast<size_t>(frame.width) *
                         static_cast<size_t>(frame.height);
    if (frame.pixels.size() < count * 4) return true;
    int seen = 0;
    int white = 0;
    int black = 0;
    for (int y = 0; y < frame.height; y += 8) {
        for (int x = 0; x < frame.width; x += 8) {
            const std::uint8_t* pixel =
                frame.pixels.data() +
                (static_cast<size_t>(y) * frame.width + x) * 4;
            ++seen;
            if (pixel[0] >= 250 && pixel[1] >= 250 && pixel[2] >= 250) ++white;
            if (pixel[0] <= 4 && pixel[1] <= 4 && pixel[2] <= 4) ++black;
        }
    }
    return seen > 0 && (white * 100 >= seen * 92 || black * 100 >= seen * 98);
}

// PrintWindow on a GPU client can come back white while the window is in
// front. BitBlt of that window DC is the capture the Claim samples used.
bool captureClientBitBlt(HWND window, window_capture::Frame& frame) {
    if (!window || !IsWindow(window) || IsIconic(window)) return false;
    RECT client{};
    if (!GetClientRect(window, &client)) return false;
    const int width = client.right - client.left;
    const int height = client.bottom - client.top;
    if (width < 64 || height < 64) return false;
    HDC target = GetDC(window);
    if (!target) return false;
    HDC memory = CreateCompatibleDC(target);
    HBITMAP bitmap = CreateCompatibleBitmap(target, width, height);
    if (!memory || !bitmap) {
        if (bitmap) DeleteObject(bitmap);
        if (memory) DeleteDC(memory);
        ReleaseDC(window, target);
        return false;
    }
    HGDIOBJ previous = SelectObject(memory, bitmap);
    const BOOL captured =
        BitBlt(memory, 0, 0, width, height, target, 0, 0, SRCCOPY | CAPTUREBLT);
    bool ok = false;
    if (captured) {
        SelectObject(memory, previous);
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = width;
        info.bmiHeader.biHeight = -height;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        frame.width = width;
        frame.height = height;
        frame.pixels.assign(static_cast<size_t>(width) * height * 4, 0);
        ok = GetDIBits(memory, bitmap, 0, static_cast<UINT>(height),
                       frame.pixels.data(), &info, DIB_RGB_COLORS) != 0;
        if (!ok) frame.pixels.clear();
    } else {
        SelectObject(memory, previous);
    }
    DeleteObject(bitmap);
    DeleteDC(memory);
    ReleaseDC(window, target);
    return ok && !frameLooksBlank(frame);
}

enum class CaptureSource { Unavailable, Composed, Fallback };

CaptureSource captureClaimFrame(HWND window, window_capture::Frame& frame) {
    frame = {};
    // PrintWindow can report success while returning a stale or almost-white
    // game frame. Start with the same composed pixels the player sees.
    if (window_capture::captureVisibleClientFrame(window, frame) &&
        !frameLooksBlank(frame)) {
        return CaptureSource::Composed;
    }
    if (captureClientBitBlt(window, frame) ||
        (window_capture::captureWindowFrame(window, frame, false, false) &&
         !frameLooksBlank(frame))) return CaptureSource::Fallback;
    return CaptureSource::Unavailable;
}

bool waitForUi(int budgetMs, const std::function<bool()>& canSend) {
    int waited = 0;
    while (waited < budgetMs) {
        if (!canSend()) return false;
        const int slice = (std::min)(16, budgetMs - waited);
        Sleep(static_cast<DWORD>(slice));
        waited += slice;
    }
    return canSend();
}

bool clickMatched(HWND window, const window_capture::Frame& frame,
                  const ClaimClick& target, const std::function<bool()>& canSend) {
    RECT client{};
    if (!GetClientRect(window, &client) ||
        client.right - client.left != frame.width ||
        client.bottom - client.top != frame.height) return false;
    return cursor_click::clickClient(window, target.x, target.y, canSend);
}

bool runRewardProbes(HWND window, const std::function<bool()>& canSend,
                     const std::function<bool()>& shouldCancel, bool pending,
                     int initialWaitMs, int probesPerStage) {
    const auto canClick = [&] {
        return GetForegroundWindow() == window &&
               (!shouldCancel || !shouldCancel()) && (!canSend || canSend());
    };
    if (!waitForUi(initialWaitMs, canClick)) return !pending;
    static const auto claim = loadTemplate(L"claim.png", IDR_TEMPLATE_CLAIM);
    static const auto claimed = loadTemplate(L"claimed.png", IDR_TEMPLATE_CLAIMED);
    static const auto close = loadTemplate(L"close.png", IDR_TEMPLATE_DAILY_CLOSE);
    window_capture::Frame frame;
    bool claimSent = false;
    bool closeSent = false;
    int consecutiveClear = 0;
    int waitMs = 0;
    int remaining = probesPerStage;
    while (remaining-- > 0) {
        if (!waitForUi(waitMs, canClick)) break;
        waitMs = kRewardProbeIntervalMs;
        const auto source = captureClaimFrame(window, frame);
        if (source == CaptureSource::Unavailable) {
            consecutiveClear = 0;
            continue;
        }
        const auto decision = decideRewardClick(
            frame.pixels.data(), frame.width, frame.height, frame.width * 4,
            claim, claimed, close, claimSent || closeSent);
        if (decision.modalVisible) {
            pending = true;
            consecutiveClear = 0;
        } else if (source == CaptureSource::Composed) {
            if (++consecutiveClear >= 2 && pending) return true;
        } else {
            consecutiveClear = 0;
        }
        if (closeSent || decision.action == RewardAction::Wait) continue;
        if (!clickMatched(window, frame, decision.target, canClick)) break;
        if (decision.action == RewardAction::Close) closeSent = true;
        else claimSent = true;
        // Each input gets a fresh, bounded window for the resulting redraw.
        remaining = probesPerStage;
    }
    return !pending;
}

struct PendingWindow {
    HWND window = nullptr;
    std::int64_t processBirth = 0;
};

std::mutex g_pendingMutex;
std::map<DWORD, PendingWindow> g_pending;

std::int64_t pendingProcessBirth(DWORD processId) {
    std::lock_guard<std::mutex> lock(g_pendingMutex);
    const auto found = g_pending.find(processId);
    return found == g_pending.end() ? 0 : found->second.processBirth;
}

void rememberOutcome(DWORD processId, HWND window, std::int64_t processBirth,
                     bool cleared) {
    if (!processId || !processBirth) return;
    std::lock_guard<std::mutex> lock(g_pendingMutex);
    for (auto it = g_pending.begin(); it != g_pending.end();) {
        DWORD owner = 0;
        GetWindowThreadProcessId(it->second.window, &owner);
        if (owner != it->first) it = g_pending.erase(it);
        else ++it;
    }
    if (cleared) {
        const auto found = g_pending.find(processId);
        if (found != g_pending.end() && found->second.processBirth == processBirth) {
            g_pending.erase(found);
        }
    } else {
        g_pending[processId] = {window, processBirth};
    }
}

}  // namespace

void claimThenClose(HWND window, const std::function<bool()>& canSend,
                    const std::function<bool()>& shouldCancel) {
    DWORD processId = 0;
    if (!GetWindowThreadProcessId(window, &processId)) return;
    const auto birth = window_capture::processCreationFileTime(processId);
    const bool pending = birth && pendingProcessBirth(processId) == birth;
    const bool cleared = runRewardProbes(window, canSend, shouldCancel, pending,
                                         kClaimUiWaitMs, kRewardProbeAttempts);
    rememberOutcome(processId, window, birth, cleared);
}

bool retryPendingRewards(HWND window, const std::function<bool()>& canSend,
                         const std::function<bool()>& shouldCancel,
                         bool inspectUntracked) {
    DWORD processId = 0;
    if (!GetWindowThreadProcessId(window, &processId)) return false;
    const auto previousBirth = pendingProcessBirth(processId);
    if (!previousBirth && !inspectUntracked) return true;
    const auto birth = window_capture::processCreationFileTime(processId);
    if (!birth) return false;
    if (previousBirth && birth != previousBirth) {
        rememberOutcome(processId, window, previousBirth, true);
        if (!inspectUntracked) return true;
    }
    const bool cleared = runRewardProbes(window, canSend, shouldCancel,
                                         birth == previousBirth, 0, 2);
    rememberOutcome(processId, window, birth, cleared);
    return cleared;
}

}  // namespace daily_claim
