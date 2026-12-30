#!/bin/bash
# packaging/build-release.sh VERSION: the Linux release artifacts in packaging/out/VERSION/:
#   open-city-builder-VERSION-linux-x64.tar.gz, open-city-builder_VERSION_amd64.deb, Open_City_Builder-VERSION-x86_64.AppImage
#   (the Steam Deck artifact: one file, nothing needed from a read-only root), sc4_game_linux-VERSION.debug (symbols)
# The game is built in the build image (packaging/build.Containerfile: Ubuntu 22.04, static SDL3 / FFmpeg / libc++), the
# launcher in the .NET 10 SDK image (mcr.microsoft.com/dotnet/sdk:10.0) as a self-contained single file. CPUS (default 24-31) pins both builds.
# Job counts are fixed (8): rootless podman here cannot pin a container to cores. Needs podman. Restores packages and fetches the image's sources from the network; the builds themselves run offline.
set -euo pipefail
V=${1:?usage: packaging/build-release.sh VERSION}
R="$(cd "$(dirname "$0")/.." && pwd)"; P="$R/packaging"; OUT="$P/out/$V"; CPUS=${CPUS:-24-31}
BID=$(git -C "$R" rev-parse --short=8 HEAD)$(git -C "$R" diff --quiet HEAD -- native 2>/dev/null || echo +changes)   # the game's build stamp
SDK=mcr.microsoft.com/dotnet/sdk:10.0; ID=io.github.codingncaffeine.OpenCityBuilder; IMAGE=ocb-build:22.04
NCPU=$(( $(echo "$CPUS" | cut -d- -f2) - $(echo "$CPUS" | cut -d- -f1) + 1 ))
rm -rf "$OUT"; mkdir -p "$OUT"

# the launcher for one runtime id into $OUT/DIR (the SDK container restores from nuget.org; its output is owned by the user)
publish_launcher() {
  taskset -c "$CPUS" nice -n 10 podman run --rm -v "$R/launcher:/src:ro" -v "$R/art:/art:ro" -v "$OUT:/out" $SDK bash -c '
    cp -r /src /tmp/launcher && cp -r /art /tmp/art && rm -rf /tmp/launcher/bin /tmp/launcher/obj && cd /tmp/launcher &&
    DOTNET_CLI_TELEMETRY_OPTOUT=1 DOTNET_NOLOGO=1 dotnet publish -c Release -r '"$1"' --self-contained -v q -p:PublishSingleFile=true \
      -p:VersionPrefix='"$V"' -p:DebugType=none -p:TreatWarningsAsErrors=true -o /out/'"$2"' > /tmp/publish.log 2>&1 || { tail -20 /tmp/publish.log; exit 1; }'
}

echo "== build image"
taskset -c "$CPUS" nice -n 10 podman build -q -t $IMAGE -f "$P/build.Containerfile" "$P" > /dev/null

echo "== game"
taskset -c "$CPUS" nice -n 10 podman run --rm --network none -e OCB_VERSION="$V" -e OCB_BUILD_ID="$BID" -v "$R:/w" -w /w/native $IMAGE bash -c '
  set -e
  LIBS="$(pkg-config --static --libs sdl3) $(pkg-config --static --libs libavformat libavcodec libswscale libswresample libavutil)"
  LIBS="$LIBS -L/opt/deps/lib -Wl,-Bstatic -ljpeg -lmpg123 -Wl,-Bdynamic -lm $(pkg-config --libs epoxy freetype2 libpng zlib)"
  JOBS='"$NCPU"' WERROR=1 OCB_LINK_LIBS="$LIBS" bash scripts/build_linux_game.sh release
  objcopy --only-keep-debug build/sc4_game_linux_release build/sc4_game_linux_release.debug
  # the function names stay in the game (its crash report prints them); the line numbers are in the .debug file
  objcopy --strip-debug --add-gnu-debuglink=build/sc4_game_linux_release.debug build/sc4_game_linux_release build/sc4_game_linux_release.stripped'
cp "$R/native/build/sc4_game_linux_release.debug" "$OUT/sc4_game_linux-$V.debug"

echo "== launcher"
STAGE="$OUT/stage/open-city-builder"; mkdir -p "$STAGE"
publish_launcher linux-x64 "launcher"
cp "$OUT/launcher/open-city-builder" "$OUT/launcher/"*.so "$STAGE/"
install -m 755 "$R/native/build/sc4_game_linux_release.stripped" "$STAGE/sc4_game_linux"
install -m 644 "$P/open-city-builder.desktop" "$STAGE/$ID.desktop"
install -m 644 "$R/art/logo-256.png" "$STAGE/$ID.png"
install -m 644 "$R/LICENSE" "$STAGE/LICENSE"

