#pragma once

#include <windows.h>

#include <filesystem>
#include <stdexcept>
#include <string>
#include <utility>

// Every test process owns a fresh profile. A failed assertion or early return
// must never leave fixtures in the user's Roblox logs or Macro settings.
class TestEnvironment {
public:
    TestEnvironment() {
        oldAppData_ = readVariable(L"APPDATA");
        oldLocalAppData_ = readVariable(L"LOCALAPPDATA");
        oldTemp_ = readVariable(L"TEMP");
        oldTmp_ = readVariable(L"TMP");
        wchar_t temp[MAX_PATH]{};
        if (!GetTempPathW(MAX_PATH, temp)) {
            throw std::runtime_error("Cannot locate test temporary directory");
        }
        root_ = std::filesystem::path(temp) /
            (L"OvertureTests-" + std::to_wstring(GetCurrentProcessId()) +
             L"-" + std::to_wstring(GetTickCount64()));
        if (!std::filesystem::create_directory(root_)) {
            throw std::runtime_error("Cannot create an exclusive test profile");
        }
        try {
            std::filesystem::create_directories(root_ / L"Roaming");
            std::filesystem::create_directories(root_ / L"Local/Roblox/logs");
            std::filesystem::create_directory(root_ / L"Temp");
            if (!SetEnvironmentVariableW(L"APPDATA", (root_ / L"Roaming").c_str()) ||
                !SetEnvironmentVariableW(L"LOCALAPPDATA", (root_ / L"Local").c_str()) ||
                !SetEnvironmentVariableW(L"TEMP", (root_ / L"Temp").c_str()) ||
                !SetEnvironmentVariableW(L"TMP", (root_ / L"Temp").c_str())) {
                throw std::runtime_error("Cannot isolate test environment");
            }
        } catch (...) {
            restore();
            cleanup();
            throw;
        }
    }

    ~TestEnvironment() {
        restore();
        cleanup();
    }
    TestEnvironment(const TestEnvironment&) = delete;
    TestEnvironment& operator=(const TestEnvironment&) = delete;

private:
    struct Variable { bool present = false; std::wstring value; };
    static Variable readVariable(const wchar_t* name) {
        const DWORD size = GetEnvironmentVariableW(name, nullptr, 0);
        if (!size) return {};
        std::wstring value(size, L'\0');
        const DWORD length = GetEnvironmentVariableW(name, value.data(), size);
        value.resize(length);
        return {true, std::move(value)};
    }
    void restore() noexcept {
        SetEnvironmentVariableW(L"APPDATA",
            oldAppData_.present ? oldAppData_.value.c_str() : nullptr);
        SetEnvironmentVariableW(L"LOCALAPPDATA",
            oldLocalAppData_.present ? oldLocalAppData_.value.c_str() : nullptr);
        SetEnvironmentVariableW(L"TEMP", oldTemp_.present ? oldTemp_.value.c_str() : nullptr);
        SetEnvironmentVariableW(L"TMP", oldTmp_.present ? oldTmp_.value.c_str() : nullptr);
    }
    void cleanup() noexcept {
        // root_ is exclusively created above; never derived from an app setting.
        std::error_code ignored;
        std::filesystem::remove_all(root_, ignored);
    }
    std::filesystem::path root_;
    Variable oldAppData_, oldLocalAppData_, oldTemp_, oldTmp_;
};
