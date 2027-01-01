#define NOMINMAX
#define WIN32_LEAN_AND_MEAN

#include <windows.h>
#include <dwmapi.h>
#include <d3d11_4.h>
#include <dxgi1_6.h>
#include <shellapi.h>
#include <inspectable.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>

#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Metadata.h>
#include <winrt/Windows.Graphics.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "../src/capture/WgcProtocol.hpp"
#include "../src/capture/WgcFramePolicy.hpp"

namespace {

using winrt::Windows::Graphics::Capture::GraphicsCaptureItem;
using winrt::Windows::Graphics::Capture::GraphicsCaptureSession;
using winrt::Windows::Graphics::Capture::Direct3D11CaptureFramePool;
using winrt::Windows::Graphics::Capture::Direct3D11CaptureFrame;
using winrt::Windows::Graphics::DirectX::DirectXPixelFormat;
using winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice;

constexpr std::size_t kMaxFrameBytes = wgc::policy::kMaxFrameBytes;

struct CaptureResult {
    wgc::CaptureResponse response;
    std::vector<std::uint8_t> pixels;
};

struct WindowSearch {
    DWORD processId = 0;
    HWND window = nullptr;
    int bestArea = 0;
};

class PipeConnection {
public:
    PipeConnection(HANDLE pipe, HANDLE parent)
        : pipe_(pipe), parent_(parent),
          event_(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {}
    ~PipeConnection() { if (event_) CloseHandle(event_); }

    bool connect() {
        if (!event_) return false;
        OVERLAPPED operation{};
        operation.hEvent = event_;
        if (ConnectNamedPipe(pipe_, &operation)) return true;
        const DWORD error = GetLastError();
        if (error == ERROR_PIPE_CONNECTED) return true;
        DWORD transferred = 0;
        return error == ERROR_IO_PENDING &&
               complete(operation, transferred, 10000);
    }

    bool read(void* buffer, std::size_t size, DWORD timeout = 5000) {
        return transfer(buffer, size, false, timeout);
    }
    bool write(const void* buffer, std::size_t size) {
        return transfer(const_cast<void*>(buffer), size, true, 5000);
    }

private:
    bool complete(OVERLAPPED& operation, DWORD& transferred, DWORD timeout) {
        HANDLE waits[] = {parent_, event_};
        if (WaitForMultipleObjects(2, waits, FALSE, timeout) !=
            WAIT_OBJECT_0 + 1) {
            CancelIoEx(pipe_, &operation);
            // The OVERLAPPED and buffer must outlive cancellation completion.
            GetOverlappedResult(pipe_, &operation, &transferred, TRUE);
            return false;
        }
        return GetOverlappedResult(pipe_, &operation, &transferred, FALSE) !=
               FALSE;
    }

    bool transfer(void* buffer, std::size_t size, bool writing, DWORD timeout) {
        if (!event_) return false;
        auto* bytes = static_cast<std::uint8_t*>(buffer);
        const ULONGLONG deadline = GetTickCount64() + timeout;
        while (size > 0) {
            if (WaitForSingleObject(parent_, 0) != WAIT_TIMEOUT) return false;
            const DWORD chunk = static_cast<DWORD>(
                std::min<std::size_t>(size, 1u << 20));
            ResetEvent(event_);
            OVERLAPPED operation{};
            operation.hEvent = event_;
            DWORD transferred = 0;
            const BOOL done = writing
                ? WriteFile(pipe_, bytes, chunk, &transferred, &operation)
                : ReadFile(pipe_, bytes, chunk, &transferred, &operation);
            if (!done) {
                const DWORD error = GetLastError();
                const ULONGLONG now = GetTickCount64();
                const DWORD remaining = timeout == INFINITE ? INFINITE :
                    static_cast<DWORD>(now < deadline ? deadline - now : 0);
                if (error != ERROR_IO_PENDING ||
                    !complete(operation, transferred, remaining)) return false;
            }
            if (transferred == 0 || transferred > chunk) return false;
            bytes += transferred;
            size -= transferred;
        }
        return true;
    }

    HANDLE pipe_;
    HANDLE parent_;
    HANDLE event_;
};

HWND findWindowForProcess(DWORD processId, HWND hint) {
    WindowSearch search{processId, nullptr, 0};
    EnumWindows(
        [](HWND window, LPARAM parameter) -> BOOL {
            auto* search = reinterpret_cast<WindowSearch*>(parameter);
            DWORD owner = 0;
            GetWindowThreadProcessId(window, &owner);
            if (owner != search->processId) return TRUE;
            if (!IsWindowVisible(window) || IsIconic(window)) return TRUE;
            BOOL cloaked = FALSE;
            if (SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked,
                                                sizeof(cloaked))) &&
                cloaked) {
                return TRUE;
            }
            RECT rect{};
            if (!GetWindowRect(window, &rect)) return TRUE;
            const int width = rect.right - rect.left;
            const int height = rect.bottom - rect.top;
            if (width < 160 || height < 160) return TRUE;
            const int area = width * height;
            if (area > search->bestArea) {
                search->bestArea = area;
                search->window = window;
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&search));

