# Gathers the newest Kingdom Hearts 2: Multimix logs and settings into one zip on the desktop, for a bug report. Every file
# in it is cleaned first (private.ps1): players post it in public. No saves and no crash dumps (.dmp) go in.
$ErrorActionPreference = 'Continue'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
. (Join-Path $here 'find_game.ps1')  # Find-KH2Folders: Steam, Epic, the remembered folder, a copy of KH2 on its own
. (Join-Path $here 'private.ps1')  # Hide-KH2Private, Protect-KH2File
$game = @(Find-KH2Folders $here -Quick) | Where-Object { Test-KH2File $_ 'kh2coop_install.json' } | Select-Object -First 1
if (-not $game) {
    $game = @(Find-KH2Folders $here) | Where-Object { Test-KH2File $_ 'kh2coop_install.json' } | Select-Object -First 1
}
# No game with the mod's marker (an install that stopped before writing it, a moved folder): the installer's own log is
# what says why, so it still goes in the zip.
$modRoot = $null
if (-not $game) {
    Write-Host 'Could not find the game with the co-op mod installed: the zip holds only the installer''s log and a few facts about this PC.' -ForegroundColor Yellow
} else {
    $info = Get-Content -LiteralPath (Join-Path $game 'kh2coop_install.json') -Raw -Encoding UTF8 | ConvertFrom-Json
    # Steam can move the game folder: the mod folder is where the marker says, relative to the game folder
    $modRoot = [string]$info.modRoot
    if ($info.game -and $modRoot.StartsWith([string]$info.game, [System.StringComparison]::OrdinalIgnoreCase)) { $modRoot = $game + $modRoot.Substring(([string]$info.game).Length) }
}
$out = Join-Path $env:TEMP 'KH2Coop-logs'
if (Test-Path -LiteralPath $out) { Remove-Item -LiteralPath $out -Recurse -Force }
New-Item -ItemType Directory -Force -Path $out | Out-Null
$listing = @()
if ($modRoot) {
    # "KH2 Coop logs": a mod folder that belongs to OpenKH Mods Manager is cleared by every Build
    $logs = @((Join-Path $game 'KH2 Coop logs'), (Join-Path $modRoot 'kh2\dll') | ForEach-Object { Get-ChildItem -LiteralPath $_ -Filter 'kh2coop_*.log' -ErrorAction SilentlyContinue })
    # A log of an earlier version can hold the players' names. Only the log itself tells which kind it is (log_private.hpp):
    # its date doesn't, the earlier version may have been played after this one was built.
    $noNames = @($logs | Where-Object { @(Get-Content -LiteralPath $_.FullName -TotalCount 5 -Encoding UTF8 -ErrorAction SilentlyContinue) -match ' log format 2: no names$' })
    foreach ($log in $noNames | Sort-Object LastWriteTime -Descending | Select-Object -First 3) { Copy-Item -LiteralPath $log.FullName -Destination $out }
    if ($noNames.Count -lt $logs.Count) { $listing += "Logs left out: $($logs.Count - $noNames.Count). An earlier version of the mod made them, and they can hold player names." }
    if (-not $noNames.Count) { $listing += 'No log of this version was found: the game has not run with it yet, or the mod did not load.' }
    foreach ($line in $listing) { Write-Host $line -ForegroundColor Yellow }
}
# The installer's own log (next to Install.cmd, or in TEMP when that folder could not be written)
foreach ($log in (Join-Path (Split-Path -Parent $MyInvocation.MyCommand.Path) 'install.log'), (Join-Path $env:TEMP 'KH2Coop-install.log')) {
    if (Test-Path -LiteralPath $log) { Copy-Item -LiteralPath $log -Destination $out }
}
if ($game) {
    foreach ($name in 'kh2coop.ini', 'kh2coop_player.ini', 'panacea_settings.txt', 'kh2coop_install.json') {
        $file = Join-Path $game $name
        if (Test-Path -LiteralPath $file) { Copy-Item -LiteralPath $file -Destination $out }
    }
    $saves = Join-Path $game 'KH2 Coop saves'
    $listing += @("Game folder: $game", "Mod folder: $modRoot", "Co-op save folder exists: $(Test-Path -LiteralPath $saves)")
    if (Test-Path -LiteralPath $saves) { $listing += (Get-ChildItem -LiteralPath $saves | ForEach-Object { "  $($_.Name)  $($_.Length) bytes  $($_.LastWriteTime)" }) }
    $exe = Join-Path $game 'KINGDOM HEARTS II FINAL MIX.exe'
    $listing += "Game exe sha256: $((Get-FileHash -LiteralPath $exe -Algorithm SHA256).Hash)"
    $listing += "Store: $(if ($info.store) { $info.store } else { 'steam' })"
} else {
    $listing += 'No game with the co-op mod installed was found (no kh2coop_install.json in a game folder).'
}
# Where the game keeps things, and whether it can write there: a save error ("Failed to check system storage") usually
# means it can't write its save folder (Controlled Folder Access, OneDrive, permissions).
function Test-Writable([string]$folder) {
    if (-not (Test-Path -LiteralPath $folder)) { return 'missing' }
    $probe = Join-Path $folder ('kh2coop_write_test_' + [guid]::NewGuid().ToString('N') + '.tmp')
    try { [System.IO.File]::WriteAllText($probe, 'x'); Remove-Item -LiteralPath $probe -Force; return 'writable' } catch { return "NOT writable ($($_.Exception.Message))" }
}
if ($game) {
    $listing += "Game folder: $(Test-Writable $game)"
    $listing += "Mod log folder: $(Test-Writable (Join-Path $modRoot 'kh2\dll'))"
    $gameLogs = Join-Path $game 'KH2 Coop logs'
    if (Test-Path -LiteralPath $gameLogs) { $listing += "KH2 Coop logs folder: $(Test-Writable $gameLogs)" }
}
$documents = [Environment]::GetFolderPath('MyDocuments')
$listing += "Documents: $documents$(if ($documents -match 'OneDrive') { '  (in OneDrive)' })"
# The save folder is only listed, never written to (Controlled Folder Access judges each program on its own, so a
# test write from here would say nothing about the game anyway: the block records below do).
$saveRoot = Join-Path $documents 'My Games\KINGDOM HEARTS HD 1.5+2.5 ReMIX'
$listing += "Save folder: $saveRoot ($(if (Test-Path -LiteralPath $saveRoot) { 'there' } else { 'missing' }))"
foreach ($dir in Get-ChildItem -LiteralPath $saveRoot -Directory -ErrorAction SilentlyContinue) {
    foreach ($account in Get-ChildItem -LiteralPath $dir.FullName -Directory -ErrorAction SilentlyContinue) {
        $listing += "  $($dir.Name)\(an account folder):"
        $listing += (Get-ChildItem -LiteralPath $account.FullName -File -ErrorAction SilentlyContinue | ForEach-Object { "    $($_.Name)  $($_.Length) bytes  $($_.LastWriteTime)" })
    }
}
try {
    $cfa = (Get-MpPreference -ErrorAction Stop).EnableControlledFolderAccess
    $listing += "Controlled Folder Access (Windows Security, ransomware protection): $(switch ($cfa) { 0 { 'off' } 1 { 'ON' } 2 { 'audit only' } default { $cfa } })"
} catch { $listing += 'Controlled Folder Access: unknown' }
try {
    $blocks = @(Get-WinEvent -LogName 'Microsoft-Windows-Windows Defender/Operational' -MaxEvents 400 -ErrorAction Stop |
        Where-Object { ($_.Id -eq 1123 -or $_.Id -eq 1124) -and $_.Message -match 'KINGDOM HEARTS' } | Select-Object -First 5)
    $listing += "Windows Security blocked the game from writing: $(if ($blocks.Count) { "$($blocks.Count) time(s), last $($blocks[0].TimeCreated)" } else { 'no record' })"
} catch { $listing += 'Windows Security blocks: unknown' }
# What Windows noted when the game crashed or hung: the module it happened in, the code and the place in it.
try {
    $crashes = @(Get-WinEvent -FilterHashtable @{ LogName = 'Application'; Id = 1000, 1002; StartTime = (Get-Date).AddDays(-30) } -ErrorAction Stop |
        Where-Object { $_.Properties.Count -and "$($_.Properties[0].Value)" -like 'KINGDOM HEARTS II*' } | Select-Object -First 5)
    $listing += "Crashes Windows noted in the last 30 days (the newest five at most): $($crashes.Count)"
    foreach ($crash in $crashes) {
        $what = if ($crash.Id -eq 1000) { "module $($crash.Properties[3].Value), code $($crash.Properties[6].Value), at $($crash.Properties[7].Value)" } else { 'the game stopped answering' }
        $listing += "  $($crash.TimeCreated): $what"
    }
} catch { $listing += 'Crashes Windows noted in the last 30 days: none' }
if ($game) {
    $listing += "DLL files in the game folder: $((Get-ChildItem -LiteralPath $game -Filter '*.dll' -File -ErrorAction SilentlyContinue | ForEach-Object Name) -join ', ')"
}
$listing | Set-Content -LiteralPath (Join-Path $out 'info.txt') -Encoding UTF8
foreach ($file in Get-ChildItem -LiteralPath $out -File) {
    try { Protect-KH2File $file.FullName } catch {
        Remove-Item -LiteralPath $file.FullName -Force
        Write-Host "$($file.Name) is left out: it could not be cleaned ($($_.Exception.Message))." -ForegroundColor Yellow
    }
}
$zip = if ($env:KH2COOP_LOGS_ZIP) { $env:KH2COOP_LOGS_ZIP } else { Join-Path ([Environment]::GetFolderPath('Desktop')) 'KH2Coop-logs.zip' }
if (Test-Path -LiteralPath $zip) { Remove-Item -LiteralPath $zip -Force }
Compress-Archive -Path (Join-Path $out '*') -DestinationPath $zip -Force
if (-not (Test-Path -LiteralPath $zip)) {
    Write-Host "Could not make the zip on your desktop ($zip). Zip the folder $out by hand and send that." -ForegroundColor Yellow
    exit 1
}
Write-Host "Done: $zip" -ForegroundColor Green
Write-Host 'Add that file to your bug report. It holds the newest logs, your mod settings and file lists (no saves), without your Windows user name, PC name, Steam ID or public address.'
