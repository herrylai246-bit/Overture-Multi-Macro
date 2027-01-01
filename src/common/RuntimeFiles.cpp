#define NOMINMAX
#include "RuntimeFiles.hpp"
#include "AtomicFile.hpp"
#include "../../res/embedded_payloads.hpp"
#include <windows.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <iterator>
#include <vector>

namespace runtime_files {
namespace {
namespace fs = std::filesystem;
struct Entry { int id; const wchar_t* name; };
constexpr Entry files[] = {
    {IDR_WEBVIEW_LOADER, L"WebView2Loader.dll"},
    {IDR_UPDATE_SCRIPT, L"Update.ps1"},
    {IDR_FONT, L"NotoSansHK-VF.ttf"},
    {IDR_OFL, L"OFL.txt"},
    {IDR_LICENSE, L"LICENSE"},
    {IDR_NOTICES, L"THIRD-PARTY-NOTICES.md"},
    {IDR_WEBVIEW_LICENSE, L"third_party/webview2/LICENSE.txt"},
    {IDR_WEBVIEW_NOTICES, L"third_party/webview2/NOTICE.txt"},
#ifdef OVERTURE_BUNDLED_HELPER
    {IDR_CAPTURE_HELPER, L"OvertureCaptureHelper.exe"},
#endif
#ifndef OVERTURE_CODE_ONLY
    {IDR_EDEN_REFERENCE, L"test-assets/eden-reference.png"},
#endif
};
struct Cache {
    fs::path root;
    // Deny writes and renames until exit, including between validation and load.
    std::vector<HANDLE> locks;
    ~Cache() { for (auto file : locks) CloseHandle(file); }
};
Cache cache;

bool ensureDirectory(const fs::path& path) {
    if (!CreateDirectoryW(path.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS)
        return false;
    const DWORD flags = GetFileAttributesW(path.c_str());
    return flags != INVALID_FILE_ATTRIBUTES && (flags & FILE_ATTRIBUTE_DIRECTORY)
        && !(flags & FILE_ATTRIBUTE_REPARSE_POINT);
}

bool validate(const fs::path& path, const char* content, DWORD length) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                              OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    BY_HANDLE_FILE_INFORMATION info{};
    bool match = GetFileInformationByHandle(file, &info) &&
                 !(info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) &&
                 !info.nFileSizeHigh && info.nFileSizeLow == length;
    std::array<char, 65536> buffer;
    for (DWORD offset = 0; match && offset < length;) {
        const DWORD take = std::min<DWORD>(buffer.size(), length - offset);
        DWORD read = 0;
        match = ReadFile(file, buffer.data(), take, &read, nullptr) && read == take &&
                !std::memcmp(content + offset, buffer.data(), take);
        offset += take;
    }
    if (match) cache.locks.push_back(file);
    else CloseHandle(file);
    return match;
}

bool materialize(const Entry& entry) {
    HRSRC resource = FindResourceW(nullptr, MAKEINTRESOURCEW(entry.id), MAKEINTRESOURCEW(10));
    if (!resource) return false;
    DWORD size = SizeofResource(nullptr, resource);
    HGLOBAL handle = LoadResource(nullptr, resource);
    const auto* bytes = handle ? static_cast<const char*>(LockResource(handle)) : nullptr;
    if (!bytes || !size) return false;
    auto dir = cache.root;
    const fs::path relative(entry.name);
    for (const auto& part : relative.parent_path()) {
        dir /= part;
        if (!ensureDirectory(dir)) return false;
    }
    const auto file = cache.root / relative;
    if (validate(file, bytes, size)) return true;
    const DWORD attr = GetFileAttributesW(file.c_str());
    if (attr != INVALID_FILE_ATTRIBUTES &&
        (attr & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) return false;
    // Concurrent launches may both create the file. Only verified bytes count.
    atomic_file::write(file.wstring(), std::string(bytes, size));
    return validate(file, bytes, size);
}
}

const std::filesystem::path& directory() { return cache.root; }

bool prepare(std::wstring& failedFile) {
    failedFile = L"%LOCALAPPDATA%";
    wchar_t local[32768]{};
    const DWORD count = GetEnvironmentVariableW(L"LOCALAPPDATA", local, std::size(local));
    if (!count || count >= std::size(local)) return false;
    cache.root = fs::path(local);
    if (!cache.root.is_absolute() || cache.root.native().rfind(L"\\\\", 0) == 0) return false;
    for (const auto part : { L"OvertureMultiMacro", L"Runtime", OVERTURE_RUNTIME_ID }) {
        cache.root /= part;
        failedFile = cache.root.wstring();
        if (!ensureDirectory(cache.root)) return false;
    }
    for (const auto& entry : files) {
        failedFile = (cache.root / entry.name).wstring();
        if (!materialize(entry)) return false;
    }
    failedFile.clear();
    return true;
}
}