    if (hint && IsWindow(hint)) {
        DWORD owner = 0;
        GetWindowThreadProcessId(hint, &owner);
        if (owner == processId) {
            RECT rect{};
            if (GetWindowRect(hint, &rect)) {
                const int width = rect.right - rect.left;
                const int height = rect.bottom - rect.top;
                if (width >= 160 && height >= 160 &&
                    width * height >= search.bestArea) {
                    return hint;
                }
            }
        }
    }
    return search.window;
}

std::uint32_t blackPermille(const std::vector<std::uint8_t>& pixels) {
    if (pixels.empty()) return 1000;
    const std::size_t pixelCount = pixels.size() / 4;
    const std::size_t pixelStep = std::max<std::size_t>(1, pixelCount / 8192);
    std::size_t samples = 0;
    std::size_t black = 0;
    for (std::size_t pixel = 0; pixel < pixelCount; pixel += pixelStep) {
        const std::size_t i = pixel * 4;
        ++samples;
        if (pixels[i] < 16 && pixels[i + 1] < 16 && pixels[i + 2] < 16) {
            ++black;
        }
    }
    return samples == 0
               ? 1000
               : static_cast<std::uint32_t>((black * 1000) / samples);
}

void copyScaledPixels(const D3D11_MAPPED_SUBRESOURCE& source,
                      std::uint32_t sourceWidth, std::uint32_t sourceHeight,
                      std::uint32_t maxWidth, std::uint32_t maxHeight,
                      CaptureResult& result) {
    const bool bounded = maxWidth > 0 && maxHeight > 0;
    const double scale = bounded
        ? std::min({1.0, static_cast<double>(maxWidth) / sourceWidth,
                    static_cast<double>(maxHeight) / sourceHeight})
        : 1.0;
    const std::uint32_t width = std::max(
        1u, static_cast<std::uint32_t>(sourceWidth * scale));
    const std::uint32_t height = std::max(
        1u, static_cast<std::uint32_t>(sourceHeight * scale));
    result.response.width = width;
    result.response.height = height;
    result.response.stride = width * 4;
    result.pixels.resize(static_cast<std::size_t>(width) * height * 4);
    const auto* bytes = static_cast<const std::uint8_t*>(source.pData);
    for (std::uint32_t y = 0; y < height; ++y) {
        const std::uint32_t sourceY =
            static_cast<std::uint32_t>(
                static_cast<std::uint64_t>(y) * sourceHeight / height);
        const auto* row = bytes + static_cast<std::size_t>(sourceY) *
                                      source.RowPitch;
        auto* output = result.pixels.data() +
                       static_cast<std::size_t>(y) * result.response.stride;
        if (width == sourceWidth) {
            std::memcpy(output, row, result.response.stride);
            continue;
        }
        for (std::uint32_t x = 0; x < width; ++x) {
            const std::uint32_t sourceX =
                static_cast<std::uint32_t>(
                    static_cast<std::uint64_t>(x) * sourceWidth / width);
            std::memcpy(output + static_cast<std::size_t>(x) * 4,
                        row + static_cast<std::size_t>(sourceX) * 4, 4);
        }
    }
}

std::int64_t qpcTime100ns() {
    LARGE_INTEGER counter{}, frequency{};
    QueryPerformanceCounter(&counter);
    QueryPerformanceFrequency(&frequency);
    return static_cast<std::int64_t>(
        static_cast<long double>(counter.QuadPart) * 10000000 /
        frequency.QuadPart);
}

std::uint64_t toQpc(std::int64_t time100ns) {
    LARGE_INTEGER frequency{};
    QueryPerformanceFrequency(&frequency);
    return static_cast<std::uint64_t>(
        static_cast<long double>(time100ns) * frequency.QuadPart / 10000000);
}

bool processIsRunning(HANDLE process) {
    return process && WaitForSingleObject(process, 0) == WAIT_TIMEOUT;
}

class CaptureSession : public std::enable_shared_from_this<CaptureSession> {
public:
    static std::shared_ptr<CaptureSession> create(DWORD processId, HWND window) {
        auto session = std::shared_ptr<CaptureSession>(
            new CaptureSession(processId, window));
        if (session->process_) session->initialize();
        return session;
    }

