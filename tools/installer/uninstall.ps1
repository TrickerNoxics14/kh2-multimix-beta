# Removes what install.ps1 added and puts back what it replaced. Your saves and game files are never touched.
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
. (Join-Path $here 'find_game.ps1')  # Find-KH2Folders, Test-KH2File, Select-KH2Folder, Forget-KH2Folder
# The game with the mod in it: Steam, Epic, the folder the installer remembered, then a copy of KH2 on its own.
$marker = @(Find-KH2Folders $here -Quick) | Where-Object { Test-KH2File $_ 'kh2coop_install.json' } | ForEach-Object { [System.IO.Path]::Combine($_, 'kh2coop_install.json') } | Select-Object -First 1
if (-not $marker) {
    $marker = @(Find-KH2Folders $here) | Where-Object { Test-KH2File $_ 'kh2coop_install.json' } | ForEach-Object { [System.IO.Path]::Combine($_, 'kh2coop_install.json') } | Select-Object -First 1
}
if (-not $marker) {
    if ($env:KH2COOP_INSTALL_NO_PICKER -eq '1') { Write-Host 'No game with the co-op mod installed was found.'; exit 1 }  # tests: no window to wait on
    Write-Host 'A window opens now to pick the game folder the mod was installed into.' -ForegroundColor Yellow
    $picked = Select-KH2Folder 'Choose the game folder the mod was installed into (the one with kh2coop_install.json)'
    if (-not $picked) { exit 1 }
    $marker = Join-Path $picked 'kh2coop_install.json'
    if (-not (Test-Path -LiteralPath $marker)) { Write-Host 'No kh2coop_install.json there: nothing to remove.'; exit 1 }
}
if (Get-Process -Name 'KINGDOM HEARTS II FINAL MIX' -ErrorAction SilentlyContinue) {
    Write-Host 'The game is running. Close it first, then run Uninstall.cmd again.' -ForegroundColor Yellow
    exit 1
}
$info = Get-Content -LiteralPath $marker -Raw -Encoding UTF8 | ConvertFrom-Json
$game = Split-Path -Parent $marker

# Steam can move the game folder: the paths in the marker follow it.
function Rebase([string]$path) {
    if ($info.game -and $path -and $path.StartsWith([string]$info.game, [System.StringComparison]::OrdinalIgnoreCase)) {
        return $game + $path.Substring(([string]$info.game).Length)
    }
    return $path
}
$modRoot = Rebase ([string]$info.modRoot)
$launcherDir = Rebase ([string]$info.launcherDir)
$dbghelp = Join-Path $game 'DBGHELP.dll'
$ourLoader = Join-Path $here 'files\DBGHELP.dll'

