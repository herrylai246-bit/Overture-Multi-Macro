#pragma once

namespace protection {

// The two persisted booleans are legacy storage keys for one exclusive mode.
// PauseAccount suppresses only the affected account's notifications and
// automation until its own private server is positively verified again.
enum class OwnershipMode {
    Off,
    PauseAccount,
    Rejoin,
};

constexpr OwnershipMode modeFromFlags(bool pauseAccount, bool rejoin) {
    // Older settings can contain both flags. Rejoin historically won in the
    // engine, so migration must preserve that choice rather than change it.
    return rejoin ? OwnershipMode::Rejoin
                  : pauseAccount ? OwnershipMode::PauseAccount
                                 : OwnershipMode::Off;
}

inline void applyMode(OwnershipMode mode, bool& pauseAccount, bool& rejoin) {
    pauseAccount = mode == OwnershipMode::PauseAccount;
    rejoin = mode == OwnershipMode::Rejoin;
}

inline void normalizeFlags(bool& pauseAccount, bool& rejoin) {
    applyMode(modeFromFlags(pauseAccount, rejoin), pauseAccount, rejoin);
}

} // namespace protection