    CaptureSession(DWORD processId, HWND window)
        : processId_(processId), window_(window) {
        process_ = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION,
                               FALSE, processId_);
        if (!process_) {
            lastError_ = HRESULT_FROM_WIN32(GetLastError());
        }
    }

    ~CaptureSession() {
        if (framePool_ && frameToken_.value) {
            framePool_.FrameArrived(frameToken_);
        }
        if (item_ && closedToken_.value) item_.Closed(closedToken_);
        if (session_) session_.Close();
        if (pendingFrame_) pendingFrame_.Close();
        if (framePool_) framePool_.Close();
        if (process_) CloseHandle(process_);
    }

    bool isClosed() const {
        if (!process_ || WaitForSingleObject(process_, 0) == WAIT_OBJECT_0) {
            return true;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        return closed_;
    }

    HWND windowHandle() const { return window_; }

    CaptureResult& capture(std::uint32_t timeoutMs, HWND requestedWindow,
                           std::uint32_t maxWidth, std::uint32_t maxHeight,
                           std::uint32_t flags, CaptureResult& result) {
        result.response.window =
            reinterpret_cast<std::uint64_t>(window_);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            result.response.hresult = static_cast<std::int32_t>(lastError_);
        }

        if (!process_) {
            result.response.state =
                static_cast<std::uint32_t>(wgc::CaptureState::Unavailable);
            return result;
        }
        if (!processIsRunning(process_)) {
            result.response.state =
                static_cast<std::uint32_t>(wgc::CaptureState::Closed);
            return result;
        }
        if (!window_ || !IsWindow(window_)) {
            result.response.state =
                static_cast<std::uint32_t>(wgc::CaptureState::Unavailable);
            result.response.hresult = static_cast<std::int32_t>(
                HRESULT_FROM_WIN32(ERROR_NOT_FOUND));
            return result;
        }
        if (requestedWindow && requestedWindow != window_) {
            result.response.state =
                static_cast<std::uint32_t>(wgc::CaptureState::Closed);
            result.response.hresult = static_cast<std::int32_t>(
                HRESULT_FROM_WIN32(ERROR_INVALID_WINDOW_HANDLE));
            return result;
        }
        if (IsIconic(window_)) {
            result.response.state =
                static_cast<std::uint32_t>(wgc::CaptureState::Minimized);
            return result;
        }
        DWORD cloaked = 0;
        if (FAILED(DwmGetWindowAttribute(window_, DWMWA_CLOAKED, &cloaked,
                                         sizeof(cloaked))) ||
            cloaked != 0) {
            result.response.state =
                static_cast<std::uint32_t>(wgc::CaptureState::Unavailable);
            result.response.hresult = static_cast<std::int32_t>(E_ACCESSDENIED);
            return result;
        }
        if (!ready_) {
            result.response.state =
                static_cast<std::uint32_t>(wgc::CaptureState::Unavailable);
            return result;
        }

        std::unique_lock<std::mutex> lock(mutex_);
        const auto deadline = std::chrono::steady_clock::now() +
                              std::chrono::milliseconds(timeoutMs);
        const auto initialErrors = errorGeneration_;
        for (;;) {
            if (closed_ || errorGeneration_ != initialErrors) break;
            if (pendingFrame_) {
                if (wgc::policy::freshUndelivered(
                        latestFrameId_, consumedFrameId_, pendingTime100ns_,
                        qpcTime100ns())) break;
                pendingFrame_.Close();
                pendingFrame_ = nullptr;
            }
            if (!condition_.wait_until(lock, deadline, [&] {
                    return closed_ || pendingFrame_ ||
                           errorGeneration_ != initialErrors;
                })) break;
        }
        if (closed_ || !processIsRunning(process_)) {
            result.response.state =
                static_cast<std::uint32_t>(wgc::CaptureState::Closed);
            return result;
        }
        if (errorGeneration_ != initialErrors) {
            result.response.hresult = static_cast<std::int32_t>(lastError_);
            return result;
        }
        if (!pendingFrame_) {
            result.response.state =
                static_cast<std::uint32_t>(wgc::CaptureState::Stale);
            return result;
        }

        const auto frameId = latestFrameId_;
        const auto captured100ns = pendingTime100ns_;
        consumedFrameId_ = frameId;
        try {
            // Protect the borrowed source only until its GPU copy is queued.
            // Callbacks never touch the context or staging texture.
            queueReadback(pendingFrame_);
            pendingFrame_.Close();
            pendingFrame_ = nullptr;
            lock.unlock();
            readback(maxWidth, maxHeight, result, deadline);
            lock.lock();
            lastError_ = S_OK;
        } catch (const winrt::hresult_error& error) {
            if (!lock.owns_lock()) lock.lock();
            lastError_ = error.code().value;
            if (pendingFrame_ && latestFrameId_ == frameId) {
                pendingFrame_.Close();
                pendingFrame_ = nullptr;
            }
            result.pixels.clear();
            result.response = wgc::CaptureResponse{};
            result.response.window = reinterpret_cast<std::uint64_t>(window_);
            result.response.hresult = static_cast<std::int32_t>(lastError_);
            if (lastError_ == HRESULT_FROM_WIN32(WAIT_TIMEOUT)) {
                result.response.state =
                    static_cast<std::uint32_t>(wgc::CaptureState::Stale);
            }
            return result;
        }
        const bool closed = closed_ || !processIsRunning(process_) ||
                            !IsWindow(window_);
        lock.unlock();

        DWORD currentCloaked = 0;
        const bool minimized = IsIconic(window_) != FALSE;
        const bool inaccessible = FAILED(DwmGetWindowAttribute(
            window_, DWMWA_CLOAKED, &currentCloaked, sizeof(currentCloaked))) ||
            currentCloaked != 0;
        if (closed || minimized || inaccessible ||
            !wgc::policy::freshUndelivered(frameId, 0, captured100ns,
                                           qpcTime100ns())) {
            result.pixels.clear();
            result.response = wgc::CaptureResponse{};
            result.response.window = reinterpret_cast<std::uint64_t>(window_);
            result.response.state = static_cast<std::uint32_t>(
                closed ? wgc::CaptureState::Closed :
                minimized ? wgc::CaptureState::Minimized :
                inaccessible ? wgc::CaptureState::Unavailable :
                               wgc::CaptureState::Stale);
            return result;
        }
        result.response.hresult = S_OK;
        result.response.frameId = frameId;
        result.response.qpc = toQpc(captured100ns);
        result.response.blackPermille = blackPermille(result.pixels);
        result.response.state = static_cast<std::uint32_t>(
            result.response.blackPermille >= 995 ? wgc::CaptureState::Blank
                                                 : wgc::CaptureState::Live);
        const wgc::policy::Representation representation{
            result.response.width, result.response.height,
            result.response.stride, maxWidth, maxHeight,
            flags & ~wgc::kCaptureFlagOmitUnchangedPixels};
        const bool equal = wgc::policy::exactPixels(
            representation, result.pixels.data(), result.pixels.size(),
            deliveredRepresentation_, deliveredPixels_.data(),
            deliveredPixels_.size());
        unchangedCount_ = wgc::policy::nextUnchangedCount(equal, unchangedCount_);
        result.response.unchangedCount = unchangedCount_;
        result.response.contentHash = equal ? deliveredHash_ :
            wgc::policy::contentHash(representation, result.pixels.data(),
                                      result.pixels.size());
        if (result.response.state ==
                static_cast<std::uint32_t>(wgc::CaptureState::Live) &&
            equal && (flags & wgc::kCaptureFlagOmitUnchangedPixels) != 0) {
            result.pixels.clear();
        } else {
            // Requests/writes are serialized. A failed write closes the pipe
            // and destroys all sessions, so an unreceived baseline cannot
            // survive to influence another request.
            deliveredRepresentation_ = representation;
            deliveredPixels_.assign(result.pixels.begin(), result.pixels.end());
            deliveredHash_ = result.response.contentHash;
        }
        result.response.imageBytes =
            static_cast<std::uint32_t>(result.pixels.size());
        return result;
    }

private:
    void initialize() {
        if (!GraphicsCaptureSession::IsSupported()) {
            lastError_ = E_NOTIMPL;
            return;
        }
        if (!window_ || !IsWindow(window_)) {
            lastError_ = HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
            return;
        }

        UINT creationFlags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
        D3D_FEATURE_LEVEL featureLevel{};
        HRESULT result = D3D11CreateDevice(
            nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, creationFlags, nullptr,
            0, D3D11_SDK_VERSION, device_.put(), &featureLevel,
            context_.put());
        if (FAILED(result)) {
            result = D3D11CreateDevice(
                nullptr, D3D_DRIVER_TYPE_WARP, nullptr, creationFlags, nullptr,
                0, D3D11_SDK_VERSION, device_.put(), &featureLevel,
                context_.put());
        }
        if (FAILED(result)) {
            lastError_ = result;
            return;
        }

        winrt::com_ptr<IDXGIDevice> dxgiDevice;
        result = device_->QueryInterface(__uuidof(IDXGIDevice),
                                          dxgiDevice.put_void());
        if (FAILED(result)) {
            lastError_ = result;
            return;
        }

        winrt::com_ptr<IInspectable> inspectableDevice;
        result = CreateDirect3D11DeviceFromDXGIDevice(
            dxgiDevice.get(), inspectableDevice.put());
        if (FAILED(result)) {
            lastError_ = result;
            return;
        }
        directDevice_ = inspectableDevice.as<IDirect3DDevice>();

        try {
            auto factory = winrt::get_activation_factory<
                GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
            winrt::check_hresult(factory->CreateForWindow(
                window_, winrt::guid_of<GraphicsCaptureItem>(),
                winrt::put_abi(item_)));

            const auto size = item_.Size();
            if (size.Width <= 0 || size.Height <= 0 ||
                !wgc::policy::validBgraSize(size.Width, size.Height,
                                            size.Width * 4u)) {
                lastError_ = HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
                return;
            }
            framePool_ = Direct3D11CaptureFramePool::CreateFreeThreaded(
                directDevice_, DirectXPixelFormat::B8G8R8A8UIntNormalized, 2,
                size);
            poolSize_ = size;
            session_ = framePool_.CreateCaptureSession(item_);
            session_.IsCursorCaptureEnabled(false);
            const std::weak_ptr<CaptureSession> weak = shared_from_this();
            frameToken_ = framePool_.FrameArrived(
                [weak](const Direct3D11CaptureFramePool& sender,
                       const winrt::Windows::Foundation::IInspectable&) {
                    if (const auto self = weak.lock()) self->onFrameArrived(sender);
                });
            closedToken_ = item_.Closed(
                [weak](const GraphicsCaptureItem&,
                       const winrt::Windows::Foundation::IInspectable&) {
                    if (const auto self = weak.lock()) {
                        std::lock_guard<std::mutex> lock(self->mutex_);
                        self->closed_ = true;
                        self->condition_.notify_all();
                    }
                });
            session_.StartCapture();
            ready_ = true;
        } catch (const winrt::hresult_error& error) {
            std::lock_guard<std::mutex> lock(mutex_);
            lastError_ = error.code().value;
        }
    }

