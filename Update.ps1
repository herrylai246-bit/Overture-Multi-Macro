param(
    [Parameter(Mandatory = $true, ParameterSetName = 'Install')]
    [string]$ArchivePath,
    [Parameter(Mandatory = $true, ParameterSetName = 'Recover')]
    [switch]$RecoverOnly,
    [Parameter(Mandatory = $true)]
    [string]$TargetDirectory,
    [Parameter(Mandatory = $true)]
    [int]$ProcessId
)

$ErrorActionPreference = "Stop"
$TargetDirectory = [IO.Path]::GetFullPath($TargetDirectory)
$format = 'OvertureMultiMacroUpdate1'
$work = Join-Path $TargetDirectory '.overture-update'
$owner = Join-Path $work 'owner'
$journal = Join-Path $work 'pending.json'
$mirror = Join-Path $work 'recovery.json'
$finished = Join-Path $work 'finished.json'
$extract = Join-Path $work 'extract'
$staged = Join-Path $work 'new'
$originals = Join-Path $work 'old'
$discard = Join-Path $work 'discard'
$logPath = Join-Path $TargetDirectory "update.log"

function Write-UpdateLog([string]$Message) {
    $line = "$(Get-Date -Format o) $Message"
    foreach ($path in @($logPath, (Join-Path $env:TEMP "OvertureMultiMacro-update.log"))) {
        try {
            Add-Content -LiteralPath $path -Value $line -Encoding UTF8
        }
        catch {
        }
    }
}

function Show-UpdateFailure([string]$Message) {
    Write-UpdateLog $Message
    try {
        Add-Type -AssemblyName System.Windows.Forms -ErrorAction Stop
        [System.Windows.Forms.MessageBox]::Show(
            "$Message`n`n詳細紀錄請查看安裝資料夾內的 update.log。",
            "Overture哥のMulti Macro",
            "OK",
            "Error"
        ) | Out-Null
    }
    catch {
    }
}

function Wait-ProcessExit([int]$Id, [int]$Seconds) {
    $deadline = (Get-Date).AddSeconds($Seconds)
    while ((Get-Date) -lt $deadline) {
        $process = Get-Process -Id $Id -ErrorAction SilentlyContinue
        if ($null -eq $process) {
            return $true
        }
        Start-Sleep -Milliseconds 250
    }
    return -not [bool](Get-Process -Id $Id -ErrorAction SilentlyContinue)
}

function Wait-FileUnlocked([string]$Path, [int]$Seconds) {
    if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) {
        return
    }
    $deadline = (Get-Date).AddSeconds($Seconds)
    while ((Get-Date) -lt $deadline) {
        try {
            $stream = [IO.File]::Open(
                $Path,
                [IO.FileMode]::Open,
                [IO.FileAccess]::ReadWrite,
                [IO.FileShare]::None
            )
            $stream.Close()
            return
        }
        catch {
            Start-Sleep -Milliseconds 250
        }
    }
    throw 'The running executable is still locked.'
}

