#pragma once

#include "../../src/app/Config.hpp"
#include "../TestEnvironment.hpp"

template <typename Check>
void protectionSettingsChecks(Check check) {
    using protection::OwnershipMode;
    TestEnvironment isolatedProfile;

    Config defaults;
    check(protection::modeFromFlags(defaults.serverOwnershipCheckEnabled,
                                    defaults.autoRejoinPrivateServerEnabled) ==
              OwnershipMode::PauseAccount,
          "new profiles default to pausing the affected wrong-server account");

    json::Value legacy(json::Object{});
    legacy.set("serverOwnershipCheckEnabled", true);
    legacy.set("autoRejoinPrivateServerEnabled", true);
    legacy.set("autoReconnectOnDisconnectEnabled", true);
    legacy.set("lockUserInputDuringPlayNavigation", false);
    Config imported;
    check(imported.importJson(legacy, false) &&
              !imported.serverOwnershipCheckEnabled &&
              imported.autoRejoinPrivateServerEnabled,
          "legacy imports with both actions selected preserve Rejoin precedence");
    check(imported.autoReconnectOnDisconnectEnabled &&
              !imported.lockUserInputDuringPlayNavigation,
          "normalizing ownership mode does not change reconnect or input lock");

    // Use raw legacy JSON to test disk loading, not a newly normalized export.
    check(defaults.save() &&
              Config::writeFileAtomically(Config::configPath(), legacy.dump()),
          "creates legacy protection settings in an isolated test profile");
    Config loadedLegacy;
    check(loadedLegacy.load() && !loadedLegacy.serverOwnershipCheckEnabled &&
              loadedLegacy.autoRejoinPrivateServerEnabled &&
              loadedLegacy.autoReconnectOnDisconnectEnabled &&
              !loadedLegacy.lockUserInputDuringPlayNavigation,
          "disk loading normalizes old conflicting flags without changing independent settings");

    Config inconsistent;
    inconsistent.serverOwnershipCheckEnabled = true;
    inconsistent.autoRejoinPrivateServerEnabled = true;
    const auto normalizedExport = inconsistent.exportJson(false);
    check(!normalizedExport["serverOwnershipCheckEnabled"].as_bool(true) &&
              normalizedExport["autoRejoinPrivateServerEnabled"].as_bool(false),
          "exports cannot reintroduce two selected ownership actions");

    for (const auto mode : {OwnershipMode::Off, OwnershipMode::PauseAccount,
                            OwnershipMode::Rejoin}) {
        Config source;
        protection::applyMode(mode, source.serverOwnershipCheckEnabled,
                              source.autoRejoinPrivateServerEnabled);
        source.autoReconnectOnDisconnectEnabled = mode != OwnershipMode::Rejoin;
        source.lockUserInputDuringPlayNavigation = mode == OwnershipMode::Rejoin;
        const json::Value exported = source.exportJson(false);
        Config restored;
        check(restored.importJson(exported, false) &&
                  protection::modeFromFlags(restored.serverOwnershipCheckEnabled,
                                             restored.autoRejoinPrivateServerEnabled) == mode &&
                  restored.autoReconnectOnDisconnectEnabled == source.autoReconnectOnDisconnectEnabled &&
                  restored.lockUserInputDuringPlayNavigation == source.lockUserInputDuringPlayNavigation,
              "each protection mode survives export/import with independent options intact");
        check(restored.save(), "protection settings save to the isolated profile");
        Config reloaded;
        check(reloaded.load() &&
                  protection::modeFromFlags(reloaded.serverOwnershipCheckEnabled,
                                             reloaded.autoRejoinPrivateServerEnabled) == mode &&
                  reloaded.autoReconnectOnDisconnectEnabled == source.autoReconnectOnDisconnectEnabled &&
                  reloaded.lockUserInputDuringPlayNavigation == source.lockUserInputDuringPlayNavigation,
              "each protection mode survives a settings-file round trip");
    }

    Config missing;
    check(missing.importJson(json::Value(json::Object{}), false) &&
              missing.serverOwnershipCheckEnabled &&
              !missing.autoRejoinPrivateServerEnabled &&
              !missing.autoReconnectOnDisconnectEnabled &&
              missing.lockUserInputDuringPlayNavigation,
          "older profiles without protection fields retain safe documented defaults");
}
