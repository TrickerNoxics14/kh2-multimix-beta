# -Beta: the open beta's DLL: sessions capped at 3 players (KH2COOP_BETA), built into build\local-beta (build\local
#   stays the normal DLL). The build id is a hash of src/dll only: a beta and a full DLL of the same source share it
#   and accept each other's packets; the edition is a claim on the wire (join flags, capability datagram), not part of the id.
# -PrintBuildId: only prints the build id this switch set would get, and stops.
param([switch]$Beta, [switch]$PrintBuildId)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$build = Join-Path $root $(if ($Beta) { 'build\local-beta' } else { 'build\local' })
$srcDir = Join-Path $root 'src\dll'
# One build id for the full and the beta DLL of the same source (avatar_link.cpp): a hash of src/dll.
$sha = [System.Security.Cryptography.SHA256]::Create()
$all = Get-ChildItem (Join-Path $root 'src\dll') -File | Sort-Object Name | ForEach-Object { [System.IO.File]::ReadAllBytes($_.FullName) }
$joined = New-Object System.Collections.Generic.List[byte]
foreach ($b in $all) { $joined.AddRange([byte[]]$b) }
$buildId = '0x' + (($sha.ComputeHash($joined.ToArray()) | Select-Object -First 4 | ForEach-Object { $_.ToString('x2') }) -join '') + 'u'
if ($PrintBuildId) { Write-Output "build id: $buildId"; return }
$defines = "/DKH2COOP_BUILD_ID=$buildId" + $(if ($Beta) { ' /DKH2COOP_BETA=1' } else { '' })
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (!$vs) { throw 'Microsoft C++ x64 build tools are required.' }
$vcvars = Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat'
New-Item -ItemType Directory -Force $build | Out-Null
Remove-Item (Join-Path $build 'c.rsp') -ErrorAction SilentlyContinue
$sources = @(Get-ChildItem "$srcDir\*.cpp")   # includes hook_engine.cpp
$cpp = $sources | ForEach-Object { '"' + $_.FullName + '"' }
Set-Content "$build\cpp.rsp" -Encoding ascii -Value (@('/nologo /MP6 /c /std:c++20 /O2 /MT /EHsc /W4 /permissive- /DWIN32_LEAN_AND_MEAN /DNOMINMAX /DUNICODE /D_UNICODE ' + $defines) + $cpp)
# Only the objects of the current sources are linked: an object left from a source file that has since been taken out
# would otherwise be linked in (unresolved symbols, or removed code in the DLL).
$objects = $sources | ForEach-Object { $_.BaseName + '.obj' }
Get-ChildItem "$build\*.obj" | Where-Object { $objects -notcontains $_.Name } | ForEach-Object {
    Write-Host "build: removing $($_.Name) (its source is gone)"
    Remove-Item $_.FullName
}
Set-Content "$build\link.rsp" -Encoding ascii -Value $objects
$batch = @"
@echo off
call "$vcvars" >nul
if errorlevel 1 exit /b 1
cd /d "$build"
cl @cpp.rsp
if errorlevel 1 exit /b 1
link /nologo /DLL /MAP:kh2coop.map /OUT:kh2coop.dll @link.rsp xinput.lib ws2_32.lib gdi32.lib user32.lib
exit /b %errorlevel%
"@
Set-Content "$build\compile.cmd" -Value $batch -Encoding ascii
& $env:ComSpec /d /c "`"$build\compile.cmd`""
if ($LASTEXITCODE -ne 0) { throw "C++ build failed: $LASTEXITCODE" }
Get-FileHash "$build\kh2coop.dll" -Algorithm SHA256
