#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include <gdiplus.h>

#include "WindowCapture.hpp"

namespace {

using RawFrame = window_capture::Frame;

void cropBlankLetterbox(RawFrame& frame);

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
    return executable == L"RobloxPlayerBeta.exe";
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

bool captureFrame(HWND window, RawFrame& frame, bool maximize,
                  bool foreground, bool cropLetterbox) {
    WINDOWPLACEMENT originalPlacement{};
    originalPlacement.length = sizeof(originalPlacement);
    const bool havePlacement =
        GetWindowPlacement(window, &originalPlacement) != FALSE;
    const HWND originalForeground = GetForegroundWindow();

    auto restore = [&] {
        if ((maximize || foreground) && havePlacement) {
            SetWindowPlacement(window, &originalPlacement);
        }
        if ((maximize || foreground) && originalForeground &&
            IsWindow(originalForeground)) {
            SetForegroundWindow(originalForeground);
        }
    };

    if (maximize) {
        ShowWindow(window, SW_MAXIMIZE);
        Sleep(250);
    }
    if (foreground) {
        if (IsIconic(window)) ShowWindow(window, SW_RESTORE);
        BringWindowToTop(window);
        SetForegroundWindow(window);
        Sleep(80);
    }

    RECT client{};
    if (!GetClientRect(window, &client)) {
        restore();
        return false;
    }
    const int width = client.right - client.left;
    const int height = client.bottom - client.top;
    if (width < 64 || height < 64) {
        restore();
        return false;
    }

    HDC target = GetDC(window);
    HDC memory = target ? CreateCompatibleDC(target) : nullptr;
    HBITMAP bitmap =
        target ? CreateCompatibleBitmap(target, width, height) : nullptr;
    if (!target || !memory || !bitmap) {
        if (bitmap) DeleteObject(bitmap);
        if (memory) DeleteDC(memory);
        if (target) ReleaseDC(window, target);
        restore();
        return false;
    }

    HGDIOBJ oldBitmap = SelectObject(memory, bitmap);
    BOOL captured = PrintWindow(window, memory, PW_CLIENTONLY | 0x00000002);
    if (!captured) {
        captured = BitBlt(memory, 0, 0, width, height, target, 0, 0,
                          SRCCOPY | CAPTUREBLT);
    }
    if (captured) {
        SelectObject(memory, oldBitmap);
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = width;
        info.bmiHeader.biHeight = -height;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        frame.width = width;
        frame.height = height;
        frame.pixels.resize(static_cast<size_t>(width) * height * 4);
        if (GetDIBits(memory, bitmap, 0, static_cast<UINT>(height),
                      frame.pixels.data(), &info, DIB_RGB_COLORS) == 0) {
            captured = FALSE;
            frame.pixels.clear();
        }
    } else {
        SelectObject(memory, oldBitmap);
    }

    DeleteObject(bitmap);
    DeleteDC(memory);
    ReleaseDC(window, target);
    restore();
    if (captured && cropLetterbox) cropBlankLetterbox(frame);
    return captured != FALSE;
}

int pngEncoderClsid(CLSID& clsid) {
    UINT count = 0;
    UINT bytes = 0;
    if (Gdiplus::GetImageEncodersSize(&count, &bytes) !=
            Gdiplus::Ok ||
        bytes == 0) {
        return 0;
    }
    std::vector<std::uint8_t> storage(bytes);
    auto* encoders =
        reinterpret_cast<Gdiplus::ImageCodecInfo*>(storage.data());
    if (Gdiplus::GetImageEncoders(count, bytes, encoders) != Gdiplus::Ok) {
        return 0;
    }
    for (UINT i = 0; i < count; ++i) {
        if (std::wcscmp(encoders[i].MimeType, L"image/png") == 0) {
            clsid = encoders[i].Clsid;
            return 1;
        }
    }
    return 0;
}

bool encodePng(const RawFrame& frame, std::vector<std::uint8_t>& png) {
    static const bool gdiplusReady = [] {
        static Gdiplus::GdiplusStartupInput input;
        static ULONG_PTR token = 0;
        return Gdiplus::GdiplusStartup(&token, &input, nullptr) == Gdiplus::Ok;
    }();
    if (!gdiplusReady) return false;

    CLSID encoder{};
    if (!pngEncoderClsid(encoder)) return false;
    Gdiplus::Bitmap bitmap(frame.width, frame.height, frame.width * 4,
                           PixelFormat32bppARGB,
                           const_cast<BYTE*>(frame.pixels.data()));
    if (bitmap.GetLastStatus() != Gdiplus::Ok) return false;

    IStream* stream = nullptr;
    if (CreateStreamOnHGlobal(nullptr, TRUE, &stream) != S_OK || !stream) {
        return false;
    }
    const Gdiplus::Status saved = bitmap.Save(stream, &encoder, nullptr);
    if (saved != Gdiplus::Ok) {
        stream->Release();
        return false;
    }

    STATSTG stat{};
    LARGE_INTEGER start{};
    stream->Seek(start, STREAM_SEEK_SET, nullptr);
    if (stream->Stat(&stat, STATFLAG_NONAME) != S_OK ||
        stat.cbSize.HighPart != 0) {
        stream->Release();
        return false;
    }
    png.resize(static_cast<size_t>(stat.cbSize.LowPart));
    ULONG read = 0;
    const HRESULT result =
        stream->Read(png.data(), static_cast<ULONG>(png.size()), &read);
    stream->Release();
    if (result != S_OK && result != S_FALSE) {
        png.clear();
        return false;
    }
    png.resize(read);
    return !png.empty();
}

int jpegEncoderClsid(CLSID& clsid) {
    UINT count = 0;
    UINT bytes = 0;
    if (Gdiplus::GetImageEncodersSize(&count, &bytes) != Gdiplus::Ok ||
        bytes == 0) {
        return 0;
    }
    std::vector<std::uint8_t> storage(bytes);
    auto* encoders =
        reinterpret_cast<Gdiplus::ImageCodecInfo*>(storage.data());
    if (Gdiplus::GetImageEncoders(count, bytes, encoders) != Gdiplus::Ok) {
        return 0;
    }
    for (UINT i = 0; i < count; ++i) {
        if (std::wcscmp(encoders[i].MimeType, L"image/jpeg") == 0) {
            clsid = encoders[i].Clsid;
            return 1;
        }
    }
    return 0;
}

bool encodeJpeg(const RawFrame& frame, std::vector<std::uint8_t>& jpeg) {
    static const bool gdiplusReady = [] {
        static Gdiplus::GdiplusStartupInput input;
        static ULONG_PTR token = 0;
        return Gdiplus::GdiplusStartup(&token, &input, nullptr) == Gdiplus::Ok;
    }();
    if (!gdiplusReady) return false;

    CLSID encoder{};
    if (!jpegEncoderClsid(encoder)) return false;
    Gdiplus::Bitmap bitmap(frame.width, frame.height, frame.width * 4,
                           PixelFormat32bppARGB,
                           const_cast<BYTE*>(frame.pixels.data()));
    if (bitmap.GetLastStatus() != Gdiplus::Ok) return false;

    IStream* stream = nullptr;
    if (CreateStreamOnHGlobal(nullptr, TRUE, &stream) != S_OK || !stream) {
        return false;
    }
    ULONG quality = 90;
    Gdiplus::EncoderParameters parameters{};
    parameters.Count = 1;
    parameters.Parameter[0].Guid = Gdiplus::EncoderQuality;
    parameters.Parameter[0].Type = Gdiplus::EncoderParameterValueTypeLong;
    parameters.Parameter[0].NumberOfValues = 1;
    parameters.Parameter[0].Value = &quality;
    const Gdiplus::Status saved = bitmap.Save(stream, &encoder, &parameters);
    if (saved != Gdiplus::Ok) {
        stream->Release();
        return false;
    }

    STATSTG stat{};
    LARGE_INTEGER start{};
    stream->Seek(start, STREAM_SEEK_SET, nullptr);
    if (stream->Stat(&stat, STATFLAG_NONAME) != S_OK ||
        stat.cbSize.HighPart != 0) {
        stream->Release();
        return false;
    }
    jpeg.resize(static_cast<size_t>(stat.cbSize.LowPart));
    ULONG read = 0;
    const HRESULT result =
        stream->Read(jpeg.data(), static_cast<ULONG>(jpeg.size()), &read);
    stream->Release();
    if (result != S_OK && result != S_FALSE) {
        jpeg.clear();
        return false;
    }
    jpeg.resize(read);
    return !jpeg.empty();
}

bool nearWhite(const std::uint8_t* pixel) {
    return pixel[0] >= 250 && pixel[1] >= 250 && pixel[2] >= 250;
}

// PrintWindow can leave the real frame in the top-left of a larger bitmap
// (maximized client, or a DPI size mismatch). Drop that blank margin.
void cropBlankLetterbox(RawFrame& frame) {
    if (frame.width < 64 || frame.height < 64) return;
    const size_t need =
        static_cast<size_t>(frame.width) * frame.height * 4;
    if (frame.pixels.size() < need) return;

    const auto blankAt = [&](int x, int y) {
        return nearWhite(&frame.pixels[(static_cast<size_t>(y) * frame.width +
                                        x) *
                                       4]);
    };
    int top = 0;
    int bottom = frame.height - 1;
    int left = 0;
    int right = frame.width - 1;
    while (top < bottom) {
        bool rowBlank = true;
        for (int x = 0; x < frame.width; ++x) {
            if (!blankAt(x, top)) {
                rowBlank = false;
                break;
            }
        }
        if (!rowBlank) break;
        ++top;
    }
    while (bottom > top) {
        bool rowBlank = true;
        for (int x = 0; x < frame.width; ++x) {
            if (!blankAt(x, bottom)) {
                rowBlank = false;
                break;
            }
        }
        if (!rowBlank) break;
        --bottom;
    }
    while (left < right) {
        bool colBlank = true;
        for (int y = top; y <= bottom; ++y) {
            if (!blankAt(left, y)) {
                colBlank = false;
                break;
            }
        }
        if (!colBlank) break;
        ++left;
    }
    while (right > left) {
        bool colBlank = true;
        for (int y = top; y <= bottom; ++y) {
            if (!blankAt(right, y)) {
                colBlank = false;
                break;
            }
        }
        if (!colBlank) break;
        --right;
    }

    const int newWidth = right - left + 1;
    const int newHeight = bottom - top + 1;
    if (newWidth < 64 || newHeight < 64) return;
    if (newWidth > frame.width - 16 && newHeight > frame.height - 16) return;

    std::vector<std::uint8_t> cropped(
        static_cast<size_t>(newWidth) * newHeight * 4);
    for (int y = 0; y < newHeight; ++y) {
        const size_t source =
            (static_cast<size_t>(y + top) * frame.width + left) * 4;
        const size_t target = static_cast<size_t>(y) * newWidth * 4;
        std::copy_n(frame.pixels.data() + source,
                    static_cast<size_t>(newWidth) * 4,
                    cropped.data() + target);
    }
    frame.width = newWidth;
    frame.height = newHeight;
    frame.pixels = std::move(cropped);
}

bool greenPixel(const std::uint8_t* pixel) {
    const int red = pixel[2];
    const int green = pixel[1];
    const int blue = pixel[0];
    return green >= 150 && green > red + 45 && green > blue + 20;
}

}  // namespace

