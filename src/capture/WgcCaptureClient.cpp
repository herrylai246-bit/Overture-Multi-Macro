#ifdef OVERTURE_SINGLE_FILE
#include "../common/RuntimeFiles.hpp"
#endif
#define NOMINMAX
#include "WgcCaptureClient.hpp"

#include "../../res/embedded_payloads.hpp"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <iterator>
#include <mutex>
#include <string>
#include <vector>

#include "WindowCapture.hpp"
#include "WgcFramePolicy.hpp"

namespace window_capture {

namespace {

constexpr wchar_t kPipePrefix[] = L"\\\\.\\pipe\\OvertureWgc-";
constexpr std::size_t kMaxFrameBytes = wgc::policy::kMaxFrameBytes;
std::atomic<std::uint64_t> nextPipeId{1};

CaptureState mapCaptureState(wgc::CaptureState state) {
    switch (state) {
        case wgc::CaptureState::Live:
            return CaptureState::Live;
        case wgc::CaptureState::Stale:
            return CaptureState::Stale;
        case wgc::CaptureState::Blank:
            return CaptureState::Blank;
        case wgc::CaptureState::Minimized:
            return CaptureState::Minimized;
        case wgc::CaptureState::Closed:
            return CaptureState::Closed;
        case wgc::CaptureState::Unavailable:
        default:
            return CaptureState::Unavailable;
    }
}

std::wstring quoteArgument(const std::wstring& value) {
    return L"\"" + value + L"\"";
}

bool isSuccessfulRead(DWORD read, std::size_t expected) {
    return read == static_cast<DWORD>(expected);
}

#ifndef OVERTURE_SINGLE_FILE
bool writeResourceToFile(int resourceId, const std::wstring& path) {
    if (path.empty()) return false;

    HRSRC resource = FindResourceW(nullptr, MAKEINTRESOURCEW(resourceId),
                                   MAKEINTRESOURCEW(10));
    if (!resource) return false;
    const DWORD resourceSize = SizeofResource(nullptr, resource);
    HGLOBAL loaded = LoadResource(nullptr, resource);
    const void* bytes = loaded ? LockResource(loaded) : nullptr;
    if (!bytes || resourceSize == 0) return false;

    WIN32_FILE_ATTRIBUTE_DATA info{};
    if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &info) &&
        (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
        ULARGE_INTEGER size{};
        size.LowPart = info.nFileSizeLow;
        size.HighPart = info.nFileSizeHigh;
        if (size.QuadPart == resourceSize) return true;
    }

    std::filesystem::path destination(path);
    std::error_code error;
    std::filesystem::create_directories(destination.parent_path(), error);
    const std::wstring temporary = path + L".part";
    HANDLE file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const BOOL ok =
        WriteFile(file, bytes, resourceSize, &written, nullptr) &&
        written == resourceSize;
    CloseHandle(file);
    if (!ok) {
        DeleteFileW(temporary.c_str());
        return false;
    }
    if (MoveFileExW(temporary.c_str(), path.c_str(),
                    MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED)) {
        return true;
    }
    DeleteFileW(temporary.c_str());
    if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &info) &&
        (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
        ULARGE_INTEGER size{};
        size.LowPart = info.nFileSizeLow;
        size.HighPart = info.nFileSizeHigh;
        return size.QuadPart == resourceSize;
    }
    return false;
}

std::wstring moduleDirectory() {
    wchar_t executable[MAX_PATH * 2]{};
    const DWORD length =
        GetModuleFileNameW(nullptr, executable, std::size(executable));
    if (length == 0 || length >= std::size(executable)) return {};
    std::filesystem::path path(std::wstring(executable, length));
    path.remove_filename();
    return path.wstring();
}

#endif
}  // namespace

void ensureBundledCaptureFiles() {
#ifndef OVERTURE_SINGLE_FILE
    static std::once_flag once;
    std::call_once(once, [] {
        const std::wstring directory = moduleDirectory();
        if (directory.empty()) return;
        std::filesystem::path root(directory);
        writeResourceToFile(IDR_CAPTURE_HELPER,
                            (root / L"OvertureCaptureHelper.exe").wstring());
        writeResourceToFile(
            IDR_EDEN_REFERENCE,
            (root / L"test-assets" / L"eden-reference.png").wstring());
    });
#endif
}

WgcCaptureClient::~WgcCaptureClient() {
    stop();
}

std::wstring WgcCaptureClient::helperPath() const {
#ifdef OVERTURE_SINGLE_FILE
    return (runtime_files::directory() / L"OvertureCaptureHelper.exe").wstring();
#else
    wchar_t executable[MAX_PATH * 2]{};
    const DWORD length =
        GetModuleFileNameW(nullptr, executable, std::size(executable));
    if (length == 0 || length >= std::size(executable)) return {};
    std::filesystem::path path(std::wstring(executable, length));
    path.replace_filename(L"OvertureCaptureHelper.exe");
    return path.wstring();
#endif
}

