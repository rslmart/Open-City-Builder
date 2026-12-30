#!/bin/bash
# Installs the desktop entry and icons the taskbar needs for the Linux game build. On Wayland a taskbar shows a window's icon
# by matching its app id (the game sets io.github.codingncaffeine.OpenCityBuilder) to a desktop entry of that name; without the entry it shows a
# generic icon. Per user, under $XDG_DATA_HOME (default ~/.local/share); rerunning updates the entry in place.
#   scripts/install_desktop_entry.sh   the entry starts the dev launcher, bin/open-city-builder
# With a packaged game installed, its entry already gives the taskbar the icon and stays the menu's "Open City Builder"; the dev
# build then gets an entry of its own, "Open City Builder (dev build)".
set -e
cd "$(dirname "$0")/.."
ROOT="$(pwd)"
SHARE="${XDG_DATA_HOME:-$HOME/.local/share}"
ID=io.github.codingncaffeine.OpenCityBuilder
mkdir -p "$SHARE/applications" "$SHARE/icons/hicolor/256x256/apps"
cp ../art/logo-256.png "$SHARE/icons/hicolor/256x256/apps/$ID.png"
if command -v magick >/dev/null; then
  for size in 16 24 32 48 64 128; do
    mkdir -p "$SHARE/icons/hicolor/${size}x${size}/apps"
    magick ../art/logo-256.png -resize ${size}x${size} "$SHARE/icons/hicolor/${size}x${size}/apps/$ID.png"
  done
fi
EXEC="\"$(realpath "$ROOT/../bin")/open-city-builder\""
ENTRY_ID=$ID NAME="Open City Builder"
IFS=: read -ra DATA_DIRS <<< "${XDG_DATA_DIRS:-/usr/local/share:/usr/share}"
for dir in "${DATA_DIRS[@]}"; do
  if [ -f "$dir/applications/$ID.desktop" ] && ! [ "$dir" -ef "$SHARE" ]; then
    ENTRY_ID=$ID.Dev NAME="Open City Builder (dev build)"
    # an entry this script wrote before the package came would hide the package's
    grep -qsF "Exec=$EXEC" "$SHARE/applications/$ID.desktop" && rm -f "$SHARE/applications/$ID.desktop"
    break
  fi
done
cat > "$SHARE/applications/$ENTRY_ID.desktop" <<ENTRY
[Desktop Entry]
Type=Application
Name=$NAME
Comment=City building on Linux
Exec=$EXEC
Icon=$ID
StartupWMClass=$ID
Terminal=false
Categories=Game;Simulation;
ENTRY
command -v update-desktop-database >/dev/null && update-desktop-database -q "$SHARE/applications" 2>/dev/null || true
command -v gtk-update-icon-cache >/dev/null && gtk-update-icon-cache -q -t "$SHARE/icons/hicolor" 2>/dev/null || true
echo "desktop entry: $SHARE/applications/$ENTRY_ID.desktop"
