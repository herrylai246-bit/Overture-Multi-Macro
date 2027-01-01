#ifdef OVERTURE_SINGLE_FILE
#include "../../common/RuntimeFiles.hpp"
#endif
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cwctype>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <cstdlib>
#include <map>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <dwmapi.h>
#include <gdiplus.h>

#include "EdenDetector.hpp"
#include "../AccountAutomationGate.hpp"
#include "EdenObservation.hpp"
#include "EdenVisualMatcher.hpp"
#include "../../automation/RobloxInputCoordinator.hpp"
#include "../../capture/WgcProtocol.hpp"
#include "../../capture/WindowCapture.hpp"

namespace {

constexpr int kMinScanIntervalMs = 300;
constexpr int kMaxScanIntervalMs = 5000;
constexpr int kMinCooldownSeconds = 10;
constexpr int kMaxCooldownSeconds = 3600;
constexpr UINT kSyntheticPresentMessage = WM_APP + 41;
constexpr std::uint32_t kSyntheticSessionOpenTimeoutMs = 50;
constexpr std::uint32_t kSyntheticStartupCaptureTimeoutMs = 1500;
constexpr std::uint32_t kSyntheticCaptureTimeoutMs = 400;
constexpr DWORD kSyntheticPresentSettleMs = 100;

using CapturedFrame = window_capture::Frame;

bool isRobloxProcess(DWORD processId) {
    HANDLE process =
        OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, processId);
    if (!process) return false;

    wchar_t path[MAX_PATH]{};
    DWORD pathLength = MAX_PATH;
    const bool readPath =
        QueryFullProcessImageNameW(process, 0, path, &pathLength);
    CloseHandle(process);
    if (!readPath) return false;

    std::wstring executable(path, pathLength);
    const size_t slash = executable.find_last_of(L"\\/");
    if (slash != std::wstring::npos) executable.erase(0, slash + 1);
    return _wcsicmp(executable.c_str(), L"RobloxPlayerBeta.exe") == 0;
}

BOOL CALLBACK collectRobloxWindow(HWND window, LPARAM parameter) {
    if (!IsWindowEnabled(window) || GetWindow(window, GW_OWNER) != nullptr) {
        return TRUE;
    }
    DWORD processId = 0;
    GetWindowThreadProcessId(window, &processId);
    if (processId == 0 || !isRobloxProcess(processId)) return TRUE;
    auto* windows = reinterpret_cast<std::vector<HWND>*>(parameter);
    windows->push_back(window);
    return TRUE;
}

bool isBrowserProcess(DWORD processId) {
    HANDLE process =
        OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, processId);
    if (!process) return false;

    wchar_t path[MAX_PATH]{};
    DWORD pathLength = MAX_PATH;
    const bool readPath =
        QueryFullProcessImageNameW(process, 0, path, &pathLength);
    CloseHandle(process);
    if (!readPath) return false;

    std::wstring executable(path, pathLength);
    const size_t slash = executable.find_last_of(L"\\/");
    if (slash != std::wstring::npos) executable.erase(0, slash + 1);
    std::transform(executable.begin(), executable.end(), executable.begin(),
                   [](wchar_t character) {
                       return static_cast<wchar_t>(std::towlower(character));
                   });
    return executable == L"chrome.exe" || executable == L"msedge.exe" ||
           executable == L"firefox.exe" || executable == L"brave.exe" ||
           executable == L"opera.exe" || executable == L"vivaldi.exe";
}

BOOL CALLBACK collectYoutubeWindow(HWND window, LPARAM parameter) {
    if (!IsWindowEnabled(window) || GetWindow(window, GW_OWNER) != nullptr) {
        return TRUE;
    }
    wchar_t title[512]{};
    GetWindowTextW(window, title, static_cast<int>(std::size(title)));
    std::wstring lowerTitle(title);
    std::transform(lowerTitle.begin(), lowerTitle.end(), lowerTitle.begin(),
                   [](wchar_t character) {
                       return static_cast<wchar_t>(std::towlower(character));
                   });
    if (lowerTitle.find(L"youtube") == std::wstring::npos) return TRUE;

    DWORD processId = 0;
    GetWindowThreadProcessId(window, &processId);
    if (processId == 0 || !isBrowserProcess(processId)) return TRUE;
    auto* windows = reinterpret_cast<std::vector<HWND>*>(parameter);
    windows->push_back(window);
    return TRUE;
}

std::vector<HWND> robloxWindows() {
    std::vector<HWND> windows;
    EnumWindows(collectRobloxWindow, reinterpret_cast<LPARAM>(&windows));
    std::sort(windows.begin(), windows.end(),
              [](HWND left, HWND right) {
                  DWORD leftId = 0;
                  DWORD rightId = 0;
                  GetWindowThreadProcessId(left, &leftId);
                  GetWindowThreadProcessId(right, &rightId);
                  return leftId < rightId;
              });
    windows.erase(std::unique(windows.begin(), windows.end()), windows.end());
    return windows;
}

std::vector<HWND> youtubeWindows() {
    std::vector<HWND> windows;
    EnumWindows(collectYoutubeWindow, reinterpret_cast<LPARAM>(&windows));
    return windows;
}

bool captureClient(HWND window, CapturedFrame& frame, bool foreground = false) {
    return window_capture::captureWindowFrame(window, frame, foreground);
}

bool captureDesktop(CapturedFrame& frame) {
    return window_capture::captureDesktopFrame(frame);
}

