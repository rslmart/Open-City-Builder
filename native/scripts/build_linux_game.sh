#!/bin/bash
# Builds build/sc4_game_linux: the game on Linux (SDL3 window and audio, OpenGL 3.3 core through cGLGDriver).
# Incremental: one object per source of scripts/linux_game_link_list.txt under build/linux_obj (debug: build/linux_obj_debug).
#   scripts/build_linux_game.sh [debug]      debug: -O0 + AddressSanitizer + the main-thread check (platform/MainThread.h)
#   scripts/build_linux_game.sh cover        function coverage: every function entry recorded, written to $SC4_FUNC_COVERAGE at exit
#                                            (build/sc4_game_linux_cover; src/platform/FuncCoverage.cpp; tools/names/port_cover.py)
#   scripts/build_linux_game.sh release      the packaged build (packaging/build-release.sh, in its container): build/sc4_game_linux_release,
#                                            the same optimization as the dev build (the one every kit runs), libc++ linked statically,
#                                            the libraries from $OCB_LINK_LIBS (the container's static SDL3 / FFmpeg / libjpeg / libmpg123)
#   OCB_ARCH=arm64|x86_64 scripts/build_linux_game.sh macos
#                                            the macOS release build of one architecture (packaging/build-macos-release.sh joins them):
#                                            build/sc4_game_macos_ARCH, for macOS $OCB_MACOS_MIN (13.0) and newer, the libraries static from
#                                            packaging/out/macos-deps (packaging/build-macos-deps.sh)
#   scripts/build_linux_game.sh windows      the Windows build (in packaging/build-windows.Containerfile's image: llvm-mingw, the
#                                            libraries static in /opt/deps): build/sc4_game.exe, the POSIX shims (platform/win_posix.h,
#                                            platform/win/include) and the Windows crash handler; WIN_CONSOLE=1: a console program (tests)
#   scripts/build_linux_game.sh tsan         the thread sanitizer and the thread check (-O1, -fsanitize=thread, -DOCB_THREADCHECK):
#                                            build/sc4_game_linux_tsan, on macOS build/sc4_game_macos_tsan_ARCH against the macos mode's
#                                            libraries (packaging/out/macos-deps); its own object folder. The static libraries are not
#                                            instrumented, so their own locking is invisible to it (compare runs with a mod-absent baseline)
#   JOBS=N scripts/build_linux_game.sh      N parallel compiles (default: a quarter of the cores, so the desktop stays usable)
#   WERROR=1 scripts/build_linux_game.sh    any compiler warning fails the build (the gate builds this way)
#   SC4_GAME_CONTENTS=<folder with GameData/> build/sc4_game_linux [--shot out.png [--frames N] | --script scenario.txt]
# A header edit rebuilds only the objects that include it (each object keeps the list of what it included in <object>.d).
# Needs clang, ar, xxd, libc++, SDL3, libepoxy, FreeType, libpng, zlib, libjpeg(-turbo) and libmpg123 (the Mac-derived classes assert libc++'s layouts).
set -e
cd "$(dirname "$0")/.."
MODE=${1:-fast}
if [ "$MODE" = debug ]; then OBJ=build/linux_obj_debug; OUT=build/sc4_game_linux_debug; OPT="-O0 -g -fno-omit-frame-pointer -fsanitize=address -DOCB_THREADCHECK"; LD="-fsanitize=address"
elif [ "$MODE" = release ]; then OBJ=build/linux_obj_release; OUT=build/sc4_game_linux_release; OPT="-O1 -g"; LD="-static-libstdc++ -Wl,--as-needed"
elif [ "$MODE" = windows ]; then OBJ=build/win_obj; OUT=build/sc4_game.exe; OPT="-O1 -g"
  LD="-static -Wl,--subsystem,$([ "${WIN_CONSOLE:-0}" = 1 ] && echo console || echo windows)"
