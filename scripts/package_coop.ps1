# Builds the co-op test kit: dist\CrimsonTogether-coop-<date>.zip with the ASI loader,
# the mod, the host's and the guest's configs, the relay (cdmp_peer.exe) and the README.
#
#   .\scripts\package_coop.ps1            # uses the RelWithDebInfo build

param(
    [ValidateSet('Debug', 'Release', 'RelWithDebInfo')]
    [string]$Config = 'RelWithDebInfo'
)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$bin = Join-Path $root "build\bin\$Config"
foreach ($f in 'CrimsonTogether.asi', 'cdmp_peer.exe') {
    if (-not (Test-Path (Join-Path $bin $f))) { throw "Build first: $f not found in $bin" }
}

$stamp = Get-Date -Format 'yyyyMMdd'
$staging = Join-Path $root "dist\CrimsonTogether-coop-$stamp"
if (Test-Path $staging) { Remove-Item -Recurse -Force $staging }
New-Item -ItemType Directory -Force $staging | Out-Null

Copy-Item (Join-Path $root 'third_party\ultimate-asi-loader\v9.7.4\dinput8.dll') (Join-Path $staging 'winmm.dll')
Copy-Item (Join-Path $bin 'CrimsonTogether.asi') $staging
Copy-Item (Join-Path $bin 'cdmp_peer.exe') $staging
# Two profiles; CrimsonTogether.ini starts as the guest's (the host renames theirs).
Copy-Item (Join-Path $root 'kit\coop\CrimsonTogether.ini.anfitrion') $staging
Copy-Item (Join-Path $root 'kit\coop\CrimsonTogether.ini.invitado') $staging
Copy-Item (Join-Path $root 'kit\coop\CrimsonTogether.ini.invitado') (Join-Path $staging 'CrimsonTogether.ini')
Copy-Item (Join-Path $root 'README.md') (Join-Path $staging 'README.txt')

Get-ChildItem $staging -File | Where-Object Name -ne 'SHA256.txt' | ForEach-Object {
    '{0}  {1}' -f (Get-FileHash $_.FullName -Algorithm SHA256).Hash.ToLower(), $_.Name
} | Set-Content -Encoding ascii (Join-Path $staging 'SHA256.txt')

$zip = "$staging.zip"
if (Test-Path $zip) { Remove-Item $zip }
Compress-Archive -Path (Join-Path $staging '*') -DestinationPath $zip
Write-Host "Co-op kit: $zip ($([math]::Round((Get-Item $zip).Length / 1KB)) KB)"
