#include "InventoryTemplateMatch.hpp"

#include <objidl.h>
#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include <gdiplus.h>

#include "../../res/embedded_payloads.hpp"
#include "../capture/TemplateMatch.hpp"

namespace inventory_template {
namespace {

using auto_items::InventoryControl;
using inventory_match::GrayImage;

constexpr char kCaptureUnavailable[] = "無法確認遊戲畫面，已略過這次操作。";
constexpr char kTemplateUnavailable[] = "找不到背包定位範本，已略過這次操作。";
constexpr char kSearchTimedOut[] = "辨識背包畫面逾時，已略過這次操作。";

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
                absoluteStride;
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

bool loadResourceBgra(int resourceId, std::vector<std::uint8_t>& pixels,
                      int& width, int& height) {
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

int resourceFor(auto_items::InventoryControl control) {
    switch (control) {
        case auto_items::InventoryControl::Open:
            return IDR_TEMPLATE_OPEN;
        case auto_items::InventoryControl::ItemsTab:
            return IDR_TEMPLATE_ITEMS_TAB;
        case auto_items::InventoryControl::Search:
            return IDR_TEMPLATE_SEARCH;
        case auto_items::InventoryControl::FirstSlot:
            return IDR_TEMPLATE_FIRST_SLOT;
        case auto_items::InventoryControl::Use:
            return IDR_TEMPLATE_USE;
        case auto_items::InventoryControl::Close:
            return IDR_TEMPLATE_CLOSE;
    }
    const auto_items::InventoryControl unhandled = control;
    (void)unhandled;
    return 0;
}

int controlIndex(auto_items::InventoryControl control) {
    switch (control) {
        case auto_items::InventoryControl::Open:
            return 0;
        case auto_items::InventoryControl::ItemsTab:
            return 1;
        case auto_items::InventoryControl::Search:
            return 2;
        case auto_items::InventoryControl::FirstSlot:
            return 3;
        case auto_items::InventoryControl::Use:
            return 4;
        case auto_items::InventoryControl::Close:
            return 5;
    }
    const auto_items::InventoryControl unhandled = control;
    (void)unhandled;
    return -1;
}

std::wstring moduleDirectory() {
#ifdef OVERTURE_SINGLE_FILE
    return {}; // Only the embedded templates belong to this build.
#else
    wchar_t executable[MAX_PATH * 2]{};
    const DWORD length =
        GetModuleFileNameW(nullptr, executable, static_cast<DWORD>(std::size(executable)));
    if (length == 0 || length >= std::size(executable)) return {};
    std::filesystem::path path(std::wstring(executable, length));
    path.remove_filename();
    return path.wstring();
#endif
}

struct LoadedTemplate {
    inventory_match::GrayImage gray;
    double centerX = 0;
    bool ok = false;
};

struct Catalog {
    LoadedTemplate controls[6];
};

const Catalog& templates() {
    static const Catalog catalog = [] {
        Catalog loaded;
        if (!gdiplusReady()) return loaded;
        const std::wstring directory = moduleDirectory();
        const auto_items::InventoryControl controls[] = {
            auto_items::InventoryControl::Open,
            auto_items::InventoryControl::ItemsTab,
            auto_items::InventoryControl::Search,
            auto_items::InventoryControl::FirstSlot,
            auto_items::InventoryControl::Use,
            auto_items::InventoryControl::Close,
        };
        for (auto_items::InventoryControl control : controls) {
            const int index = controlIndex(control);
            if (index < 0) continue;
            const inventory_match::ControlPolicy policy =
                inventory_match::policyFor(control);
            std::wstring path;
            if (!directory.empty() && policy.fileName != nullptr) {
                std::filesystem::path file(directory);
                file /= L"assets";
                file /= L"inventory-templates";
                file /= policy.fileName;
                path = file.wstring();
            }
            std::vector<std::uint8_t> pixels;
            int width = 0;
            int height = 0;
            const bool decoded =
                loadFileBgra(path, pixels, width, height) ||
                loadResourceBgra(resourceFor(control), pixels, width, height);
            if (!decoded) continue;
            auto& loadedControl = loaded.controls[index];
            auto gray = inventory_match::grayFromBgra(pixels.data(), width,
                                                     height, width * 4);
            // The shipped assets include neighboring lines and borders. For
            // these controls match the distinctive glyph rather than chrome
            // that appears on unrelated controls or changes between widths.
            if (control == InventoryControl::Open && width == 64 && height == 73) {
                gray = inventory_match::cropGray(gray, 10, 20, 46, 45);
            } else if (control == InventoryControl::ItemsTab && width >= 100) {
                gray = inventory_match::cropGray(gray, width / 2 - 47, 3, 94,
                                                  height - 3);
            } else if (control == InventoryControl::Search && width == 109 &&
                       height == 43) {
                gray = inventory_match::cropGray(gray, 1, 1, 38, 41);
                // Find the magnifier and left brackets even when the query
                // hides the placeholder, then click inside the text field.
                loadedControl.centerX = width / 2.0 - 20.0;
            }
            loadedControl.ok = gray.width >= 4 && gray.height >= 4;
            loadedControl.gray = std::move(gray);
        }
        return loaded;
    }();
    return catalog;
}

struct SearchPolicy {
    int shiftX;
    int shiftY;
    int radiusX;
    int radiusY;
    double minimumScore;
};

SearchPolicy searchPolicy(InventoryControl control) {
    switch (control) {
        case InventoryControl::Open:      return {2, -8, 17, 15, 0.69};
        case InventoryControl::ItemsTab:  return {2, -9, 16, 12, 0.51};
        case InventoryControl::Search:    return {0, -16, 18, 12, 0.70};
        case InventoryControl::FirstSlot: return {0, 0, 22, 20, 0.68};
        case InventoryControl::Use:       return {0, 0, 40, 24, 0.78};
        case InventoryControl::Close:     return {0, -16, 21, 15, 0.82};
    }
    return {0, 0, 0, 0, 1.0};
}

RECT searchRegion(int width, int height, const GrayImage& templ,
                  auto_items::ClientPixel center, const SearchPolicy& policy,
                  double scale) {
    // Room for the largest variant plus a small translation. Clamp work on
    // atypically large clients even when one of the templates has no mask.
    const int marginX = (std::max)(6, static_cast<int>(std::ceil(policy.radiusX * scale)));
    const int marginY = (std::max)(6, static_cast<int>(std::ceil(policy.radiusY * scale)));
    const int halfW = (std::min)(250, marginX +
        static_cast<int>(std::ceil(templ.width * scale * 0.6)));
    const int halfH = (std::min)(170, marginY +
        static_cast<int>(std::ceil(templ.height * scale * 0.6)));
    return {(std::max)(0, center.x - halfW), (std::max)(0, center.y - halfH),
            (std::min)(width, center.x + halfW + 1),
            (std::min)(height, center.y + halfH + 1)};
}

auto_items::ClientPixel templateSearchCenter(auto_items::ClientPixel center,
                                             const LoadedTemplate& templ,
                                             double scale, int shiftX, int shiftY) {
    center.x += static_cast<int>(std::lround((shiftX - templ.centerX) * scale));
    center.y += static_cast<int>(std::lround(shiftY * scale));
    return center;
}

GrayImage copyRegion(HWND sourceWindow, const RECT& region) {
    GrayImage captured;
    const int width = region.right - region.left;
    const int height = region.bottom - region.top;
    if (width < 4 || height < 4) return captured;

    HDC source = GetDC(sourceWindow);
    if (!source) return captured;
    HDC memory = CreateCompatibleDC(source);
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(info.bmiHeader);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void* pixels = nullptr;
    HBITMAP bitmap = memory ? CreateDIBSection(source, &info, DIB_RGB_COLORS,
                                               &pixels, nullptr, 0) : nullptr;
    if (bitmap) {
        HGDIOBJ previous = SelectObject(memory, bitmap);
        if (previous && previous != HGDI_ERROR) {
            if (BitBlt(memory, 0, 0, width, height, source, region.left,
                       region.top, SRCCOPY | CAPTUREBLT)) {
                GdiFlush();
                captured = inventory_match::grayFromBgra(
                    static_cast<const std::uint8_t*>(pixels), width, height, width * 4);
                captured.mask.clear();  // A screen capture has no template alpha mask.
            }
            SelectObject(memory, previous);
        }
        DeleteObject(bitmap);
    }
    if (memory) DeleteDC(memory);
    ReleaseDC(sourceWindow, source);
    return captured;
}

GrayImage captureRegion(HWND window, const RECT& region) {
    POINT origin{region.left, region.top};
    const LONG width = region.right - region.left;
    const LONG height = region.bottom - region.top;
    if (width < 4 || height < 4) return {};
    if (ClientToScreen(window, &origin)) {
        // Capture composed pixels where the client is visible. The window DC
        // can return a blank surface for GPU-rendered games.
        const RECT screen{origin.x, origin.y, origin.x + width, origin.y + height};
        const POINT corners[] = {{screen.left, screen.top},
                                 {screen.right - 1, screen.top},
                                 {screen.left, screen.bottom - 1},
                                 {screen.right - 1, screen.bottom - 1}};
        if (std::all_of(std::begin(corners), std::end(corners), [&](POINT point) {
                return GetAncestor(WindowFromPoint(point), GA_ROOT) == window;
            })) {
            auto visible = copyRegion(nullptr, screen);
            POINT currentOrigin{region.left, region.top};
            if (!ClientToScreen(window, &currentOrigin) ||
                currentOrigin.x != origin.x || currentOrigin.y != origin.y) return {};
            if (!visible.samples.empty()) return visible;
        }
    }
    return copyRegion(window, region);
}

bool readable(const GrayImage& frame) {
    if (frame.samples.empty()) return false;
    const auto bounds = std::minmax_element(frame.samples.begin(), frame.samples.end());
    return *bounds.second - *bounds.first >= 8;
}

// Include a narrow ring around the white strokes. Correlation of only the
// white pixels accepts unrelated bright spots and is unreliable when the
// game's thin anti-aliased chrome shrinks on smaller clients.
GrayImage scaledChrome(const GrayImage& source, double scale) {
    const int width = static_cast<int>(std::lround(source.width * scale));
    const int height = static_cast<int>(std::lround(source.height * scale));
    if (width < 4 || height < 4) return {};
    if (!inventory_match::hasMask(source)) {
        return inventory_match::detail::resizeGray(source, width, height);
    }
    GrayImage silhouette = source;
    silhouette.mask.clear();
    for (size_t i = 0; i < silhouette.samples.size(); ++i) {
        if (!source.mask[i]) silhouette.samples[i] = 0;
    }
    GrayImage scaled = inventory_match::detail::resizeGray(silhouette, width, height);
    scaled.mask.resize(scaled.samples.size());
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            if (scaled.samples[static_cast<size_t>(y) * width + x] < 32) continue;
            const int left = (std::max)(0, x - 1);
            const int right = (std::min)(width - 1, x + 1);
            for (int row = (std::max)(0, y - 1); row <= (std::min)(height - 1, y + 1);
                 ++row) {
                std::fill_n(scaled.mask.begin() + static_cast<size_t>(row) * width + left,
                            right - left + 1, 1);
            }
        }
    }
    return scaled;
}

inventory_match::MatchResult matchRegion(const GrayImage& frame,
                                         const GrayImage& templ,
                                         InventoryControl control,
                                         const SearchPolicy& policy, double scale,
                                         const std::function<bool()>& canContinue) {
    inventory_match::MatchResult best;
    const double offsets[] = {1.0, 0.94, 1.06, 0.88, 1.12, 0.84, 1.18};
    // At very small sizes an unrelated fragment can resemble the few
    // remaining letter pixels. Require a stronger match for that tab.
    const double minimumScore = control == InventoryControl::ItemsTab && scale < 0.4
        ? 0.58 : policy.minimumScore;
    for (const double offset : offsets) {
        if (canContinue && !canContinue()) return {};
        const double adjusted = scale * offset;
        const GrayImage chrome = scaledChrome(templ, adjusted);
        if (chrome.width < 4 || chrome.height < 4) continue;
        inventory_match::MatchOptions options;
        options.minimumScore = minimumScore;
        options.preferTopLeft = control == InventoryControl::FirstSlot;
        options.scales = {1.0};
        options.canContinue = canContinue;
        auto match = inventory_match::matchGray(frame, chrome, options);
        match.scale = adjusted;
        if (match.score > best.score) best = match;
        if (match.found && match.score >= 0.94) break;
    }
    return best;
}

std::string controlMissing(InventoryControl control) {
    return std::string("找不到「") + inventory_match::controlLabel(control) +
           "」，已略過這次操作。";
}

}  // namespace

