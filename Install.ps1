param(
    [string]$InstallDirectory = ""
)

$ErrorActionPreference = "Stop"

function Fail-Install([string]$Message) {
    Write-Host ""
    Write-Host "Installation failed: $Message" -ForegroundColor Red
    Write-Host ""
    Read-Host "Press Enter to close"
    exit 1
}

try {
    if (-not [Environment]::Is64BitOperatingSystem) {
        Fail-Install "This release requires 64-bit Windows."
    }

    $sourceDirectory = Split-Path -Parent $MyInvocation.MyCommand.Path
    $executable = Join-Path $sourceDirectory "Overture-Multi-Macro.exe"
    $loader = Join-Path $sourceDirectory "WebView2Loader.dll"
    $updater = Join-Path $sourceDirectory "Update.ps1"
    $captureHelper = Join-Path $sourceDirectory "OvertureCaptureHelper.exe"
    $edenReference = Join-Path $sourceDirectory "test-assets\eden-reference.png"

    if (-not (Test-Path -LiteralPath $executable -PathType Leaf)) {
        $executable = Join-Path $sourceDirectory "build\Overture-Multi-Macro.exe"
    }
    if (-not (Test-Path -LiteralPath $loader -PathType Leaf)) {
        $loader = Join-Path $sourceDirectory "build\WebView2Loader.dll"
    }
    if (-not (Test-Path -LiteralPath $updater -PathType Leaf)) {
        Fail-Install "Update.ps1 is missing from this installer package."
    }
    if (-not (Test-Path -LiteralPath $executable -PathType Leaf)) {
        Fail-Install "Overture-Multi-Macro.exe is missing from this installer package."
    }
    if (-not (Test-Path -LiteralPath $loader -PathType Leaf)) {
        Fail-Install "WebView2Loader.dll is missing from this installer package."
    }

    if ([string]::IsNullOrWhiteSpace($InstallDirectory)) {
        $InstallDirectory = Join-Path $env:LOCALAPPDATA "Programs\Overture Multi Macro"
    }
    $InstallDirectory = [Environment]::ExpandEnvironmentVariables($InstallDirectory)

    Write-Host "Installing Overture Multi Macro..." -ForegroundColor Cyan
    New-Item -ItemType Directory -Path $InstallDirectory -Force | Out-Null
    Copy-Item -LiteralPath $executable -Destination (Join-Path $InstallDirectory "Overture-Multi-Macro.exe") -Force
    Copy-Item -LiteralPath $loader -Destination (Join-Path $InstallDirectory "WebView2Loader.dll") -Force
    $noto = Join-Path $sourceDirectory "NotoSansHK-VF.ttf"
    if (-not (Test-Path -LiteralPath $noto -PathType Leaf)) {
        $noto = Join-Path $sourceDirectory "fonts\NotoSansHK-VF.ttf"
    }
    if (Test-Path -LiteralPath $noto -PathType Leaf) {
        Copy-Item -LiteralPath $noto -Destination (Join-Path $InstallDirectory "NotoSansHK-VF.ttf") -Force
        $ofl = Join-Path (Split-Path -Parent $noto) "OFL.txt"
        if (-not (Test-Path -LiteralPath $ofl -PathType Leaf)) {
            $ofl = Join-Path $sourceDirectory "fonts\OFL.txt"
        }
        if (Test-Path -LiteralPath $ofl -PathType Leaf) {
            Copy-Item -LiteralPath $ofl -Destination (Join-Path $InstallDirectory "OFL.txt") -Force
        }

    }
    Copy-Item -LiteralPath $updater -Destination (Join-Path $InstallDirectory "Update.ps1") -Force
    foreach ($relative in @('LICENSE', 'THIRD-PARTY-NOTICES.md', 'third_party/webview2/LICENSE.txt', 'third_party/webview2/NOTICE.txt')) {
        $target = Join-Path $InstallDirectory $relative
        New-Item -ItemType Directory -Path (Split-Path -Parent $target) -Force | Out-Null
        Copy-Item -LiteralPath (Join-Path $sourceDirectory $relative) -Destination $target -Force
    }
    if (Test-Path -LiteralPath $captureHelper -PathType Leaf) {
        Copy-Item -LiteralPath $captureHelper `
            -Destination (Join-Path $InstallDirectory "OvertureCaptureHelper.exe") `
            -Force
    }
    if (Test-Path -LiteralPath $edenReference -PathType Leaf) {
        $installedAssets = Join-Path $InstallDirectory "test-assets"
        New-Item -ItemType Directory -Path $installedAssets -Force | Out-Null
        Copy-Item -LiteralPath $edenReference -Destination $installedAssets -Force
    }
    foreach ($relativePath in @("assets\inventory-templates", "assets\daily-rewards")) {
        $templates = Join-Path $sourceDirectory $relativePath
        if (-not (Test-Path -LiteralPath $templates -PathType Container)) {
            $templates = Join-Path (Join-Path $sourceDirectory "build") $relativePath
        }
        if (Test-Path -LiteralPath $templates -PathType Container) {
            $installedTemplates = Join-Path $InstallDirectory $relativePath
            New-Item -ItemType Directory -Path $installedTemplates -Force | Out-Null
            Get-ChildItem -LiteralPath $templates -Filter "*.png" -File |
                Copy-Item -Destination $installedTemplates -Force
        }
    }

    $webView2Runtime = $false
    $runtimeKeys = @(
        "HKCU:\Software\Microsoft\EdgeUpdate\Clients\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}",
        "HKLM:\Software\Microsoft\EdgeUpdate\Clients\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}",
        "HKLM:\Software\WOW6432Node\Microsoft\EdgeUpdate\Clients\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}"
    )
    foreach ($key in $runtimeKeys) {
        if (Test-Path $key) {
            $version = (Get-ItemProperty -Path $key -Name pv -ErrorAction SilentlyContinue).pv
            if (-not [string]::IsNullOrWhiteSpace([string]$version)) {
                $webView2Runtime = $true
                break
            }
        }
    }

    if (-not $webView2Runtime) {
        Write-Host "Microsoft Edge WebView2 Runtime was not found." -ForegroundColor Yellow
        Write-Host "Downloading the official Microsoft installer..."
        $bootstrapper = Join-Path $env:TEMP "MicrosoftEdgeWebView2Setup.exe"
        [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
        Invoke-WebRequest `
            -Uri "https://go.microsoft.com/fwlink/p/?LinkId=2124703" `
            -OutFile $bootstrapper `
            -UseBasicParsing

        Write-Host "Installing WebView2 Runtime..."
        $runtimeProcess = Start-Process -FilePath $bootstrapper -ArgumentList "/silent", "/install" -Wait -PassThru
        if ($runtimeProcess.ExitCode -ne 0) {
            Fail-Install "WebView2 Runtime installation returned exit code $($runtimeProcess.ExitCode)."
        }
        Remove-Item -LiteralPath $bootstrapper -Force -ErrorAction SilentlyContinue
    }

    $desktop = [Environment]::GetFolderPath("Desktop")
    $startMenu = Join-Path $env:APPDATA "Microsoft\Windows\Start Menu\Programs"
    New-Item -ItemType Directory -Path $startMenu -Force | Out-Null
    $shell = New-Object -ComObject WScript.Shell

    $desktopShortcut = $shell.CreateShortcut((Join-Path $desktop "Overture Multi Macro.lnk"))
    $desktopShortcut.TargetPath = Join-Path $InstallDirectory "Overture-Multi-Macro.exe"
    $desktopShortcut.WorkingDirectory = $InstallDirectory
    $desktopShortcut.Description = "Overture Multi Macro - Sol's RNG"
    $desktopShortcut.Save()

    $startShortcut = $shell.CreateShortcut((Join-Path $startMenu "Overture Multi Macro.lnk"))
    $startShortcut.TargetPath = Join-Path $InstallDirectory "Overture-Multi-Macro.exe"
    $startShortcut.WorkingDirectory = $InstallDirectory
    $startShortcut.Description = "Overture Multi Macro - Sol's RNG"
    $startShortcut.Save()

    Write-Host ""
    Write-Host "Installation completed." -ForegroundColor Green
    Write-Host "Installed to: $InstallDirectory"
    Write-Host "A desktop shortcut was created."
    $launch = Read-Host "Launch Overture Multi Macro now? [Y/N]"
    if ($launch -match "^(y|yes)$") {
        Start-Process -FilePath (Join-Path $InstallDirectory "Overture-Multi-Macro.exe")
    }
    exit 0
}
catch {
    Fail-Install $_.Exception.Message
}
