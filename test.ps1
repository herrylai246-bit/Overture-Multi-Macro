# Builds offline regression tests without rebuilding or launching the Macro.
param([ValidateSet('All', 'MacroFlow', 'Eden', 'CodeOnly')][string]$Suite = 'All')
$ErrorActionPreference = 'Stop'
Push-Location $PSScriptRoot
try {
    . (Join-Path $PSScriptRoot 'tools/build/MinGW.ps1')
    $compilerPath = Resolve-MacroCompiler
    New-Item -ItemType Directory -Path 'build' -Force | Out-Null
    $testLibs = @('-lwinhttp', '-lcrypt32', '-lshell32', '-lshlwapi', '-lgdiplus',
                  '-lgdi32', '-lole32', '-lbcrypt', '-lpsapi',
                  '-static-libgcc', '-static-libstdc++', '-static')
    $sources = @(
        'src/common/AtomicFile.cpp', 'src/app/LogTranslation.cpp', 'src/app/LogView.cpp',
        'tests/watcher_test.cpp', 'src/common/Json.cpp', 'src/common/Util.cpp', 'src/common/Http.cpp',
        'src/detection/BiomeCatalog.cpp', 'src/roblox/RobloxLogWatcher.cpp', 'src/roblox/MultiRobloxLogWatcher.cpp',
        'src/accounts/MultiInstanceGuard.cpp', 'src/app/Config.cpp', 'src/accounts/AccountStore.cpp',
        'src/accounts/AccountLauncher.cpp', 'src/roblox/RobloxClientPrefs.cpp', 'src/app/SettingsTransfer.cpp',
        'src/capture/WindowCapture.cpp', 'src/app/Diagnostics.cpp', 'src/app/UpdateChecker.cpp',
        'src/capture/WgcCaptureClient.cpp', 'src/automation/RobloxInputCoordinator.cpp', 'src/automation/RobloxInputGuard.cpp',
        'src/automation/CursorClick.cpp', 'src/automation/DailyClaim.cpp', 'src/detection/BiomeStats.cpp', 'src/detection/sinister/SinisterHistory.cpp'
    )
    & $compilerPath -std=c++17 -O1 -Wall @sources -o 'build/tests.exe' @testLibs
    if ($LASTEXITCODE -ne 0) { throw 'Test build failed' }
    $testArguments = @()
    if ($Suite -eq 'MacroFlow') { $testArguments = @('--macro-flow') }
    if ($Suite -eq 'Eden') { $testArguments = @('--eden') }
    if ($Suite -eq 'CodeOnly') { $testArguments = @('--code-only') }
    & '.\build\tests.exe' @testArguments
    if ($LASTEXITCODE -ne 0) { throw 'Regression tests failed' }

    & $compilerPath -std=c++17 -O1 -Wall 'tests/ownership_detector_test.cpp' `
        'src/roblox/RobloxServerDetector.cpp' 'src/common/Json.cpp' `
        -o 'build/ownership-detector-tests.exe' @testLibs
    if ($LASTEXITCODE -ne 0) { throw 'Ownership test build failed' }
    & '.\build\ownership-detector-tests.exe'
    if ($LASTEXITCODE -ne 0) { throw 'Ownership tests failed' }

    & $compilerPath -std=c++17 -O1 -Wall -static 'tests/update_launch_test.cpp' `
        'src/common/Json.cpp' -lshell32 -lbcrypt -o 'build/update-launch-test.exe'
    if ($LASTEXITCODE -ne 0) { throw 'Updater fixture build failed' }
    & '.\build\update-launch-test.exe'
    if ($LASTEXITCODE -ne 0) { throw 'Updater launch tests failed' }
    & (Join-Path $PSScriptRoot 'tests/update_recovery_test.ps1')
    if ($LASTEXITCODE -ne 0) { throw 'Update recovery tests failed' }
} finally {
    Pop-Location
}