    void onFrameArrived(const Direct3D11CaptureFramePool& sender) {
        try {
            std::lock_guard<std::mutex> lock(mutex_);
            // Keep only the newest surface. No texture allocation, CPU
            // readback, hashing, or scaling runs at compositor frequency.
            for (unsigned drained = 0; drained < 2; ++drained) {
                auto frame = sender.TryGetNextFrame();
                if (!frame) break;
                const auto contentSize = frame.ContentSize();
                if (contentSize.Width <= 0 || contentSize.Height <= 0 ||
                    !wgc::policy::validBgraSize(contentSize.Width,
                        contentSize.Height, contentSize.Width * 4u)) {
                    frame.Close();
                    winrt::throw_hresult(HRESULT_FROM_WIN32(ERROR_INVALID_DATA));
                }
                if (contentSize.Width != poolSize_.Width ||
                    contentSize.Height != poolSize_.Height) {
                    if (pendingFrame_) pendingFrame_.Close();
                    pendingFrame_ = nullptr;
                    frame.Close();
                    sender.Recreate(
                        directDevice_, DirectXPixelFormat::B8G8R8A8UIntNormalized,
                        2, contentSize);
                    poolSize_ = contentSize;
                    break;
                }
                const auto captured100ns = frame.SystemRelativeTime().count();
                if (captured100ns <= latestTime100ns_) {
                    frame.Close();
                    continue;
                }
                if (pendingFrame_) pendingFrame_.Close();
                pendingFrame_ = std::move(frame);
                pendingTime100ns_ = captured100ns;
                latestTime100ns_ = captured100ns;
                ++latestFrameId_;
            }
            condition_.notify_all();
        } catch (const winrt::hresult_error& error) {
            std::lock_guard<std::mutex> lock(mutex_);
            lastError_ = error.code().value;
            ++errorGeneration_;
            condition_.notify_all();
        }
    }