ControlHit findInventoryControl(HWND window,
                                InventoryControl control,
                                const std::function<bool()>& canSend,
                                const InventoryPoint& hint) {
    ControlHit hit;
    RECT client{};
    const auto canCapture = [&] {
        return window && GetForegroundWindow() == window &&
               (!canSend || canSend());
    };
    if (!canCapture() || !GetClientRect(window, &client)) {
        hit.status = kCaptureUnavailable;
        return hit;
    }
    const int clientW = client.right - client.left;
    const int clientH = client.bottom - client.top;
    const auto center = auto_items::proportionClick(control, clientW, clientH);
    if (!center.valid) {
        hit.status = kCaptureUnavailable;
        return hit;
    }
    const int index = controlIndex(control);
    const LoadedTemplate* templ =
        index < 0 ? nullptr : &templates().controls[index];
    if (templ == nullptr || !templ->ok) {
        hit.status = kTemplateUnavailable;
        return hit;
    }
    const double scale = control == InventoryControl::Open
        ? auto_items::sidebarScale(clientW) : auto_items::panelScale(clientW, clientH);
    const SearchPolicy policy = searchPolicy(control);
    auto calibrated = auto_items::clientPixel(hint, clientW, clientH);
    if (std::abs(calibrated.x - center.x) < 6 &&
        std::abs(calibrated.y - center.y) < 6) {
        calibrated.valid = false;
    }
    const auto defaultRegion = templateSearchCenter(center, *templ, scale,
                                                   policy.shiftX, policy.shiftY);
    const auto calibratedRegion = templateSearchCenter(calibrated, *templ, scale, 0, 0);
    bool timedOut = false;
    for (const auto& position : {defaultRegion, calibratedRegion}) {
        if (!position.valid) continue;
        if (!canCapture()) return {};
        const RECT region = searchRegion(clientW, clientH, templ->gray, position,
                                         policy, scale);
        const GrayImage frame = captureRegion(window, region);
        if (!canCapture()) return {};
        if (frame.samples.empty()) continue;
        if (!readable(frame)) {
            // A closed backpack can leave this small probe on uniform sky or
            // darkness. Open still requires a separately matched sidebar icon.
            if (control == InventoryControl::Close) hit.checked = true;
            continue;
        }
        using Clock = std::chrono::steady_clock;
        const auto deadline = Clock::now() + std::chrono::milliseconds(250);
        auto nextCheck = Clock::time_point::min();
        bool allowed = true;
        const auto canContinue = [&] {
            const auto now = Clock::now();
            if (now >= deadline || !allowed) return false;
            if (now >= nextCheck) {
                allowed = canCapture();
                nextCheck = now + std::chrono::milliseconds(8);
            }
            return allowed;
        };
        const auto match = matchRegion(frame, templ->gray, control, policy, scale,
                                       canContinue);
        if (!allowed || !canCapture()) return {};
        if (Clock::now() >= deadline) {
            timedOut = true;
            continue;
        }
        hit.checked = true;
        if (match.found) {
            hit.x = region.left + static_cast<int>(
                std::lround(match.centerX + templ->centerX * match.scale));
            hit.y = region.top + static_cast<int>(std::lround(match.centerY));
            RECT currentClient{};
            if (!GetClientRect(window, &currentClient) ||
                currentClient.right - currentClient.left != clientW ||
                currentClient.bottom - currentClient.top != clientH) {
                hit.checked = false;
                break;
            }
            hit.click = hit.x >= 0 && hit.x < clientW && hit.y >= 0 && hit.y < clientH;
            if (hit.click) return hit;
        }
    }
    hit.status = hit.checked ? controlMissing(control)
                             : timedOut ? kSearchTimedOut : kCaptureUnavailable;
    return hit;
}

}  // namespace inventory_template
