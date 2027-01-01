# Offline fixtures for Windows PowerShell 5.1 and PowerShell 7. Only the
# temporary script copies get artificial interrupts. Never launch the EXEs.
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.IO.Compression.FileSystem
$updater = Join-Path (Split-Path -Parent $PSScriptRoot) 'Update.ps1'
$sourceText = [IO.File]::ReadAllText($updater)
$root = Join-Path ([IO.Path]::GetTempPath()) ('OvertureUpdateTests-' + [Guid]::NewGuid().ToString('N'))
[IO.Directory]::CreateDirectory($root) | Out-Null
$oldTemp = $env:TEMP
$env:TEMP = $root
$script:checks = 0

function Check([bool]$Ok, [string]$Label) {
    if (-not $Ok) { throw "FAIL $Label" }
    Write-Host "PASS $Label"
    $script:checks++
}
function Start-Process([string]$FilePath, [string]$WorkingDirectory) {
    if ($WorkingDirectory -ne $case.Target -or $FilePath -ne (Join-Path $case.Target 'Overture-Multi-Macro.exe')) {
        throw 'Unexpected restart target'
    }
    $qa.Restarts++
    if ($qa.BlockRestart) { throw 'Simulated restart failure' }
}
function Add-Type {
    [CmdletBinding()]
    param([string]$AssemblyName)
    if ($AssemblyName -eq 'System.Windows.Forms') { throw 'No interactive dialogs in tests' }
    Microsoft.PowerShell.Utility\Add-Type @PSBoundParameters
}
function Put([string]$Folder, [string]$Name, [string]$Value) {
    $file = Join-Path $Folder $Name
    [IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($file)) | Out-Null
    [IO.File]::WriteAllText($file, $Value)
}
function Snapshot([string]$Folder) {
    $rows = @(foreach ($file in Get-ChildItem -LiteralPath $Folder -Recurse -File -Force) {
        $name = $file.FullName.Substring($Folder.Length + 1).Replace('\','/')
        if ($name -eq 'update.log' -or $name.StartsWith('.overture-update/')) { continue }
        $name + '=' + [IO.File]::ReadAllText($file.FullName)
    })
    return ($rows | Sort-Object) -join '|'
}
function New-Case([string]$Layout = 'nested') {
    $base = Join-Path $root ([Guid]::NewGuid().ToString('N'))
    $target = Join-Path $base '測試 Macro [A]'
    $package = Join-Path $base 'package'
    $payload = if ($Layout -eq 'flat') { $package } else { Join-Path $package 'Overture-Multi-Macro' }
    $zip = Join-Path $base 'archive.zip'
    foreach ($name in 'Overture-Multi-Macro.exe','WebView2Loader.dll','Update.ps1',
             'NotoSansHK-VF.ttf','assets/icon.png','test-assets/test.png','background/child-host.exe',
             'third_party/webview2/LICENSE.txt','OvertureCaptureHelper.exe') {
        Put $target $name 'original'
        if ($Layout -ne 'incomplete' -or $name -ne 'WebView2Loader.dll') { Put $payload $name 'new' }
    }
    Put $target 'assets/old-only.png' 'old asset'
    Put $target 'personal.txt' 'do not change'
    Put $payload 'added.txt' 'new'
    Put $payload 'new-folder/file' 'new'
    if ($Layout -eq 'reserved') { Put $payload 'update.log' 'unexpected' }
    [IO.Compression.ZipFile]::CreateFromDirectory($package, $zip)
    Put $payload 'personal.txt' 'do not change'
    return @{
        Target = $target; Zip = $zip; Work = (Join-Path $target '.overture-update')
        Before = (Snapshot $target); After = (Snapshot $payload)
        Pending = (Join-Path $target '.overture-update/pending.json')
    }
}
function Add-ArchiveEntry($Case, [string]$Name) {
    $zip = [IO.Compression.ZipFile]::Open($Case.Zip, [IO.Compression.ZipArchiveMode]::Update)
    try {
        $entry = $zip.CreateEntry('Overture-Multi-Macro/' + $Name)
        $stream = $entry.Open()
        try { $stream.WriteByte(65) }
        finally { $stream.Dispose() }
    }
    finally { $zip.Dispose() }
}
function Invoke-Case($Case, [int]$Expected, [string]$At = '', [string]$Fault = '',
                     [switch]$Recover, [switch]$RestartError, [switch]$Instead) {
    $program = $updater
    $qa = @{ Restarts = 0 }
    $qa.BlockRestart = $RestartError
    if ($At) {
        if (-not $sourceText.Contains($At)) { throw "Missing test interruption point: $At" }
        $program = Join-Path $root 'interrupted.ps1'
        $injection = if ($Instead) { $Fault } else { $At + [Environment]::NewLine + $Fault }
        $text = $sourceText.Replace($At, $injection)
        [IO.File]::WriteAllText($program, $text, [Text.UTF8Encoding]::new($true))
    }
    $params = @{ TargetDirectory = $Case.Target; ProcessId = 2147483647 }
    if ($Recover) { $params.RecoverOnly = $true } else { $params.ArchivePath = $Case.Zip }
    & $program @params
    $actual = $LASTEXITCODE
    if ($actual -ne $Expected) {
        Get-Content -LiteralPath (Join-Path $Case.Target 'update.log')
        throw "Expected exit $Expected, got $actual"
    }
    $expectedRestarts = [int]($Expected -eq 0 -or $RestartError)
    if ($qa.Restarts -ne $expectedRestarts) { throw "Unexpected restart count $qa.Restarts" }
}

try {
    foreach ($layout in 'nested','flat') {
        $case = New-Case $layout
        Invoke-Case $case 0
        Check ((Snapshot $case.Target) -ceq $case.After -and !(Test-Path -LiteralPath $case.Work) -and
               !(Test-Path -LiteralPath $case.Zip)) "$layout package installs completely without nested or stale assets"
    }
    foreach ($layout in 'incomplete','reserved') {
        $case = New-Case $layout
        Invoke-Case $case 1
        Check ((Snapshot $case.Target) -ceq $case.Before -and !(Test-Path -LiteralPath $case.Work)) "$layout package keeps the old installation"
    }
    foreach ($name in 'assets/ICON.png','assets/icon.png','assets/icon.png/file','assets/a:stream',
                     'assets/../other','assets/CONIN$.json','assets/conout$','assets/LPT².png',
                     'assets/COM¹','assets/NUL .png','assets/file.','assets/file ','.overture-update/owner') {
        $case = New-Case
        Add-ArchiveEntry $case $name
        Invoke-Case $case 1
        Check ((Snapshot $case.Target) -ceq $case.Before -and [IO.File]::Exists($case.Zip) -and
               !(Test-Path -LiteralPath $case.Work)) "reject ambiguous or reserved archive entry [$name]"
    }
    $case = New-Case
    Add-ArchiveEntry $case 'assets/圖示 [1].png'
    Invoke-Case $case 0
    Check ([IO.File]::ReadAllText((Join-Path $case.Target 'assets/圖示 [1].png')) -ceq 'A') 'literal brackets and Chinese names survive extraction'

    foreach ($fault in 'short','full','flush') {
        $case = New-Case
        $at = '$source.CopyTo($output)'
        $injection = 'if ($entry.Name -eq "WebView2Loader.dll") { $output.WriteByte(65) } else { $source.CopyTo($output) }'
        if ($fault -eq 'full') {
            $injection = '$output.WriteByte(65); $output.Flush($true); throw [IO.IOException]::new("Injected disk full", -2147024784)'
        } elseif ($fault -eq 'flush') {
            $at = '$output.Flush($true)'
            $injection = 'throw [IO.IOException]::new("Injected flush error", -2147024784)'
        }
        Invoke-Case $case 1 $at $injection -Instead
        Check ((Snapshot $case.Target) -ceq $case.Before -and [IO.File]::Exists($case.Zip) -and
               !(Test-Path -LiteralPath $case.Work)) "payload $fault write stops before publication and restart"
        Invoke-Case $case 0
        Check ((Snapshot $case.Target) -ceq $case.After) "retry the same ZIP after payload $fault failure"
    }
    $case = New-Case
    $afterCopy = 'Install-Entry $entry'
    Invoke-Case $case 1 $afterCopy 'if ($entry.Name -eq "Update.ps1") { throw "forced final failure" }'
    Check ((Snapshot $case.Target) -ceq $case.Before -and (Test-Path -LiteralPath $case.Zip) -and
           !(Test-Path -LiteralPath $case.Work)) 'last-step failure rolls back every file, directory and new-only entry'
    Invoke-Case $case 0
    Check ((Snapshot $case.Target) -ceq $case.After) 'a failed update can be retried with the same archive'

    $case = New-Case
    Invoke-Case $case 72 'Move-UpdateEntry $destination $backup' 'exit 72'
    Check ((Test-Path -LiteralPath $case.Pending) -and !(Test-Path -LiteralPath (Join-Path $case.Target 'assets'))) 'exit between directory moves leaves a journal'
    [IO.File]::Delete($case.Zip)
    Invoke-Case $case 0 -Recover
    Check ((Snapshot $case.Target) -ceq $case.Before -and !(Test-Path -LiteralPath $case.Work)) 'startup restores even when the original download has gone'

    $case = New-Case
    $stopAfterExe = 'if ($entry.Name -eq "Overture-Multi-Macro.exe") { exit 73 }'
    Invoke-Case $case 73 $afterCopy $stopAfterExe
    Check ((Test-Path -LiteralPath $case.Pending) -and
           [IO.File]::ReadAllText((Join-Path $case.Target 'Overture-Multi-Macro.exe')) -eq 'new') 'executable remains present after abrupt replacement'
    Invoke-Case $case 74 'Move-UpdateEntry $destination $removed' 'exit 74' -Recover
    Check (Test-Path -LiteralPath $case.Pending) 'interruption during rollback keeps its journal'
    Invoke-Case $case 0 -Recover
    Check ((Snapshot $case.Target) -ceq $case.Before) 'restoration itself is restartable'

    $case = New-Case
    Invoke-Case $case 73 $afterCopy $stopAfterExe
    Put $case.Target 'assets/icon.png' 'changed outside updater'
    Invoke-Case $case 1 -Recover
    Check ((Test-Path -LiteralPath $case.Pending) -and
           [IO.File]::ReadAllText((Join-Path $case.Work 'old/assets/icon.png')) -eq 'original' -and
           [IO.File]::ReadAllText((Join-Path $case.Target 'assets/icon.png')) -eq 'changed outside updater') 'blocked rollback retains originals and never overwrites a later edit'
    Put $case.Target 'assets/icon.png' 'new'
    Invoke-Case $case 0 -Recover
    Check ((Snapshot $case.Target) -ceq $case.Before) 'recovery finishes after resolving a conflict'

    $case = New-Case
    Invoke-Case $case 73 $afterCopy $stopAfterExe
    Invoke-Case $case 0
    Check ((Snapshot $case.Target) -ceq $case.After -and !(Test-Path -LiteralPath $case.Work)) 'next update first repairs an interrupted installation'

    $case = New-Case
    Invoke-Case $case 73 $afterCopy $stopAfterExe
    $pendingText = [IO.File]::ReadAllText($case.Pending)
    $record = $pendingText | ConvertFrom-Json
    $record.Entries[0].Name = '../outside.txt'
    [IO.File]::WriteAllText($case.Pending, ($record | ConvertTo-Json -Depth 4))
    $partial = Snapshot $case.Target
    Invoke-Case $case 1 -Recover
    Check ((Snapshot $case.Target) -ceq $partial -and (Test-Path -LiteralPath $case.Pending)) 'conflicting journals do not authorize rollback or cleanup'
    $copy = Join-Path $case.Work 'recovery.json'
    foreach ($bad in '../outside.txt','conout$.txt','LPT³.foo','assets:other','assets.','NUL .png') {
        $record.Entries[0].Name = $bad
        $invalid = $record | ConvertTo-Json -Depth 4
        [IO.File]::WriteAllText($case.Pending, $invalid)
        [IO.File]::WriteAllText($copy, $invalid)
        Invoke-Case $case 1 -Recover
        Check ((Snapshot $case.Target) -ceq $partial -and [IO.File]::Exists($case.Pending) -and
               [IO.File]::Exists((Join-Path $case.Work 'old/assets/icon.png'))) "reject invalid recovery name [$bad] before touching backups"
    }
    [IO.File]::WriteAllText($copy, $pendingText)
    [IO.File]::WriteAllText($case.Pending, $pendingText)
    Invoke-Case $case 0 -Recover
    Check ((Snapshot $case.Target) -ceq $case.Before) 'a rejected journal does not consume any backups'

    $case = New-Case
    Invoke-Case $case 75 $afterCopy 'if ($entry.Name -eq "added.txt") { exit 75 }'
    Put $case.Target 'Update.ps1' 'later edit'
    Invoke-Case $case 0 -Recover
    Check ([IO.File]::ReadAllText((Join-Path $case.Target 'Update.ps1')) -eq 'later edit') 'skip untouched entries even when edited after interruption'

    $case = New-Case
    Invoke-Case $case 76 '            [IO.File]::Move($journal, $finished)' 'exit 76'
    Check ((Snapshot $case.Target) -ceq $case.After -and !(Test-Path -LiteralPath $case.Pending)) 'interruption after commit cannot reactivate rollback'
    Invoke-Case $case 0
    Check ((Snapshot $case.Target) -ceq $case.After -and !(Test-Path -LiteralPath $case.Work)) 'a second identical update clears leftover backups safely'

    $case = New-Case
    Invoke-Case $case 1 -RestartError
    Check ((Snapshot $case.Target) -ceq $case.After -and !(Test-Path -LiteralPath $case.Pending)) 'failed restart never rolls back a committed install'
    $case = New-Case
    Put $case.Work 'unrelated.txt' 'do not touch'
    Invoke-Case $case 1
    Check ((Snapshot $case.Target) -ceq $case.Before -and (Test-Path -LiteralPath (Join-Path $case.Work 'unrelated.txt'))) 'unknown recovery directories are not removed'

    # Actually write and flush a prefix before simulating the device error.
    # A second variant returns short without raising, to exercise readback.
    $write = '$stream.Write($bytes, 0, $bytes.Length)'
    foreach ($leaf in 'owner','pending.tmp','recovery.tmp') {
        $case = New-Case
        $fail = @'
if ([IO.Path]::GetFileName($Path) -eq 'LEAF') {
    $stream.Write($bytes, 0, 5)
    $stream.Flush($true)
    throw [IO.IOException]::new('Injected disk full', -2147024784)
} else { $stream.Write($bytes, 0, $bytes.Length) }
'@
        Invoke-Case $case 1 $write ($fail.Replace('LEAF', $leaf)) -Instead
        Check ((Snapshot $case.Target) -ceq $case.Before -and [IO.File]::Exists($case.Zip) -and
               !(Test-Path -LiteralPath $case.Work)) "partial $leaf write keeps the original and permits retry"
        Invoke-Case $case 0
        Check ((Snapshot $case.Target) -ceq $case.After) "same archive retries after $leaf write failure"
    }
    $case = New-Case
    Invoke-Case $case 1 $write 'if ($Path -eq $temporary) { $stream.Write($bytes, 0, 9) } else { $stream.Write($bytes, 0, $bytes.Length) }' -Instead
    Check ((Snapshot $case.Target) -ceq $case.Before -and [IO.File]::Exists($case.Zip) -and
           !(Test-Path -LiteralPath $case.Work)) 'short journal readback stops before any installation change'
    $case = New-Case
    Invoke-Case $case 0 '[IO.File]::Delete((Join-Path $retired ''owner''))' "throw 'Injected folder removal failure'"
    Check ((Snapshot $case.Target) -ceq $case.After -and !(Test-Path -LiteralPath $case.Work)) 'cleanup interruptions free the active recovery path'
    $second = New-Case
    $case.Zip = $second.Zip
    Invoke-Case $case 0
    Check ((Snapshot $case.Target) -ceq $case.After) 'cleanup interruption does not block the next update'

    foreach ($failure in 'missing','truncated','legacy') {
        $case = New-Case
        Invoke-Case $case 73 $afterCopy $stopAfterExe
        $copy = Join-Path $case.Work 'recovery.json'
        $bytes = [IO.File]::ReadAllBytes($case.Pending)
        Check ([IO.File]::Exists($copy) -and [IO.File]::ReadAllText($copy) -ceq
               [IO.File]::ReadAllText($case.Pending)) 'the second journal is complete before publication'
        if ($failure -eq 'missing') { [IO.File]::Delete($case.Pending) }
        if ($failure -eq 'truncated') { [IO.File]::WriteAllBytes($case.Pending, [byte[]]$bytes[0..23]) }
        if ($failure -eq 'legacy') { [IO.File]::Delete($copy) }
        [IO.File]::Delete($case.Zip)
        Invoke-Case $case 0 -Recover
        Check ((Snapshot $case.Target) -ceq $case.Before -and !(Test-Path -LiteralPath $case.Work)) "rollback without ZIP and with $failure journal"
    }
    $case = New-Case
    Invoke-Case $case 73 $afterCopy $stopAfterExe
    $partial = Snapshot $case.Target
    $bytes = [IO.File]::ReadAllBytes($case.Pending)
    [IO.File]::Delete($case.Pending)
    [IO.File]::Delete((Join-Path $case.Work 'recovery.json'))
    Invoke-Case $case 1
    Check ((Snapshot $case.Target) -ceq $partial -and [IO.File]::Exists($case.Zip) -and
           [IO.File]::ReadAllText((Join-Path $case.Work 'old/assets/icon.png')) -eq 'original') 'missing journals cannot discard the last backup on retry'
    [IO.File]::WriteAllBytes($case.Pending, $bytes)
    Invoke-Case $case 0 -Recover
    Check ((Snapshot $case.Target) -ceq $case.Before) 'preserved originals remain restorable'

    $case = New-Case
    Invoke-Case $case 73 $afterCopy $stopAfterExe
    Invoke-Case $case 1 'Move-UpdateEntry $destination $removed' "throw [IO.IOException]::new('Injected disk full', -2147024784)" -Recover
    Check ([IO.File]::Exists($case.Pending) -and [IO.File]::Exists((Join-Path $case.Work 'old/assets/icon.png'))) 'disk error during rollback retains the remaining originals'
    Invoke-Case $case 0 -Recover
    Check ((Snapshot $case.Target) -ceq $case.Before) 'rollback can resume after the disk error is cleared'
    Write-Host "Update checks passed: $script:checks"
}
finally {
    $env:TEMP = $oldTemp
    Remove-Item -LiteralPath $root -Force -Recurse
}
exit 0
