#!/bin/bash
# packaging/build-macos-release.sh VERSION: the macOS release, run ON a Mac (Apple Silicon or Intel), in packaging/out/VERSION-macos/:
#   Open City Builder.app, universal (Apple Silicon and Intel), for macOS $OCB_MACOS_MIN (13.0) and newer, ad-hoc signed, and
#   open-city-builder-VERSION-macos-universal.dmg. In Contents/MacOS: the game (sc4_game, both architectures in one file, its
#   libraries linked in statically), the launcher once per architecture (open-city-builder-arm64 / -x86_64) and the app's
#   executable, open-city-builder, which starts the one for the architecture it runs as (packaging/macos/launcher-start.c).
# Needs: Xcode command line tools (xcode-select --install), Homebrew, and
#   brew install cmake ninja meson nasm pkg-config expat
# (the .NET SDK for the launcher is Microsoft's, installed by this script into packaging/out/dotnet)
# The game's libraries come from packaging/build-macos-deps.sh (run from here, once: they are kept in packaging/out/macos-deps).
# Notarization needs a paid Apple developer account and is not done here: the first start of an unnotarized app is Control-click
# > Open.
# Verified 2026-12-13 on an M4 (macOS 26.2): the Apple Silicon game boots the intro, region and city. The Intel game is built and
# linked the same way; on Apple Silicon it runs under Rosetta 2 (softwareupdate --install-rosetta; then the app's Get Info > Open
# using Rosetta, or `arch -x86_64` on the binaries). .NET 10 (the launcher) is supported by Microsoft on macOS 14 and newer; its
# binaries are built for macOS 12.
set -euo pipefail
V=${1:?usage: packaging/build-macos-release.sh VERSION}
[ "$(uname -s)" = Darwin ] || { echo "run this on a Mac"; exit 1; }
R="$(cd "$(dirname "$0")/.." && pwd)"; OUT="$R/packaging/out/$V-macos"
MIN=${OCB_MACOS_MIN:-13.0}; export OCB_MACOS_MIN=$MIN
APP="$OUT/Open City Builder.app"; C="$APP/Contents"
for tool in xxd lipo curl; do command -v $tool >/dev/null || { echo "missing: $tool (see the header)"; exit 1; }; done
rm -rf "$OUT"; mkdir -p "$C/MacOS" "$C/Resources"

echo "== libraries"
bash "$R/packaging/build-macos-deps.sh"

echo "== game"
for A in arm64 x86_64; do
  ( cd "$R/native" && OCB_ARCH=$A OCB_VERSION="$V" WERROR=1 bash scripts/build_linux_game.sh macos )
done
lipo -create "$R/native/build/sc4_game_macos_arm64" "$R/native/build/sc4_game_macos_x86_64" -output "$C/MacOS/sc4_game"
# from native/: the program names the linker's objects (build/macos_obj_ARCH/lto) by the path it was linked with
( cd "$R/native" && dsymutil "$C/MacOS/sc4_game" -o "$OUT/sc4_game-$V.dSYM" )
strip -S "$C/MacOS/sc4_game"

echo "== launcher"
# Microsoft's .NET SDK, installed into packaging/out/dotnet: a source-built one (Homebrew's dotnet formula) links its own Homebrew
# libraries into the launcher (brotli), which a Mac without Homebrew does not have
DOTNET="$R/packaging/out/dotnet/dotnet"
if [ ! -x "$DOTNET" ]; then
  curl -fsSL https://dot.net/v1/dotnet-install.sh -o "$R/packaging/out/dotnet-install.sh"
  bash "$R/packaging/out/dotnet-install.sh" --channel 10.0 --install-dir "$R/packaging/out/dotnet" --no-path > /dev/null
fi
export DOTNET_ROOT="$R/packaging/out/dotnet" DOTNET_CLI_TELEMETRY_OPTOUT=1 DOTNET_NOLOGO=1
for RID in osx-arm64 osx-x64; do
  A=$([ $RID = osx-arm64 ] && echo arm64 || echo x86_64)
  ( cd "$R/launcher" && "$DOTNET" publish -c Release -r $RID --self-contained -v q -p:PublishSingleFile=true -p:VersionPrefix="$V" \
      -p:DebugType=none -o "$OUT/launcher-$A" )
  cp "$OUT/launcher-$A/open-city-builder" "$C/MacOS/open-city-builder-$A"