bool WgcCaptureClient::available() const {
    const std::wstring path = helperPath();
    if (path.empty()) return false;
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES &&
           (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

void WgcCaptureClient::closeLocked() {
    if (pipe_ != INVALID_HANDLE_VALUE) {
        CloseHandle(pipe_);
        pipe_ = INVALID_HANDLE_VALUE;
    }
    if (helperProcess_) {
        if (WaitForSingleObject(helperProcess_, 0) == WAIT_TIMEOUT) {
            TerminateProcess(helperProcess_, 0);
            WaitForSingleObject(helperProcess_, 1000);
        }
        CloseHandle(helperProcess_);
        helperProcess_ = nullptr;
    }
    pipeName_.clear();
}

void WgcCaptureClient::stop() {
    std::lock_guard<std::mutex> lock(mutex_);
    closeLocked();
}

bool WgcCaptureClient::connectLocked() {
    if (pipe_ != INVALID_HANDLE_VALUE) return true;
    ensureBundledCaptureFiles();
    const std::wstring executable = helperPath();
    if (executable.empty() || !available()) {
        return false;
    }

    pipeName_ = std::wstring(kPipePrefix) +
                std::to_wstring(GetCurrentProcessId()) + L"-" +
                std::to_wstring(GetTickCount64()) + L"-" +
                std::to_wstring(nextPipeId.fetch_add(1, std::memory_order_relaxed));
    std::wstring command =
        quoteArgument(executable) + L" --pipe " + quoteArgument(pipeName_) +
        L" --parent-pid " + std::to_wstring(GetCurrentProcessId());
    std::vector<wchar_t> commandLine(command.begin(), command.end());
    commandLine.push_back(L'\0');

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(nullptr, commandLine.data(), nullptr, nullptr, FALSE,
                         CREATE_NO_WINDOW | DETACHED_PROCESS, nullptr, nullptr,
                         &startup, &process)) {
        pipeName_.clear();
        return false;
    }
    CloseHandle(process.hThread);
    helperProcess_ = process.hProcess;

    const ULONGLONG deadline = GetTickCount64() + 5000;
    while (GetTickCount64() < deadline) {
        pipe_ = CreateFileW(pipeName_.c_str(), GENERIC_READ | GENERIC_WRITE, 0,
                            nullptr, OPEN_EXISTING, 0, nullptr);
        if (pipe_ != INVALID_HANDLE_VALUE) {
            DWORD mode = PIPE_READMODE_BYTE;
            if (SetNamedPipeHandleState(pipe_, &mode, nullptr, nullptr)) {
                return true;
            }
            CloseHandle(pipe_);
            pipe_ = INVALID_HANDLE_VALUE;
        }
        if (WaitForSingleObject(helperProcess_, 0) != WAIT_TIMEOUT) break;
        Sleep(50);
    }

    closeLocked();
    return false;
}

bool WgcCaptureClient::writeAllLocked(const void* data, std::size_t size) {
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    while (size > 0) {
        const DWORD chunk = static_cast<DWORD>(
            std::min<std::size_t>(size, static_cast<std::size_t>(1u << 20)));
        DWORD written = 0;
        if (!WriteFile(pipe_, bytes, chunk, &written, nullptr) ||
            !isSuccessfulRead(written, chunk)) {
            return false;
        }
        bytes += written;
        size -= written;
    }
    return true;
}

bool WgcCaptureClient::readAllLocked(void* data, std::size_t size,
                                     std::uint32_t timeoutMs) {
    auto* bytes = static_cast<std::uint8_t*>(data);
    const ULONGLONG deadline = GetTickCount64() + timeoutMs;
    while (size > 0) {
        DWORD available = 0;
        if (!PeekNamedPipe(pipe_, nullptr, 0, nullptr, &available, nullptr)) {
            return false;
        }
        if (available == 0) {
            if (helperProcess_ &&
                WaitForSingleObject(helperProcess_, 0) != WAIT_TIMEOUT) {
                return false;
            }
            if (GetTickCount64() >= deadline) return false;
            Sleep(10);
            continue;
        }
        const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(
            size, std::min<std::size_t>(available, 1u << 20)));
        DWORD read = 0;
        if (!ReadFile(pipe_, bytes, chunk, &read, nullptr) ||
            read == 0) {
            return false;
        }
        bytes += read;
        size -= read;
    }
    return true;
}