echo "== tarball"
tar -C "$OUT/stage" --owner=0 --group=0 -czf "$OUT/open-city-builder-$V-linux-x64.tar.gz" open-city-builder

echo "== AppImage"
A="$OUT/AppDir"; rm -rf "$A"; mkdir -p "$A/usr/lib"
cp -a "$STAGE/." "$A/"; rm "$A/LICENSE"
cp "$P/open-city-builder.desktop" "$A/$ID.desktop"
cat > "$A/AppRun" <<'APPRUN'
#!/bin/sh
# the launcher and the game, with the few shared libraries bundled next to them (glibc, GL, X11, fontconfig: the system's)
HERE="$(dirname "$(readlink -f "$0")")"
export LD_LIBRARY_PATH="$HERE/usr/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
exec "$HERE/open-city-builder" "$@"
APPRUN
chmod 755 "$A/AppRun"
taskset -c "$CPUS" nice -n 10 podman run --rm --network none -v "$OUT:/out" -v "$R/native/build:/build:ro" $IMAGE bash -c '
  set -e
  for lib in libepoxy.so.0 libfreetype.so.6 libpng16.so.16 libbrotlidec.so.1 libbrotlicommon.so.1 libbz2.so.1.0; do
    cp -L "$(ldconfig -p | awk -v l=$lib "\$1 == l && /x86-64/ {print \$NF; exit}")" /out/AppDir/usr/lib/
  done
  cd /out && ARCH=x86_64 VERSION='"$V"' /opt/appimagetool --appimage-extract-and-run --runtime-file /opt/runtime-x86_64 -n AppDir "Open_City_Builder-'"$V"'-x86_64.AppImage" > /tmp/appimagetool.log 2>&1 || { tail -15 /tmp/appimagetool.log; exit 1; }
  cat /opt/runtime-x86_64.sha256'
rm -rf "$A"

echo "== deb"
D="$OUT/deb"; rm -rf "$D"; mkdir -p "$D/DEBIAN" "$D/opt" "$D/usr/bin" "$D/usr/share/applications" "$D/usr/share/doc/open-city-builder"
cp -a "$STAGE" "$D/opt/open-city-builder"; rm "$D/opt/open-city-builder/$ID.desktop" "$D/opt/open-city-builder/$ID.png"
printf '#!/bin/sh\nexec /opt/open-city-builder/open-city-builder "$@"\n' > "$D/usr/bin/open-city-builder"; chmod 755 "$D/usr/bin/open-city-builder"
install -m 644 "$P/open-city-builder.desktop" "$D/usr/share/applications/$ID.desktop"
for size in 16 24 32 48 64 128 256; do
  mkdir -p "$D/usr/share/icons/hicolor/${size}x${size}/apps"
  magick "$R/art/logo-256.png" -resize ${size}x${size} "$D/usr/share/icons/hicolor/${size}x${size}/apps/$ID.png"
done
mv "$D/opt/open-city-builder/LICENSE" "$D/usr/share/doc/open-city-builder/copyright"
SIZE=$(du -sk "$D" --exclude=DEBIAN | cut -f1)
cat > "$D/DEBIAN/control" <<CONTROL
Package: open-city-builder
Version: $V
Architecture: amd64
Maintainer: codingncaffeine <codingncaffeine@users.noreply.github.com>
Installed-Size: $SIZE
Depends: libc6 (>= 2.35), libepoxy0, libfreetype6, libpng16-16 | libpng16-16t64, zlib1g, libgl1, libx11-6, libfontconfig1, libice6, libsm6
Recommends: libpipewire-0.3-0 | libpulse0, libwayland-client0, libxkbcommon0, libdecor-0-0
Section: games
Priority: optional
Homepage: https://github.com/codingncaffeine/Open-City-Builder
Description: City building on Linux, on your own copy of the game
 Open City Builder runs the city builder natively on Linux from the files of an
 installed copy of the game (the GOG, Steam or disc edition). Its launcher finds
 the copy in Steam libraries and Wine prefixes, or lets you pick its folder.
CONTROL
dpkg-deb --root-owner-group --build "$D" "$OUT/open-city-builder_${V}_amd64.deb" > /dev/null
rm -rf "$D" "$OUT/launcher"

( cd "$OUT" && sha256sum *.tar.gz *.deb *.AppImage > SHA256SUMS )
ls -la "$OUT"
