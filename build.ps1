# Builds Overture-Multi-Macro.exe.
#
# Preferred over build.bat: cmd.exe mishandles the non-ASCII characters in this
# folder's path, while PowerShell and g++ both handle them correctly.
#
# Usage:  .\build.ps1           (build the app)
#         .\build.ps1 -Tests    (build and run the test suite)
#         .\build.ps1 -Release  (pack identity: v1.1.0 / update code 14, no (N) suffix)

param(
    [switch]$Tests,
    [switch]$Release,
    [switch]$CodeOnly,
    [switch]$SingleFile,
    [string]$ReleaseVersion = "v1.1.0",
    [int]$ReleaseUpdateCode = 14
)

$ErrorActionPreference = "Stop"
Set-Location $PSScriptRoot

. (Join-Path $PSScriptRoot 'tools/build/MinGW.ps1')
$compiler = Resolve-MacroCompiler
$windres = Join-Path (Split-Path -Parent $compiler) 'windres.exe'
if (-not (Test-Path -LiteralPath $windres -PathType Leaf)) { throw "Missing resource compiler: $windres" }
if ($Release -and $CodeOnly) { throw 'Use -CodeOnly for development, or -Release for the complete distribution.' }
$outputDir = if ($SingleFile) { 'build/single-file' } elseif ($CodeOnly) { 'build/code-only' } else { 'build' }
New-Item -ItemType Directory -Path $outputDir -Force | Out-Null