function Find-PackageDirectory([string]$Staging) {
    $exeName = "Overture-Multi-Macro.exe"
    $nested = Join-Path $Staging "Overture-Multi-Macro"
    if (Test-Path -LiteralPath (Join-Path $nested $exeName) -PathType Leaf) {
        return $nested
    }
    if (Test-Path -LiteralPath (Join-Path $Staging $exeName) -PathType Leaf) {
        return $Staging
    }
    $found = Get-ChildItem -LiteralPath $Staging -Recurse -Filter $exeName -File `
        -ErrorAction SilentlyContinue |
        Select-Object -First 1
    if ($null -ne $found) {
        return $found.DirectoryName
    }
    return $null
}

# Only take paths from the caller's install directory, never absolute paths
# from an archive or a recovery record.
function Assert-Leaf([string]$Name) {
    if ([string]::IsNullOrWhiteSpace($Name) -or $Name -match '[\x00-\x1f\\/:*?"<>|]|[. ]$' -or
        $Name -match '^(CON|CONIN\$|CONOUT\$|PRN|AUX|NUL|(?:COM|LPT)[1-9¹²³]) *(\.|$)') {
        throw "Invalid update path component: $Name"
    }
}

function Assert-EntryName([string]$Name) {
    Assert-Leaf $Name
    if ($Name -in @('.overture-update', 'update.log')) {
        throw "Reserved update path: $Name"
    }
}

function Expand-Update([string]$Archive, [string]$Directory) {
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $spellings = [Collections.Generic.Dictionary[string,string]]::new([StringComparer]::OrdinalIgnoreCase)
    $zip = [IO.Compression.ZipFile]::OpenRead($Archive)
    try {
        foreach ($entry in $zip.Entries) {
            $path = $Directory
            $name = $entry.FullName.Replace('\', '/')
            foreach ($part in $name.TrimEnd('/').Split('/')) {
                Assert-Leaf $part
                $path = [IO.Path]::Combine($path, $part)
                if ($spellings.ContainsKey($path) -and
                    -not [String]::Equals($spellings[$path], $path, [StringComparison]::Ordinal)) {
                    throw "Ambiguous Windows update path: $name"
                }
                $spellings[$path] = $path
            }
            if ($name.EndsWith('/')) {
                [IO.Directory]::CreateDirectory($path) | Out-Null
            } else {
                [IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($path)) | Out-Null
                # The journal's content IDs are built from the extracted tree.
                # A truncated payload must never become the expected version.
                $source = $entry.Open()
                try {
                    $output = [IO.File]::Open($path, 'CreateNew', 'Write', 'None')
                    try {
                        $source.CopyTo($output)
                        $output.Flush($true)
                        if ($output.Length -ne $entry.Length) { throw "Incomplete update file: $name" }
                    }
                    finally { $output.Dispose() }
                }
                finally { $source.Dispose() }
                [IO.File]::SetLastWriteTime($path, $entry.LastWriteTime.LocalDateTime)
            }
        }
    }
    finally { $zip.Dispose() }
}

# Use content identities to distinguish new files from a user's later edits.
# Refuse to follow junctions or symbolic links in either direction.
function Get-EntryId([string]$Path) {
    try { $item = Get-Item -LiteralPath $Path -Force -ErrorAction Stop }
    catch [System.Management.Automation.ItemNotFoundException] { return 'missing' }
    # Windows PowerShell 5.1 can return no item for a missing literal path
    # under a directory containing square brackets, even with -ErrorAction Stop.
    if ($null -eq $item) { return 'missing' }
    if ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) {
        throw "Cannot update a linked path: $Path"
    }
    if (-not $item.PSIsContainer) {
        return 'file:' + (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash
    }
    [string[]]$lines = @(foreach ($child in Get-ChildItem -LiteralPath $Path -Force) {
        "$($child.Name.Length):$($child.Name):$(Get-EntryId $child.FullName)"
    })
    [array]::Sort($lines, [StringComparer]::Ordinal)
    $hash = [Security.Cryptography.SHA256]::Create()
    try {
        $bytes = [Text.Encoding]::UTF8.GetBytes([string]::Join("`n", $lines))
        return 'dir:' + [BitConverter]::ToString($hash.ComputeHash($bytes)).Replace('-', '')
    }
    finally { $hash.Dispose() }
}

function Move-UpdateEntry([string]$From, [string]$To, [string]$Backup = '') {
    $deadline = (Get-Date).AddSeconds(30)
    while ($true) {
        try {
            if ($Backup) {
                # Keep the EXE and Update.ps1 launchable across interruptions.
                [IO.File]::Replace($From, $To, $Backup)
            } elseif ([IO.Directory]::Exists($From)) {
                [IO.Directory]::Move($From, $To)
            } else {
                [IO.File]::Move($From, $To)
            }
            return
        }
        catch {
            if ((Get-Date) -ge $deadline -or -not (Test-Path -LiteralPath $From) -or
                ($Backup -and (Test-Path -LiteralPath $Backup))) { throw }
            Start-Sleep -Milliseconds 250
        }
    }
}

function Write-VerifiedText([string]$Path, [string]$Text) {
    $bytes = [Text.Encoding]::UTF8.GetBytes($Text)
    $stream = [IO.File]::Open($Path, 'CreateNew', 'Write', 'None')
    try {
        $stream.Write($bytes, 0, $bytes.Length)
        $stream.Flush($true)
    }
    finally { $stream.Dispose() }
    if (-not [String]::Equals([IO.File]::ReadAllText($Path), $Text, [StringComparison]::Ordinal)) {
        throw 'Update metadata write was incomplete.'
    }
}