bool loadEdenReferenceFrame(CapturedFrame& frame) {
    static const bool gdiplusReady = [] {
        Gdiplus::GdiplusStartupInput input;
        static ULONG_PTR token = 0;
        return Gdiplus::GdiplusStartup(&token, &input, nullptr) ==
               Gdiplus::Ok;
    }();
    if (!gdiplusReady) return false;

#ifdef OVERTURE_SINGLE_FILE
    auto path = runtime_files::directory();
#else
    wchar_t executable[MAX_PATH * 2]{};
    const DWORD length =
        GetModuleFileNameW(nullptr, executable, std::size(executable));
    if (length == 0 || length >= std::size(executable)) return false;
    std::filesystem::path path(std::wstring(executable, length));
    path.remove_filename();
#endif
    path /= L"test-assets";
    path /= L"eden-reference.png";

    Gdiplus::Bitmap bitmap(path.c_str());
    if (bitmap.GetLastStatus() != Gdiplus::Ok) return false;
    const UINT width = bitmap.GetWidth();
    const UINT height = bitmap.GetHeight();
    if (width < 64 || height < 64) return false;

    Gdiplus::Rect rectangle(0, 0, static_cast<INT>(width),
                            static_cast<INT>(height));
    Gdiplus::BitmapData data{};
    if (bitmap.LockBits(&rectangle, Gdiplus::ImageLockModeRead,
                        PixelFormat32bppARGB, &data) != Gdiplus::Ok) {
        return false;
    }

    frame.width = static_cast<int>(width);
    frame.height = static_cast<int>(height);
    frame.pixels.resize(static_cast<size_t>(width) * height * 4);
    const int stride = data.Stride;
    const int absoluteStride = std::abs(stride);
    for (UINT y = 0; y < height; ++y) {
        const auto* source =
            static_cast<const std::uint8_t*>(data.Scan0) +
            static_cast<size_t>(stride >= 0 ? y : height - 1 - y) *
                absoluteStride;
        std::copy_n(source, static_cast<size_t>(width) * 4,
                    frame.pixels.data() + static_cast<size_t>(y) * width * 4);
    }
    bitmap.UnlockBits(&data);
    return true;
}

struct SyntheticWindowState {
    CapturedFrame referenceFrame;
    std::uint32_t presentGeneration = 0;
};

void paintPresentTick(HDC dc, std::uint32_t generation) {
    // FillRect, not a 2x2 blit: a covered window only submits a WGC frame when
    // the paint changes a block DWM will actually composite.
    const bool alternate = (generation & 1u) != 0;
    HBRUSH brush = CreateSolidBrush(alternate ? RGB(12, 0, 0) : RGB(0, 0, 12));
    const RECT corner{0, 0, 16, 16};
    FillRect(dc, &corner, brush);
    DeleteObject(brush);
}

void paintSyntheticClient(HDC dc, const SyntheticWindowState& state, int width,
                          int height) {
    const CapturedFrame& frame = state.referenceFrame;
    if (width < 2 || height < 2 || frame.pixels.empty()) return;
    // Nearest-neighbor keeps the Eden dark/white gates. The default
    // black-and-white stretch mode does not.
    SetStretchBltMode(dc, COLORONCOLOR);
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = frame.width;
    info.bmiHeader.biHeight = -frame.height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    StretchDIBits(dc, 0, 0, width, height, 0, 0, frame.width, frame.height,
                  frame.pixels.data(), &info, DIB_RGB_COLORS, SRCCOPY);
    paintPresentTick(dc, state.presentGeneration);
}

