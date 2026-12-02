#!/bin/sh
# Downloads the pinned third-party sources into ./third_party and verifies their hashes: what
# scripts/fetch-deps.ps1 does on Windows, for Linux. Needs git, curl, tar, bzip2 and sha256sum.
#
#   sh scripts/fetch-deps.sh
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
TP=$ROOT/third_party
DL=$TP/downloads
mkdir -p "$DL" "$TP/json" "$TP/fonts"

# pinned URL FILE SHA256: downloads FILE if it is not there, and refuses it if it is not the expected one
pinned() {
  [ -f "$2" ] || curl -fL --retry 3 -o "$2" "$1"
  actual=$(sha256sum "$2" | cut -d' ' -f1)
  [ "$actual" = "$3" ] || { echo "Hash mismatch for $2: $actual"; exit 1; }
}

LDC=$TP/libdatachannel
if [ ! -d "$LDC" ]; then
  git clone --depth 1 --branch v0.24.9 https://github.com/paullouisageneau/libdatachannel.git "$LDC"
  git -C "$LDC" submodule update --init --depth 1 deps/libjuice deps/usrsctp deps/plog
fi
HEAD=$(git -C "$LDC" rev-parse HEAD)
[ "$HEAD" = "bdd115e4f8f303591cb8d1932efed4375036a112" ] || { echo "Unexpected libdatachannel commit $HEAD"; exit 1; }

# FeliDesk's changes to the libraries (see patches/): applied once, and checked every time
JUICE=$LDC/deps/libjuice
for patch in "$ROOT"/patches/libjuice-*.patch; do
  git -C "$JUICE" apply --reverse --check "$patch" >/dev/null 2>&1 && continue
  git -C "$JUICE" apply "$patch" || { echo "Cannot apply $patch"; exit 1; }
done

pinned https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-3.6.8/mbedtls-3.6.8.tar.bz2 \
  "$DL/mbedtls-3.6.8.tar.bz2" bc54b818e87f49c0b3281dd85d24adaede0e63b4e822e3fbd49c005a38b9595b
[ -d "$TP/mbedtls-3.6.8" ] || tar -xjf "$DL/mbedtls-3.6.8.tar.bz2" -C "$TP"

pinned https://github.com/xiph/opus/releases/download/v1.5.2/opus-1.5.2.tar.gz \
  "$DL/opus-1.5.2.tar.gz" 65c1d2f78b9f2fb20082c38cbe47c951ad5839345876e46941612ee87f9a7ce1
[ -d "$TP/opus-1.5.2" ] || tar -xzf "$DL/opus-1.5.2.tar.gz" -C "$TP"

pinned https://github.com/nlohmann/json/releases/download/v3.12.0/json.hpp \
  "$TP/json/json.hpp" aaf127c04cb31c406e5b04a63f1ae89369fccde6d8fa7cdda1ed4f32dfc5de63

# one fixed revision of the font: its main branch can change at any time
OUTFIT=https://github.com/Outfitio/Outfit-Fonts/raw/902773808eb372f70fb34e8946dd1ffe604efc79
for pair in Light:181c6867345960e0fbd807131624d092accb5f87185910f9496ba8b188aa2730 \
            Regular:3b64ac4f6ab6a8eebddd4b0bc03c811c43602e11e176382ab0ee6be615ab861b \
            Medium:dc8d9212fc57556a55d01e863071f727cd6264b748e28885d853807aeb186142 \
            SemiBold:bf2e1d2a6ec2a67952e8b36edd2b2bb9f340c0cdd10b0ad5145b4dbbc1339608; do
  pinned "$OUTFIT/fonts/ttf/Outfit-${pair%%:*}.ttf" "$TP/fonts/Outfit-${pair%%:*}.ttf" "${pair#*:}"
done
pinned "$OUTFIT/OFL.txt" "$TP/fonts/OFL.txt" c676351bf8576b9aba743cd5eaa8c0e7ee0d51f805d720447b4df4ddb6a2e416

echo "Dependencies ready."