namespace window_capture {

bool encodeFramePng(const Frame& frame, std::vector<std::uint8_t>& png) {
    png.clear();
    if (frame.width <= 0 || frame.height <= 0 ||
        frame.width > 16384 || frame.height > 16384) return false;
    const std::uint64_t bytes =
        static_cast<std::uint64_t>(frame.width) * frame.height * 4;
    if (bytes > 64u * 1024u * 1024u || bytes != frame.pixels.size()) return false;
    return encodePng(frame, png);
}

bool encodeFrameJpeg(const Frame& frame, std::vector<std::uint8_t>& jpeg) {
    jpeg.clear();
    if (frame.width <= 0 || frame.height <= 0 ||
        frame.width > 16384 || frame.height > 16384) return false;
    const std::uint64_t bytes =
        static_cast<std::uint64_t>(frame.width) * frame.height * 4;
    if (bytes > 64u * 1024u * 1024u || bytes != frame.pixels.size()) return false;
    return encodeJpeg(frame, jpeg);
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

HWND likelyRobloxWindow() {
    const HWND foreground = GetForegroundWindow();
    const std::vector<HWND> windows = robloxWindows();
    if (std::find(windows.begin(), windows.end(), foreground) !=
        windows.end()) {
        return foreground;
    }
    return windows.empty() ? nullptr : windows.front();
}

int64_t processCreationFileTime(DWORD processId) {
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE,
                                 processId);
    if (!process) return 0;
    FILETIME created{};
    FILETIME exited{};
    FILETIME kernel{};
    FILETIME user{};
    const bool read =
        GetProcessTimes(process, &created, &exited, &kernel, &user) != FALSE;
    CloseHandle(process);
    if (!read) return 0;
    ULARGE_INTEGER value{};
    value.LowPart = created.dwLowDateTime;
    value.HighPart = created.dwHighDateTime;
    return static_cast<int64_t>(value.QuadPart);
}

bool isGameWindowClass(HWND window) {
    wchar_t name[64]{};
    if (GetClassNameW(window, name, 64) == 0) return false;
    return _wcsicmp(name, L"WINDOWSCLIENT") == 0;
}

HWND robloxWindowForProcess(DWORD processId,
                            int64_t expectedCreationFileTime) {
    if (processId == 0) return nullptr;
    if (expectedCreationFileTime != 0) {
        const int64_t actual = processCreationFileTime(processId);
        if (actual != 0 && actual != expectedCreationFileTime) return nullptr;
    }
    return robloxWindowForProcess(processId, robloxWindows());
}

HWND robloxWindowForProcess(DWORD processId, const std::vector<HWND>& windows,
                            bool allowMinimized) {
    if (processId == 0) return nullptr;
    HWND best = nullptr;
    long long bestScore = -1;
    for (const HWND window : windows) {
        DWORD windowProcessId = 0;
        GetWindowThreadProcessId(window, &windowProcessId);
        if (windowProcessId != processId) continue;
        const bool minimized = IsIconic(window) != FALSE;
        if (!IsWindowVisible(window) || (minimized && !allowMinimized)) continue;
        RECT client{};
        if (!GetClientRect(window, &client)) continue;
        const long long width = client.right - client.left;
        const long long height = client.bottom - client.top;
        if (width < 64 || height < 64) continue;
        long long score = width * height;
        if (!minimized) score += 1000000000LL;
        if (isGameWindowClass(window)) score += 2000000000LL;
        if (score > bestScore) {
            bestScore = score;
            best = window;
        }
    }
    return best;
}

bool captureWindowPng(HWND window, std::vector<std::uint8_t>& png,
                      bool maximize) {
    if (!window || !IsWindow(window)) return false;
    RawFrame frame;
    return captureFrame(window, frame, maximize, false, true) &&
           encodePng(frame, png);
}

bool captureWindowFrame(HWND window, Frame& frame, bool foreground,
                        bool cropLetterbox) {
    if (!window || !IsWindow(window)) return false;
    RawFrame raw;
    if (!captureFrame(window, raw, false, foreground, cropLetterbox)) return false;
    frame.width = raw.width;
    frame.height = raw.height;
    frame.pixels = std::move(raw.pixels);
    return true;
}

static RECT desktopBounds() {
    const int x = GetSystemMetrics(SM_XVIRTUALSCREEN);
    const int y = GetSystemMetrics(SM_YVIRTUALSCREEN);
    return {x, y, x + GetSystemMetrics(SM_CXVIRTUALSCREEN),
                  y + GetSystemMetrics(SM_CYVIRTUALSCREEN)};
}

static bool captureDesktopRegion(const RECT& bounds, Frame& frame) {
    const int width = bounds.right - bounds.left;
    const int height = bounds.bottom - bounds.top;
    if (width < 64 || height < 64) return false;

    HDC desktop = GetDC(nullptr);
    if (!desktop) return false;
    HDC memory = CreateCompatibleDC(desktop);
    HBITMAP bitmap = CreateCompatibleBitmap(desktop, width, height);
    if (!memory || !bitmap) {
        if (bitmap) DeleteObject(bitmap);
        if (memory) DeleteDC(memory);
        ReleaseDC(nullptr, desktop);
        return false;
    }

    Frame capturedFrame;
    HGDIOBJ oldBitmap = SelectObject(memory, bitmap);
    bool captured = false;
    if (oldBitmap && oldBitmap != HGDI_ERROR) {
        captured = BitBlt(memory, 0, 0, width, height, desktop, bounds.left,
                          bounds.top, SRCCOPY | CAPTUREBLT) != FALSE;
        SelectObject(memory, oldBitmap);
    }
    if (captured) {
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = width;
        info.bmiHeader.biHeight = -height;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        capturedFrame.width = width;
        capturedFrame.height = height;
        capturedFrame.pixels.resize(static_cast<size_t>(width) * height * 4);
        captured = GetDIBits(memory, bitmap, 0, static_cast<UINT>(height),
                             capturedFrame.pixels.data(), &info,
                             DIB_RGB_COLORS) == height;
    }
    DeleteObject(bitmap);
    DeleteDC(memory);
    ReleaseDC(nullptr, desktop);
    if (captured) frame = std::move(capturedFrame);
    return captured;
}

bool captureDesktopFrame(Frame& frame) {
    return captureDesktopRegion(desktopBounds(), frame);
}

bool captureVisibleClientFrame(HWND window, Frame& frame) {
    const auto readBounds = [window](RECT& bounds) {
        if (!window || GetForegroundWindow() != window ||
            !IsWindowVisible(window) || IsIconic(window) ||
            !GetClientRect(window, &bounds)) {
            return false;
        }
        POINT origin{bounds.left, bounds.top};
        return ClientToScreen(window, &origin) != FALSE &&
               OffsetRect(&bounds, origin.x - bounds.left,
                          origin.y - bounds.top) != FALSE;
    };

    RECT bounds{};
    if (!readBounds(bounds)) return false;
    const RECT desktop = desktopBounds();
    if (bounds.left < desktop.left || bounds.top < desktop.top ||
        bounds.right > desktop.right || bounds.bottom > desktop.bottom) {
        return false;
    }

    Frame captured;
    RECT currentBounds{};
    if (!captureDesktopRegion(bounds, captured) || !readBounds(currentBounds) ||
        !EqualRect(&bounds, &currentBounds)) {
        return false;
    }
    frame = std::move(captured);
    return true;
}

bool captureForegroundDesktopFrame(HWND window, Frame& frame) {
    if (!window || !IsWindow(window)) return false;
    WINDOWPLACEMENT originalPlacement{};
    originalPlacement.length = sizeof(originalPlacement);
    const bool havePlacement =
        GetWindowPlacement(window, &originalPlacement) != FALSE;
    const HWND originalForeground = GetForegroundWindow();
    if (IsIconic(window)) ShowWindow(window, SW_RESTORE);
    BringWindowToTop(window);
    SetForegroundWindow(window);
    Sleep(80);
    const auto restore = [&] {
        if (havePlacement) SetWindowPlacement(window, &originalPlacement);
        if (originalForeground && IsWindow(originalForeground)) {
            SetForegroundWindow(originalForeground);
        }
    };
    const bool captured = captureVisibleClientFrame(window, frame);
    restore();
    return captured;
}

std::optional<POINT> playButtonCenter(const Frame& frame) {
    if (frame.width < 160 || frame.height < 160) {
        return std::nullopt;
    }
    if (frame.pixels.size() <
        static_cast<size_t>(frame.width) * frame.height * 4) {
        return std::nullopt;
    }

    // Sol's RNG renders its Play label in a green outlined button in the
    // lower-left portion of the client. The outline is anti-aliased and
    // segmented, so detect its overall bounding shape instead of requiring
    // one long uninterrupted scanline.
    const int xEnd = frame.width * 45 / 100;
    const int yStart = frame.height * 55 / 100;
    const int yEnd = frame.height * 99 / 100;
    int minX = frame.width;
    int minY = frame.height;
    int maxX = 0;
    int maxY = 0;
    int greenCount = 0;

    for (int y = yStart; y < yEnd; ++y) {
        for (int x = 0; x < xEnd; ++x) {
            const std::uint8_t* pixel =
                &frame.pixels[(static_cast<size_t>(y) * frame.width + x) * 4];
            if (greenPixel(pixel)) {
                ++greenCount;
                minX = std::min(minX, x);
                minY = std::min(minY, y);
                maxX = std::max(maxX, x);
                maxY = std::max(maxY, y);
            }
        }
    }

    if (greenCount == 0 || minX >= maxX || minY >= maxY) return std::nullopt;
    const int width = maxX - minX + 1;
    const int height = maxY - minY + 1;
    const int scale = std::min(frame.width, frame.height);
    if (width < std::max(64, scale / 5) ||
        height < std::max(12, scale / 30) || height > frame.height / 4 ||
        width < height * 3 || maxY < frame.height * 85 / 100 ||
        greenCount < std::max(110, scale / 3)) {
        return std::nullopt;
    }
    return POINT{(minX + maxX) / 2, (minY + maxY) / 2};
}

bool playButtonTextVisible(HWND window) {
    if (!window || !IsWindowVisible(window) || IsIconic(window)) return false;

    Frame frame;
    if (!captureWindowFrame(window, frame, false)) return false;
    return playButtonTextVisible(frame);
}

bool playButtonTextVisible(const Frame& frame) {
    return playButtonCenter(frame).has_value();
}

}  // namespace window_capture
