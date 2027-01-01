#pragma once
#include <filesystem>
#include <string>

namespace runtime_files {
// Before opening the UI, verify all of the embedded runtime files. The caller
// must stop on failure instead of loading a neighbouring DLL or script.
bool prepare(std::wstring& failedFile);
const std::filesystem::path& directory();
}
