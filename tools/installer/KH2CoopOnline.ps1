# Kingdom Hearts 2: Multimix: starts KH2 with the co-op mod (the desktop shortcut). The title screen's ONLINE button hosts
# or joins a party.
param([switch]$Play)   # the shortcut passes it
Add-Type -AssemblyName System.Windows.Forms
$game = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
$exe = Join-Path $game 'KINGDOM HEARTS II FINAL MIX.exe'
# The game's environment settings. Every PC must match on the co-op features that are compared when they connect.
$common = @{
    KH2COOP_LISTEN = '27701'
    KH2COOP_PAUSE_SYNC = '1'; KH2COOP_WORLD_SYNC = '1'; KH2COOP_COPY_AGGRO = '1'; KH2COOP_CLONE_TARGET = '1'
    KH2COOP_PUPPET = '1'; KH2COOP_PUPPET_COLLIDE = '1'; KH2COOP_SAVE_GUARD = '0'
    SteamAppId = '2552430'; SteamGameId = '2552430'
}

function Start-Game {
    if (-not (Test-Path -LiteralPath $exe)) { throw "The game was not found at $exe" }
    # no party left from the console this was started in: Host and Join happen in the game
    foreach ($key in 'KH2COOP_ROLE', 'KH2COOP_PEER', 'KH2COOP_PAD', 'KH2COOP_XINPUT_ONLY', 'KH2COOP_COOP_SAVE_DIR') { [Environment]::SetEnvironmentVariable($key, $null, 'Process') }
    foreach ($key in $common.Keys) { [Environment]::SetEnvironmentVariable($key, $common[$key], 'Process') }
    Start-Process -FilePath $exe -WorkingDirectory $game | Out-Null
}

# What stops the co-op mod from loading in this game folder, in plain words; empty when the loader and the mod are there.
# An antivirus can take the loader (DBGHELP.dll) away after the install: the game then starts with no mod and no word.
function Get-ModProblem {
    if (-not (Test-Path -LiteralPath (Join-Path $game 'DBGHELP.dll'))) { return 'The mod loader (DBGHELP.dll) is missing from the game folder' }
    $settings = Join-Path $game 'panacea_settings.txt'
    $modPath = $null
    if (Test-Path -LiteralPath $settings) {
        foreach ($line in Get-Content -LiteralPath $settings -Encoding UTF8) { if ($line -match '^\s*mod_path\s*=\s*(.+?)\s*$') { $modPath = $Matches[1].Trim('"') } }
    }
    if (-not $modPath) { return 'The mod loader''s settings (panacea_settings.txt) are missing from the game folder' }
    if (-not [System.IO.Path]::IsPathRooted($modPath)) { $modPath = Join-Path $game $modPath }
    if (-not (Test-Path -LiteralPath (Join-Path $modPath 'kh2\dll\kh2coop.dll'))) { return "The co-op mod (kh2\dll\kh2coop.dll) is missing from $modPath" }
    return ''
}

$problem = Get-ModProblem
if ($problem) {
    $text = "$problem, so the game would start without co-op. An antivirus may have removed it.`n`nRun Install.cmd again to put the mod back.`n`nStart the game without co-op anyway?"
    if ($env:KH2COOP_LAUNCH_DRY -eq '1') { Write-Output "would ask: $text"; exit 3 }  # tests: no window to wait on
    if ([System.Windows.Forms.MessageBox]::Show($text, 'Kingdom Hearts 2: Multimix', 'YesNo', 'Warning') -ne 'Yes') { exit 1 }
} elseif ($env:KH2COOP_LAUNCH_DRY -eq '1') { Write-Output 'would start the game'; exit 0 }
try { Start-Game } catch { [System.Windows.Forms.MessageBox]::Show("$($_.Exception.Message)", 'Kingdom Hearts 2: Multimix') | Out-Null }