elif [ "$MODE" = cover ]; then OBJ=build/linux_obj_cover; OUT=build/sc4_game_linux_cover; OPT="-O1 -g -finstrument-functions"; LD=""
elif [ "$MODE" = macos ]; then   # the macOS release: one architecture, the static libraries of packaging/build-macos-deps.sh
  A=${OCB_ARCH:-$(uname -m)}; MIN=${OCB_MACOS_MIN:-13.0}
  OBJ=build/macos_obj_$A; OUT=build/sc4_game_macos_$A; OPT="-O3 -flto=thin -g -arch $A -mmacosx-version-min=$MIN"
  # the linker compiles the objects: it leaves its own in $OBJ/lto, where dsymutil finds their debug information
  rm -rf $OBJ/lto; mkdir -p $OBJ/lto
  LD="-O3 -flto=thin -Wl,-object_path_lto,$OBJ/lto -arch $A -mmacosx-version-min=$MIN"
elif [ "$MODE" = tsan ]; then OPT="-O1 -g -fno-omit-frame-pointer -fsanitize=thread -DOCB_THREADCHECK"; LD="-fsanitize=thread"
  if [ "$(uname -s)" = Darwin ]; then   # this Mac builds against the macos mode's libraries
    A=${OCB_ARCH:-$(uname -m)}; MIN=${OCB_MACOS_MIN:-13.0}
    OBJ=build/macos_obj_tsan_$A; OUT=build/sc4_game_macos_tsan_$A; OPT="$OPT -arch $A -mmacosx-version-min=$MIN"; LD="$LD -arch $A -mmacosx-version-min=$MIN"
  else OBJ=build/linux_obj_tsan; OUT=build/sc4_game_linux_tsan; fi
else OBJ=build/linux_obj; OUT=build/sc4_game_linux; OPT="-O1 -g"; LD=""; fi
# MACDEPS: a build against packaging/out/macos-deps (the macos mode, and the tsan mode on macOS)
MACDEPS=0; [ "$MODE" = macos ] && MACDEPS=1; [ "$MODE" = tsan ] && [ "$(uname -s)" = Darwin ] && MACDEPS=1
if [ $MACDEPS = 1 ]; then
  DEPS="$(cd .. && pwd)/packaging/out/macos-deps/$A"
  [ -f "$DEPS/lib/libSDL3.a" ] || { echo "no libraries for $A: run packaging/build-macos-deps.sh"; exit 1; }
  # through a relative link in build/: the flags are split at spaces (the project's path can have them), and a path that changed
  # from run to run would change the flags and rebuild every object
  mkdir -p build; ln -sfn "$DEPS" build/macos_deps_$A
  export PKG_CONFIG_LIBDIR="build/macos_deps_$A/lib/pkgconfig" PKG_CONFIG_PATH=""
  OCB_LINK_LIBS="$(pkg-config --static --libs sdl3 epoxy freetype2 libpng zlib libjpeg libmpg123 libavformat libavcodec libswscale libswresample libavutil)"
