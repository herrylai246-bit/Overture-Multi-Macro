param(
    [string]$Configuration = "Release"
)

$ErrorActionPreference = "Stop"
Set-Location $PSScriptRoot

$programFilesX86 = ${env:ProgramFiles(x86)}
if ([string]::IsNullOrWhiteSpace($programFilesX86)) {
    $programFilesX86 = [Environment]::GetFolderPath("ProgramFilesX86")
}
if ([string]::IsNullOrWhiteSpace($programFilesX86)) {
    $programFilesX86 = "C:\Program Files (x86)"
}
$vswhere = Join-Path $programFilesX86 `
    "Microsoft Visual Studio\Installer\vswhere.exe"
$vsDevCmd = $null
$installationPath = $null
if (Test-Path -LiteralPath $vswhere) {
    $env:Path = (Split-Path -Parent $vswhere) + ";" + $env:Path
    $installationPath = & $vswhere -latest -products * `
        -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 `
        -property installationPath
    if (-not [string]::IsNullOrWhiteSpace($installationPath)) {
        $candidate = Join-Path $installationPath "Common7\Tools\VsDevCmd.bat"
        if (Test-Path -LiteralPath $candidate) {
            $vsDevCmd = $candidate
        }
    }
}
if ($null -eq $vsDevCmd -and
    $null -eq (Get-Command cl -ErrorAction SilentlyContinue)) {
    throw "Visual Studio C++ Build Tools are required for the WGC helper."
}

$cmake = $null
if (-not [string]::IsNullOrWhiteSpace($installationPath)) {
    $vsCMake = Join-Path $installationPath `
        "Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
    if (Test-Path -LiteralPath $vsCMake -PathType Leaf) {
        $cmake = $vsCMake
    }
}
if ($null -eq $cmake) {
    $cmakeCommand = Get-Command cmake -ErrorAction SilentlyContinue
    if ($null -eq $cmakeCommand) {
        throw "CMake is required to build OvertureCaptureHelper.exe."
    }
    $cmake = $cmakeCommand.Source
}

$generator = "Visual Studio 17 2022"
if (-not [string]::IsNullOrWhiteSpace($installationPath)) {
    $installationVersion = & $vswhere -latest -products * `
        -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 `
        -property installationVersion
    $major = 17
    if (-not [string]::IsNullOrWhiteSpace($installationVersion)) {
        $major = [int]($installationVersion.Split(".")[0])
    }
    if ($major -ge 18) {
        $generator = "Visual Studio 18 2026"
    } elseif ($major -eq 17) {
        $generator = "Visual Studio 17 2022"
    } else {
        $generator = "Visual Studio $major"
    }
}

$buildDirectory = Join-Path $PSScriptRoot "build\capture-helper"
$sourceDirectory = Join-Path $PSScriptRoot "capture-helper"
$cmakeConfigure = "`"$cmake`" -S `"$sourceDirectory`" -B `"$buildDirectory`" " +
                  "-G `"$generator`" -A x64"
$cmakeBuild = "`"$cmake`" --build `"$buildDirectory`" --config $Configuration"

Write-Host "Using cmake: $cmake"
Write-Host "Using generator: $generator"

if ($null -ne $vsDevCmd) {
    & $env:ComSpec /c (
        "call `"$vsDevCmd`" -arch=x64 && " + $cmakeConfigure + " && " +
        $cmakeBuild
    )
} else {
    & $env:ComSpec /c ($cmakeConfigure + " && " + $cmakeBuild)
}
if ($LASTEXITCODE -ne 0) {
    throw "OvertureCaptureHelper build failed."
}

$helper = Join-Path $buildDirectory "$Configuration\OvertureCaptureHelper.exe"
if (-not (Test-Path -LiteralPath $helper -PathType Leaf)) {
    throw "CMake completed but OvertureCaptureHelper.exe was not found."
}
New-Item -ItemType Directory -Path (Join-Path $PSScriptRoot "build") -Force |
    Out-Null
Copy-Item -LiteralPath $helper `
    -Destination (Join-Path $PSScriptRoot "build\OvertureCaptureHelper.exe") `
    -Force
Write-Host "OK -> build\OvertureCaptureHelper.exe" -ForegroundColor Green
