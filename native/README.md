# Open City Builder: the native build

This folder is the playable native game: a C++20 decompilation of the PC release (version 1.1.641) that builds and
runs on Linux, Windows and macOS with SDL3 and Vulkan or OpenGL 3.3 (macOS: OpenGL). The PC release is the reference
for how the game behaves. See the [main README](../README.md) for what plays today and what is still missing.

No game data is included: the game reads your own copy's data folder and never changes it.

## Building and running

Needs clang with libc++, SDL3, libepoxy, FreeType, libpng, libjpeg-turbo, libmpg123, the Vulkan headers and glslang;
FFmpeg is optional (intro movies). The package names per distribution are in the [main README](../README.md#building-from-source-linux).

```bash
scripts/build_linux_game.sh                  # incremental; installs ../bin/open-city-builder-dev
../bin/open-city-builder-dev /path/to/game/folder
scripts/run_tests.sh                         # every unit test, about three minutes
```

On a Mac, the tests need bash 5 or newer and pkg-config with libpng and libjpeg (`brew install bash pkgconf libpng jpeg-turbo`). Test runs side by side need a `TMPDIR` each.

The source layout, the tests and the rest of the technical notes are in the
[wiki](https://github.com/codingncaffeine/Open-City-Builder/wiki).

## License

GNU General Public License v3.0 (`LICENSE.txt`).