done
# the launcher's native libraries (Avalonia, Skia, HarfBuzz) come universal: one copy serves both launchers
for f in "$OUT/launcher-arm64/"*.dylib; do
  lipo "$f" -verify_arch arm64 x86_64 || { echo "not universal: $f"; exit 1; }
  cp "$f" "$C/MacOS/"
done
rm -rf "$OUT"/launcher-*
clang -arch arm64 -arch x86_64 -mmacosx-version-min=$MIN -O2 -Wall -Wextra -Werror "$R/packaging/macos/launcher-start.c" -o "$C/MacOS/open-city-builder"

# nothing in the bundle may load a library from outside macOS itself, or need a newer macOS than $MIN
for f in "$C/MacOS/"*; do
  for A in arm64 x86_64; do
    ID=$(otool -arch $A -D "$f" | tail -n +2)   # a library's own name (Avalonia's names its build machine) is not a dependency
    LEFT=$(otool -arch $A -L "$f" | tail -n +2 | sed -E 's/^[[:space:]]+//; s/ \(compatibility version.*//' | grep -vxF "${ID:-/}" \
      | grep -vE "^(/System/Library/|/usr/lib/|@rpath/|@loader_path/|@executable_path/)" || true)
    [ -z "$LEFT" ] || { echo "$f ($A) loads libraries from outside macOS:"; echo "$LEFT"; exit 1; }
    NEED=$(otool -arch $A -l "$f" | awk '/minos/{print $2; exit}')
    [ -z "$NEED" ] || [ "$(printf '%s\n%s\n' "$NEED" "$MIN" | sort -V | tail -1)" = "$MIN" ] || { echo "$f ($A) needs macOS $NEED"; exit 1; }
  done
done

echo "== icon and Info.plist"
I="$OUT/icon.iconset"; mkdir -p "$I"
for s in 16 32 64 128 256; do sips -z $s $s "$R/art/logo-256.png" --out "$I/icon_${s}x${s}.png" > /dev/null; done
for s in 16 32 64 128; do cp "$I/icon_$((s * 2))x$((s * 2)).png" "$I/icon_${s}x${s}@2x.png"; done
iconutil -c icns "$I" -o "$C/Resources/OpenCityBuilder.icns"; rm -rf "$I"
cat > "$C/Info.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
  <key>CFBundleName</key><string>Open City Builder</string>
  <key>CFBundleDisplayName</key><string>Open City Builder</string>
  <key>CFBundleIdentifier</key><string>io.github.codingncaffeine.OpenCityBuilder</string>
  <key>CFBundleExecutable</key><string>open-city-builder</string>
  <key>CFBundleIconFile</key><string>OpenCityBuilder</string>
  <key>CFBundlePackageType</key><string>APPL</string>
  <key>CFBundleShortVersionString</key><string>$V</string>
  <key>CFBundleVersion</key><string>$V</string>
  <key>LSMinimumSystemVersion</key><string>$MIN</string>
  <key>NSHighResolutionCapable</key><true/>
  <key>LSApplicationCategoryType</key><string>public.app-category.simulation-games</string>
</dict></plist>
PLIST
cp "$R/LICENSE" "$C/Resources/LICENSE.txt"

echo "== sign and disk image"
codesign --force --deep -s - "$APP"
codesign --verify --deep --strict "$APP"
# hdiutil fails now and then on CI runners ("Resource busy") with nothing wrong in the app: retried, its errors shown
for try in 1 2 3 4 5; do
  hdiutil create -volname "Open City Builder" -srcfolder "$APP" -ov -format UDZO "$OUT/open-city-builder-$V-macos-universal.dmg" && break
  [ "$try" = 5 ] && { echo "hdiutil create failed 5 times"; exit 1; }
  echo "hdiutil create failed (try $try of 5), retrying in 10 s"; sleep 10
done
( cd "$OUT" && shasum -a 256 *.dmg > SHA256SUMS )
ls -la "$OUT"
