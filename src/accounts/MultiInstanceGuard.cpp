#include "MultiInstanceGuard.hpp"

#include <windows.h>

#include <system_error>
#include <thread>

namespace {

constexpr wchar_t kRobloxSingletonMutex[] = L"ROBLOX_singletonMutex";

}

MultiInstanceGuard::~MultiInstanceGuard() {
    disableRobloxMultiInstance();
    disable();
}

bool MultiInstanceGuard::enable() {
    if (handle_) return active();

    SetLastError(ERROR_SUCCESS);
    // Never reserve ROBLOX_singletonEvent. Roblox creates that Event itself and
    // refuses to start normally when another process owns the name.
    HANDLE handle =
        CreateMutexW(nullptr, TRUE, L"OvertureMultiMacroGuard");
    lastError_ = GetLastError();
    if (!handle) {
        alreadyExisted_ = lastError_ == ERROR_INVALID_HANDLE;
        return false;
    }

    if (lastError_ == ERROR_ALREADY_EXISTS) {
        alreadyExisted_ = true;
        CloseHandle(handle);
        return false;
    }
    handle_ = handle;
    alreadyExisted_ = false;
    return active();
}

void MultiInstanceGuard::disable() {
    if (!handle_) return;

    CloseHandle(static_cast<HANDLE>(handle_));
    handle_ = nullptr;
    alreadyExisted_ = false;
    lastError_ = 0;
}

std::string MultiInstanceGuard::statusText() const {
    if (active()) {
        return "已啟用執行保護。";
    }
    if (alreadyExisted_) {
        return "已有另一個程式視窗正在執行。請關閉後再啟動本程式。";
    }
    if (lastError_ == ERROR_ACCESS_DENIED) {
        return "Windows 拒絕啟用 Roblox 多開保護。請嘗試以系統管理員"
               "身分執行本程式。";
    }
    return "無法啟用 Roblox 多開模式（Windows 錯誤 " +
           std::to_string(lastError_) + "）。";
}

bool MultiInstanceGuard::enableRobloxMultiInstance() {
    if (!active()) {
        robloxMultiInstanceError_ = ERROR_ACCESS_DENIED;
        return false;
    }
    if (robloxMultiInstanceEnabled_) return true;

    HANDLE stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!stopEvent) {
        robloxMultiInstanceError_ = GetLastError();
        return false;
    }

    SetLastError(ERROR_SUCCESS);
    HANDLE singletonMutex =
        CreateMutexW(nullptr, FALSE, kRobloxSingletonMutex);
    const DWORD mutexError = GetLastError();
    if (!singletonMutex) {
        robloxMultiInstanceError_ = mutexError;
        CloseHandle(stopEvent);
        return false;
    }

    robloxStopEvent_ = stopEvent;
    robloxMultiInstanceError_ = ERROR_SUCCESS;
    robloxMultiInstanceHeld_ = false;

    try {
        robloxWorker_ = std::thread([this, stopEvent, singletonMutex]() {
            HANDLE waits[] = {stopEvent, singletonMutex};
            const DWORD result =
                WaitForMultipleObjects(2, waits, FALSE, INFINITE);
            if (result == WAIT_OBJECT_0 + 1 ||
                result == WAIT_ABANDONED_0 + 1) {
                robloxMultiInstanceHeld_ = true;
                WaitForSingleObject(stopEvent, INFINITE);
                robloxMultiInstanceHeld_ = false;
                ReleaseMutex(singletonMutex);
            }
            CloseHandle(singletonMutex);
        });
    } catch (const std::system_error& error) {
        robloxMultiInstanceError_ =
            static_cast<unsigned long>(error.code().value());
        CloseHandle(singletonMutex);
        CloseHandle(stopEvent);
        robloxStopEvent_ = nullptr;
        return false;
    }

    robloxMultiInstanceEnabled_ = true;
    return true;
}

void MultiInstanceGuard::disableRobloxMultiInstance() {
    if (!robloxMultiInstanceEnabled_ && !robloxStopEvent_ &&
        !robloxWorker_.joinable()) {
        return;
    }

    HANDLE stopEvent = static_cast<HANDLE>(robloxStopEvent_);
    if (stopEvent) SetEvent(stopEvent);
    if (robloxWorker_.joinable()) robloxWorker_.join();

    if (stopEvent) CloseHandle(stopEvent);
    robloxStopEvent_ = nullptr;
    robloxMultiInstanceEnabled_ = false;
    robloxMultiInstanceHeld_ = false;
}

bool MultiInstanceGuard::robloxMultiInstanceEnabled() const {
    return robloxMultiInstanceEnabled_;
}

bool MultiInstanceGuard::robloxMultiInstanceHeld() const {
    return robloxMultiInstanceHeld_;
}

std::string MultiInstanceGuard::robloxMultiInstanceStatusText() const {
    if (!robloxMultiInstanceEnabled_) {
        return "Roblox 多開模式尚未啟用。";
    }
    if (robloxMultiInstanceHeld_) {
        return "已取得 Roblox 多開鎖，可以啟動多個帳戶。";
    }
    if (robloxMultiInstanceError_ != ERROR_SUCCESS) {
        return "無法取得 Roblox 多開鎖（Windows 錯誤 " +
               std::to_string(robloxMultiInstanceError_) + "）。";
    }
    return "正在等待現有的 Roblox 視窗釋放多開鎖。"
           "請先關閉所有 Roblox 視窗。";
}