    void queueReadback(const Direct3D11CaptureFrame& frame) {
        auto access = frame.Surface().as<
            ::Windows::Graphics::DirectX::Direct3D11::
                IDirect3DDxgiInterfaceAccess>();
        winrt::com_ptr<ID3D11Texture2D> source;
        winrt::check_hresult(access->GetInterface(
            __uuidof(ID3D11Texture2D), source.put_void()));

        D3D11_TEXTURE2D_DESC sourceDesc{};
        source->GetDesc(&sourceDesc);
        const auto contentSize = frame.ContentSize();
        if (contentSize.Width != sourceDesc.Width ||
            contentSize.Height != sourceDesc.Height ||
            !wgc::policy::validBgraSize(sourceDesc.Width, sourceDesc.Height,
                                        sourceDesc.Width * 4u) ||
            sourceDesc.Format != DXGI_FORMAT_B8G8R8A8_UNORM ||
            sourceDesc.SampleDesc.Count != 1 ||
            sourceDesc.MipLevels != 1 || sourceDesc.ArraySize != 1) {
            winrt::throw_hresult(HRESULT_FROM_WIN32(ERROR_INVALID_DATA));
        }

        if (!staging_ || stagingWidth_ != sourceDesc.Width ||
            stagingHeight_ != sourceDesc.Height) {
            staging_ = nullptr;
            D3D11_TEXTURE2D_DESC stagingDesc = sourceDesc;
            stagingDesc.Usage = D3D11_USAGE_STAGING;
            stagingDesc.BindFlags = 0;
            stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            stagingDesc.MiscFlags = 0;
            winrt::check_hresult(device_->CreateTexture2D(
                &stagingDesc, nullptr, staging_.put()));
            stagingWidth_ = sourceDesc.Width;
            stagingHeight_ = sourceDesc.Height;
        }
        context_->CopyResource(staging_.get(), source.get());
        context_->Flush();
    }