$debugStatePath = Join-Path $PSScriptRoot "build\debug-version-state.json"
$identityDefines = @()
$debugRevision = 1
if ($Release) {
    if ([string]::IsNullOrWhiteSpace($ReleaseVersion)) {
        throw "ReleaseVersion cannot be empty."
    }
    if ($ReleaseUpdateCode -lt 1) {
        throw "ReleaseUpdateCode must be a positive integer."
    }
    $releaseIdentityHeader = Join-Path $PSScriptRoot "build\ReleaseIdentity.hpp"
    @"
#pragma once
#define OVERTURE_RELEASE_BUILD 1
#define OVERTURE_RELEASE_VERSION "$ReleaseVersion"
#define OVERTURE_RELEASE_UPDATE_CODE $ReleaseUpdateCode
"@ | Set-Content -LiteralPath $releaseIdentityHeader -Encoding ASCII
    $identityDefines = @(
        "-include", $releaseIdentityHeader
    )
    Write-Host (
        "Release identity: $ReleaseVersion (update code $ReleaseUpdateCode, no debug suffix)"
    )
} else {
    $codeFiles = @(Get-ChildItem -Path @("src", "capture-helper", "tests") `
        -Recurse -File -ErrorAction Stop |
        Where-Object {
            $_.Extension -in @(".c", ".cc", ".cpp", ".h", ".hh", ".hpp")
        } |
        Sort-Object FullName)
    $fingerprintInput = New-Object System.Text.StringBuilder
    foreach ($file in $codeFiles) {
        $relative = $file.FullName.Substring($PSScriptRoot.Length).TrimStart("\")
        $fileHash = (Get-FileHash -LiteralPath $file.FullName -Algorithm SHA256).Hash
        [void]$fingerprintInput.AppendLine(
            $relative.ToLowerInvariant() + ":" + $fileHash)
    }
    $fingerprintBytes = [Text.Encoding]::UTF8.GetBytes($fingerprintInput.ToString())
    $fingerprint = [BitConverter]::ToString(
        ([Security.Cryptography.SHA256]::Create().ComputeHash($fingerprintBytes))
    ).Replace("-", "")
    $debugRevision = 0
    $previousFingerprint = ""
    if (Test-Path -LiteralPath $debugStatePath -PathType Leaf) {
        $debugState = Get-Content -LiteralPath $debugStatePath -Raw |
            ConvertFrom-Json
        if ($debugState.fingerprint -is [string]) {
            $previousFingerprint = $debugState.fingerprint
        }
        if ($debugState.revision -as [int]) {
            $debugRevision = [int]$debugState.revision
        }
    }
    if ($previousFingerprint -ne $fingerprint) {
        ++$debugRevision
    }
    if ($debugRevision -lt 1) {
        $debugRevision = 1
    }
    [ordered]@{
        fingerprint = $fingerprint
        revision = $debugRevision
    } | ConvertTo-Json | Set-Content -LiteralPath $debugStatePath -Encoding ASCII
    Write-Host "App-only debug revision: $debugRevision"
    $identityDefines = @(
        "-DOVERTURE_DEBUG_REVISION=$debugRevision"
    )
}

# Windows-only libraries: WinHTTP for networking, Crypt32 for DPAPI, Comctl32
# for themed controls. -mwindows suppresses the console window (this is a GUI
# app); -static avoids needing the MinGW runtime DLLs on machines that build
# didn't run on.
$libs = @("-lwinhttp", "-lcrypt32", "-lcomctl32", "-lcomdlg32", "-lshell32", "-lshlwapi", "-luxtheme",
          "-ldwmapi", "-lole32", "-luuid", "-lbcrypt", "-lpsapi", "-mwindows",
          "-lgdiplus",
          "-static-libgcc", "-static-libstdc++", "-static")

$lib = @(
    "src/common/Json.cpp",
    "src/common/AtomicFile.cpp",
    "src/common/Util.cpp",
    "src/common/Http.cpp",
    "src/app/Config.cpp",
    "src/app/LogTranslation.cpp",
    "src/app/LogView.cpp",
    "src/app/HotkeyDialog.cpp",
    "src/accounts/AccountStore.cpp",
    "src/accounts/BrowserLogin.cpp",
    "src/accounts/AccountLauncher.cpp",
    "src/roblox/RobloxClientPrefs.cpp",
    "src/detection/BiomeCatalog.cpp",
    "src/discord/DiscordWebhook.cpp",
    "src/roblox/RobloxLogWatcher.cpp",
    "src/roblox/MultiRobloxLogWatcher.cpp",
    "src/roblox/RobloxServerDetector.cpp",
    "src/accounts/MultiInstanceGuard.cpp",
    "src/automation/AntiAfk.cpp",
    "src/automation/AutoItems.cpp",
    "src/automation/CursorClick.cpp",
    "src/automation/DailyClaim.cpp",
    "src/detection/eden/EdenDetector.cpp",
    "src/detection/BiomeStats.cpp",
    "src/detection/sinister/SinisterHistory.cpp",
    "src/app/ResourceMeter.cpp",
    "src/capture/WindowCapture.cpp",
    "src/detection/DetectionEngine.cpp",
    "src/app/SettingsTransfer.cpp",
    "src/app/SessionLog.cpp",
    "src/app/Diagnostics.cpp",
    "src/app/UpdateChecker.cpp",
    "src/capture/WgcCaptureClient.cpp",
    "src/automation/RobloxInputCoordinator.cpp",
    "src/automation/RobloxInputGuard.cpp"
)

# Compile the manifest/icon resource with windres (ships alongside g++).
# Release builds also embed the capture helper and Eden reference PNG so a
# Beta 1 in-app update can write them next to the new exe.
Write-Host "Compiling resources..."
$helperSource = Join-Path $PSScriptRoot "build\OvertureCaptureHelper.exe"
$resourceName = if ($CodeOnly) { 'code-only-resources' } else { 'packaged_resources' }
$packagedRc = Join-Path $PSScriptRoot "build/$resourceName.rc"
$resourceObject = "build/$resourceName.o"
$rcLines = @()
if ($CodeOnly) { $rcLines += '#define OVERTURE_CODE_ONLY 1' }
$rcLines += '#include "../res/resources.rc"'
if (Test-Path -LiteralPath $helperSource -PathType Leaf) {
    $rcLines += '101 RCDATA "OvertureCaptureHelper.exe"'
} elseif ($Release) {
    throw 'Build the capture helper first with .\build-helper.ps1.'
}
if (-not $CodeOnly) {
    $images = [ordered]@{
        102 = 'test-assets/eden-reference.png'
        103 = 'res/sinister-thumb.png'
        111 = 'assets/inventory-templates/open.png'
        112 = 'assets/inventory-templates/itemsTab.png'
        113 = 'assets/inventory-templates/search.png'
        114 = 'assets/inventory-templates/firstSlot.png'
        115 = 'assets/inventory-templates/use.png'
        116 = 'assets/inventory-templates/close.png'
        117 = 'assets/daily-rewards/claim.png'
        118 = 'assets/daily-rewards/close.png'
        119 = 'assets/daily-rewards/claimed.png'
    }
    foreach ($entry in $images.GetEnumerator()) {
        if (-not (Test-Path -LiteralPath $entry.Value -PathType Leaf)) {
            if ($entry.Key -eq 102 -and -not $Release) { continue }
            throw "Missing $($entry.Value). Use -CodeOnly when building from the public source snapshot."
        }
        $rcLines += "$($entry.Key) RCDATA `"../$($entry.Value)`""
    }
}
if ($SingleFile) {
    $bundled = [ordered]@{
        120 = 'third_party/webview2/WebView2Loader.dll'
        121 = 'Update.ps1'
        122 = 'fonts/NotoSansHK-VF.ttf'
        123 = 'fonts/OFL.txt'
        124 = 'LICENSE'
        125 = 'THIRD-PARTY-NOTICES.md'
        126 = 'third_party/webview2/LICENSE.txt'
        127 = 'third_party/webview2/NOTICE.txt'
    }
    foreach ($entry in $bundled.GetEnumerator()) {
        $rcLines += "$($entry.Key) RCDATA ""../$($entry.Value)"""
    }
    $lib += 'src/common/RuntimeFiles.cpp'
    $identityDefines += '-DOVERTURE_SINGLE_FILE'
    if ($CodeOnly) { $identityDefines += '-DOVERTURE_CODE_ONLY' }
    if (Test-Path -LiteralPath $helperSource -PathType Leaf) {
        $identityDefines += '-DOVERTURE_BUNDLED_HELPER'
    }
}
$utf8NoBom = New-Object System.Text.UTF8Encoding $false
[System.IO.File]::WriteAllLines($packagedRc, $rcLines, $utf8NoBom)
& $windres "build/$resourceName.rc" -O coff -o $resourceObject --include-dir "res"
if ($LASTEXITCODE -ne 0) { throw "Resource compile failed" }