LRESULT CALLBACK syntheticWindowProcedure(HWND window, UINT message,
                                          WPARAM wParam, LPARAM lParam) {
    if (message == WM_NCCREATE) {
        auto* create = reinterpret_cast<CREATESTRUCTW*>(lParam);
        SetWindowLongPtrW(
            window, GWLP_USERDATA,
            reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    }
    if (message == WM_ERASEBKGND) return 1;
    if (message == kSyntheticPresentMessage) {
        auto* state = reinterpret_cast<SyntheticWindowState*>(
            GetWindowLongPtrW(window, GWLP_USERDATA));
        if (state) ++state->presentGeneration;
        InvalidateRect(window, nullptr, FALSE);
        UpdateWindow(window);
        DwmFlush();
        return 0;
    }
    if (message == WM_PAINT) {
        PAINTSTRUCT paint{};
        HDC dc = BeginPaint(window, &paint);
        auto* state = reinterpret_cast<SyntheticWindowState*>(
            GetWindowLongPtrW(window, GWLP_USERDATA));
        if (state) {
            RECT client{};
            GetClientRect(window, &client);
            paintSyntheticClient(dc, *state, client.right, client.bottom);
        }
        EndPaint(window, &paint);
        return 0;
    }
    if (message == WM_DESTROY) {
        SetWindowLongPtrW(window, GWLP_USERDATA, 0);
        return 0;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

bool ensureSyntheticWindowClass() {
    static std::once_flag registration;
    static bool registered = false;
    std::call_once(registration, [] {
        WNDCLASSW windowClass{};
        windowClass.lpfnWndProc = syntheticWindowProcedure;
        windowClass.hInstance = GetModuleHandleW(nullptr);
        windowClass.lpszClassName = L"OvertureSyntheticEden";
        windowClass.hCursor =
            LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
        registered = RegisterClassW(&windowClass) != 0 ||
                     GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
    });
    return registered;
}

bool createSyntheticWindows(SyntheticWindowState& state, HWND& target,
                            HWND& cover) {
    if (!ensureSyntheticWindowClass()) return false;
    const HINSTANCE instance = GetModuleHandleW(nullptr);
    constexpr int kTestWidth = 800;
    const int testHeight = std::max(
        64, static_cast<int>(kTestWidth * state.referenceFrame.height /
                             static_cast<double>(state.referenceFrame.width)));
    target = CreateWindowExW(
        WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, L"OvertureSyntheticEden",
        L"Overture Synthetic Eden Test", WS_POPUP, 80, 80, kTestWidth,
        testHeight, nullptr, nullptr, instance, &state);
    if (!target) return false;
    ShowWindow(target, SW_SHOWNOACTIVATE);
    UpdateWindow(target);

    cover = CreateWindowExW(
        WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE, L"STATIC", nullptr,
        WS_POPUP | WS_VISIBLE | SS_BLACKRECT, 80, 80, kTestWidth, testHeight,
        nullptr, nullptr, instance, nullptr);
    if (!cover) {
        DestroyWindow(target);
        target = nullptr;
        return false;
    }
    SetWindowPos(cover, HWND_TOPMOST, 80, 80, kTestWidth, testHeight,
                 SWP_SHOWWINDOW | SWP_NOACTIVATE);
    return true;
}

void pumpSyntheticMessages() {
    MSG message{};
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
}

struct SyntheticWindowThread {
    SyntheticWindowState* state = nullptr;
    HWND target = nullptr;
    HWND cover = nullptr;
    std::atomic<bool> ready{false};
    std::atomic<bool> failed{false};
    std::atomic<DWORD> threadId{0};
};

void syntheticWindowThreadMain(SyntheticWindowThread& thread) {
    thread.threadId.store(GetCurrentThreadId());
    MSG message{};
    PeekMessageW(&message, nullptr, WM_USER, WM_USER, PM_NOREMOVE);
    if (!thread.state ||
        !createSyntheticWindows(*thread.state, thread.target, thread.cover)) {
        thread.failed.store(true, std::memory_order_release);
        return;
    }
    thread.ready.store(true, std::memory_order_release);
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    if (thread.cover) {
        DestroyWindow(thread.cover);
        thread.cover = nullptr;
    }
    if (thread.target) {
        DestroyWindow(thread.target);
        thread.target = nullptr;
    }
}

using eden::darkRatio;
using eden::whiteRatio;
using eden::matchesVisual;

CapturedFrame cropFrame(const CapturedFrame& source, double left, double top,
                        double right, double bottom) {
    const int x0 = std::max(0, static_cast<int>(source.width * left));
    const int y0 = std::max(0, static_cast<int>(source.height * top));
    const int x1 = std::min(source.width, static_cast<int>(source.width * right));
    const int y1 =
        std::min(source.height, static_cast<int>(source.height * bottom));
    CapturedFrame result;
    result.width = x1 - x0;
    result.height = y1 - y0;
    if (result.width <= 0 || result.height <= 0) return result;
    result.pixels.resize(static_cast<size_t>(result.width) * result.height * 4);
    for (int y = 0; y < result.height; ++y) {
        const size_t sourceOffset =
            (static_cast<size_t>(y + y0) * source.width + x0) * 4;
        const size_t resultOffset =
            static_cast<size_t>(y) * result.width * 4;
        std::copy_n(source.pixels.data() + sourceOffset,
                    static_cast<size_t>(result.width) * 4,
                    result.pixels.data() + resultOffset);
    }
    return result;
}

bool matchesYoutubeEden(const CapturedFrame& frame, std::string& metrics) {
    // A browser window includes tabs, the address bar, and sometimes related
    // video controls. Try the full client and common 16:9 player placements.
    constexpr double regions[][4] = {
        {0.0, 0.0, 1.0, 1.0},
        {0.0, 0.00, 1.0, 0.78},
        {0.0, 0.05, 1.0, 0.80},
        {0.0, 0.08, 1.0, 0.82},
        {0.0, 0.10, 1.0, 0.90},
        {0.02, 0.10, 0.98, 0.90},
        {0.0, 0.15, 1.0, 1.0},
        {0.0, 0.20, 1.0, 1.0},
    };
    double bestScore = -1.0;
    std::string bestMetrics;
    for (const auto& region : regions) {
        CapturedFrame candidate =
            cropFrame(frame, region[0], region[1], region[2], region[3]);
        if (candidate.width < 64 || candidate.height < 64) continue;
        const double dark = darkRatio(candidate);
        const double mouth = whiteRatio(candidate, 0.20, 0.18, 0.80, 0.78);
        const double caption =
            whiteRatio(candidate, 0.02, 0.55, 0.98, 0.98);
        const double score = dark + mouth * 2.0 + caption * 4.0;
        const std::string candidateMetrics =
            "dark=" + std::to_string(dark) + ", mouth=" +
            std::to_string(mouth) + ", caption=" + std::to_string(caption);
        if (score > bestScore) {
            bestScore = score;
            bestMetrics = candidateMetrics;
        }
        // Browser chrome and canvas margins change the relative vertical
        // position, so use a slightly wider text region than Roblox capture.
        if (dark >= 0.65 && mouth >= 0.02 && caption >= 0.0015) {
            metrics = candidateMetrics;
            return true;
        }
    }
    metrics = bestMetrics.empty() ? "no usable crop" : bestMetrics;
    return false;
}

const char* captureStateName(window_capture::CaptureState state) {
    switch (state) {
        case window_capture::CaptureState::Live:
            return "Live";
        case window_capture::CaptureState::Stale:
            return "Stale";
        case window_capture::CaptureState::Blank:
            return "Blank";
        case window_capture::CaptureState::Unavailable:
            return "Unavailable";
        case window_capture::CaptureState::Minimized:
            return "Minimized";
        case window_capture::CaptureState::Closed:
            return "Closed";
    }
    return "Unknown";
}

}  // namespace

EdenDetector::~EdenDetector() {
    stop();
}

bool EdenDetector::start(const EdenDetectorSettings& input,
                         DebugCallback onDebug,
                         DetectedCallback onDetected) {
    EdenDetectorSettings settings = input;
    settings.scanIntervalMs =
        std::clamp(settings.scanIntervalMs, kMinScanIntervalMs,
                   kMaxScanIntervalMs);
    settings.cooldownSeconds =
        std::clamp(settings.cooldownSeconds, kMinCooldownSeconds,
                   kMaxCooldownSeconds);

    std::lock_guard<std::mutex> lock(mutex_);
    if (worker_.joinable()) return false;
    stopRequested_ = false;
    running_.store(true);
    worker_ = std::thread(&EdenDetector::run, this, settings,
                          std::move(onDebug), std::move(onDetected), false,
                          false);
    return true;
}

bool EdenDetector::startDesktopTest(const EdenDetectorSettings& input,
                                    DebugCallback onDebug,
                                    DetectedCallback onDetected) {
    EdenDetectorSettings settings = input;
    settings.scanIntervalMs =
        std::clamp(settings.scanIntervalMs, kMinScanIntervalMs,
                   kMaxScanIntervalMs);
    settings.cooldownSeconds =
        std::clamp(settings.cooldownSeconds, kMinCooldownSeconds,
                   kMaxCooldownSeconds);

    std::lock_guard<std::mutex> lock(mutex_);
    if (worker_.joinable()) return false;
    stopRequested_ = false;
    running_.store(true);
    worker_ = std::thread(&EdenDetector::run, this, settings,
                          std::move(onDebug), std::move(onDetected), true,
                          false);
    return true;
}

bool EdenDetector::startSyntheticTest(const EdenDetectorSettings& input,
                                      DebugCallback onDebug,
                                      DetectedCallback onDetected) {
    EdenDetectorSettings settings = input;
    settings.scanIntervalMs =
        std::clamp(settings.scanIntervalMs, kMinScanIntervalMs,
                   kMaxScanIntervalMs);
    settings.cooldownSeconds =
        std::clamp(settings.cooldownSeconds, kMinCooldownSeconds,
                   kMaxCooldownSeconds);

    std::lock_guard<std::mutex> lock(mutex_);
    if (worker_.joinable()) return false;
    stopRequested_ = false;
    running_.store(true);
    worker_ = std::thread(&EdenDetector::run, this, settings,
                          std::move(onDebug), std::move(onDetected), false,
                          true);
    return true;
}

void EdenDetector::requestStop() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopRequested_ = true;
    }
    robloxInputCoordinator().cancelForOwner(
        static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(this)));
    wakeup_.notify_all();
}

