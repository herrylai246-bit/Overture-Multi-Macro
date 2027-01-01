#pragma once

struct HotkeyBinding {
    unsigned int key = 0;
    unsigned int modifiers = 0;
};

struct HotkeySettings {
    HotkeyBinding start{0x70, 0};  // F1
    HotkeyBinding stop{0x71, 0};   // F2
};

constexpr bool operator==(HotkeyBinding lhs, HotkeyBinding rhs) {
    return lhs.key == rhs.key && lhs.modifiers == rhs.modifiers;
}

constexpr bool operator!=(HotkeyBinding lhs, HotkeyBinding rhs) {
    return !(lhs == rhs);
}

constexpr bool operator==(HotkeySettings lhs, HotkeySettings rhs) {
    return lhs.start == rhs.start && lhs.stop == rhs.stop;
}

constexpr bool operator!=(HotkeySettings lhs, HotkeySettings rhs) {
    return !(lhs == rhs);
}

namespace hotkeys {

// Win32 RegisterHotKey modifier values, kept portable for the policy tests.
inline constexpr unsigned int kAlt = 1;
inline constexpr unsigned int kCtrl = 2;
inline constexpr unsigned int kShift = 4;
inline constexpr unsigned int kModifiers = kAlt | kCtrl | kShift;

constexpr bool validBinding(HotkeyBinding binding) {
    if ((binding.modifiers & ~kModifiers) != 0) return false;
    // Windows reserves F12. The macro sends F15 for Anti-AFK and Ctrl+A
    // when clearing a backpack search, so those keys cannot be registered.
    if (binding.key >= 0x70 && binding.key <= 0x87) {
        return binding.key != 0x7B && binding.key != 0x7E;
    }
    if (binding.key == 'A' && (binding.modifiers & kCtrl) != 0) return false;
    const bool alphanumeric = (binding.key >= 'A' && binding.key <= 'Z') ||
                              (binding.key >= '0' && binding.key <= '9');
    return alphanumeric && (binding.modifiers & (kCtrl | kAlt)) != 0;
}

constexpr bool validSettings(HotkeySettings settings) {
    return settings.start != settings.stop && validBinding(settings.start) &&
           validBinding(settings.stop);
}

}  // namespace hotkeys
