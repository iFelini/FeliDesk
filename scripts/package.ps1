# Builds the release and assembles the deliverables in .\dist
#   FeliDesk.exe, FeliDeskServer.exe, FeliDesk-Setup-<v>.exe,
#   FeliDesk-<v>-portable.zip, SHA256SUMS.txt
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
& (Join-Path $PSScriptRoot 'build.ps1') -Config Release

$version = (Select-String -Path (Join-Path $root 'CMakeLists.txt') -Pattern 'project\(FeliDesk VERSION ([\d.]+)').Matches.Groups[1].Value
$bin = Join-Path $root 'build\Release\bin'
$dist = Join-Path $root 'dist'
New-Item -ItemType Directory -Force $dist | Out-Null

$portable = Join-Path $dist "FeliDesk-$version-portable"
if (Test-Path $portable) { Remove-Item -Recurse -Force $portable }
New-Item -ItemType Directory -Force (Join-Path $portable 'docs'), (Join-Path $portable 'licenses') | Out-Null
Copy-Item (Join-Path $bin 'FeliDesk.exe'), (Join-Path $bin 'FeliDeskServer.exe') $portable
Copy-Item (Join-Path $root 'docs\*.md') (Join-Path $portable 'docs')
Copy-Item (Join-Path $root 'licenses\*') (Join-Path $portable 'licenses')
Set-Content -Path (Join-Path $portable 'portable.flag') -Encoding ascii -Value 'FeliDesk portable edition: settings and identity are stored in the data folder next to the program.'
Set-Content -Path (Join-Path $portable 'LEGGIMI.txt') -Encoding utf8 -Value @"
FeliDesk $version - versione portable

1. Estrai l'intera cartella dove preferisci (non eseguire FeliDesk.exe dall'interno dello zip).
2. Avvia FeliDesk.exe.
3. La guida completa e' in docs\GUIDA.md.

Identita' e impostazioni vengono salvate nella cartella 'data' accanto al programma.
L'identita' e' protetta dall'account Windows in uso: su un altro PC ne verra' creata una nuova.
"@

$zip = Join-Path $dist "FeliDesk-$version-portable.zip"
if (Test-Path $zip) { Remove-Item -Force $zip }
Compress-Archive -Path $portable -DestinationPath $zip -CompressionLevel Optimal

Copy-Item (Join-Path $bin 'FeliDesk.exe'), (Join-Path $bin 'FeliDeskServer.exe') $dist -Force
Copy-Item (Join-Path $bin 'FeliDeskSetup.exe') (Join-Path $dist "FeliDesk-Setup-$version.exe") -Force

$files = Get-ChildItem $dist -File | Where-Object { $_.Name -ne 'SHA256SUMS.txt' }
$files | ForEach-Object { "{0}  {1}" -f (Get-FileHash -Algorithm SHA256 $_.FullName).Hash.ToLower(), $_.Name } |
    Set-Content -Path (Join-Path $dist 'SHA256SUMS.txt') -Encoding ascii
$files | Select-Object Name, @{ n = 'MiB'; e = { [math]::Round($_.Length / 1MB, 2) } }