function New-Workspace {
    # A failed marker write must not leave an unidentifiable directory
    # occupying the only recovery path. Never adopt a pre-existing directory.
    $draft = $work + '.new-' + [Guid]::NewGuid().ToString('N')
    $marker = Join-Path $draft 'owner'
    [IO.Directory]::CreateDirectory($draft) | Out-Null
    try {
        Write-VerifiedText $marker $format
        [IO.Directory]::Move($draft, $work)
    }
    catch {
        try {
            [IO.File]::Delete($marker)
            [IO.Directory]::Delete($draft)
        } catch { }
        throw
    }
}

function Write-Journal($Entries) {
    $record = @{ Format = $format; Entries = @($Entries) } | ConvertTo-Json -Depth 4
    $temporary = Join-Path $work 'pending.tmp'
    $copy = Join-Path $work 'recovery.tmp'
    Write-VerifiedText $temporary $record
    Write-VerifiedText $copy $record
    [IO.File]::Move($copy, $mirror)
    [IO.File]::Move($temporary, $journal)
}

function Assert-Workspace {
    $item = Get-Item -LiteralPath $work -Force
    if (-not $item.PSIsContainer -or ($item.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
        throw 'Unknown update workspace.'
    }
    foreach ($child in Get-ChildItem -LiteralPath $work -Force) {
        if (($child.Attributes -band [IO.FileAttributes]::ReparsePoint) -or
            $child.Name -notin @('owner','pending.json','pending.tmp','recovery.json','recovery.tmp',
                                 'finished.json','extract','new','old','discard')) {
            throw "Unexpected update workspace item: $($child.Name)"
        }
    }
    if ([IO.File]::ReadAllText($owner) -cne $format) { throw 'Unknown update workspace.' }
}

function Test-RecoveryNeeded {
    if (-not (Test-Path -LiteralPath $work)) { return $false }
    Assert-Workspace
    foreach ($path in $journal, $mirror, $finished) {
        if ((Test-Path -LiteralPath $path) -and -not [IO.File]::Exists($path)) {
            throw 'Invalid update marker.'
        }
    }
    $pending = Test-Path -LiteralPath $journal
    if (Test-Path -LiteralPath $finished) {
        if ($pending) { throw 'Conflicting update markers.' }
        return $false
    }
    if ($pending -or (Test-Path -LiteralPath $mirror)) { return $true }
    foreach ($dir in $originals, $discard) {
        if ((Test-Path -LiteralPath $dir) -and
            (-not [IO.Directory]::Exists($dir) -or @(Get-ChildItem -LiteralPath $dir -Force).Count)) {
            throw 'Recovery metadata is missing. Keeping all backups.'
        }
    }
    return $false
}

function Clear-Workspace {
    if (-not (Test-Path -LiteralPath $work)) { return }
    if (Test-RecoveryNeeded) { throw 'Recovery has not finished.' }
    foreach ($child in Get-ChildItem -LiteralPath $work -Force) {
        if ($child.Name -in @('owner','finished.json')) { continue }
        # Validate the whole tree before using recursive removal.
        Get-EntryId $child.FullName | Out-Null
        Remove-Item -LiteralPath $child.FullName -Recurse -Force
    }
    # Keep the marker and commit point until all payloads have been removed.
    # A crash while deleting the last two files cannot block another update.
    $retired = $work + '.done-' + [Guid]::NewGuid().ToString('N')
    [IO.Directory]::Move($work, $retired)
    [IO.File]::Delete((Join-Path $retired 'finished.json'))
    [IO.File]::Delete((Join-Path $retired 'owner'))
    [IO.Directory]::Delete($retired)
}

function Install-Entry($Entry) {
    $source = Join-Path $staged $Entry.Name
    $destination = Join-Path $TargetDirectory $Entry.Name
    $backup = Join-Path $originals $Entry.Name
    if ((Get-EntryId $destination) -ne $Entry.Before) { throw "Changed before install: $($Entry.Name)" }
    if ($Entry.Before -eq 'missing') {
        Move-UpdateEntry $source $destination
    } elseif ($Entry.After.StartsWith('file:')) {
        Move-UpdateEntry $source $destination $backup
    } else {
        Move-UpdateEntry $destination $backup
        Move-UpdateEntry $source $destination
    }
    if ((Get-EntryId $destination) -ne $Entry.After) { throw "Install verification failed: $($Entry.Name)" }
}

function Restore-Entry($Entry) {
    $destination = Join-Path $TargetDirectory $Entry.Name
    $backup = Join-Path $originals $Entry.Name
    $removed = Join-Path $discard $Entry.Name
    # If the source was never consumed and no backup was taken, this entry
    # was never published. A later edit to it belongs to the user.
    if ((Test-Path -LiteralPath (Join-Path $staged $Entry.Name)) -and
        -not (Test-Path -LiteralPath $backup)) { return }
    $current = Get-EntryId $destination
    if ($current -eq $Entry.Before) { return }
    if ($current -ne 'missing' -and $current -ne $Entry.After) {
        throw "Refusing to overwrite an unexpected edit: $($Entry.Name)"
    }
    if ($Entry.Before -ne 'missing' -and (Get-EntryId $backup) -ne $Entry.Before) {
        throw "Original backup unavailable: $($Entry.Name)"
    }
    if ($current.StartsWith('file:') -and $Entry.Before.StartsWith('file:')) {
        Move-UpdateEntry $backup $destination $removed
    } else {
        if ($current -ne 'missing') { Move-UpdateEntry $destination $removed }
        if ($Entry.Before -ne 'missing') { Move-UpdateEntry $backup $destination }
    }
    if ((Get-EntryId $destination) -ne $Entry.Before) { throw "Restore verification failed: $($Entry.Name)" }
}

function Restore-Update {
    if (-not (Test-RecoveryNeeded)) { throw 'No pending update to restore.' }
    # Legacy installations have just pending.json. For a short write use
    # the longer record only when the shorter one is an exact byte prefix.
    $primary = [IO.File]::Exists($journal)
    $fallback = [IO.File]::Exists($mirror)
    $source = if ($primary) { $journal } else { $mirror }
    if ($primary -and $fallback) {
        $a = [IO.File]::ReadAllBytes($journal)
        $b = [IO.File]::ReadAllBytes($mirror)
        $common = [Math]::Min($a.Length, $b.Length)
        if ([Convert]::ToBase64String($a, 0, $common) -cne [Convert]::ToBase64String($b, 0, $common)) {
            throw 'Conflicting update journals. Keeping all backups.'
        }
        if ($b.Length -gt $a.Length) { $source = $mirror }
    }
    $record = [IO.File]::ReadAllText($source) | ConvertFrom-Json
    $entries = @($record.Entries)
    if ($record.Format -cne $format -or -not $entries.Count) { throw 'Invalid recovery record.' }
    $names = @{}
    foreach ($entry in $entries) {
        if ($entry.Name -isnot [string] -or $entry.Before -isnot [string] -or $entry.After -isnot [string]) {
            throw 'Invalid recovery entry type.'
        }
        Assert-EntryName $entry.Name
        if ($names.ContainsKey($entry.Name) -or $entry.Before -notmatch '^(missing|(file|dir):[0-9a-f]{64})$' -or
            $entry.After -notmatch '^(file|dir):[0-9a-f]{64}$') { throw 'Invalid recovery entry.' }
        $names[$entry.Name] = $true
    }
    [array]::Reverse($entries)
    $errors = @()
    foreach ($entry in $entries) {
        try { Restore-Entry $entry }
        catch { $errors += $_.Exception.Message }
    }
    if ($errors.Count) { throw ($errors -join ' / ') }
    if ($primary) { [IO.File]::Move($journal, $finished) }
    else { [IO.File]::Move($mirror, $finished) }
    Write-UpdateLog 'Restored the previous installation.'
}

$mutex = $null
$locked = $false
$installing = $false
$installed = $false
$recovering = $false
$ready = $false
try {
    $mutex = [Threading.Mutex]::new($false, 'Local\OvertureMultiMacro.Update')
    try { $locked = $mutex.WaitOne(0) }
    catch [Threading.AbandonedMutexException] { $locked = $true }
    if (-not $locked) { throw 'Another updater is still running.' }
    [IO.Directory]::CreateDirectory($TargetDirectory) | Out-Null
    Write-UpdateLog "Updater started. target=$TargetDirectory pid=$ProcessId recovery=$RecoverOnly"
    if ($ProcessId -gt 0 -and -not (Wait-ProcessExit -Id $ProcessId -Seconds 90)) {
        throw 'The running macro did not exit before the update timeout.'
    }
    $exe = Join-Path $TargetDirectory 'Overture-Multi-Macro.exe'
    Wait-FileUnlocked -Path $exe -Seconds 30

    # An interrupted run takes priority even if the downloaded ZIP has gone.
    $recovering = $true
    if (Test-RecoveryNeeded) {
        Restore-Update
        $ready = $true
    }
    $recovering = $false
    if ($RecoverOnly) {
        if (-not $ready) { throw 'No pending update to restore.' }
    } else {
        Clear-Workspace
        $ready = $false
        if (-not (Test-Path -LiteralPath $ArchivePath -PathType Leaf)) {
            throw 'The downloaded update archive is missing.'
        }
        New-Workspace
        foreach ($path in $extract, $originals, $discard) {
            [IO.Directory]::CreateDirectory($path) | Out-Null
        }
        Expand-Update ([IO.Path]::GetFullPath($ArchivePath)) $extract
        $package = Find-PackageDirectory $extract
        if (-not $package -or -not (Test-Path -LiteralPath (Join-Path $package 'WebView2Loader.dll') -PathType Leaf)) {
            throw 'Missing macro executable or WebView2Loader.dll in the update.'
        }
        [IO.Directory]::Move($package, $staged)
        $entries = @()
        $names = @{}
        # Keep the existing recovery entry point until the other assets are installed.
        foreach ($item in Get-ChildItem -LiteralPath $staged -Force | Sort-Object @{
            Expression = { $_.Name -in @('Overture-Multi-Macro.exe','Update.ps1') }
        }, Name) {
            Assert-EntryName $item.Name
            if ($names.ContainsKey($item.Name)) { throw "Duplicate update entry: $($item.Name)" }
            $names[$item.Name] = $true
            $before = Get-EntryId (Join-Path $TargetDirectory $item.Name)
            $after = Get-EntryId $item.FullName
            if ($before -eq $after) { continue }
            if ($before -ne 'missing' -and $before.Split(':')[0] -ne $after.Split(':')[0]) {
                throw "File and directory conflict: $($item.Name)"
            }
            $entries += @{ Name = $item.Name; Before = $before; After = $after }
        }
        if ($entries.Count) {
            Write-Journal $entries
            $installing = $true
            foreach ($entry in $entries) {
                Install-Entry $entry
            }
            [IO.File]::Move($journal, $finished)
            $installing = $false
        }
        $installed = $true
        Remove-Item -LiteralPath $ArchivePath -Force -ErrorAction SilentlyContinue
        Write-UpdateLog "Update installed to $TargetDirectory"
    }
    try { Clear-Workspace }
    catch { Write-UpdateLog "Cleanup deferred: $($_.Exception.Message)" }
    Start-Process -FilePath $exe -WorkingDirectory $TargetDirectory
    Write-UpdateLog "Restarted $exe"
    exit 0
}
catch {
    Write-UpdateLog "Update exception: $($_.Exception.Message)"
    $message = '更新失敗，原本的檔案沒有變更。請稍後再試。'
    if (-not $locked) {
        $message = '目前已有更新作業，請等它完成後再試。'
    } elseif ($installed) {
        $message = '更新已完成，但無法重新啟動。請手動開啟 Overture-Multi-Macro.exe。'
    } elseif ($ready) {
        $message = '已還原更新前的檔案。請手動開啟 Overture-Multi-Macro.exe。'
    } elseif ($installing) {
        try {
            Restore-Update
            $message = '更新失敗，已還原更新前的檔案。請重新開啟 Macro。'
        }
        catch {
            $recovering = $true
            Write-UpdateLog "Rollback deferred: $($_.Exception.Message)"
        }
    }
    if ($recovering) {
        $message = '尚未完成還原。請關閉使用中的程式，再開啟 Macro 重試。請保留安裝資料夾內的 .overture-update。'
    } elseif ($locked -and -not $installed -and -not (Test-Path -LiteralPath $journal)) {
        try { Clear-Workspace }
        catch { Write-UpdateLog "Cleanup deferred: $($_.Exception.Message)" }
    }
    Show-UpdateFailure $message
    exit 1
}
finally {
    if ($locked) { $mutex.ReleaseMutex() }
    if ($mutex) { $mutex.Dispose() }
}