fi
# macOS: the system frameworks the Apple-only code calls (CoreGraphics: the mouse button state in NativeCityView; CoreVideo and
# OpenGL: the wait for the display's refresh in game_main_linux)
[ "$(uname -s)" = Darwin ] && LD="$LD -framework CoreGraphics -framework CoreVideo -framework OpenGL"
[ "$(uname -s)" = Darwin ] && [ $MACDEPS = 0 ] && LD="$LD -arch $(uname -m)"   # the dev build: this Mac's own architecture
mkdir -p $OBJ
PKG="$(pkg-config --cflags sdl3 epoxy freetype2 libpng zlib libjpeg libmpg123)"
# the Vulkan headers: the release images keep the pinned Khronos copy in /opt/deps/include; elsewhere the system's
[ -f /opt/deps/include/vulkan/vulkan.h ] && PKG="$PKG -I/opt/deps/include"
# The intro movies decode through FFmpeg when it is installed (libavformat, libavcodec, libavutil, libswscale, libswresample);
# without it the game builds the same and skips the intro.
FFMPEG_PKGS="libavformat libavcodec libavutil libswscale libswresample"
if pkg-config --exists $FFMPEG_PKGS; then PKG="$PKG $(pkg-config --cflags $FFMPEG_PKGS) -DOCB_HAVE_FFMPEG"; FFMPEG_LIBS="$(pkg-config --libs $FFMPEG_PKGS)"; else FFMPEG_LIBS=""; fi
. scripts/warning_flags.sh
WARN="$OCB_WARN"
CXX_CMD=clang++; WINCF=""
# the Mac-derived sources' Darwin names on Linux and Windows (macOS has them: stat's *timespec fields, confstr's temp dir)
POSIXCF="-Dst_atimespec=st_atim -Dst_mtimespec=st_mtim -Dst_ctimespec=st_ctim -D_CS_DARWIN_USER_TEMP_DIR=_CS_PATH"
[ "$(uname -s)" = Darwin ] && POSIXCF=""
CORES=$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)
XARGS_R=-r; [ "$(uname -s)" = Darwin ] && XARGS_R=""   # BSD xargs runs nothing on empty input already
if [ "$MODE" = windows ]; then
  CXX_CMD=x86_64-w64-mingw32-clang++
  WINCF="-include platform/win_posix.h -Isrc/platform/win/include -D_WIN32_WINNT=0x0A00"
fi
CF="${WINCF:+$WINCF }-std=c++20 -stdlib=libc++ -ffp-contract=off -include cstdlib -include cmath -include platform/linux_char_traits.h $POSIXCF $OPT $WARN -Isrc -Iscripts/tests/stubs $PKG"
# The window and taskbar icon (art/logo-256.png) is compiled into the game; a new logo rebuilds the file that includes it.
mkdir -p build/generated
if [ ! -f build/generated/app_icon.inc ] || [ ../art/logo-256.png -nt build/generated/app_icon.inc ]; then
  (cd ../art && xxd -i logo-256.png | sed "s/logo_256_png/app_icon_png/g") > build/generated/app_icon.inc   # no -n: Ubuntu 22.04's xxd lacks it
  rm -f $OBJ/src_app_linux_game_main_linux.cpp.o
