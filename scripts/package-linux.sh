#!/bin/sh
# Makes the folder and the archive of the Linux version, from a source tree that is already built.
#
#   sh scripts/package-linux.sh [BIN_DIR [OUT_DIR]]      (defaults: build/bin and dist)
#
# The archive holds the programs, the fonts, the texts, the installer for one user (install.sh) and the
# checks (prove/). The sources, with what they need to be built again, are an archive of their own.
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
BIN=${1:-$ROOT/build/bin}
OUT=${2:-$ROOT/dist}
VERSION=$(sed -n -E 's/^project\([A-Za-z]+ +VERSION +([0-9.]+).*/\1/p' "$ROOT/CMakeLists.txt" | head -1)
[ -n "$VERSION" ] || { echo "version not found in CMakeLists.txt"; exit 1; }
NAME=FeliDesk-Linux-x86_64-$VERSION
STAGE=$OUT/$NAME
for f in felidesk FeliDeskServer; do [ -x "$BIN/$f" ] || { echo "$BIN/$f is missing: build first"; exit 1; }; done

rm -rf "$STAGE"
mkdir -p "$STAGE/fonts" "$STAGE/prove"
cp "$BIN/felidesk" "$BIN/FeliDeskServer" "$STAGE/"
cp "$ROOT"/third_party/fonts/*.ttf "$ROOT/third_party/fonts/OFL.txt" "$STAGE/fonts/"
cp "$ROOT/resources/felidesk.png" "$STAGE/"
cp "$ROOT/LICENSE" "$STAGE/"
cp -r "$ROOT/licenses" "$STAGE/licenses"
cp "$ROOT/docs/LEGGIMI-LINUX.txt" "$STAGE/LEGGIMI.txt"
cp "$ROOT/scripts/install-linux.sh" "$STAGE/install.sh"
for s in test-linux try-linux try-gui try-mouse try-keyboard try-wayland; do cp "$ROOT/scripts/$s.sh" "$STAGE/prove/"; done
for f in "$BIN"/felidesk_*check "$BIN"/felidesk_xprobe "$BIN"/felidesk_selftest; do
  [ -x "$f" ] && cp "$f" "$STAGE/prove/"
done
chmod +x "$STAGE/install.sh" "$STAGE/felidesk" "$STAGE/FeliDeskServer"
strip --strip-unneeded "$STAGE/felidesk" "$STAGE/FeliDeskServer" 2>/dev/null || true

# the sources: everything needed to build, without the folders of the builds and of the downloads
tar -C "$ROOT" --exclude='./build' --exclude='./dist' --exclude='.git' --exclude='third_party/downloads' --exclude='third_party/libdatachannel/examples' \
    --exclude='./references' --exclude='./installer' \
    -czf "$OUT/FeliDesk-Linux-sorgenti-$VERSION.tar.gz" CMakeLists.txt LICENSE README.md cmake docs licenses patches protocols resources scripts server src tests \
    third_party tools

( cd "$OUT" && tar -czf "$NAME.tar.gz" "$NAME" )
ls -la "$OUT/$NAME.tar.gz" "$OUT/FeliDesk-Linux-sorgenti-$VERSION.tar.gz"
