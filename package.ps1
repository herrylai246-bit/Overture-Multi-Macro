param(
    [string]$OutputDirectory = "release",
    [switch]$RequireCaptureHelper,
    [switch]$Release,
    [string]$ReleaseVersion = "v1.1.0",
    [int]$ReleaseUpdateCode = 14,
    [string]$BuildDirectory = "build"
)

$ErrorActionPreference = "Stop"
Set-Location $PSScriptRoot

if ($Release) {
    if ($BuildDirectory -ne "build") {
        throw "Use -BuildDirectory without -Release to package a prebuilt executable."
    }
    $RequireCaptureHelper = $true
    & (Join-Path $PSScriptRoot "build.ps1") -Release `
        -ReleaseVersion $ReleaseVersion `
        -ReleaseUpdateCode $ReleaseUpdateCode
}

$buildDirectory = (Resolve-Path -LiteralPath $BuildDirectory).Path
$executable = Join-Path $buildDirectory "Overture-Multi-Macro.exe"
$loader = Join-Path $buildDirectory "WebView2Loader.dll"
$updater = Join-Path $PSScriptRoot "Update.ps1"
$captureHelper = Join-Path $buildDirectory "OvertureCaptureHelper.exe"
$assetGroups = [ordered]@{
    "assets\inventory-templates" = @("open.png", "itemsTab.png", "search.png",
        "firstSlot.png", "use.png", "close.png")
    "assets\daily-rewards" = @("claim.png", "claimed.png", "close.png")
    "test-assets" = @("eden-reference.png")
}
if (-not (Test-Path -LiteralPath $executable -PathType Leaf)) {
    throw "Build the application first: .\build.ps1"
}
if (-not (Test-Path -LiteralPath $loader -PathType Leaf)) {
    throw "WebView2Loader.dll is missing from build. Run .\build.ps1 again."
}
if (-not (Test-Path -LiteralPath $updater -PathType Leaf)) {
    throw "Update.ps1 is missing from the project."
}
if ($RequireCaptureHelper -and
    -not (Test-Path -LiteralPath $captureHelper -PathType Leaf)) {
    throw "OvertureCaptureHelper.exe is required but was not found. Run .\build-helper.ps1 first."
}
foreach ($assetGroup in $assetGroups.GetEnumerator()) {
    $assetSource = Join-Path $buildDirectory $assetGroup.Key
    foreach ($file in $assetGroup.Value) {
        if (-not (Test-Path -LiteralPath (Join-Path $assetSource $file) -PathType Leaf)) {
            throw "Missing package asset: $($assetGroup.Key)\$file"
        }
    }
}

$packageName = "Overture-Multi-Macro"
New-Item -ItemType Directory -Path $OutputDirectory -Force | Out-Null
$outputRoot = (Resolve-Path $OutputDirectory).Path
$packageDirectory = Join-Path $outputRoot $packageName
if (Test-Path -LiteralPath $packageDirectory) {
    $existingPackage = Get-Item -LiteralPath $packageDirectory -Force
    if (-not $existingPackage.PSIsContainer -or
        $existingPackage.Parent.FullName -ne $outputRoot -or
        ($existingPackage.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
        throw "Refusing to replace an unexpected package directory: $packageDirectory"
    }
    Remove-Item -LiteralPath $existingPackage.FullName -Recurse -Force
}
New-Item -ItemType Directory -Path $packageDirectory -Force | Out-Null

Copy-Item -LiteralPath $executable -Destination $packageDirectory -Force
Copy-Item -LiteralPath $loader -Destination $packageDirectory -Force
$noto = Join-Path $PSScriptRoot "fonts\NotoSansHK-VF.ttf"
$ofl = Join-Path $PSScriptRoot "fonts\OFL.txt"
if (Test-Path -LiteralPath $noto -PathType Leaf) {
    Copy-Item -LiteralPath $noto -Destination $packageDirectory -Force
    if (Test-Path -LiteralPath $ofl -PathType Leaf) {
        Copy-Item -LiteralPath $ofl -Destination $packageDirectory -Force
    }
} elseif ($Release) {
    throw "fonts\NotoSansHK-VF.ttf is required for a release pack."
} else {
    Write-Warning "NotoSansHK-VF.ttf is missing; the UI will fall back to Microsoft JhengHei UI."

}
Copy-Item -LiteralPath (Join-Path $PSScriptRoot "Install.ps1") -Destination $packageDirectory -Force
Copy-Item -LiteralPath (Join-Path $PSScriptRoot "Install.bat") -Destination $packageDirectory -Force
Copy-Item -LiteralPath $updater -Destination $packageDirectory -Force
foreach ($relative in @('LICENSE', 'THIRD-PARTY-NOTICES.md', 'third_party/webview2/LICENSE.txt', 'third_party/webview2/NOTICE.txt')) {
    $target = Join-Path $packageDirectory $relative
    New-Item -ItemType Directory -Path (Split-Path -Parent $target) -Force | Out-Null
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot $relative) -Destination $target -Force
}
if (Test-Path -LiteralPath $captureHelper -PathType Leaf) {
    Copy-Item -LiteralPath $captureHelper -Destination $packageDirectory -Force
} else {
    Write-Warning "OvertureCaptureHelper.exe is not present; package will use legacy capture fallback."
}
foreach ($assetGroup in $assetGroups.GetEnumerator()) {
    $assetSource = Join-Path $buildDirectory $assetGroup.Key
    $assetDestination = Join-Path $packageDirectory $assetGroup.Key
    New-Item -ItemType Directory -Path $assetDestination -Force | Out-Null
    foreach ($file in $assetGroup.Value) {
        Copy-Item -LiteralPath (Join-Path $assetSource $file) `
            -Destination $assetDestination -Force
    }
}

$zipPath = Join-Path $outputRoot "$packageName.zip"
if (Test-Path -LiteralPath $zipPath) {
    Remove-Item -LiteralPath $zipPath -Force
}
Compress-Archive -Path $packageDirectory -DestinationPath $zipPath
Write-Host "Release package created: $zipPath" -ForegroundColor Green
if ($Release) {
    Write-Host (
        "Packaged identity: $ReleaseVersion (update code $ReleaseUpdateCode)"
    ) -ForegroundColor Green
}
