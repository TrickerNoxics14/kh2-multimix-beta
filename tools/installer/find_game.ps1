# Finds KINGDOM HEARTS II FINAL MIX for Install.cmd, Uninstall.cmd and SendLogs.cmd (dot-sourced by each).
# Where it looks, in this order: KH2COOP_INSTALL_GAME (tests, unusual setups); the collection in every Steam library and
# in the Epic Games Store; the folder the mod was last installed into (remembered in %LOCALAPPDATA%\KH2Coop); and a copy
# of KH2 on its own (the exe and KH2's data without the rest of the collection, kept alone to save space)
# next to the installer, on the desktop, in Documents, Downloads or Games, or up to two folders deep on any
# fixed drive. A folder counts only with the exe AND KH2's data (Image\dt\kh2_first.hed), so a stray exe is not picked.

$KH2ExeName = 'KINGDOM HEARTS II FINAL MIX.exe'
# Automated tests point these at a scratch folder, so they never see the player's real folders:
#   KH2COOP_INSTALL_REMEMBER       the remembered-folder file
#   KH2COOP_INSTALL_SEARCH_ROOTS   the only folders searched for a lone KH2 (';' between them), nothing else
$KH2RememberFile = if ($env:KH2COOP_INSTALL_REMEMBER) { $env:KH2COOP_INSTALL_REMEMBER } else { Join-Path $env:LOCALAPPDATA 'KH2Coop\game_folder.txt' }

# Is there a file $leaf in $folder? Never Join-Path for a folder from outside (Steam's or Epic's lists, the remembered
# folder, a dropped one): on Windows PowerShell 5.1 Join-Path fails on a drive that is not there (an unplugged disk, the
# drive of another Epic game), and Install / Uninstall stop on every error.
function Test-KH2File([string]$folder, [string]$leaf) {
    if (-not $folder) { return $false }
    try { return [System.IO.File]::Exists([System.IO.Path]::Combine($folder, $leaf)) } catch { return $false }
}

# The folder Save-KH2Folder wrote ('' when there is none). Every file is read with -Encoding UTF8 here: Windows PowerShell
# 5.1 takes a file without a mark at its start for the PC's own code page, and a folder with an accent comes out wrong.
function Get-KH2Remembered {
    try { return (Get-Content -LiteralPath $KH2RememberFile -Raw -Encoding UTF8 -ErrorAction Stop).Trim() } catch { return '' }
}

