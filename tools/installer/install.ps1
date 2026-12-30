# Kingdom Hearts 2: Multimix installer: puts the mod into the player's own Steam copy of KH2 and adds a desktop shortcut.
# Nothing is downloaded. Uninstall.cmd undoes everything (it keeps a list of what was added and backs up what it replaces).
# The game's folder can be dropped onto Install.cmd (it passes it here); otherwise the installer looks for it.
param([string]$GameFolder = '')
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$files = Join-Path $here 'files'
$exeName = 'KINGDOM HEARTS II FINAL MIX.exe'
# The game build the mod is made for: Steam's. The Epic Games Store's exe is still recognised, only to say the mod
# doesn't support it (the mod is neither built nor tested for Epic).
$supportedExe = @{
    '9002b2de6a1f91a790bd0673de125d1cf833f7942bfec827cdcf6ba64d5849ed' = 'steam'
    '7db77a7a241f2d1df01643a5bff367305727ca46aa6cc1ce5679a4aaf1e8f623' = 'epic'
}

. (Join-Path $here 'private.ps1')  # Hide-KH2Private

# Everything shown is also written to install.log next to Install.cmd (in TEMP when this folder can't be written), so
# the player can send it (SendLogs.cmd picks it up) and every stop can point at it. The installer's own lines, not PowerShell's
# transcript: that starts with the Windows user name and the PC name.
$log = if ($env:KH2COOP_INSTALL_LOG) { $env:KH2COOP_INSTALL_LOG } else { Join-Path $here 'install.log' }
function Write-Log([string]$text) {
    if (-not $script:log) { return }
    try { [System.IO.File]::AppendAllText($script:log, (Hide-KH2Private $text) + "`r`n") } catch { $script:log = $null }
}
$started = "`r`n=== Install.cmd, $(Get-Date -Format 'yyyy-MM-dd HH:mm')"
Write-Log $started
if (-not $log) { $log = Join-Path $env:TEMP 'KH2Coop-install.log'; Write-Log $started }
function Say([string]$text, [string]$color) {
    if ($color) { Write-Host $text -ForegroundColor $color } else { Write-Host $text }
    Write-Log $text
}
trap { Write-Log "Stopped by an error: $_ (line $($_.InvocationInfo.ScriptLineNumber))"; break }

# Every stop ends here: what happened and what to do, in plain words, and where the log is.
function Stop-Install([string]$what, [string[]]$todo) {
    Say ''
    Say $what Yellow
    Say ('+--- What to do ' + ('-' * 60))
    foreach ($line in $todo) { Say "| $line" }
    if ($log) { Say "| What the installer did is in $log" }
    Say ('+' + ('-' * 75))
    exit 1
}

. (Join-Path $here 'find_game.ps1')  # Find-KH2Folders, Get-KH2StoreFolders, Test-KH2File, Get-KH2FullPath, Save-KH2Folder, Select-KH2Folder

Say ''
Say 'Kingdom Hearts 2: Multimix installer' Cyan
Say '-------------------'

# The kit must be whole before anything happens: a zip unzipped only partly, or a file an antivirus took away, would
# install half a mod with no word. files\mod\kh2\kh2coop_files.txt (tools/make_installer.py) lists
# every file of the kit as sha256, size and path; it goes into the mod folder too, where the mod checks it at start.
$fileList = Join-Path $files 'mod\kh2\kh2coop_files.txt'
$unzipAgain = @('Unzip the installer''s zip again: right-click it > Extract All (into a folder with free space).',
    'If an antivirus removed a file, allow the unzipped folder in it, then unzip again.',
    'Then double-click Install.cmd in the new folder.')