    void readback(std::uint32_t maxWidth, std::uint32_t maxHeight,
                  CaptureResult& result,
                  std::chrono::steady_clock::time_point deadline) {
        D3D11_MAPPED_SUBRESOURCE mapped{};
        for (;;) {
            const HRESULT mappedResult = context_->Map(
                staging_.get(), 0, D3D11_MAP_READ,
                D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
            if (mappedResult != DXGI_ERROR_WAS_STILL_DRAWING) {
                winrt::check_hresult(mappedResult);
                break;
            }
            if (std::chrono::steady_clock::now() >= deadline ||
                !processIsRunning(process_)) {
                winrt::throw_hresult(HRESULT_FROM_WIN32(WAIT_TIMEOUT));
            }
            Sleep(1);
        }
        struct Unmap {
            ID3D11DeviceContext* context;
            ID3D11Texture2D* texture;
            ~Unmap() { context->Unmap(texture, 0); }
        } unmap{context_.get(), staging_.get()};
        if (!mapped.pData || mapped.RowPitch < stagingWidth_ * 4u) {
            winrt::throw_hresult(HRESULT_FROM_WIN32(ERROR_INVALID_DATA));
        }
        copyScaledPixels(mapped, stagingWidth_, stagingHeight_,
                         maxWidth, maxHeight, result);
    }

    DWORD processId_ = 0;
    HWND window_ = nullptr;
    HANDLE process_ = nullptr;
    HRESULT lastError_ = S_OK;
    bool ready_ = false;
    bool closed_ = false;
    winrt::com_ptr<ID3D11Device> device_;
    winrt::com_ptr<ID3D11DeviceContext> context_;
    IDirect3DDevice directDevice_{nullptr};
    GraphicsCaptureItem item_{nullptr};
    Direct3D11CaptureFramePool framePool_{nullptr};
    GraphicsCaptureSession session_{nullptr};
    winrt::event_token frameToken_{};
    winrt::event_token closedToken_{};
    winrt::Windows::Graphics::SizeInt32 poolSize_{};
    mutable std::mutex mutex_;
    std::condition_variable condition_;
    Direct3D11CaptureFrame pendingFrame_{nullptr};
    std::uint64_t latestFrameId_ = 0;
    std::uint64_t consumedFrameId_ = 0;
    std::uint64_t errorGeneration_ = 0;
    std::int64_t pendingTime100ns_ = 0;
    std::int64_t latestTime100ns_ = 0;
    winrt::com_ptr<ID3D11Texture2D> staging_;
    std::uint32_t stagingWidth_ = 0;
    std::uint32_t stagingHeight_ = 0;
    wgc::policy::Representation deliveredRepresentation_;
    std::vector<std::uint8_t> deliveredPixels_;
    std::uint64_t deliveredHash_ = 0;
    std::uint32_t unchangedCount_ = 0;
};

class CaptureManager {
public:
    const CaptureResult& capture(const wgc::CaptureRequest& request) {
        result_.response = wgc::CaptureResponse{};
        result_.pixels.clear();
        constexpr auto supportedFlags = wgc::kCaptureFlagNoCursor |
            wgc::kCaptureFlagAllowRestore | wgc::kCaptureFlagOmitUnchangedPixels;
        if (request.processId == 0 || request.timeoutMs > 2000 ||
            (request.flags & ~supportedFlags) != 0 ||
            (request.maxWidth == 0) != (request.maxHeight == 0) ||
            request.maxWidth > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION ||
            request.maxHeight > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION) {
            result_.response.hresult = static_cast<std::int32_t>(E_INVALIDARG);
            return result_;
        }
        for (auto iterator = sessions_.begin(); iterator != sessions_.end();) {
            if (iterator->first != request.processId &&
                iterator->second->isClosed()) {
                iterator = sessions_.erase(iterator);
            } else {
                ++iterator;
            }
        }
        const HWND hint =
            reinterpret_cast<HWND>(static_cast<std::uintptr_t>(
                request.windowHint));
        HWND window = findWindowForProcess(request.processId, hint);
        auto existing = sessions_.find(request.processId);
        if (existing != sessions_.end()) {
            const HWND capturedWindow = existing->second->windowHandle();
            if (window && (existing->second->isClosed() ||
                           capturedWindow != window)) {
                sessions_.erase(existing);
                existing = sessions_.end();
            }
        }
        if (existing != sessions_.end()) {
            const CaptureResult& result =
                existing->second->capture(request.timeoutMs, window,
                                          request.maxWidth, request.maxHeight,
                                          request.flags, result_);
            if (result.response.state != static_cast<std::uint32_t>(
                                             wgc::CaptureState::Closed)) {
                return result;
            }
            const HWND capturedWindow = reinterpret_cast<HWND>(
                static_cast<std::uintptr_t>(result.response.window));
            if (window && capturedWindow != window) {
                sessions_.erase(existing);
            } else {
                return result;
            }
        }
        if (!window) {
            result_.response.state =
                static_cast<std::uint32_t>(wgc::CaptureState::Unavailable);
            result_.response.hresult = static_cast<std::int32_t>(
                HRESULT_FROM_WIN32(ERROR_NOT_FOUND));
            return result_;
        }

        auto session = CaptureSession::create(request.processId, window);
        sessions_[request.processId] = std::move(session);
        result_.response = wgc::CaptureResponse{};
        return sessions_[request.processId]->capture(
            request.timeoutMs, window, request.maxWidth, request.maxHeight,
            request.flags, result_);
    }