# WinLibs' GCC auto-links a default-manifest.o (for UTF-8 codepage support)
# into every executable, which conflicts with our custom manifest above
# ("multiple non-default manifests" link error). Overriding it with an empty
# object of the same name, placed earlier on the -B search path, removes the
# conflict while keeping our manifest as the only one embedded.
& $compiler -std=c++17 -c "res/empty_manifest_stub.cpp" -o "build/default-manifest.o"
if ($LASTEXITCODE -ne 0) { throw "default-manifest.o override build failed" }

if ($SingleFile) {
    # A new set of embedded files gets its own cache, even across local rebuilds.
    $bundleId = (Get-FileHash -LiteralPath $resourceObject -Algorithm SHA256).Hash.Substring(0,24)
    $runtimeHeader = Join-Path $PSScriptRoot 'build/RuntimeIdentity.hpp'
    ('#define OVERTURE_RUNTIME_ID L"' + $bundleId + '"') | Set-Content -LiteralPath $runtimeHeader -Encoding ASCII
    $identityDefines += @('-include', $runtimeHeader)
}
Write-Host "Building Overture-Multi-Macro.exe..."
& $compiler -std=c++17 -O2 -Wall -municode `
    @identityDefines `
    -I "third_party/webview2" -B "build" @("src/app/ModernGui.cpp") @lib $resourceObject `
    -o "$outputDir/Overture-Multi-Macro.exe" @libs
if ($LASTEXITCODE -ne 0) { throw "Build failed" }
if ($SingleFile) {
    Write-Host "Single EXE: $outputDir/Overture-Multi-Macro.exe"
    if ($Tests) {
        $suite = if ($CodeOnly) { 'CodeOnly' } else { 'All' }
        & (Join-Path $PSScriptRoot 'test.ps1') -Suite $suite
    }
    return
}
Copy-Item "third_party/webview2/WebView2Loader.dll" "$outputDir/WebView2Loader.dll" -Force
Copy-Item -LiteralPath "Update.ps1" -Destination "$outputDir/Update.ps1" -Force
$noto = Join-Path $PSScriptRoot "fonts\NotoSansHK-VF.ttf"
if (Test-Path -LiteralPath $noto -PathType Leaf) {
    Copy-Item -LiteralPath $noto -Destination "$outputDir/NotoSansHK-VF.ttf" -Force
    $ofl = Join-Path $PSScriptRoot "fonts\OFL.txt"
    if (Test-Path -LiteralPath $ofl -PathType Leaf) {
        Copy-Item -LiteralPath $ofl -Destination "$outputDir/OFL.txt" -Force
    }

}
if (Test-Path -LiteralPath $helperSource -PathType Leaf) {
    Write-Host "Capture helper present: build\OvertureCaptureHelper.exe"
} else {
    Write-Warning "OvertureCaptureHelper.exe is not in build\; covered-window Eden needs .\build-helper.ps1"
}
if ($CodeOnly) {
    foreach ($name in @('OvertureCaptureHelper.exe')) {
        if (Test-Path -LiteralPath "build/$name" -PathType Leaf) {
            Copy-Item -LiteralPath "build/$name" -Destination $outputDir -Force
        }
    }
    Write-Host "Code-only development build: $outputDir/Overture-Multi-Macro.exe"
    if ($Tests) { & (Join-Path $PSScriptRoot 'test.ps1') -Suite CodeOnly }
    return
}
$testAssets = Join-Path $PSScriptRoot "test-assets"
if (Test-Path -LiteralPath $testAssets -PathType Container) {
    Copy-Item -LiteralPath $testAssets -Destination "build" -Recurse -Force
}
$inventoryTemplates = Join-Path $PSScriptRoot "assets\inventory-templates"
if (Test-Path -LiteralPath $inventoryTemplates -PathType Container) {
    $builtTemplates = Join-Path $PSScriptRoot "build\assets\inventory-templates"
    New-Item -ItemType Directory -Path $builtTemplates -Force | Out-Null
    Get-ChildItem -LiteralPath $inventoryTemplates -File |
        Copy-Item -Destination $builtTemplates -Force
} else {
    throw "assets\inventory-templates is required."
}
$claimTemplates = Join-Path $PSScriptRoot "assets\daily-rewards"
if (Test-Path -LiteralPath $claimTemplates -PathType Container) {
    $builtClaim = Join-Path $PSScriptRoot "build\assets\daily-rewards"
    New-Item -ItemType Directory -Path $builtClaim -Force | Out-Null
    Get-ChildItem -LiteralPath $claimTemplates -File |
        Copy-Item -Destination $builtClaim -Force
}
Write-Host "OK -> build\Overture-Multi-Macro.exe" -ForegroundColor Green

if ($Tests) {
    & (Join-Path $PSScriptRoot 'test.ps1')
}