if (-not (Test-Path -LiteralPath $fileList -PathType Leaf)) {
    Stop-Install 'The installer folder is not complete: its file list (files\mod\kh2\kh2coop_files.txt) is missing. Nothing was changed.' $unzipAgain
}
$kit = @(Get-Content -LiteralPath $fileList -Encoding UTF8 | Where-Object { $_ -and -not $_.StartsWith('#') } | ForEach-Object {
    $parts = $_ -split "`t", 3
    [pscustomobject]@{ Sha = $parts[0].ToLower(); Size = [int64]$parts[1]; Path = $parts[2].Replace('/', '\') }
})
# The zip holds one copy of mod files with the same bytes: every mod file is copied from the first listed one with its
# sha256. What is at the other paths (left by an older zip unzipped to the same folder) is not looked at.
$first = @{}  # sha -> the first listed mod file with those bytes
$short = @()
foreach ($entry in $kit) {
    $p = Join-Path $files $entry.Path
    if ($entry.Path.StartsWith('mod\')) {
        if ($first.ContainsKey($entry.Sha)) { $p = $first[$entry.Sha] } else { $first[$entry.Sha] = $p }
    }
    if ((Test-Path -LiteralPath $p -PathType Leaf) -and (Get-Item -LiteralPath $p).Length -eq $entry.Size) { $entry | Add-Member From $p }
    else { $short += $entry }
}
if ($kit.Count -eq 0 -or $short.Count -gt 0) {
    $example = if ($short.Count) { " (for example files\$($short[0].Path))" } else { '' }
    Stop-Install "The installer folder is not complete: $($short.Count) of $($kit.Count) files are missing or cut short$example. Nothing was changed." $unzipAgain
}
Say "Installer files: all $($kit.Count) there."

$game = $null
$GameFolder = $GameFolder.Trim().Trim('"')
if ($GameFolder) {
    # Dropped onto Install.cmd: the folder (or the exe itself) is used as it is.
    if (Test-Path -LiteralPath $GameFolder -PathType Leaf) { $GameFolder = Split-Path -Parent $GameFolder }
    if (-not (Test-KH2File $GameFolder $exeName)) {
        Stop-Install "There is no $exeName in $GameFolder. Nothing was changed." @(
            'Drag the folder that holds the game''s exe onto Install.cmd,',
            'or just double-click Install.cmd: it looks for the game itself.')
    }
    $game = $GameFolder
    Say "Using the folder dropped on Install.cmd: $game"
} else {
    Say 'Looking for the game: Steam, or a copy of KINGDOM HEARTS II on its own...'
    $found = @(Find-KH2Folders $here)
    if ($found.Count -gt 0) {
        $game = $found[0]
        $stores = @(if ($env:KH2COOP_INSTALL_SKIP_STORES -ne '1') { Get-KH2StoreFolders })
        if (@($stores | ForEach-Object { Get-KH2FullPath $_ }) -contains (Get-KH2FullPath $game)) { Say "Found KINGDOM HEARTS HD 1.5+2.5 ReMIX: $game" }
        else { Say "Found a copy of KINGDOM HEARTS II on its own (not the whole collection): $game" }
        if ($found.Count -gt 1) {
            Say 'Other copies found (to use one of them instead, drag its folder onto Install.cmd):'
            foreach ($other in $found | Select-Object -Skip 1) { Say "  $other" }
        }
    }
}
if (-not $game) {
    Say 'Could not find the game: not in your Steam libraries, and no copy of'
    Say 'KINGDOM HEARTS II on its own on your desktop, in Documents, Downloads or Games, or on your drives.'
    if ($env:KH2COOP_INSTALL_NO_PICKER -eq '1') {  # tests: no window to wait on
        Stop-Install 'Could not find the game. Nothing was changed.' @('Drag the game''s folder onto Install.cmd.')
    }
    Say 'A window opens now to pick the game''s folder (the one with "KINGDOM HEARTS II FINAL MIX.exe").' Yellow
    $game = Select-KH2Folder 'Choose the folder that contains "KINGDOM HEARTS II FINAL MIX.exe" (Steam: right click the game > Manage > Browse local files; a copy of KH2 on its own: the folder you copied it to)'
    if (-not $game) {
        Stop-Install 'Cancelled: no game folder was picked. Nothing was changed.' @(
            'In Steam: right-click KINGDOM HEARTS HD 1.5+2.5 ReMIX > Manage > Browse local files. That opens the folder.',
            'A copy of KH2 on its own: the folder that holds "KINGDOM HEARTS II FINAL MIX.exe".',
            'Drag that folder onto Install.cmd, or double-click Install.cmd again and pick it.')
    }
}
$exe = Join-Path $game $exeName
if (-not (Test-Path -LiteralPath $exe)) {
    Stop-Install "There is no $exeName in $game. Nothing was changed." @(
        'Pick the folder Steam opens with: right-click KINGDOM HEARTS HD 1.5+2.5 ReMIX > Manage > Browse local files.',
        'Double-click Install.cmd again.')
}
if (Get-Process -Name ([System.IO.Path]::GetFileNameWithoutExtension($exeName)) -ErrorAction SilentlyContinue) {
    Stop-Install 'The game is running. Nothing was changed (its files cannot be replaced while it runs).' @(
        'Close the game.', 'Double-click Install.cmd again.')
}

# The game build must be the one the mod was tested with. Stop before writing anything unless the player insists.
$hash = (Get-FileHash -LiteralPath $exe -Algorithm SHA256).Hash.ToLower()
Write-Log "Game exe sha256: $hash"
$store = $supportedExe[$hash]
if (-not $store -and (Test-KH2File $game 'EOSSDK-Win64-Shipping.dll')) { $store = 'epic' }  # Epic Online Services
if ($store -eq 'epic') {
    Stop-Install 'This is the Epic Games Store version of KINGDOM HEARTS. The Multimix mod works with the Steam version only. Nothing was changed.' @(
        'The co-op mod is made and tested on the Steam version of KINGDOM HEARTS HD 1.5+2.5 ReMIX only;',
        '  it has no Epic Games Store build any more.',
        'If an earlier version of the mod is in this game folder, Uninstall.cmd removes it.')
}
if ($store) { Say 'Game build: Steam' }
if (-not $store) {
    $store = 'steam'
    Say ''
    Say 'This is not the game version the mod was made for (KH 1.5+2.5 ReMIX, current update, Steam).' Yellow
    Say 'Nothing has been changed yet. The mod checks the game when it starts and stays off in a version it does not know,'
    Say 'so installing anyway is safe, but co-op will probably not work.'
    $insist = $env:KH2COOP_INSTALL_ANY_BUILD -eq '1'
    if (-not $insist -and $env:KH2COOP_INSTALL_YES -ne '1') { $insist = (Read-Host 'Type yes to install anyway, or press Enter to stop') -eq 'yes' }
    if (-not $insist) {
        Stop-Install 'Stopped: the game version does not match. Nothing was changed.' @(
            'In Steam: right-click KINGDOM HEARTS HD 1.5+2.5 ReMIX > Properties > Installed Files >',
            '  Verify integrity of game files. That undoes changes to the game files, then double-click Install.cmd again.',
            'Did Steam update the game since this installer was made? Then verifying does not help: get the newest',
            '  version of the mod, or wait until there is one for the new game version.',
            'Changed or older game on purpose? Run Install.cmd again and type yes when it asks.')
    }
    Say 'Installing anyway, as asked.'
}

$marker = Join-Path $game 'kh2coop_install.json'
$old = $null
if (Test-Path -LiteralPath $marker) {
    Say 'The mod was installed before: updating it.'
    try { $old = Get-Content -LiteralPath $marker -Raw -Encoding UTF8 | ConvertFrom-Json } catch { $old = $null }
}
$dbghelp = Join-Path $game 'DBGHELP.dll'
$panacea = Join-Path $game 'panacea_settings.txt'
$ourModRoot = Join-Path $game 'kh2coop_mod'

# Steam can move the game folder: the paths in an older marker follow it.
function Rebase([string]$path) {
    if ($old -and $old.game -and $path -and $path.StartsWith([string]$old.game, [System.StringComparison]::OrdinalIgnoreCase)) {
        return $game + $path.Substring(([string]$old.game).Length)
    }
    return $path
}

# The mod loader reads its folder from panacea_settings.txt; a path with letters outside ASCII is written by its short name.
# -Quiet: only to compare with what is in the settings now, so without the warning.
function Get-LoaderPath([string]$path, [switch]$Quiet) {
    if ($path -notmatch '[^\x00-\x7F]') { return $path }
    try {
        $short = if ($env:KH2COOP_INSTALL_SHORT_GAME) { $env:KH2COOP_INSTALL_SHORT_GAME }  # tests: a drive without short names
                 else { (New-Object -ComObject Scripting.FileSystemObject).GetFolder($game).ShortPath }
        if ($short -and $short -notmatch '[^\x00-\x7F]') { return (Join-Path $short (Split-Path -Leaf $path)) }
    } catch { }
    if (-not $Quiet) {
        Say 'Your game folder has special letters in its path; the mod loader may not find the mod. If the mod does not load, move the game to a folder with plain letters.' Yellow
        $script:pathWarning = $true
    }
    return $path
}

# Whose mod loader is in the game folder right now? Decided from the files on disk, every run (a marker can be stale:
# OpenKH may have been installed after the mod, or an earlier run may have stopped half way).
#   mod's     no DBGHELP.dll, or the very file the kit ships (and its settings point at the mod's folder, or are missing)
#   player's  any other DBGHELP.dll that has a panacea_settings.txt with a mod_path: OpenKH's Panacea, left as it is
#   other     a DBGHELP.dll with no mod_path: another loader (LuaBackend ...): the installer stops
$modPath = $null
if (Test-Path -LiteralPath $panacea) {
    foreach ($line in Get-Content -LiteralPath $panacea -Encoding UTF8) {  # as the loader itself reads it
        if ($line -match '^\s*mod_path\s*=\s*(.+?)\s*$') { $modPath = $Matches[1].Trim('"') }
    }
}
$ownsLoader = $true
$ownsModRoot = $true
$modRoot = $ourModRoot
if (Test-Path -LiteralPath $dbghelp) {
    $sameFile = (Get-FileHash -LiteralPath $dbghelp -Algorithm SHA256).Hash -eq (Get-FileHash -LiteralPath (Join-Path $files 'DBGHELP.dll') -Algorithm SHA256).Hash
    # The mod's folder can be written by its short name (Get-LoaderPath), also the one from before the game folder was moved:
    # taken for the player's own loader, Uninstall would leave it behind without its dependencies (the game then crashes).
    $pointsAtOurs = $modPath -and ($modPath.TrimEnd('\') -ieq $ourModRoot.TrimEnd('\') -or (Rebase $modPath).TrimEnd('\') -ieq $ourModRoot.TrimEnd('\') -or
        $modPath.TrimEnd('\') -ieq (Get-LoaderPath $ourModRoot -Quiet).TrimEnd('\') -or ($old.ownsLoader -and $modPath.TrimEnd('\') -like '*\kh2coop_mod'))
    if ($sameFile -and (-not $modPath -or $pointsAtOurs)) {
        $ownsLoader = $true
    } elseif (-not $modPath) {
        Stop-Install 'Stopped: the game folder has another mod loader (a DBGHELP.dll that is not OpenKH''s Panacea). Nothing was changed.' @(
            'It is probably LuaBackend or a similar loader; this installer does not replace it, so it keeps working.',
            'OpenKH Mods Manager can load Lua scripts and this mod together. Set it up with Panacea, then',
            'add the mod''s other download there: the zip with "OpenKH" in its name.')
    } else {
        $ownsLoader = $false
        $ownsModRoot = $false
        if (-not [System.IO.Path]::IsPathRooted($modPath)) { $modPath = Join-Path $game $modPath }
        $modRoot = $modPath
        Say ''
        Say "You already have OpenKH's mod loader (Panacea). It stays as it is." Cyan
        Say "The co-op mod is added to its mod folder: $modRoot"
        Say 'If you press Build in OpenKH Mods Manager later, run Install.cmd again afterwards (a build can clear that folder).'
    }
}

$added = @()
$backups = @{}
$hashes = @{}  # each mod file's SHA-256 when the copy check last saw it whole: a dropped file that changed since stays
if ($old) {
    foreach ($path in $old.added) { $added += (Rebase ([string]$path)) }
    if ($old.hashes) { foreach ($p in $old.hashes.PSObject.Properties) { $hashes[(Rebase $p.Name)] = [string]$p.Value } }
    if ($old.backups) { foreach ($p in $old.backups.PSObject.Properties) { $backups[(Rebase $p.Name)] = (Rebase ([string]$p.Value)) } }
    if (-not $ownsLoader) {  # an earlier run owned the loader, but the player's own is there now: never touch or remove it
        $added = @($added | Where-Object { $_ -ne $dbghelp -and $_ -ne $panacea })
        foreach ($name in @($dbghelp, $panacea)) { if ($backups.ContainsKey($name)) { $backups.Remove($name) } }
    }
}
$launcherDir = Join-Path $game 'kh2coop_launcher'

function Save-Marker {
    @{ game = $game; store = $store; modRoot = $modRoot; launcherDir = $launcherDir; ownsLoader = $ownsLoader; ownsModRoot = $ownsModRoot; added = $script:added; backups = $script:backups; hashes = $script:hashes; installed = (Get-Date).ToString('s') } |
        ConvertTo-Json -Depth 4 | Set-Content -LiteralPath $marker -Encoding UTF8
}

function Put([string]$from, [string]$to) {
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $to) | Out-Null
    if ((Test-Path -LiteralPath $to) -and -not ($script:added -contains $to) -and
        ((Get-FileHash -LiteralPath $to -Algorithm SHA256).Hash -ne (Get-FileHash -LiteralPath $from -Algorithm SHA256).Hash)) {
        # somebody else's file (an identical one is just what an interrupted earlier run left): keep a copy, restored on uninstall
        $backup = "$to.kh2coop-backup"
        if (-not (Test-Path -LiteralPath $backup)) { Copy-Item -LiteralPath $to -Destination $backup -Force }  # never replace the first copy
        $script:backups[$to] = $backup
    }
    if (-not ($script:added -contains $to)) { $script:added += $to }
    $script:putNow[$to.ToLower()] = $true
    if ($script:hashes.ContainsKey($to)) { $script:hashes.Remove($to) }  # its bytes change now: the copy check records them
    Copy-Item -LiteralPath $from -Destination $to -Force
}
$pathWarning = $false
$putNow = @{}  # every file this run puts in (lower case): what an earlier install added and this one does not is stale

# SHA-256 of a file in lower-case hex (the system's hashing: much faster than Get-FileHash on PowerShell 5).
function Get-Sha256([string]$path) {
    $sha = New-Object System.Security.Cryptography.SHA256CryptoServiceProvider
    $stream = [System.IO.File]::OpenRead($path)
    try { return ([System.BitConverter]::ToString($sha.ComputeHash($stream))).Replace('-', '').ToLower() }
    finally { $stream.Dispose(); $sha.Dispose() }
}

# A text file the installer writes: through Put, so what it replaces is backed up too. Bytes, not Set-Content: no BOM, and a path with
# special letters stays readable.
function Put-Text([string]$text, [string]$to) {
    $temp = [System.IO.Path]::GetTempFileName()
    try {
        [System.IO.File]::WriteAllBytes($temp, (New-Object System.Text.UTF8Encoding $false).GetBytes($text))
        Put $temp $to
    } finally { Remove-Item -LiteralPath $temp -Force -ErrorAction SilentlyContinue }
}

Say 'Copying files...'
Save-Marker   # first: whatever happens below, Uninstall can undo it
try {
    if ($ownsLoader) {
        Put (Join-Path $files 'DBGHELP.dll') $dbghelp
        # The loader loads these from <game>\dependencies the first time the game streams music; a missing one crashes it.
        foreach ($dep in Get-ChildItem -LiteralPath (Join-Path $files 'dependencies') -File) {
            Put $dep.FullName (Join-Path $game "dependencies\$($dep.Name)")
        }
        Put-Text "mod_path=$(Get-LoaderPath $modRoot)`r`nshow_console=false`r`ndebug_log=false`r`nenable_cache=true" $panacea
    }
    # A package built by OpenKH Mods Manager leaves kh2coop_package.txt ("openkh") in the mod folder; this install is the
    # installer kind now, so a stale marker would make the missing-files notice say "press Build".
    $staleMarker = Join-Path $modRoot 'kh2\kh2coop_package.txt'
    if (Test-Path -LiteralPath $staleMarker -PathType Leaf) { Remove-Item -LiteralPath $staleMarker -Force }
    # What another package of this mod (the beta or the full version from Mods Manager) left in this mod folder is ours, not
    # another mod's: its own file list names it. Without this the beta would keep the full version's data files, and Uninstall
    # would bring the other version's DLL back.
    $oldList = Join-Path $modRoot 'kh2\kh2coop_files.txt'
    if (Test-Path -LiteralPath $oldList -PathType Leaf) {
        foreach ($line in Get-Content -LiteralPath $oldList -Encoding UTF8) {
            $sha, $size, $rel = $line -split "`t", 3
            if (-not $rel -or -not $rel.StartsWith('mod/')) { continue }
            $path = Join-Path $modRoot $rel.Substring(4).Replace('/', '\')
            if ($added -notcontains $path -and (Test-Path -LiteralPath $path -PathType Leaf) -and (Get-Sha256 $path) -eq $sha) { $added += $path; $hashes[$path] = $sha }
        }
        if ($added -notcontains $oldList) { $added += $oldList }
    }
    foreach ($entry in $kit) {
        if ($entry.Path.StartsWith('mod\')) { Put $entry.From (Join-Path $modRoot $entry.Path.Substring(4)) }
    }
    Put $fileList (Join-Path $modRoot 'kh2\kh2coop_files.txt')  # the list is not in itself
    # Earlier versions of the installer added KH1 Full Party (kh1\dll\kh1party.dll); the mod is for KH2 only.
    # An update takes out the copy an earlier install added; a player's own copy it had replaced comes back.
    foreach ($oldKh1 in @($added | Where-Object { $_ -like '*\kh1\dll\kh1party.dll' })) {
        if ($backups.ContainsKey($oldKh1) -and (Test-Path -LiteralPath $backups[$oldKh1])) {
            Move-Item -LiteralPath $backups[$oldKh1] -Destination $oldKh1 -Force
        } elseif (Test-Path -LiteralPath $oldKh1) {
            Remove-Item -LiteralPath $oldKh1 -Force
        }
        if ($backups.ContainsKey($oldKh1)) { $backups.Remove($oldKh1) }
        $added = @($added | Where-Object { $_ -ne $oldKh1 })
        foreach ($dir in @((Split-Path -Parent $oldKh1), (Split-Path -Parent (Split-Path -Parent $oldKh1)))) {
            if ((Test-Path -LiteralPath $dir) -and -not (Get-ChildItem -LiteralPath $dir -Force)) { Remove-Item -LiteralPath $dir -Force }
        }
        Say 'KH1 Full Party, which an earlier version added, is taken out (the co-op mod is for KH2 only).'
    }
    Put (Join-Path $files 'KH2CoopOnline.ps1') (Join-Path $launcherDir 'KH2CoopOnline.ps1')
    # The same start as the desktop shortcut, inside the game folder: the way to start when there is no shortcut.
    # A launcher under the mod's earlier name (Start KH2 Co-op.cmd) goes; the current name replaces it.
    $oldStartCmd = Join-Path $launcherDir 'Start KH2 Co-op.cmd'
    if (Test-Path -LiteralPath $oldStartCmd) {
        Remove-Item -LiteralPath $oldStartCmd -Force -ErrorAction SilentlyContinue
        $added = @($added | Where-Object { $_ -ne $oldStartCmd })
    }
    $startCmd = Join-Path $launcherDir 'Start Kingdom Hearts 2 Multimix.cmd'
    Put-Text "@echo off`r`npowershell -NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File `"%~dp0KH2CoopOnline.ps1`" -Play`r`n" $startCmd
    $ini = Join-Path $game 'kh2coop.ini'
    Put (Join-Path $files 'kh2coop.ini') $ini

    # A mod file an earlier version added and this one no longer ships goes (an old DLL in the dll folder would still be
    # loaded); a player's own file it had replaced comes back. A file that changed since the copy check saw it is not
    # ours any more (OpenKH Mods Manager's Build can put another mod's file there): it stays, and so
    # does the backup of the player's earlier copy, if there is one.
    $modPrefix = $modRoot.TrimEnd('\') + '\'
    $stale = @($added | Where-Object { $_.StartsWith($modPrefix, [System.StringComparison]::OrdinalIgnoreCase) -and -not $putNow.ContainsKey($_.ToLower()) })
    $keptChanged = @()
    foreach ($path in $stale) {
        if ($hashes.ContainsKey($path) -and (Test-Path -LiteralPath $path -PathType Leaf) -and (Get-Sha256 $path) -ine $hashes[$path]) {
            $keptChanged += $path
        } elseif ($backups.ContainsKey($path) -and (Test-Path -LiteralPath $backups[$path])) {
            Move-Item -LiteralPath $backups[$path] -Destination $path -Force
        } elseif (Test-Path -LiteralPath $path) {
            Remove-Item -LiteralPath $path -Force
        }
        if ($backups.ContainsKey($path)) { $backups.Remove($path) }
        if ($hashes.ContainsKey($path)) { $hashes.Remove($path) }
    }
    if ($stale.Count) {
        $added = @($added | Where-Object { $stale -notcontains $_ })
        Say "Files an earlier version added and this one no longer has, taken out: $($stale.Count - $keptChanged.Count)"
        foreach ($kept in $keptChanged) { Say "  kept $($kept): it changed since the mod put it there (another mod's file now)" }
    }

    # Every copied file is checked against the kit's list (a disk or an antivirus can spoil or take a file).
    Say "Checking the copied files..."
    $bad = @()
    foreach ($entry in $kit) {
        $to = $null
        if ($entry.Path.StartsWith('mod\')) { $to = Join-Path $modRoot $entry.Path.Substring(4) }
        elseif ($entry.Path -eq 'kh2coop.ini') { $to = $ini }
        elseif ($entry.Path -eq 'KH2CoopOnline.ps1') { $to = Join-Path $launcherDir 'KH2CoopOnline.ps1' }
        elseif ($ownsLoader -and $entry.Path -eq 'DBGHELP.dll') { $to = $dbghelp }
        elseif ($ownsLoader -and $entry.Path.StartsWith('dependencies\')) { $to = Join-Path $game $entry.Path }
        if (-not $to) { continue }
        if (-not (Test-Path -LiteralPath $to -PathType Leaf) -or (Get-Sha256 $to) -ne $entry.Sha) { $bad += $to }
        elseif ($entry.Path.StartsWith('mod\')) { $hashes[$to] = $entry.Sha }  # compared without case (Get-FileHash gives upper case)
    }
    if ($bad.Count) {
        throw "$($bad.Count) copied file(s) are missing or not the installer's (for example $($bad[0])); an antivirus or a full disk can do that"
    }
    Say "Copied files checked: all there and whole."
} catch {
    $problem = $_.Exception.Message
    Save-Marker
    Stop-Install "The install stopped half way: $problem" @(
        'Double-click Uninstall.cmd: it puts the game back as it was.',
        'Then double-click Install.cmd again.',
        'If it stops again, double-click SendLogs.cmd and report it with KH2Coop-logs.zip (on your desktop).')
} finally {
    Save-Marker
}

# The desktop shortcut is a convenience, made once every file is in: when the Desktop cannot be written (Controlled Folder
# Access guards it, or it is moved or missing) the install still counts, and the player starts with Start Kingdom Hearts 2 Multimix.cmd.
$shortcutProblem = $null
try {
    $shortcutFolder = if ($env:KH2COOP_INSTALL_DESKTOP) { $env:KH2COOP_INSTALL_DESKTOP } else { [Environment]::GetFolderPath('Desktop') }
    # Hosting and joining happen in the game (the title's ONLINE button): the shortcut just starts KH2 (-Play). The
    # "KH2 Co-op Online" shortcut (the Host / Join window) of an earlier version goes, if it is ours.
    $oldShortcut = Join-Path $shortcutFolder 'KH2 Co-op Online.lnk'
    if (($added -contains $oldShortcut) -and (Test-Path -LiteralPath $oldShortcut)) {
        Remove-Item -LiteralPath $oldShortcut -Force
        $added = @($added | Where-Object { $_ -ne $oldShortcut })
    }
    # A shortcut under the mod's earlier name (KH2 Co-op.lnk) goes, if it is ours; the current name replaces it.
    $renamedShortcut = Join-Path $shortcutFolder 'KH2 Co-op.lnk'
    if (($added -contains $renamedShortcut) -and (Test-Path -LiteralPath $renamedShortcut)) {
        Remove-Item -LiteralPath $renamedShortcut -Force
        $added = @($added | Where-Object { $_ -ne $renamedShortcut })
    }
    $shortcut = Join-Path $shortcutFolder 'Kingdom Hearts 2 Multimix.lnk'
    $shell = New-Object -ComObject WScript.Shell
    $link = $shell.CreateShortcut($shortcut)
    $link.TargetPath = (Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe')
    $arguments = "-NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File `"$(Join-Path $launcherDir 'KH2CoopOnline.ps1')`" -Play"
    $link.Arguments = $arguments
    $link.WorkingDirectory = $game
    $link.IconLocation = "$exe,0"
    $link.Save()
    if (-not ($added -contains $shortcut)) { $added += $shortcut }
    # A shortcut keeps only the letters of the PC's own code page: any other turns into '?' (in $link too), and it starts nothing.
    if ($shell.CreateShortcut($shortcut).Arguments -cne $arguments) {
        Remove-Item -LiteralPath $shortcut -Force
        $added = @($added | Where-Object { $_ -ne $shortcut })
        throw 'Windows cannot write the letters of the game folder''s name into a shortcut'
    }
} catch {
    $shortcutProblem = $_.Exception.Message
    Say ''
    Say "The desktop shortcut could not be made: $shortcutProblem" Yellow
} finally {
    Save-Marker
}

Save-KH2Folder $game
Say ''
Say 'Done.' Green
Say "Game folder: $game"
Say "Mod folder:  $modRoot"
Say "Files added or updated: $($added.Count); files of yours kept as backups: $($backups.Count) (Uninstall.cmd puts them back)."
if ($pathWarning) {  # said during the copy too, but that scrolls away
    Say 'Your game folder has special letters in its path: the mod loader may not find the mod. If the mod does not load, move the game to a folder with plain letters.' Yellow
}
$startWith = if ($shortcutProblem) { "double-click `"Start Kingdom Hearts 2 Multimix.cmd`" in $launcherDir" } else { 'use the "Kingdom Hearts 2 Multimix" shortcut on your desktop' }
if ($shortcutProblem) {
    Say "No desktop shortcut: the desktop shortcut could not be made ($shortcutProblem). Start Kingdom Hearts 2 Multimix.cmd starts the game the same way." Yellow
}
if (-not (Test-Path -LiteralPath (Join-Path $game 'KINGDOM HEARTS HD 1.5+2.5 Launcher.exe'))) {  # no collection launcher: KH2 alone
    Say "This is a copy of KH2 on its own: to start it, $startWith (it starts KH2 for"
    Say 'Steam without the collection''s launcher). Steam must be running and you should be signed in.'
} else {
    Say "Start KH2 as usual, or $startWith. Steam must be running and you should be signed in."
}
Say 'On the title screen press ONLINE (top left: Y on a pad, the O key): host a party or join one, all in the game.'
Say 'To remove everything later, run Uninstall.cmd from this folder.'
if ($log) { Say "This log: $log" }
