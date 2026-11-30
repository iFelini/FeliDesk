# Builds, signs and publishes the current version as a release of the private repository.
#   .\scripts\publish.ps1              build, sign, push the code and the version tag
#   .\scripts\publish.ps1 -NoPush      only build and sign
# With the GitHub CLI installed and signed in ("gh auth login") the release is created too;
# otherwise the page where to attach the two files is shown.
param([switch]$NoPush)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$repository = 'maxim-cognigni/FeliDesk'
$key = Join-Path $env:APPDATA 'FeliDesk-Publisher\update-key.bin'
$public = Join-Path $root 'resources\update-key.pub'
$clientId = Join-Path $root 'resources\update-client-id.txt'

if (-not (Test-Path $clientId)) { throw "Manca $clientId (il Client ID dell'app GitHub)." }
if (-not (Test-Path $key) -or -not (Test-Path $public)) {
    throw 'Manca la chiave di firma. Creala una sola volta con felidesk_sign key (vedi docs\AGGIORNAMENTI.md).'
}
& (Join-Path $PSScriptRoot 'package.ps1')
$sign = Join-Path $root 'build\Release\bin\felidesk_sign.exe'
$current = (& $sign key $key).Trim()
if ($current -ne (Get-Content $public -Raw).Trim()) { throw 'La chiave di firma non corrisponde a resources\update-key.pub.' }

$version = (Select-String -Path (Join-Path $root 'CMakeLists.txt') -Pattern 'project\(FeliDesk VERSION ([\d.]+)').Matches.Groups[1].Value
$setup = Join-Path $root "dist\FeliDesk-Setup-$version.exe"
& $sign sign $key $setup $version
if ($LASTEXITCODE) { throw 'Firma non riuscita.' }
$signature = "$setup.sig"
if ($NoPush) { return }

Set-Location $root
if (git status --porcelain) { throw 'Ci sono modifiche non salvate in Git: fai prima un commit.' }
$gh = (Get-Command gh -ErrorAction SilentlyContinue).Source
if (-not $gh) {
    $local = Join-Path $env:LOCALAPPDATA 'Programs\GitHubCLI\bin\gh.exe'
    if (Test-Path $local) { $gh = $local }
}
# With the GitHub CLI, its sign-in is used for these pushes only: nothing is added to the Git settings.
$auth = @()
if ($gh) {
    $helper = "credential.helper=!'" + $gh.Replace('\', '/') + "' auth git-credential"
    $auth = @('-c', 'credential.helper=', '-c', $helper)
}

$ErrorActionPreference = 'Continue'  # git reports progress on stderr
git @auth push origin HEAD
if ($LASTEXITCODE) { throw 'Invio del codice non riuscito.' }
$tag = "v$version"
if (-not (git tag --list $tag)) { git tag -a $tag -m "FeliDesk $version" }
git @auth push origin $tag
if ($LASTEXITCODE) { throw 'Invio del tag non riuscito.' }
$ErrorActionPreference = 'Stop'

if ($gh) {
    & $gh release create $tag $setup $signature --repo $repository --title "FeliDesk $version" --notes "FeliDesk $version"
    if ($LASTEXITCODE) { throw 'Creazione della release non riuscita.' }
    "Pubblicata: https://github.com/$repository/releases/tag/$tag"
} else {
    "Allega questi due file alla release e premi Publish release:"
    "  $setup"
    "  $signature"
    "https://github.com/$repository/releases/new?tag=$tag&title=FeliDesk%20$version"
}