fi
CF="$CF -Ibuild/generated"
# The Vulkan driver's shaders (src/render/vk/shaders), SPIR-V in arrays compiled into the game (glslang's glslangValidator). macOS
# has no Vulkan driver (it stays on OpenGL): its build leaves the Vulkan sources out.
if [ $MACDEPS = 0 ]; then
  GLSLANG=$(command -v glslangValidator || true)
  [ -n "$GLSLANG" ] || { echo "glslangValidator (glslang) is needed to build the Vulkan driver's shaders"; exit 1; }
  # gd.vert -> kGdVert, bloom_blur.frag -> kBloomBlurFrag (a changed *.glsl, which they include, recompiles every one)
  for src in src/render/vk/shaders/*.vert src/render/vk/shaders/*.geom src/render/vk/shaders/*.frag; do
    file=$(basename "$src"); inc=build/generated/vk_${file/./_}.inc
    if [ ! -f "$inc" ] || [ "$src" -nt "$inc" ] || [ -n "$(find src/render/shaders src/render/vk/shaders -name '*.glsl' -newer "$inc")" ]; then
      var=k$(echo "${file/./_}" | sed -E 's/(^|_)([a-z])/\U\2/g')
      "$GLSLANG" -V --target-env vulkan1.1 --quiet --vn "$var" -o "$inc" "$src" || exit 1
    fi
  done
fi
# The effects' shared shader bodies (render/shaders/*.glsl) as C++ strings for the OpenGL driver, which compiles them at run time.
for glsl in src/render/shaders/*.glsl; do
  inc=build/generated/$(basename "${glsl%.glsl}")_glsl.inc
  if [ ! -f "$inc" ] || [ "$glsl" -nt "$inc" ]; then { printf 'R"OCBFX('; cat "$glsl"; printf ')OCBFX"\n'; } > "$inc"; fi
done
# The scripting language: Lua 5.0.2 as a static library, and its Lua 4 compatibility script compiled into the host.
LUA=../third_party/lua-5.0.2
CF="$CF -I$LUA/include -I$LUA/src"
[ $LUA/etc/compat.lua -nt build/generated/lua_compat.inc ] && rm -f $OBJ/src_lua_SCLuaInstance.cpp.o
if [ "$MODE" = windows ]; then   # Lua 5.0 on Windows' 64-bit model (long is 32 bits) and its own pclose: two warnings of third-party code
  LUA_EXTRA_FLAGS="-Wno-tautological-constant-out-of-range-compare -Wno-macro-redefined" CC=x86_64-w64-mingw32-clang AR=x86_64-w64-mingw32-ar LUA_OPT="$OPT" bash scripts/build_lua50.sh $OBJ/lua50
else LUA_OPT="$OPT" bash scripts/build_lua50.sh $OBJ/lua50; fi
LIST=scripts/linux_game_link_list.txt
if [ "$MODE" = cover ]; then grep -v "^#" scripts/linux_game_link_list.txt > $OBJ/link_list.txt; echo src/platform/FuncCoverage.cpp >> $OBJ/link_list.txt; LIST=$OBJ/link_list.txt; fi
# Windows: the same sources with the Windows crash handler in place of the Linux one
if [ "$MODE" = windows ]; then grep -v "^#" scripts/linux_game_link_list.txt | sed 's#^src/app/linux/CrashLog.cpp$#src/app/win/CrashLog.cpp#' > $OBJ/link_list.txt; LIST=$OBJ/link_list.txt; fi
# macOS: no Vulkan driver
if [ $MACDEPS = 1 ]; then grep -v "^#" scripts/linux_game_link_list.txt | grep -v -e '^src/render/vk/' -e '^src/render/gd/VKGDriver.cpp$' > $OBJ/link_list.txt; LIST=$OBJ/link_list.txt; CF="$CF -DOCB_NO_VULKAN"; fi
# Objects compiled with other flags are rebuilt: a flag change (a new warning, a new define) reaches every object.
if [ "$(cat $OBJ/.flags 2>/dev/null)" != "$CF" ]; then rm -f $OBJ/*.o; echo "$CF" > $OBJ/.flags; fi
OBJS=""
for s in $(grep -v '^#' $LIST); do OBJS="$OBJS $OBJ/$(echo "$s" | tr '/' '_').o"; done
FAILED=$(mktemp)
# An object is rebuilt when its source or any file it included is newer. The compiler writes the list of included files next to
# the object (<object>.d); an object without that list is rebuilt.
stale() {
  local o=$1 line d
  [ -f "$o.d" ] || return 0
  while read -r line; do
    for d in $line; do
      case $d in *:|\\) continue;; esac
      [ "$d" -nt "$o" ] && return 0
    done
  done < "$o.d"
  return 1
}
for s in $(grep -v '^#' $LIST); do
  o=$OBJ/$(echo "$s" | tr '/' '_').o
  if [ -f "$o" ] && [ "$o" -nt "$s" ] && ! stale "$o"; then continue; fi
  echo "$s $o"
done | xargs $XARGS_R -P "${JOBS:-$(( CORES > 4 ? CORES / 4 : 1 ))}" -L 1 sh -c ''"$CXX_CMD"' '"$CF"' -MMD -MF "$1.d" -c "$0" -o "$1" 2>"$1.err" || { rm -f "$1.d"; echo "$0" >>'"$FAILED"'; }'
if [ -s "$FAILED" ]; then
  echo "COMPILE ERRORS:"; for s in $(cat "$FAILED"); do echo "--- $s"; grep -m5 error "$OBJ/$(echo "$s" | tr '/' '_').o.err"; done
  rm -f "$FAILED"; exit 1
fi
rm -f "$FAILED"
# The build stamp (platform/SystemInfo.cpp, the session log's first line): the release scripts pass OCB_VERSION and OCB_BUILD_ID;
# otherwise the version is "dev" and the id the commit read here. Recompiled every build so a stamp never outlives its build.
if [ -z "${OCB_BUILD_ID:-}" ] && git -C .. rev-parse --short=8 HEAD > /dev/null 2>&1; then
  OCB_BUILD_ID=$(git -C .. rev-parse --short=8 HEAD)$(git -C .. diff --quiet HEAD -- . 2>/dev/null || echo +changes)
fi
SI=$OBJ/src_platform_SystemInfo.cpp.o
$CXX_CMD $CF -DOCB_VERSION_STRING="\"${OCB_VERSION:-dev}\"" -DOCB_BUILD_ID_STRING="\"${OCB_BUILD_ID:-unknown}\"" -MMD -MF "$SI.d" \
  -c src/platform/SystemInfo.cpp -o "$SI" 2> "$SI.err" || { cat "$SI.err"; exit 1; }
# Every object's warnings (kept in <object>.err from its last compile), each once.
WARNINGS=$(for s in $(grep -v '^#' $LIST); do cat "$OBJ/$(echo "$s" | tr '/' '_').o.err" 2>/dev/null; done | grep -E '^[^ ]+:[0-9]+:[0-9]+: warning:' | sort -u)
if [ -n "$WARNINGS" ]; then
  echo "$WARNINGS"; echo "$(echo "$WARNINGS" | wc -l) compiler warnings"
  [ "${WERROR:-0}" = 1 ] && { echo "WERROR=1: warnings fail the build"; exit 1; }
fi
if [ "$MODE" = windows ]; then   # every library static (the image's /opt/deps), plus the Windows system libraries they need
  OCB_LINK_LIBS="$(pkg-config --static --libs sdl3 epoxy freetype2 libpng zlib libjpeg libmpg123) $(pkg-config --static --libs libavformat libavcodec libswscale libswresample libavutil 2>/dev/null) -lws2_32 -lpsapi -lpthread"
  # binmode.o: files open in binary mode by default, as on POSIX (the sources pass no O_BINARY; text mode would turn the
  # packages' CR LF bytes into LF)
  OCB_LINK_LIBS="$($CXX_CMD -print-file-name=binmode.o) $OCB_LINK_LIBS"
  OCB_LINK_LIBS="$OCB_LINK_LIBS -lshell32 -lole32"
  # the icon (an .ico holding the 256 px PNG, which Windows reads since Vista) and the manifest, as a resource object
  python3 -c "import struct,sys; p=open('../art/logo-256.png','rb').read(); sys.stdout.buffer.write(struct.pack('<HHH',0,1,1)+struct.pack('<BBBBHHII',0,0,0,0,1,32,len(p),22)+p)" > build/generated/app.ico
  cp src/app/win/game.manifest build/generated/game.manifest
  x86_64-w64-mingw32-windres -I build/generated src/app/win/game.rc -O coff -o $OBJ/game_res.o
  OBJS="$OBJS $OBJ/game_res.o"
fi
$CXX_CMD -stdlib=libc++ $LD $OBJS $OBJ/lua50/liblua50.a ${OCB_LINK_LIBS:-$(pkg-config --libs sdl3 epoxy freetype2 libpng zlib libjpeg libmpg123) $FFMPEG_LIBS} -o $OUT
echo "built $OUT"
# The runnable dev build in the project's bin/ folder (gitignored): the game beside the launcher (bin/open-city-builder, copied
# there by the launcher's Release build), and bin/open-city-builder-dev, which starts the game on a data folder without it.
if [ "$MODE" = fast ]; then
  mkdir -p ../bin
  cp -f "$OUT" ../bin/sc4_game_linux
  cp -f scripts/open-city-builder.sh ../bin/open-city-builder-dev
  chmod +x ../bin/open-city-builder-dev
  echo "installed ../bin/open-city-builder-dev"
  [ -f ../bin/open-city-builder.dll ] || echo "bin/open-city-builder (the launcher): build it with dotnet build -c Release launcher/"
fi
