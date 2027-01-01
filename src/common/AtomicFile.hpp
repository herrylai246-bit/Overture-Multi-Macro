#pragma once

#include <string>

namespace atomic_file {
// The destination is replaced only after the complete sibling file is closed.
bool write(const std::wstring& destination, const std::string& bytes);
}
