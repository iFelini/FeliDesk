#!/bin/sh
# Installs FeliDesk for the person who runs it (no root needed), or removes it.
#
#   sh install.sh              copies the program to ~/.local/opt/felidesk, adds it to the menu of applications
#                              and puts "felidesk" in ~/.local/bin
#   sh install.sh --remove     takes all of that away (the settings in ~/.config/FeliDesk stay: remove them by hand)
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
DEST=${FELIDESK_PREFIX:-$HOME/.local/opt/felidesk}
BINDIR=$HOME/.local/bin
APPS=${XDG_DATA_HOME:-$HOME/.local/share}/applications
ICONS=${XDG_DATA_HOME:-$HOME/.local/share}/icons/hicolor/256x256/apps
AUTOSTART=${XDG_CONFIG_HOME:-$HOME/.config}/autostart/felidesk.desktop

if [ "${1:-}" = "--remove" ]; then
  rm -rf "$DEST"
  rm -f "$BINDIR/felidesk" "$APPS/felidesk.desktop" "$ICONS/felidesk.png" "$AUTOSTART"
  echo "FeliDesk removed. The settings are still in ~/.config/FeliDesk (rm -rf it to remove them too)."
  exit 0
fi

[ -x "$HERE/felidesk" ] || { echo "run this from the folder that holds the felidesk program"; exit 1; }
rm -rf "$DEST"
mkdir -p "$DEST" "$BINDIR" "$APPS" "$ICONS"
cp "$HERE/felidesk" "$HERE/FeliDeskServer" "$HERE/LICENSE" "$HERE/LEGGIMI.txt" "$HERE/felidesk.png" "$DEST/"
cp -r "$HERE/fonts" "$HERE/licenses" "$DEST/"
ln -sf "$DEST/felidesk" "$BINDIR/felidesk"
cp "$HERE/felidesk.png" "$ICONS/felidesk.png"
cat > "$APPS/felidesk.desktop" <<EOF
[Desktop Entry]
Type=Application
Name=FeliDesk
Comment=Remote desktop
Exec=$DEST/felidesk
Icon=felidesk
Terminal=false
Categories=Network;RemoteAccess;
EOF
echo "FeliDesk installed in $DEST"
echo "Start it from the menu of applications, or with: felidesk"
case ":$PATH:" in *":$BINDIR:"*) ;; *) echo "(add $BINDIR to PATH to start it by name from a terminal)" ;; esac
