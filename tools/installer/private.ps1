# What a player sends or posts must not tell who they are: takes the Windows user name, the PC name, Steam IDs and public
# addresses out of a text (dot-sourced by install.ps1 and collect_logs.ps1). The rules for folders, IDs and addresses are the
# game log's own (src/dll/log_private.hpp).

function Hide-KH2Private([string]$text) {
    # The files are read byte by byte, so a name with letters outside ASCII is looked for as those bytes too.
    function Get-Spellings([string]$name) {
        $bytes = [System.Text.Encoding]::GetEncoding(28591)
        $all = @($name) + @(foreach ($e in [System.Text.Encoding]::UTF8, [System.Text.Encoding]::Default) { $bytes.GetString($e.GetBytes($name)) })
        return $all | Select-Object -Unique
    }
    $slash = '[\\/]+'  # JSON doubles them
    if ($env:USERPROFILE) {
        foreach ($folder in Get-Spellings $env:USERPROFILE) {
            $text = $text -replace ((($folder -split $slash | ForEach-Object { [regex]::Escape($_) }) -join $slash) + '(?![^\\/\s"'',;:)])'), '~'
        }
    }
    $text = $text -replace "($slash(?:Users|home)$slash)[^\\/`"\r\n]+", '$1~'
    if ($env:USERNAME) {
        foreach ($user in Get-Spellings $env:USERNAME) {
            $u = [regex]::Escape($user)
            foreach ($pc in $env:COMPUTERNAME, $env:USERDOMAIN) { if ($pc) { $text = $text -replace "\b$([regex]::Escape($pc))\\$u(?!\w)", '(this player)' } }
            $text = $text -replace "(?<=[\\/])$u(?=[\\/])", '~'
        }
    }
    # With its capitals only: a PC called SORA must not take Sora out of a log.
    if ($env:COMPUTERNAME) { $text = $text -creplace "(?<!\w)$([regex]::Escape($env:COMPUTERNAME))(?!\w)", '(this PC)' }
    $text = $text -replace '(?<!\d)7656119\d{6}(\d{4})(?!\d)', '*$1'
    # This PC and home networks stay: they tell nobody anything.
    $part = '(?:25[0-5]|2[0-4]\d|1?\d?\d)'
    return $text -replace "(?<![\d.])(?!(?:0|10|127|255|192\.168|169\.254|172\.(?:1[6-9]|2\d|3[01]))\.)(?:$part\.){3}($part)(?!\d|\.\d)", 'x.x.x.$1'
}

# Cleans a copied file in place. In a settings file the lines that name a player, a friend or an address go.
function Protect-KH2File([string]$path) {
    $bytes = [System.Text.Encoding]::GetEncoding(28591)
    $text = $bytes.GetString([System.IO.File]::ReadAllBytes($path))
    if ($path -like '*.ini') { $text = $text -replace '(?im)^[ \t]*(?:KH2COOP_)?(?:NAME|ONLINE_LAST|STEAM_ID|PEER|LOCAL_IP)[ \t]*=.*(?:\n|\z)', '' }
    [System.IO.File]::WriteAllBytes($path, $bytes.GetBytes((Hide-KH2Private $text)))
}