# Each mod file's SHA-256 when the install checked it (not there for installs of early versions): in someone else's mod folder, a file
# that changed since is not the mod's any more (OpenKH Mods Manager's Build can put another mod's file there) and stays.
$hashes = @{}
if ($info.hashes) { foreach ($p in $info.hashes.PSObject.Properties) { $hashes[(Rebase $p.Name)] = [string]$p.Value } }
$modPrefix = $modRoot.TrimEnd('\') + '\'
function Test-Changed([string]$path) {  # true only for a file that can be read and is not what the install checked
    if (-not $hashes.ContainsKey($path)) { return $false }
    try { return (Get-FileHash -LiteralPath $path -Algorithm SHA256 -ErrorAction Stop).Hash -ine $hashes[$path] } catch { return $false }
}
# OpenKH Mods Manager was set up after this install: its settings file points at its own mod folder now, and the loader
# files, which can be byte for byte ours, are Mods Manager's.
$settings = Join-Path $game 'panacea_settings.txt'
$loaderTaken = (Test-Path -LiteralPath $settings) -and -not (Select-String -LiteralPath $settings -Pattern 'mod_path=.*kh2coop_mod' -Quiet)
function Test-LoaderFile([string]$path) {
    return $path -eq $dbghelp -or $path -eq $settings -or $path.StartsWith((Join-Path $game 'dependencies\'), [System.StringComparison]::OrdinalIgnoreCase)
}
$leftOver = @()
$keptChanged = @()
foreach ($item in $info.added) {
    $path = Rebase ([string]$item)
    if (-not (Test-Path -LiteralPath $path)) { continue }
    if ($loaderTaken -and (Test-LoaderFile $path)) { continue }
    # DBGHELP.dll goes only if it is still the file the installer put there (OpenKH may have replaced it since)
    if ($path -eq $dbghelp -and (Test-Path -LiteralPath $ourLoader) -and
        (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash -ne (Get-FileHash -LiteralPath $ourLoader -Algorithm SHA256).Hash) { continue }
    $inMods = $modRoot -and $path.StartsWith($modPrefix, [System.StringComparison]::OrdinalIgnoreCase)
    # Only in someone else's mod folder (OpenKH): the mod's own kh2coop_mod goes as a whole below, so a file kept here would be
    # deleted anyway and the "Kept" line would be wrong.
    if ($inMods -and $info.ownsModRoot -eq $false -and (Test-Path -LiteralPath $path -PathType Leaf) -and (Test-Changed $path)) {
        $keptChanged += $path; continue
    }
    # Only the desktop shortcut may stay behind (Controlled Folder Access guards the Desktop, or it is open): the game is
    # still put back and the player is told to delete it. A file in the game folder or the mod folder (an OpenKH mod
    # folder can be outside the game folder) that stays would still be loaded: the uninstall stops with its list kept,
    # and a second run finishes the job.
    $inGame = $path.StartsWith($game.TrimEnd('\') + '\', [System.StringComparison]::OrdinalIgnoreCase)
    try { Remove-Item -LiteralPath $path -Force } catch {
        if (-not ($inGame -or $inMods)) { $leftOver += "$path ($($_.Exception.Message))"; continue }
        Write-Host "Uninstall stopped: $path could not be removed ($($_.Exception.Message))." -ForegroundColor Red
        Write-Host 'Close the program that has it open (OpenKH Mods Manager, an antivirus scan), then run Uninstall.cmd again: it finishes the job.' -ForegroundColor Yellow
        exit 1
    }
}
if ($info.backups) {
    foreach ($property in $info.backups.PSObject.Properties) {
        $backup = Rebase ([string]$property.Value)
        if ($loaderTaken -and (Test-LoaderFile (Rebase $property.Name))) { continue }
        if (Test-Path -LiteralPath $backup) { Move-Item -LiteralPath $backup -Destination (Rebase $property.Name) -Force }
    }
}
# Only a mod folder this installer made is deleted; an existing OpenKH mod folder keeps everything else in it.
if ($info.ownsModRoot -ne $false -and (Test-Path -LiteralPath $modRoot)) { Remove-Item -LiteralPath $modRoot -Recurse -Force }
elseif (Test-Path -LiteralPath $modRoot) {
    Get-ChildItem -LiteralPath $modRoot -Recurse -Directory | Sort-Object { $_.FullName.Length } -Descending |
        Where-Object { -not (Get-ChildItem -LiteralPath $_.FullName -Force) } | Remove-Item -Force
}
if ($launcherDir -and (Test-Path -LiteralPath $launcherDir)) { Remove-Item -LiteralPath $launcherDir -Recurse -Force }
# The loader's dependencies folder goes too once it is empty (files someone else put there were kept above).
$deps = Join-Path $game 'dependencies'
if ((Test-Path -LiteralPath $deps) -and -not (Get-ChildItem -LiteralPath $deps -Force)) { Remove-Item -LiteralPath $deps -Force }
Remove-Item -LiteralPath $marker -Force
Forget-KH2Folder $game
Write-Host 'Kingdom Hearts 2: Multimix removed. The game is back to how it was.' -ForegroundColor Green
foreach ($left in $leftOver) { Write-Host "Could not remove $($left): delete it yourself." -ForegroundColor Yellow }
foreach ($kept in $keptChanged) { Write-Host "Kept $($kept): it changed since the install (another mod's file now), so it is not the co-op mod's." }
# The mod's own personal settings (written by the game the first time it started with the mod) and the co-op saves are
# the player's: they stay, and a new install picks them up again. The message names them.
Write-Host 'Kept for you in the game folder: your co-op saves (the "KH2 Coop saves" folder), your own settings (kh2coop_player.ini),'
Write-Host 'your co-op gear and characters (kh2coop_*.bin) and logs ("KH2 Coop logs"), if they are there.'
Write-Host 'Delete them yourself if you do not want them any more.'
