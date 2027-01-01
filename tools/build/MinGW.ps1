# Keep the contributor's selected toolchain (including a Developer shell PATH).
function Resolve-MacroCompiler {
    $command = Get-Command g++.exe -CommandType Application -ErrorAction SilentlyContinue |
        Select-Object -First 1
    if ($command) { return $command.Source }

    $wingetBin = Join-Path $env:LOCALAPPDATA 'Microsoft\WinGet\Packages\BrechtSanders.WinLibs.POSIX.UCRT_Microsoft.Winget.Source_8wekyb3d8bbwe\mingw64\bin'
    $searchPath = @([Environment]::GetEnvironmentVariable('Path', 'Machine'),
                    [Environment]::GetEnvironmentVariable('Path', 'User'), $wingetBin) -join ';'
    foreach ($entry in ($searchPath -split ';')) {
        if ([string]::IsNullOrWhiteSpace($entry)) { continue }
        $directory = [Environment]::ExpandEnvironmentVariables($entry.Trim('"'))
        $candidate = Join-Path $directory 'g++.exe'
        if (Test-Path -LiteralPath $candidate -PathType Leaf) {
            $env:Path = "$directory;$env:Path"
            return $candidate
        }
    }
    throw 'Install x64 WinLibs MinGW-w64 (POSIX/UCRT) and add its bin directory to PATH.'
}
