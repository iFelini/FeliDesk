# Downloads the pinned third-party sources into .\third_party and verifies their hashes.
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$tp = Join-Path $root 'third_party'
$dl = Join-Path $tp 'downloads'
New-Item -ItemType Directory -Force $dl, (Join-Path $tp 'json'), (Join-Path $tp 'fonts') | Out-Null

function Get-Pinned([string]$url, [string]$out, [string]$sha256) {
    if (-not (Test-Path $out)) { Invoke-WebRequest -Uri $url -OutFile $out -UseBasicParsing }
    $actual = (Get-FileHash -Algorithm SHA256 $out).Hash
    if ($actual -ne $sha256.ToUpperInvariant()) { throw "Hash mismatch for $out : $actual" }
}

$ldc = Join-Path $tp 'libdatachannel'
if (-not (Test-Path $ldc)) {
    git clone --depth 1 --branch v0.24.9 https://github.com/paullouisageneau/libdatachannel.git $ldc
    git -C $ldc submodule update --init --depth 1 deps/libjuice deps/usrsctp deps/plog
}
$head = (git -C $ldc rev-parse HEAD).Trim()
if ($head -ne 'bdd115e4f8f303591cb8d1932efed4375036a112') { throw "Unexpected libdatachannel commit $head" }

# FeliDesk's changes to the libraries (see patches\): applied once, and checked every time
$juice = Join-Path $ldc 'deps\libjuice'
foreach ($patch in Get-ChildItem (Join-Path $root 'patches') -Filter 'libjuice-*.patch') {
    # git says on its error output that a patch is not there yet: that is an answer, not a failure
    $ErrorActionPreference = 'Continue'
    git -C $juice apply --reverse --check $patch.FullName 2>&1 | Out-Null
    $applied = $LASTEXITCODE -eq 0
    $ErrorActionPreference = 'Stop'
    if ($applied) { continue }
    git -C $juice apply $patch.FullName
    if ($LASTEXITCODE -ne 0) { throw "Cannot apply $($patch.Name)" }
}

$mbed = Join-Path $dl 'mbedtls-3.6.8.tar.bz2'
Get-Pinned 'https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-3.6.8/mbedtls-3.6.8.tar.bz2' $mbed 'bc54b818e87f49c0b3281dd85d24adaede0e63b4e822e3fbd49c005a38b9595b'
if (-not (Test-Path (Join-Path $tp 'mbedtls-3.6.8'))) { tar -xjf $mbed -C $tp }

$opus = Join-Path $dl 'opus-1.5.2.tar.gz'
Get-Pinned 'https://github.com/xiph/opus/releases/download/v1.5.2/opus-1.5.2.tar.gz' $opus '65c1d2f78b9f2fb20082c38cbe47c951ad5839345876e46941612ee87f9a7ce1'
if (-not (Test-Path (Join-Path $tp 'opus-1.5.2'))) { tar -xzf $opus -C $tp }

Get-Pinned 'https://github.com/nlohmann/json/releases/download/v3.12.0/json.hpp' (Join-Path $tp 'json\json.hpp') 'aaf127c04cb31c406e5b04a63f1ae89369fccde6d8fa7cdda1ed4f32dfc5de63'

# one fixed revision of the font: its main branch can change at any time
$outfit = 'https://github.com/Outfitio/Outfit-Fonts/raw/902773808eb372f70fb34e8946dd1ffe604efc79'
$fonts = @{
    Light    = '181c6867345960e0fbd807131624d092accb5f87185910f9496ba8b188aa2730'
    Regular  = '3b64ac4f6ab6a8eebddd4b0bc03c811c43602e11e176382ab0ee6be615ab861b'
    Medium   = 'dc8d9212fc57556a55d01e863071f727cd6264b748e28885d853807aeb186142'
    SemiBold = 'bf2e1d2a6ec2a67952e8b36edd2b2bb9f340c0cdd10b0ad5145b4dbbc1339608'
}
foreach ($w in $fonts.Keys) {
    Get-Pinned "$outfit/fonts/ttf/Outfit-$w.ttf" (Join-Path $tp "fonts\Outfit-$w.ttf") $fonts[$w]
}
Get-Pinned "$outfit/OFL.txt" (Join-Path $tp 'fonts\OFL.txt') 'c676351bf8576b9aba743cd5eaa8c0e7ee0d51f805d720447b4df4ddb6a2e416'

Write-Host 'Dependencies ready.'