    void reset(DWORD processId) {
        if (processId == 0) {
            sessions_.clear();
        } else {
            sessions_.erase(processId);
        }
    }

private:
    std::unordered_map<DWORD, std::shared_ptr<CaptureSession>> sessions_;
    CaptureResult result_;
};

bool sendResponse(PipeConnection& pipe, std::uint32_t requestId,
                  const CaptureResult& result) {
    if (result.pixels.size() > kMaxFrameBytes) return false;
    wgc::MessageHeader header;
    header.type = static_cast<std::uint16_t>(wgc::MessageType::Response);
    header.requestId = requestId;
    header.payloadSize =
        static_cast<std::uint32_t>(sizeof(result.response) +
                                   result.pixels.size());
    return pipe.write(&header, sizeof(header)) &&
           pipe.write(&result.response, sizeof(result.response)) &&
           (result.pixels.empty() ||
            pipe.write(result.pixels.data(), result.pixels.size()));
}

bool parseArguments(int argc, wchar_t** argv, std::wstring& pipeName,
                    DWORD& parentId) {
    for (int index = 1; index + 1 < argc; ++index) {
        const std::wstring argument = argv[index];
        if (argument == L"--pipe") {
            pipeName = argv[++index];
        } else if (argument == L"--parent-pid") {
            wchar_t* end = nullptr;
            const unsigned long value =
                std::wcstoul(argv[++index], &end, 10);
            if (!end || *end != L'\0' || value == 0) return false;
            parentId = static_cast<DWORD>(value);
        }
    }
    return !pipeName.empty() && parentId != 0;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return 2;

    std::wstring pipeName;
    DWORD parentId = 0;
    const bool argumentsValid = parseArguments(argc, argv, pipeName, parentId);
    LocalFree(argv);
    if (!argumentsValid) return 2;

    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    HANDLE parent = OpenProcess(SYNCHRONIZE, FALSE, parentId);
    if (!parent) return 3;

    HANDLE pipe = CreateNamedPipeW(
        pipeName.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT |
            PIPE_REJECT_REMOTE_CLIENTS,
        1,
        16u * 1024u * 1024u, 16u * 1024u * 1024u, 0, nullptr);
    if (pipe == INVALID_HANDLE_VALUE) {
        CloseHandle(parent);
        return 4;
    }

    PipeConnection connection(pipe, parent);
    if (!connection.connect()) {
        CloseHandle(pipe);
        CloseHandle(parent);
        return 5;
    }

    CaptureManager manager;
    for (;;) {
        if (WaitForSingleObject(parent, 0) == WAIT_OBJECT_0) break;

        wgc::MessageHeader header;
        if (!connection.read(&header, sizeof(header), INFINITE)) break;
        if (header.magic != wgc::kMagic || header.version != wgc::kVersion ||
            header.payloadSize > sizeof(wgc::CaptureRequest)) {
            break;
        }

        const auto type = static_cast<wgc::MessageType>(header.type);
        if (type == wgc::MessageType::Bye) break;
        if (type == wgc::MessageType::Reset) {
            if (header.payloadSize != sizeof(wgc::CaptureRequest)) break;
            wgc::CaptureRequest request;
            if (!connection.read(&request, sizeof(request))) break;
            manager.reset(request.processId);
            if (!sendResponse(connection, header.requestId, CaptureResult{})) break;
            continue;
        }
        if (type != wgc::MessageType::Capture ||
            header.payloadSize != sizeof(wgc::CaptureRequest)) {
            break;
        }

        wgc::CaptureRequest request;
        if (!connection.read(&request, sizeof(request))) break;
        if (!sendResponse(connection, header.requestId, manager.capture(request))) {
            break;
        }
    }

    DisconnectNamedPipe(pipe);
    CloseHandle(pipe);
    CloseHandle(parent);
    return 0;
}
