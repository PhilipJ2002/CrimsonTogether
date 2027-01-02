# Makes the release: dist\release\CrimsonTogether-v<version>.zip with one folder in it:
#   CrimsonTogether.exe   the launcher; the mod, its loader and its settings are inside and go into the game at Start
#   START HERE.txt        how to begin
#   Licences\             GPL 3, credits, licences of the parts, privacy, and where the source of exactly this build is
#
#   .\scripts\package_release.ps1 -Launcher <the published CrimsonTogether.exe>
param([Parameter(Mandatory)][string]$Launcher)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
if ((Get-Content "$root\CMakeLists.txt" -Raw) -notmatch 'project\(\w+ VERSION ([0-9.]+)') { throw 'No VERSION in CMakeLists.txt' }
$version = $Matches[1]
$commit = & git -C $root rev-parse HEAD
if ($LASTEXITCODE -or (& git -C $root status --porcelain)) { throw 'Commit everything first: the zip names the commit its source is in' }

$out = "$root\dist\release"; $top = "$out\CrimsonTogether"
if (Test-Path $top) { Remove-Item -Recurse -Force $top }
New-Item -ItemType Directory -Force "$top\Licences" | Out-Null
Copy-Item $Launcher "$top\CrimsonTogether.exe"
Copy-Item "$root\START-HERE.txt" "$top\START HERE.txt"
foreach ($f in 'LICENSE', 'CREDITS.md', 'PRIVACY.md', 'kit\public\THIRD-PARTY-NOTICES.txt') { Copy-Item "$root\$f" ("$top\Licences\" + [IO.Path]::GetFileNameWithoutExtension($f) + '.txt') }
@("Crimson Together $version - source code", '',
  'Crimson Together is free software under the GNU GPL version 3 (LICENSE.txt). The complete source code of this',
  'build, with the scripts to build it, is at:', '',
  '  https://github.com/PhilipJ2002/CrimsonTogether', "  commit $commit") | Set-Content -Encoding utf8 "$top\Licences\SOURCE.txt"

# Not Compress-Archive: Windows PowerShell 5.1 writes backslashes into the names, which other unzip programs misread.
Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
$zip = "$out\CrimsonTogether-v$version.zip"
if (Test-Path $zip) { Remove-Item $zip }
$archive = [IO.Compression.ZipFile]::Open($zip, [IO.Compression.ZipArchiveMode]::Create)
try {
    foreach ($f in Get-ChildItem $top -Recurse -File) {
        [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile($archive, $f.FullName, 'CrimsonTogether/' + $f.FullName.Substring($top.Length + 1).Replace('\', '/'), 'Optimal')
    }
} finally { $archive.Dispose() }
"{0}  {1:N1} MB  SHA-256 {2}" -f $zip, ((Get-Item $zip).Length / 1MB), (Get-FileHash $zip).Hash.ToLower()
