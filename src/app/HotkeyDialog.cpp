#include "HotkeyDialog.hpp"

#include "../../res/hotkey_dialog_ids.hpp"

namespace {

struct ModifierOption {
    unsigned int value;
    const wchar_t* label;
};

constexpr ModifierOption kModifiers[] = {
    {0, L"無"},
    {hotkeys::kCtrl, L"Ctrl"},
    {hotkeys::kAlt, L"Alt"},
    {hotkeys::kShift, L"Shift"},
    {hotkeys::kCtrl | hotkeys::kAlt, L"Ctrl + Alt"},
    {hotkeys::kCtrl | hotkeys::kShift, L"Ctrl + Shift"},
    {hotkeys::kAlt | hotkeys::kShift, L"Alt + Shift"},
    {hotkeys::kCtrl | hotkeys::kAlt | hotkeys::kShift, L"Ctrl + Alt + Shift"},
};

struct HotkeyDialogState {
    const HotkeySettings& settings;
    const std::function<std::wstring(const HotkeySettings&)>& apply;
};

std::wstring keyLabel(unsigned int key) {
    if (key >= VK_F1 && key <= VK_F24) {
        return L"F" + std::to_wstring(key - VK_F1 + 1);
    }
    return std::wstring(1, static_cast<wchar_t>(key));
}

void addOption(HWND combo, const wchar_t* label, unsigned int value) {
    const LRESULT index = SendMessageW(combo, CB_ADDSTRING, 0,
                                      reinterpret_cast<LPARAM>(label));
    if (index >= 0) SendMessageW(combo, CB_SETITEMDATA, index, value);
}

void fillBindingOptions(HWND dialog, int modifierId, int keyId) {
    const HWND modifierCombo = GetDlgItem(dialog, modifierId);
    for (const ModifierOption& option : kModifiers) {
        addOption(modifierCombo, option.label, option.value);
    }

    const HWND keyCombo = GetDlgItem(dialog, keyId);
    for (unsigned int key = VK_F1; key <= VK_F24; ++key) {
        if (hotkeys::validBinding({key, 0})) {
            addOption(keyCombo, keyLabel(key).c_str(), key);
        }
    }
    for (unsigned int key = 'A'; key <= 'Z'; ++key) {
        addOption(keyCombo, keyLabel(key).c_str(), key);
    }
    for (unsigned int key = '0'; key <= '9'; ++key) {
        addOption(keyCombo, keyLabel(key).c_str(), key);
    }
}

void selectOption(HWND dialog, int controlId, unsigned int value) {
    const HWND combo = GetDlgItem(dialog, controlId);
    const LRESULT count = SendMessageW(combo, CB_GETCOUNT, 0, 0);
    for (LRESULT index = 0; index < count; ++index) {
        if (SendMessageW(combo, CB_GETITEMDATA, index, 0) == value) {
            SendMessageW(combo, CB_SETCURSEL, index, 0);
            return;
        }
    }
}

void selectSettings(HWND dialog, const HotkeySettings& settings) {
    selectOption(dialog, IDC_HOTKEY_START_MODIFIER, settings.start.modifiers);
    selectOption(dialog, IDC_HOTKEY_START_KEY, settings.start.key);
    selectOption(dialog, IDC_HOTKEY_STOP_MODIFIER, settings.stop.modifiers);
    selectOption(dialog, IDC_HOTKEY_STOP_KEY, settings.stop.key);
    SetDlgItemTextW(dialog, IDC_HOTKEY_ERROR, L"");
}

unsigned int selectedValue(HWND dialog, int controlId) {
    const HWND combo = GetDlgItem(dialog, controlId);
    const LRESULT index = SendMessageW(combo, CB_GETCURSEL, 0, 0);
    if (index == CB_ERR) return 0;
    const LRESULT value = SendMessageW(combo, CB_GETITEMDATA, index, 0);
    return value == CB_ERR ? 0 : static_cast<unsigned int>(value);
}

HotkeySettings selectedSettings(HWND dialog) {
    return {{selectedValue(dialog, IDC_HOTKEY_START_KEY),
             selectedValue(dialog, IDC_HOTKEY_START_MODIFIER)},
            {selectedValue(dialog, IDC_HOTKEY_STOP_KEY),
             selectedValue(dialog, IDC_HOTKEY_STOP_MODIFIER)}};
}

const wchar_t* invalidSettingsMessage(const HotkeySettings& settings) {
    if (settings.start == settings.stop) {
        return L"開始與停止不能使用相同的快捷鍵。";
    }
    for (const HotkeyBinding binding : {settings.start, settings.stop}) {
        if (binding.key == 'A' && (binding.modifiers & hotkeys::kCtrl) != 0) {
            return L"含 Ctrl 與 A 的組合保留給背包操作。";
        }
    }
    return L"請選擇有效的快捷鍵。字母與數字鍵需搭配 Ctrl 或 Alt。";
}

INT_PTR CALLBACK hotkeyDialogProc(HWND dialog, UINT message, WPARAM wParam,
                                 LPARAM lParam) {
    if (message == WM_INITDIALOG) {
        auto* state = reinterpret_cast<HotkeyDialogState*>(lParam);
        SetWindowLongPtrW(dialog, DWLP_USER, reinterpret_cast<LONG_PTR>(state));
        SetWindowTextW(dialog, L"快捷鍵設定");
        SetDlgItemTextW(dialog, IDC_HOTKEY_MODIFIER_LABEL, L"修飾鍵");
        SetDlgItemTextW(dialog, IDC_HOTKEY_KEY_LABEL, L"按鍵");
        SetDlgItemTextW(dialog, IDC_HOTKEY_START_LABEL, L"開始偵測");
        SetDlgItemTextW(dialog, IDC_HOTKEY_STOP_LABEL, L"停止全部");
        SetDlgItemTextW(dialog, IDC_HOTKEY_HINT, L"字母與數字鍵需搭配 Ctrl 或 Alt。");
        SetDlgItemTextW(dialog, IDC_HOTKEY_DEFAULTS, L"還原預設 F1／F2");
        SetDlgItemTextW(dialog, IDOK, L"儲存");
        SetDlgItemTextW(dialog, IDCANCEL, L"取消");
        fillBindingOptions(dialog, IDC_HOTKEY_START_MODIFIER, IDC_HOTKEY_START_KEY);
        fillBindingOptions(dialog, IDC_HOTKEY_STOP_MODIFIER, IDC_HOTKEY_STOP_KEY);
        selectSettings(dialog, state->settings);
        return TRUE;
    }
    if (message != WM_COMMAND) return FALSE;

    switch (LOWORD(wParam)) {
        case IDC_HOTKEY_DEFAULTS:
            selectSettings(dialog, HotkeySettings{});
            return TRUE;
        case IDOK: {
            auto* state = reinterpret_cast<HotkeyDialogState*>(
                GetWindowLongPtrW(dialog, DWLP_USER));
            if (!state) return FALSE;
            const HotkeySettings settings = selectedSettings(dialog);
            if (!hotkeys::validSettings(settings)) {
                SetDlgItemTextW(dialog, IDC_HOTKEY_ERROR,
                                invalidSettingsMessage(settings));
                return TRUE;
            }
            const std::wstring error = state->apply(settings);
            if (error.empty()) EndDialog(dialog, IDOK);
            else SetDlgItemTextW(dialog, IDC_HOTKEY_ERROR, error.c_str());
            return TRUE;
        }
        case IDCANCEL:
            EndDialog(dialog, IDCANCEL);
            return TRUE;
        case IDC_HOTKEY_START_MODIFIER:
        case IDC_HOTKEY_START_KEY:
        case IDC_HOTKEY_STOP_MODIFIER:
        case IDC_HOTKEY_STOP_KEY:
            if (HIWORD(wParam) == CBN_SELCHANGE) {
                SetDlgItemTextW(dialog, IDC_HOTKEY_ERROR, L"");
                return TRUE;
            }
            break;
    }
    return FALSE;
}

}  // namespace

std::wstring hotkeyLabel(HotkeyBinding binding) {
    if (!hotkeys::validBinding(binding)) return L"未設定";
    for (const ModifierOption& option : kModifiers) {
        if (option.value != binding.modifiers) continue;
        if (option.value == 0) return keyLabel(binding.key);
        return std::wstring(option.label) + L" + " + keyLabel(binding.key);
    }
    return L"未設定";
}

void showHotkeyDialog(
    HINSTANCE instance, HWND owner, const HotkeySettings& settings,
    const std::function<std::wstring(const HotkeySettings&)>& apply) {
    HotkeyDialogState state{settings, apply};
    if (DialogBoxParamW(instance, MAKEINTRESOURCEW(IDD_HOTKEY_SETTINGS), owner,
                        hotkeyDialogProc, reinterpret_cast<LPARAM>(&state)) == -1) {
        MessageBoxW(owner, L"無法開啟快捷鍵設定。", L"快捷鍵設定", MB_OK | MB_ICONERROR);
    }
}