# A folder written one way for comparing ('' when it is not a valid path): full, without a \ at the end.
function Get-KH2FullPath([string]$folder) {
    if (-not $folder) { return '' }
    try { return [System.IO.Path]::GetFullPath($folder).TrimEnd('\') } catch { return '' }
}

function Test-KH2Folder([string]$folder) {
    return (Test-KH2File $folder $KH2ExeName) -and (Test-KH2File $folder 'Image\dt\kh2_first.hed')
}

# The collection in Steam's libraries and the Epic Games Store.
function Get-KH2StoreFolders {
    $found = @()
    $roots = @()
    foreach ($key in 'HKCU:\Software\Valve\Steam', 'HKLM:\SOFTWARE\WOW6432Node\Valve\Steam') {
        $path = (Get-ItemProperty -Path $key -ErrorAction SilentlyContinue).SteamPath
        if (-not $path) { $path = (Get-ItemProperty -Path $key -ErrorAction SilentlyContinue).InstallPath }
        if ($path) { $roots += ($path -replace '/', '\') }
    }
    $libraries = @()
    foreach ($root in $roots | Select-Object -Unique) {
        $libraries += $root
        if (Test-KH2File $root 'steamapps\libraryfolders.vdf') {
            $vdf = [System.IO.Path]::Combine($root, 'steamapps\libraryfolders.vdf')
            foreach ($line in Get-Content -LiteralPath $vdf -Encoding UTF8) {
                # Skip a library on a drive that is gone (an unplugged disk): Join-Path throws on it.
                if ($line -match '"path"\s+"([^"]+)"' -and (Test-Path -LiteralPath ($Matches[1] -replace '\\\\', '\'))) { $libraries += ($Matches[1] -replace '\\\\', '\') }
            }
        }
    }
    foreach ($library in $libraries | Select-Object -Unique) {
        $candidate = try { [System.IO.Path]::Combine($library, 'steamapps\common\KINGDOM HEARTS -HD 1.5+2.5 ReMIX-') } catch { '' }
        if (Test-KH2File $candidate $KH2ExeName) { $found += $candidate }
    }
    $manifests = if ($env:KH2COOP_EPIC_MANIFESTS) { $env:KH2COOP_EPIC_MANIFESTS } else { Join-Path $env:ProgramData 'Epic\EpicGamesLauncher\Data\Manifests' }
    if (Test-Path -LiteralPath $manifests) {
        foreach ($item in Get-ChildItem -LiteralPath $manifests -Filter '*.item' -ErrorAction SilentlyContinue) {
            try { $m = Get-Content -LiteralPath $item.FullName -Raw -Encoding UTF8 | ConvertFrom-Json } catch { continue }
            # Every Epic game has a manifest, also one on a drive that is not plugged in now.
            if (Test-KH2File ([string]$m.InstallLocation) $KH2ExeName) { $found += [string]$m.InstallLocation }
        }
    }
    return $found
}

# The folders with the exe under $root, at most $depth folders below it (quietly skips what can't be read).
function Search-KH2Exe([string]$root, [int]$depth) {
    if (-not $root -or -not (Test-Path -LiteralPath $root)) { return @() }
    try {
        return @(Get-ChildItem -LiteralPath $root -Filter $KH2ExeName -File -Recurse -Depth $depth -ErrorAction SilentlyContinue |
                 ForEach-Object { $_.DirectoryName })
    } catch { return @() }
}

# A copy of KH2 on its own, or the folder the mod was last installed into. $near: the installer's own folder.
function Get-KH2LooseFolders([string]$near, [int]$budgetSeconds = 25) {
    $found = @(Get-KH2Remembered)
    if ($env:KH2COOP_INSTALL_SEARCH_ROOTS) {
        foreach ($root in $env:KH2COOP_INSTALL_SEARCH_ROOTS -split ';') { $found += Search-KH2Exe $root 3 }
        return $found
    }
    # The installer unzipped inside or next to the game's folder.
    $dir = $near
    for ($i = 0; $i -lt 4 -and $dir; $i++) {
        $found += $dir
        $found += Search-KH2Exe $dir 1
        $dir = Split-Path -Parent $dir
    }
    $started = Get-Date
    $home1 = [Environment]::GetFolderPath('UserProfile')
    $places = @([Environment]::GetFolderPath('Desktop'), [Environment]::GetFolderPath('CommonDesktopDirectory'),
                [Environment]::GetFolderPath('MyDocuments'), (Join-Path $home1 'Downloads'), (Join-Path $home1 'Games'),
                (Join-Path $home1 'OneDrive\Desktop'))
    foreach ($place in $places | Where-Object { $_ } | Select-Object -Unique) {
        if (((Get-Date) - $started).TotalSeconds -gt $budgetSeconds) { break }
        $found += Search-KH2Exe $place 3
    }
    # Every fixed drive, up to two folders below its top folders (D:\Games\KH2\, D:\KH2\), leaving out Windows' own.
    $skip = @('Windows', 'Program Files', 'Program Files (x86)', 'ProgramData', '$Recycle.Bin', 'System Volume Information',
              'Recovery', 'PerfLogs', 'Users', 'Config.Msi', 'MSOCache', 'Intel', 'AMD', 'NVIDIA')
    foreach ($drive in [System.IO.DriveInfo]::GetDrives() | Where-Object { $_.DriveType -eq 'Fixed' -and $_.IsReady }) {
        foreach ($top in Get-ChildItem -LiteralPath $drive.RootDirectory.FullName -Directory -ErrorAction SilentlyContinue) {
            if (((Get-Date) - $started).TotalSeconds -gt $budgetSeconds) { break }
            if ($skip -contains $top.Name) { continue }
            $found += Search-KH2Exe $top.FullName 2
        }
    }
    return $found
}

# Every game folder found, best first: the override, the stores, then the loose copies (only real KH2 folders).
# -Quick: the stores and the remembered folder only, no disk search (Uninstall / SendLogs try this first).
function Find-KH2Folders([string]$near, [switch]$Quick) {
    # The override needs only the exe (tests use fake games); every other folder needs KH2's data too.
    if (Test-KH2File $env:KH2COOP_INSTALL_GAME $KH2ExeName) {
        return @([string]$env:KH2COOP_INSTALL_GAME)
    }
    # The stores' folders need only the exe (the layout of an Epic copy is not known for certain); a loose copy
    # needs KH2's data too.
    $stores = @(if ($env:KH2COOP_INSTALL_SKIP_STORES -ne '1') { Get-KH2StoreFolders })  # tests: look for a lone KH2 only
    # The folder the installer remembered was checked when the mod went in: trusted like a store's (a dropped folder may
    # hold only the exe, and Uninstall / SendLogs must still find it), as long as its exe is still there (it may have been
    # moved, deleted or be on a drive that is not plugged in: then it would hide the real copy).
    $remembered = Get-KH2Remembered
    if (Test-KH2File $remembered $KH2ExeName) { $stores += $remembered }
    $trusted = @{}
    foreach ($folder in $stores) { $full = Get-KH2FullPath $folder; if ($full) { $trusted[$full.ToLower()] = $true } }
    $all = @($stores)
    if (-not $Quick) { $all += Get-KH2LooseFolders $near }
    $seen = @{}
    $out = @()
    foreach ($folder in $all) {
        $full = Get-KH2FullPath $folder
        if (-not $full -or $seen.ContainsKey($full.ToLower())) { continue }
        $seen[$full.ToLower()] = $true
        if ($trusted.ContainsKey($full.ToLower()) -or (Test-KH2Folder $full)) { $out += $full }
    }
    return $out
}

# Remembers the folder the mod was installed into, so Uninstall.cmd, SendLogs.cmd and the next update find it at once.
function Save-KH2Folder([string]$folder) {
    try {
        New-Item -ItemType Directory -Force -Path (Split-Path -Parent $KH2RememberFile) | Out-Null
        [System.IO.File]::WriteAllText($KH2RememberFile, $folder)
    } catch { }
}

# The folder picker, in front of every window (a plain one could open behind the console and look like nothing).
function Select-KH2Folder([string]$description) {
    Add-Type -AssemblyName System.Windows.Forms
    Add-Type -AssemblyName System.Drawing
    $owner = New-Object System.Windows.Forms.Form
    $owner.TopMost = $true
    $owner.ShowInTaskbar = $false
    $owner.StartPosition = 'CenterScreen'
    $owner.Size = New-Object System.Drawing.Size(1, 1)
    $owner.Opacity = 0
    $owner.Show()
    $owner.Activate()
    $dialog = New-Object System.Windows.Forms.FolderBrowserDialog
    $dialog.Description = $description
    try {
        if ($dialog.ShowDialog($owner) -ne 'OK') { return $null }
        return $dialog.SelectedPath
    } finally { $owner.Close() }
}

# Forgets the remembered folder when it is this one or no longer holds the mod (Uninstall.cmd, once the mod is out of
# it). The marker decides, not the path's spelling: TEMP and other folders can be written in their short (8.3) form.
function Forget-KH2Folder([string]$folder) {
    try {
        if (-not (Test-Path -LiteralPath $KH2RememberFile)) { return }
        $remembered = Get-KH2Remembered
        if ((Get-KH2FullPath $remembered) -ieq (Get-KH2FullPath $folder) -or -not (Test-KH2File $remembered 'kh2coop_install.json')) {
            Remove-Item -LiteralPath $KH2RememberFile -Force
        }
    } catch { }
}
