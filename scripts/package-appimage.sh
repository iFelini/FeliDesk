#!/bin/sh
# Makes the AppImage of FeliDesk from a Linux build: one file that installs itself and updates from the
# releases. The libraries of the system are used (see scripts/appimage/AppRun for their names on Arch).
#
#   sh scripts/package-appimage.sh BIN_DIR OUT_DIR RUNTIME
#
# RUNTIME is "runtime-x86_64" of github.com/AppImage/type2-runtime, release 20251108; mksquashfs is needed.
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
BIN=${1:?folder of the built programs}
OUT=${2:?output folder}
RUNTIME=${3:?runtime-x86_64}
VERSION=$(sed -n -E 's/^project\([A-Za-z]+ +VERSION +([0-9.]+).*/\1/p' "$ROOT/CMakeLists.txt" | head -n 1)
[ -n "$VERSION" ] || { echo "version not found in CMakeLists.txt"; exit 1; }
echo "2fca8b443c92510f1483a883f60061ad09b46b978b2631c807cd873a47ec260d  $RUNTIME" | sha256sum -c --quiet - ||
  { echo "this is not the expected runtime"; exit 1; }
for f in felidesk FeliDeskServer; do [ -x "$BIN/$f" ] || { echo "$BIN/$f is missing: build first"; exit 1; }; done
command -v mksquashfs >/dev/null 2>&1 || { echo "mksquashfs is missing (squashfs-tools)"; exit 1; }

WORK=$(mktemp -d "${TMPDIR:-/tmp}/felidesk-appimage.XXXXXX")
trap 'rm -rf "$WORK"' EXIT
APPDIR=$WORK/AppDir
mkdir -p "$APPDIR/usr/bin/fonts" "$APPDIR/usr/share/licenses" "$OUT"
cp "$BIN/felidesk" "$BIN/FeliDeskServer" "$APPDIR/usr/bin/"
strip --strip-unneeded "$APPDIR/usr/bin/felidesk" "$APPDIR/usr/bin/FeliDeskServer" 2>/dev/null || true
cp "$ROOT"/third_party/fonts/*.ttf "$ROOT/third_party/fonts/OFL.txt" "$APPDIR/usr/bin/fonts/"
cp "$ROOT/resources/felidesk.png" "$APPDIR/usr/bin/"
cp "$ROOT/resources/felidesk.png" "$APPDIR/felidesk.png"
ln -s felidesk.png "$APPDIR/.DirIcon"
cp -r "$ROOT/licenses/." "$APPDIR/usr/share/licenses/"
cp "$ROOT/LICENSE" "$ROOT/docs/LEGGIMI-LINUX.txt" "$APPDIR/usr/share/licenses/"
sed -e 's/\r$//' -e "s/@VERSION@/$VERSION/" "$ROOT/scripts/appimage/AppRun" > "$APPDIR/AppRun"
chmod 755 "$APPDIR/AppRun"
cat > "$APPDIR/felidesk.desktop" <<EOF
[Desktop Entry]
Type=Application
Name=FeliDesk
Comment=Remote desktop
Exec=felidesk
Icon=felidesk
Terminal=false
Categories=Network;RemoteAccess;
EOF
chmod -R a+rX "$APPDIR"
mksquashfs "$APPDIR" "$WORK/image" -root-owned -noappend -comp zstd -quiet -no-progress >/dev/null
IMAGE=$OUT/FeliDesk-$VERSION-x86_64.AppImage
cat "$RUNTIME" "$WORK/image" > "$IMAGE"
chmod 755 "$IMAGE"
ls -l "$IMAGE"