void EdenDetector::stop() {
    requestStop();
    if (worker_.joinable()) worker_.join();
    running_.store(false);
}

void EdenDetector::run(EdenDetectorSettings settings,
                       DebugCallback onDebug,
                       DetectedCallback onDetected,
                       bool desktopTest,
                       bool syntheticTest) {
    const std::uint64_t inputOwnerId =
        static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(this));
    const auto debug = [&](const std::string& message) {
        if (onDebug) onDebug(message);
    };
    debug(std::string("worker started; mode=") +
          (desktopTest ? "desktop YouTube test"
                       : syntheticTest ? "synthetic Eden test"
                                       : "all Roblox clients") +
          ", scanIntervalMs=" +
          std::to_string(settings.scanIntervalMs));
    if (!desktopTest && !syntheticTest) {
        debug(window_capture::backgroundCaptureAvailable()
                  ? "WGC helper available; background capture enabled"
                  : "WGC helper unavailable; using legacy capture fallback");
    }

    struct MatchState {
        DWORD processId = 0;
        int consecutiveMatches = 0;
        ULONGLONG cooldownUntil = 0;
        eden::ObservationState observations;
        ULONGLONG lastFallbackAt = 0;
        ULONGLONG nextScanAt = 0;
        eden::VisualEvidence visual;
        int width = 0;
        int height = 0;
        bool backgroundSource = false;
        window_capture::CaptureState captureState =
            window_capture::CaptureState::Unavailable;
    };
    std::map<HWND, MatchState> states;
    std::map<HWND, ULONGLONG> lastDebugAt;
    std::vector<HWND> windows;
    ULONGLONG nextDiscoveryAt = 0;
    ULONGLONG lastGlobalFallbackAt = 0;
    constexpr ULONGLONG kFallbackCooldownMs = 4000;
    auto recordFor = [&](MatchState& state, bool matches, ULONGLONG now,
                         int clientCount) {
        return eden::recordObservation(
            state.observations, matches, now,
            eden::maxObservationGapMs(settings.scanIntervalMs, clientCount));
    };
    size_t lastWindowCount = static_cast<size_t>(-1);
    size_t lastTestWindowCount = static_cast<size_t>(-1);
    SyntheticWindowState syntheticState;
    SyntheticWindowThread syntheticUi;
    std::thread syntheticUiThread;
    HWND syntheticTarget = nullptr;
    ULONGLONG lastSyntheticCaptureLogAt = 0;
    ULONGLONG lastSyntheticFrameLogAt = 0;
    ULONGLONG lastSyntheticPresentLogAt = 0;
    enum class SyntheticOutcome { None, Passed, Failed };
    SyntheticOutcome syntheticOutcome = SyntheticOutcome::None;
    const ULONGLONG syntheticDeadline = GetTickCount64() + 20000;
    // Each tick presents a new corner so covered WGC can deliver a frame.
    // After one real Live frame, a later Stale read with no error still means
    // that frame is on screen. Confirmation keeps sampling it. The in-memory
    // reference is never treated as a capture.
    CapturedFrame syntheticHeldFrame;
    bool syntheticHeldFrameValid = false;
    bool syntheticCaptureArmed = false;
    if (syntheticTest) {
        syntheticOutcome = SyntheticOutcome::Failed;
        if (!window_capture::backgroundCaptureAvailable()) {
            debug("SYNTHETIC EDEN TEST FAILED: OvertureCaptureHelper.exe is "
                  "missing beside the macro; covered-window capture cannot be "
                  "tested");
        } else if (!loadEdenReferenceFrame(syntheticState.referenceFrame)) {
            debug("SYNTHETIC EDEN TEST FAILED: synthetic Eden reference image "
                  "is missing or unreadable: "
                  "test-assets\\eden-reference.png");
        } else {
            syntheticUi.state = &syntheticState;
            syntheticUiThread = std::thread(syntheticWindowThreadMain,
                                            std::ref(syntheticUi));
            const ULONGLONG readyDeadline = GetTickCount64() + 3000;
            while (!syntheticUi.ready.load(std::memory_order_acquire) &&
                   !syntheticUi.failed.load(std::memory_order_acquire)) {
                bool stop = false;
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    stop = stopRequested_;
                }
                if (stop || GetTickCount64() >= readyDeadline) break;
                Sleep(10);
            }
            if (syntheticUi.ready.load(std::memory_order_acquire)) {
                syntheticTarget = syntheticUi.target;
                debug("synthetic test window is covered; requiring live WGC "
                      "frames (in-memory PNG fallback is disabled)");
                syntheticOutcome = SyntheticOutcome::None;
            } else {
                debug("SYNTHETIC EDEN TEST FAILED: could not create its test "
                      "windows");
            }
        }
    }
    for (;;) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (stopRequested_) break;
        }
        const ULONGLONG tickStarted = GetTickCount64();
        if (!desktopTest && !syntheticTest && tickStarted >= nextDiscoveryAt) {
            windows = robloxWindows();
            nextDiscoveryAt = tickStarted + 1000;
        }
        if (!desktopTest && !syntheticTest &&
            windows.size() != lastWindowCount) {
            debug("Roblox clients visible to detector: " +
                  std::to_string(windows.size()) + ", target per-client scan=" +
                  std::to_string(eden::scheduledScanIntervalMs(
                      settings.scanIntervalMs, static_cast<int>(windows.size()))) +
                  "ms (bounded 20 scans/s total)");
            lastWindowCount = windows.size();
        }
        std::set<HWND> seen;
        if (syntheticTest && syntheticOutcome == SyntheticOutcome::Failed) {
            break;
        }
        if (syntheticTest) {
            if (GetTickCount64() >= syntheticDeadline) {
                debug("SYNTHETIC EDEN TEST FAILED: no live covered-window WGC "
                      "frames were confirmed before timeout");
                syntheticOutcome = SyntheticOutcome::Failed;
                break;
            }
            // StartCapture does not replay a present that already finished.
            // Open the session, then paint the next corner on the window
            // thread. That thread has to keep pumping; this worker blocks
            // inside the capture call.
            if (!syntheticCaptureArmed) {
                window_capture::ProcessCaptureResult warmup;
                if (window_capture::captureProcessFrame(
                        GetCurrentProcessId(), syntheticTarget, warmup,
                        kSyntheticSessionOpenTimeoutMs)) {
                    syntheticCaptureArmed = true;
                }
            }
            // Post the tick, then leave this thread free long enough for the
            // window thread to paint and for WGC to observe that present.
            // Capturing on this thread during the paint does not see it.
            if (!PostMessageW(syntheticTarget, kSyntheticPresentMessage, 0, 0)) {
                const ULONGLONG logNow = GetTickCount64();
                if (logNow >= lastSyntheticPresentLogAt + 1000) {
                    debug("synthetic window present failed, hr=0x" +
                          std::to_string(static_cast<std::uint32_t>(
                              GetLastError())));
                    lastSyntheticPresentLogAt = logNow;
                }
            }
            Sleep(kSyntheticPresentSettleMs);

            MatchState& state = states[syntheticTarget];
            CapturedFrame frame;
            bool frameAvailable = false;
            window_capture::ProcessCaptureResult capture;
            const std::uint32_t captureTimeoutMs = syntheticHeldFrameValid
                                                       ? kSyntheticCaptureTimeoutMs
                                                       : kSyntheticStartupCaptureTimeoutMs;
            const bool completed = window_capture::captureProcessFrame(
                GetCurrentProcessId(), syntheticTarget, capture,
                captureTimeoutMs);
            const bool staticCoveredFrame =
                syntheticHeldFrameValid && completed &&
                capture.state == window_capture::CaptureState::Stale &&
                capture.hresult == 0 && capture.frame.pixels.empty() &&
                IsWindow(syntheticTarget);
            if (completed &&
                capture.state == window_capture::CaptureState::Live &&
                capture.fresh && !capture.frame.pixels.empty()) {
                syntheticHeldFrame = capture.frame;
                syntheticHeldFrameValid = true;
                frame = std::move(capture.frame);
                frameAvailable = true;
                const ULONGLONG logNow = GetTickCount64();
                if (logNow >= lastSyntheticFrameLogAt + 1000) {
                    debug("synthetic WGC frame: Live, fresh=" +
                          std::to_string(capture.frameId));
                    lastSyntheticFrameLogAt = logNow;
                }
            } else if (staticCoveredFrame) {
                frame = syntheticHeldFrame;
                frameAvailable = true;
                const ULONGLONG logNow = GetTickCount64();
                if (logNow >= lastSyntheticCaptureLogAt + 1000) {
                    debug("synthetic WGC frame unchanged; reusing the last "
                          "live covered frame");
                    lastSyntheticCaptureLogAt = logNow;
                }
            } else {
                const ULONGLONG logNow = GetTickCount64();
                if (logNow >= lastSyntheticCaptureLogAt + 1000) {
                    debug("synthetic WGC state=" +
                          std::string(captureStateName(capture.state)) +
                          ", hr=0x" +
                          std::to_string(
                              static_cast<std::uint32_t>(capture.hresult)) +
                          "; waiting for a live covered-window frame");
                    lastSyntheticCaptureLogAt = logNow;
                }
            }

            if (frameAvailable) {
                std::string metrics;
                const bool matches = matchesVisual(frame, metrics);
                const ULONGLONG now = GetTickCount64();
                const auto [matchingFrames, sampledFrames] =
                    recordFor(state, matches, now, 1);
                if (now >= lastDebugAt[syntheticTarget] + 500) {
                    debug("synthetic Eden frame match=" +
                          std::string(matches ? "yes" : "no") +
                          ", recent=" + std::to_string(matchingFrames) + "/" +
                          std::to_string(sampledFrames) + ": " + metrics);
                    lastDebugAt[syntheticTarget] = now;
                }
                if (eden::temporalConfirmationReached(state.observations, now,
                                                      matchingFrames,
                                                      sampledFrames)) {
                    if (onDetected) {
                        std::vector<std::uint8_t> png;
                        if (!window_capture::encodeFramePng(frame, png)) {
                            debug("synthetic Eden screenshot PNG encoding failed");
                        }
                        onDetected("Synthetic Eden test confirmed",
                                   syntheticTarget, png);
                    }
                    debug("SYNTHETIC EDEN TEST PASSED");
                    syntheticOutcome = SyntheticOutcome::Passed;
                    break;
                }
            }
        } else if (desktopTest) {
            const std::vector<HWND> testWindows = youtubeWindows();
            if (testWindows.size() != lastTestWindowCount) {
                debug("YouTube browser windows found: " +
                      std::to_string(testWindows.size()));
                lastTestWindowCount = testWindows.size();
            }
            if (!testWindows.empty()) {
                for (HWND window : testWindows) {
                    seen.insert(window);
                    CapturedFrame frame;
                    const ULONGLONG captureNow = GetTickCount64();
                    if (!captureClient(window, frame)) {
                        if (captureNow >= lastDebugAt[window] + 2000) {
                            DWORD processId = 0;
                            GetWindowThreadProcessId(window, &processId);
                            debug("YouTube window PID " +
                                  std::to_string(processId) +
                                  " capture failed");
                            lastDebugAt[window] = captureNow;
                        }
                        continue;
                    }
                    std::string metrics;
                    MatchState& state = states[window];
                    if (!matchesYoutubeEden(frame, metrics)) {
                        state.consecutiveMatches = 0;
                        if (captureNow >= lastDebugAt[window] + 2000) {
                            DWORD processId = 0;
                            GetWindowThreadProcessId(window, &processId);
                            debug("YouTube window PID " + std::to_string(processId) +
                                  " no Eden match (" +
                                  std::to_string(frame.width) + "x" +
                                  std::to_string(frame.height) + "): " +
                                  metrics);
                            lastDebugAt[window] = captureNow;
                        }
                        continue;
                    }
                    ++state.consecutiveMatches;
                    DWORD processId = 0;
                    GetWindowThreadProcessId(window, &processId);
                    const ULONGLONG now = GetTickCount64();
                    if (state.consecutiveMatches <= 2 ||
                        now >= lastDebugAt[window] + 1000) {
                        debug("YouTube window PID " + std::to_string(processId) +
                              " visual match: " + metrics +
                              ", consecutive=" +
                              std::to_string(state.consecutiveMatches));
                        lastDebugAt[window] = now;
                    }
                    if (state.consecutiveMatches >= 2 &&
                        now >= state.cooldownUntil) {
                        state.cooldownUntil =
                            now + static_cast<ULONGLONG>(
                                      settings.cooldownSeconds) *
                                      1000;
                        if (onDetected) {
                            std::vector<std::uint8_t> png;
                            window_capture::encodeFramePng(frame, png);
                            onDetected(
                                "Eden cutscene confirmed in YouTube window",
                                window, png);
                        }
                        debug("EDEN TEST MATCHED in YouTube window; cooldown "
                              "started");
                        state.consecutiveMatches = 0;
                    }
                }
                for (auto iterator = states.begin(); iterator != states.end();) {
                    if (iterator->first != nullptr &&
                        seen.find(iterator->first) == seen.end()) {
                        lastDebugAt.erase(iterator->first);
                        iterator = states.erase(iterator);
                    } else {
                        ++iterator;
                    }
                }
            } else {
                states.clear();
                CapturedFrame frame;
                if (captureDesktop(frame)) {
                    std::string metrics;
                    MatchState& state = states[nullptr];
                    if (matchesVisual(frame, metrics)) {
                        ++state.consecutiveMatches;
                        const ULONGLONG now = GetTickCount64();
                        if (state.consecutiveMatches <= 2 ||
                            now >= lastDebugAt[nullptr] + 1000) {
                            debug("desktop fallback visual match: " + metrics +
                                  ", consecutive=" +
                                  std::to_string(state.consecutiveMatches));
                            lastDebugAt[nullptr] = now;
                        }
                        if (state.consecutiveMatches >= 2 &&
                            now >= state.cooldownUntil) {
                            state.cooldownUntil =
                                now + static_cast<ULONGLONG>(
                                          settings.cooldownSeconds) *
                                          1000;
                            if (onDetected) {
                                std::vector<std::uint8_t> png;
                                window_capture::encodeFramePng(frame, png);
                                onDetected(
                                    "Eden cutscene confirmed in desktop test",
                                    nullptr, png);
                            }
                            debug("EDEN TEST MATCHED in desktop fallback; "
                                  "cooldown started");
                            state.consecutiveMatches = 0;
                        }
                    } else {
                        state.consecutiveMatches = 0;
                    }
                }
            }
        } else {
            for (HWND window : windows) seen.insert(window);
            const int clientCount = static_cast<int>(windows.size());
            std::vector<ULONGLONG> deadlines;
            for (HWND window : windows) {
                auto& state = states[window];
                DWORD pid = 0;
                GetWindowThreadProcessId(window, &pid);
                if (account_automation::gate().isBlocked(
                        pid, window_capture::processCreationFileTime(pid))) {
                    state.consecutiveMatches = 0;
                    state.visual = {};
                    deadlines.push_back(tickStarted + 1000);
                    continue;
                }
                deadlines.push_back(std::max(state.nextScanAt, state.cooldownUntil));
            }
            const size_t selected = eden::nextDueSource(deadlines, tickStarted);
            DWORD selectedProcessId = 0;
            if (selected < windows.size()) {
                GetWindowThreadProcessId(windows[selected], &selectedProcessId);
            }
            if (selected < windows.size() && isRobloxProcess(selectedProcessId)) {
                const HWND window = windows[selected];
                const DWORD processId = selectedProcessId;
                MatchState& state = states[window];
                if (state.processId != 0 && state.processId != processId) {
                    state = MatchState{};
                }
                state.processId = processId;
                const ULONGLONG captureStarted = GetTickCount64();
                const window_capture::CaptureState previousCaptureState =
                    state.captureState;
                CapturedFrame frame;
                bool fresh = false;
                bool havePixels = false;
                bool unchanged = false;
                bool backgroundSource = false;
                window_capture::ProcessCaptureResult background;
                window_capture::CaptureState captureState =
                    window_capture::CaptureState::Unavailable;
                if (window_capture::backgroundCaptureAvailable()) {
                    window_capture::captureProcessFrame(
                        processId, window, background, 100,
                        state.visual.valid ? wgc::kCaptureFlagOmitUnchangedPixels : 0);
                    captureState = background.state;
                    state.captureState = captureState;
                    if (captureState == window_capture::CaptureState::Live) {
                        frame = std::move(background.frame);
                        backgroundSource = true;
                        fresh = background.fresh &&
                            background.window == reinterpret_cast<std::uint64_t>(window);
                        unchanged = background.unchanged ||
                                    (fresh && frame.pixels.empty());
                        havePixels = fresh && !frame.pixels.empty();
                    } else if (captureState ==
                                   window_capture::CaptureState::Closed) {
                        state.observations.recent.clear();
                        state.observations.lastAt = 0;
                        state.consecutiveMatches = 0;
                        state.visual = {};
                    } else if ((captureState ==
                                    window_capture::CaptureState::Stale ||
                                captureState ==
                                    window_capture::CaptureState::Blank) &&
                               previousCaptureState !=
                                   window_capture::CaptureState::Live &&
                               GetTickCount64() >= lastGlobalFallbackAt + 1000 &&
                               GetTickCount64() >=
                                   state.lastFallbackAt + kFallbackCooldownMs) {
                        lastGlobalFallbackAt = GetTickCount64();
                        state.lastFallbackAt = GetTickCount64();
                        InputTask fallbackTask;
                        fallbackTask.kind = InputTaskKind::CaptureFallback;
                        fallbackTask.processId = processId;
                        fallbackTask.window = window;
                        fallbackTask.ownerId = inputOwnerId;
                        fallbackTask.action =
                            [&frame, window](const InputTaskContext& context) {
                                const HWND original = GetForegroundWindow();
                                auto restoreOriginal = [&] {
                                    if (GetForegroundWindow() == window &&
                                        original && original != window &&
                                        IsWindow(original)) {
                                        SetForegroundWindow(original);
                                    }
                                };
                                if (context.cancelled() ||
                                    !RobloxInputCoordinator::focusWindow(
                                        window)) {
                                    return false;
                                }
                                if (!context.canInput()) {
                                    // Focus was already moved; give it back.
                                    restoreOriginal();
                                    return false;
                                }
                                const bool captured =
                                    captureClient(window, frame, true) ||
                                    window_capture::
                                        captureForegroundDesktopFrame(window,
                                                                      frame);
                                restoreOriginal();
                                return captured;
                            };
                        if (robloxInputCoordinator().run(
                                std::move(fallbackTask))) {
                            fresh = true;
                            havePixels = !frame.pixels.empty();
                        }
                    }
                } else if (captureClient(window, frame, false)) {
                    captureState = window_capture::CaptureState::Live;
                    state.captureState = captureState;
                    fresh = true;
                    havePixels = !frame.pixels.empty();
                }

                const ULONGLONG capturedAt = GetTickCount64();
                if (fresh && (state.width != frame.width ||
                              state.height != frame.height ||
                              state.backgroundSource != backgroundSource)) {
                    state.observations = {};
                    state.visual = {};
                    state.width = frame.width;
                    state.height = frame.height;
                    state.backgroundSource = backgroundSource;
                }
                bool known = false;
                bool matches = false;
                std::string metrics;
                if (fresh && unchanged &&
                    state.visual.canReuse(background.contentHash, background.frameId,
                                          background.qpc, frame.width, frame.height)) {
                    known = true;
                    matches = state.visual.matches;
                    state.visual.frameId = background.frameId;
                    state.visual.qpc = background.qpc;
                    metrics = "unchanged delivered pixels; reused verdict";
                } else if (fresh && havePixels && eden::validFrame(frame)) {
                    if (backgroundSource && state.visual.valid &&
                        (background.frameId <= state.visual.frameId ||
                         background.qpc <= state.visual.qpc)) {
                        // Helper restart or an out-of-order sample: start fresh evidence.
                        state.observations = {};
                    }
                    matches = matchesVisual(frame, metrics);
                    known = true;
                    state.visual = {backgroundSource, matches, background.contentHash,
                                    background.frameId, background.qpc,
                                    frame.width, frame.height};
                } else {
                    // Another screenshot consumer can change the helper's last
                    // delivered frame. Ask for pixels again rather than guessing.
                    state.visual = {};
                    metrics = "Eden result unknown; requesting pixels next scan";
                    if (state.observations.lastAt != 0 &&
                        capturedAt - state.observations.lastAt >
                            static_cast<ULONGLONG>(
                                eden::maxObservationGapMs(settings.scanIntervalMs,
                                                          clientCount))) {
                        state.observations = {};
                    }
                }
                const auto counts = known
                    ? recordFor(state, matches, capturedAt, clientCount)
                    : eden::countObservations(state.observations);
                state.consecutiveMatches = counts.first;
                if (capturedAt >= lastDebugAt[window] + 1000) {
                    debug("Roblox PID " + std::to_string(processId) +
                          " capture=" + captureStateName(captureState) +
                          ", captureMs=" + std::to_string(capturedAt - captureStarted) +
                          ", matchMs=" + std::to_string(GetTickCount64() - capturedAt) +
                          ", recent=" + std::to_string(counts.first) + "/" +
                          std::to_string(counts.second) + ": " + metrics);
                    lastDebugAt[window] = capturedAt;
                }
                if (known && matches && eden::temporalConfirmationReached(
                        state.observations, capturedAt, counts.first, counts.second) &&
                    capturedAt >= state.cooldownUntil) {
                    state.cooldownUntil = capturedAt +
                        static_cast<ULONGLONG>(settings.cooldownSeconds) * 1000;
                    if (onDetected) {
                        std::vector<std::uint8_t> png;
                        window_capture::encodeFramePng(frame, png);
                        onDetected("Eden cutscene confirmed in Roblox PID " +
                                       std::to_string(processId), window, png);
                    }
                    debug("EDEN DETECTED in Roblox PID " + std::to_string(processId) +
                          "; temporal confirmation passed");
                    state.observations = {};
                    state.visual = {};
                    state.consecutiveMatches = 0;
                }
                state.nextScanAt = eden::nextScanDeadline(
                    captureStarted, GetTickCount64(),
                    eden::scheduledScanIntervalMs(settings.scanIntervalMs,
                                                   clientCount, known && matches));
            } else if (selected < windows.size()) {
                // Enumeration is cached; never capture a recycled HWND that
                // now belongs to a different application.
                states.erase(windows[selected]);
                lastDebugAt.erase(windows[selected]);
                windows.erase(windows.begin() + selected);
                nextDiscoveryAt = GetTickCount64() + 1000;
            }
            for (auto iterator = states.begin(); iterator != states.end();) {
                if (iterator->first != nullptr &&
                    seen.find(iterator->first) == seen.end()) {
                    lastDebugAt.erase(iterator->first);
                    iterator = states.erase(iterator);
                } else {
                    ++iterator;
                }
            }
        }

        ULONGLONG nextWake = tickStarted +
            (syntheticTest ? 300ull : static_cast<ULONGLONG>(settings.scanIntervalMs));
        if (!desktopTest && !syntheticTest) {
            nextWake = nextDiscoveryAt;
            for (HWND window : windows) {
                const auto& state = states[window];
                nextWake = std::min(nextWake,
                    std::max(state.nextScanAt, state.cooldownUntil));
            }
            nextWake = std::max(nextWake, tickStarted + eden::kMinimumTickMs);
        }
        const ULONGLONG finishedAt = GetTickCount64();
        const ULONGLONG waitMs = nextWake > finishedAt ? nextWake - finishedAt : 1;
        std::unique_lock<std::mutex> lock(mutex_);
        if (wakeup_.wait_for(lock, std::chrono::milliseconds(waitMs),
                             [this] { return stopRequested_; })) {
            break;
        }
    }
    if (syntheticUiThread.joinable()) {
        if (syntheticUi.threadId.load() != 0) {
            PostThreadMessageW(syntheticUi.threadId.load(), WM_QUIT, 0, 0);
        }
        syntheticUiThread.join();
    }
    syntheticTarget = nullptr;
    pumpSyntheticMessages();
    if (syntheticTest) {
        if (syntheticOutcome == SyntheticOutcome::Passed) {
            debug("synthetic test completed");
        } else if (stopRequested_) {
            debug("synthetic test cancelled");
        } else {
            debug("synthetic test failed");
        }
    }
    debug("worker stopped");
    running_.store(false);
}