bool WgcCaptureClient::capture(DWORD processId, HWND windowHint,
                               ProcessCaptureResult& result,
                               std::uint32_t timeoutMs,
                               std::uint32_t extraFlags,
                               std::uint32_t maxWidth,
                               std::uint32_t maxHeight) {
    result = ProcessCaptureResult{};
    if (processId == 0) return false;

    std::lock_guard<std::mutex> lock(mutex_);
    if (!connectLocked()) {
        result.state = CaptureState::Unavailable;
        return false;
    }

    wgc::CaptureRequest request;
    request.processId = processId;
    request.windowHint = reinterpret_cast<std::uint64_t>(windowHint);
    request.timeoutMs = std::clamp<std::uint32_t>(timeoutMs, 50, 2000);
    request.flags = wgc::kCaptureFlagNoCursor | extraFlags;
    if (maxWidth > 0 && maxHeight > 0) {
        request.maxWidth = maxWidth;
        request.maxHeight = maxHeight;
    }
    wgc::MessageHeader header;
    header.type = static_cast<std::uint16_t>(wgc::MessageType::Capture);
    header.requestId = nextRequestId_++;
    header.payloadSize = sizeof(request);

    if (!writeAllLocked(&header, sizeof(header)) ||
        !writeAllLocked(&request, sizeof(request))) {
        closeLocked();
        result.state = CaptureState::Unavailable;
        return false;
    }

    wgc::MessageHeader responseHeader;
    if (!readAllLocked(&responseHeader, sizeof(responseHeader)) ||
        responseHeader.magic != wgc::kMagic ||
        responseHeader.version != wgc::kVersion ||
        responseHeader.type != static_cast<std::uint16_t>(
                                    wgc::MessageType::Response) ||
        responseHeader.requestId != header.requestId ||
        responseHeader.payloadSize < sizeof(wgc::CaptureResponse) ||
        responseHeader.payloadSize >
            sizeof(wgc::CaptureResponse) + kMaxFrameBytes) {
        closeLocked();
        result.state = CaptureState::Unavailable;
        return false;
    }

    wgc::CaptureResponse response;
    if (!readAllLocked(&response, sizeof(response))) {
        closeLocked();
        result.state = CaptureState::Unavailable;
        return false;
    }
    const std::size_t trailingBytes =
        responseHeader.payloadSize - sizeof(response);
    const bool hasFreshFrame =
        response.state == static_cast<std::uint32_t>(wgc::CaptureState::Live) ||
        response.state == static_cast<std::uint32_t>(wgc::CaptureState::Blank);
    const bool omitted = hasFreshFrame && response.imageBytes == 0;
    const bool validDimensions = wgc::policy::validBgraSize(
        response.width, response.height, response.stride);
    DWORD windowOwner = 0;
    if (hasFreshFrame) {
        GetWindowThreadProcessId(
            reinterpret_cast<HWND>(static_cast<std::uintptr_t>(response.window)),
            &windowOwner);
    }
    if (response.imageBytes != trailingBytes ||
        response.imageBytes > kMaxFrameBytes ||
        response.state > static_cast<std::uint32_t>(wgc::CaptureState::Closed) ||
        response.blackPermille > 1000 ||
        (hasFreshFrame &&
         (response.frameId == 0 || response.qpc == 0 ||
          response.window == 0 || windowOwner != processId ||
          !validDimensions ||
          response.format != static_cast<std::uint32_t>(wgc::PixelFormat::Bgra8) ||
          response.width > request.maxWidth ||
          response.height > request.maxHeight)) ||
        (!hasFreshFrame &&
         (response.imageBytes != 0 || response.frameId != 0 ||
          response.qpc != 0)) ||
        (omitted &&
         ((request.flags & wgc::kCaptureFlagOmitUnchangedPixels) == 0 ||
          response.state != static_cast<std::uint32_t>(wgc::CaptureState::Live) ||
          response.unchangedCount == 0)) ||
        (response.imageBytes > 0 &&
         (!validDimensions ||
          static_cast<std::uint64_t>(response.stride) * response.height !=
              response.imageBytes))) {
        closeLocked();
        result.state = CaptureState::Unavailable;
        return false;
    }

    result.state = mapCaptureState(
        static_cast<wgc::CaptureState>(response.state));
    result.hresult = response.hresult;
    result.window = response.window;
    result.frameId = response.frameId;
    result.qpc = response.qpc;
    result.contentHash = response.contentHash;
    result.blackPermille = response.blackPermille;
    result.unchangedCount = response.unchangedCount;
    result.frame.width = static_cast<int>(response.width);
    result.frame.height = static_cast<int>(response.height);
    if (response.imageBytes > 0) {
        result.frame.pixels.resize(response.imageBytes);
        if (!readAllLocked(result.frame.pixels.data(),
                           result.frame.pixels.size())) {
            closeLocked();
            result.state = CaptureState::Unavailable;
            result.frame = Frame{};
            return false;
        }
    }
    result.fresh = hasFreshFrame;
    result.unchanged = omitted;
    return true;
}

WgcCaptureClient& wgcClient() {
    static WgcCaptureClient client;
    return client;
}

bool captureProcessFrame(DWORD processId, HWND windowHint,
                         ProcessCaptureResult& result,
                         std::uint32_t timeoutMs,
                         std::uint32_t extraFlags,
                         std::uint32_t maxWidth,
                         std::uint32_t maxHeight) {
    return wgcClient().capture(processId, windowHint, result, timeoutMs,
                               extraFlags, maxWidth, maxHeight);
}

bool backgroundCaptureAvailable() {
    ensureBundledCaptureFiles();
    return wgcClient().available();
}

}  // namespace window_capture
