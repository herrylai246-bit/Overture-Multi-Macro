#define NOMINMAX

#include "RobloxInputGuard.hpp"

#include <atomic>
#include <cstdint>
#include <windows.h>

namespace {

constexpr std::uint32_t kVirtualKeyMask = 0xffffu;

constexpr std::uint32_t packBinding(HotkeyBinding binding) {
    return (static_cast<std::uint32_t>(binding.modifiers) << 16) |
           (static_cast<std::uint32_t>(binding.key) & kVirtualKeyMask);
}

// A single atomic update keeps the hook from reading a key and modifiers
// from two different registrations.
std::atomic<std::uint32_t> guardStopHotkey{packBinding(HotkeySettings{}.stop)};

unsigned int modifierForKey(DWORD key) {
    switch (key) {
        case VK_CONTROL:
        case VK_LCONTROL:
        case VK_RCONTROL:
            return MOD_CONTROL;
        case VK_MENU:
        case VK_LMENU:
        case VK_RMENU:
            return MOD_ALT;
        case VK_SHIFT:
        case VK_LSHIFT:
        case VK_RSHIFT:
            return MOD_SHIFT;
        default:
            return 0;
    }
}

unsigned int heldModifiers() {
    unsigned int modifiers = 0;
    if (GetAsyncKeyState(VK_CONTROL) < 0) modifiers |= MOD_CONTROL;
    if (GetAsyncKeyState(VK_MENU) < 0) modifiers |= MOD_ALT;
    if (GetAsyncKeyState(VK_SHIFT) < 0) modifiers |= MOD_SHIFT;
    if (GetAsyncKeyState(VK_LWIN) < 0 || GetAsyncKeyState(VK_RWIN) < 0) {
        modifiers |= MOD_WIN;
    }
    return modifiers;
}

LRESULT CALLBACK blockPhysicalKeyboard(int code, WPARAM wParam,
                                       LPARAM lParam) {
    if (code == HC_ACTION) {
        const auto* event =
            reinterpret_cast<const KBDLLHOOKSTRUCT*>(lParam);
        // Release any key that may have been pressed before the guard began.
        if ((event->flags & (LLKHF_INJECTED | LLKHF_UP)) == 0) {
            const auto binding = guardStopHotkey.load(std::memory_order_relaxed);
            const auto stopKey = binding & kVirtualKeyMask;
            const auto stopModifiers = binding >> 16;
            if ((modifierForKey(event->vkCode) & stopModifiers) == 0 &&
                (event->vkCode != stopKey || heldModifiers() != stopModifiers)) {
                return 1;
            }
        }
    }
    return CallNextHookEx(nullptr, code, wParam, lParam);
}

LRESULT CALLBACK blockPhysicalMouse(int code, WPARAM wParam, LPARAM lParam) {
    if (code == HC_ACTION) {
        const auto* event =
            reinterpret_cast<const MSLLHOOKSTRUCT*>(lParam);
        if ((event->flags & LLMHF_INJECTED) == 0) {
            return 1;
        }
    }
    return CallNextHookEx(nullptr, code, wParam, lParam);
}

}  // namespace

void setGuardStopHotkey(HotkeyBinding binding) {
    guardStopHotkey.store(packBinding(binding), std::memory_order_relaxed);
}

ScopedUserInputBlock::ScopedUserInputBlock() {
    worker_ = std::thread(&ScopedUserInputBlock::runHookThread, this);
    {
        std::unique_lock<std::mutex> lock(mutex_);
        readyCondition_.wait(lock, [this] { return ready_; });
    }
}

ScopedUserInputBlock::~ScopedUserInputBlock() {
    if (hookThreadId_ != 0) {
        PostThreadMessageW(hookThreadId_, WM_QUIT, 0, 0);
    }
    if (worker_.joinable()) worker_.join();
    active_ = false;
}

void ScopedUserInputBlock::runHookThread() {
    hookThreadId_ = GetCurrentThreadId();
    MSG message{};
    PeekMessageW(&message, nullptr, WM_USER, WM_USER, PM_NOREMOVE);

    HHOOK keyboard = SetWindowsHookExW(
        WH_KEYBOARD_LL, blockPhysicalKeyboard, GetModuleHandleW(nullptr), 0);
    HHOOK mouse = SetWindowsHookExW(
        WH_MOUSE_LL, blockPhysicalMouse, GetModuleHandleW(nullptr), 0);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        active_ = keyboard != nullptr && mouse != nullptr;
        ready_ = true;
    }
    readyCondition_.notify_one();

    if (active_) {
        while (GetMessageW(&message, nullptr, 0, 0) > 0) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }
    if (mouse) UnhookWindowsHookEx(mouse);
    if (keyboard) UnhookWindowsHookEx(keyboard);
}
