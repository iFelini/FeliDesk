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

$mbed = Join-Path $dl 'mbedtls-3.6.8.tar.bz2'
Invoke-WebRequest -Uri 'https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-3.6.8/mbedtls-3.6.8-sha256sum.txt' -OutFile "$mbed.sha256" -UseBasicParsing
$mbedHash = ((Get-Content "$mbed.sha256" -Raw) -split '\s+')[0]
Get-Pinned 'https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-3.6.8/mbedtls-3.6.8.tar.bz2' $mbed $mbedHash
if (-not (Test-Path (Join-Path $tp 'mbedtls-3.6.8'))) { tar -xjf $mbed -C $tp }

$opus = Join-Path $dl 'opus-1.5.2.tar.gz'
Get-Pinned 'https://github.com/xiph/opus/releases/download/v1.5.2/opus-1.5.2.tar.gz' $opus '65c1d2f78b9f2fb20082c38cbe47c951ad5839345876e46941612ee87f9a7ce1'
if (-not (Test-Path (Join-Path $tp 'opus-1.5.2'))) { tar -xzf $opus -C $tp }

$json = Join-Path $tp 'json\json.hpp'
if (-not (Test-Path $json)) {
    Invoke-WebRequest -Uri 'https://github.com/nlohmann/json/releases/download/v3.12.0/json.hpp' -OutFile $json -UseBasicParsing
}

foreach ($w in 'Light', 'Regular', 'Medium', 'SemiBold') {
    $f = Join-Path $tp "fonts\Outfit-$w.ttf"
    if (-not (Test-Path $f)) {
        Invoke-WebRequest -Uri "https://github.com/Outfitio/Outfit-Fonts/raw/main/fonts/ttf/Outfit-$w.ttf" -OutFile $f -UseBasicParsing
    }
}
$ofl = Join-Path $tp 'fonts\OFL.txt'
if (-not (Test-Path $ofl)) {
    Invoke-WebRequest -Uri 'https://github.com/Outfitio/Outfit-Fonts/raw/main/OFL.txt' -OutFile $ofl -UseBasicParsing
}
Write-Host 'Dependencies ready.'
