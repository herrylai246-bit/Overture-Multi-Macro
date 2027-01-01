#include "AtomicFile.hpp"

#include <windows.h>
#include <objbase.h>
#include <algorithm>
#include <filesystem>

namespace atomic_file {

namespace {
bool replaceWhenAvailable(const std::filesystem::path& temporary, const std::wstring& destination) {
    // NTFS can briefly deny delete sharing while a competing rename completes.
    // Each attempt still swaps a complete file; a persistent lock fails closed.
    for (DWORD attempt = 0; ; ++attempt) {
        if (MoveFileExW(temporary.c_str(), destination.c_str(),
                        MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
        const DWORD error = GetLastError();
        if (attempt == 5 || (error != ERROR_SHARING_VIOLATION &&
            error != ERROR_LOCK_VIOLATION && error != ERROR_ACCESS_DENIED)) return false;
        Sleep(10 * (attempt + 1));
    }
}
}

bool write(const std::wstring& destination, const std::string& bytes) {
    if (destination.empty()) return false;
    GUID id{};
    wchar_t name[39]{};
    if (FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, name, 39)) return false;
    const auto parent = std::filesystem::path(destination).parent_path();
    const auto temporary = parent / (std::wstring(name) + L".tmp");
    HANDLE file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr,
                              CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;

    size_t offset = 0;
    while (offset < bytes.size()) {
        const auto length = static_cast<DWORD>((std::min)(bytes.size() - offset, size_t{1024 * 1024}));
        DWORD written = 0;
        if (!WriteFile(file, bytes.data() + offset, length, &written, nullptr) || written == 0) break;
        offset += written;
    }
    const bool complete = offset == bytes.size() && FlushFileBuffers(file);
    const bool closed = CloseHandle(file) != FALSE;
    if (complete && closed && replaceWhenAvailable(temporary, destination)) return true;
    DeleteFileW(temporary.c_str());
    return false;
}
}
