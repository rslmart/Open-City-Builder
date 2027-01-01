# Open City Builder

![Open City Builder](art/banner.jpg)

A decompilation of a classic 2003 city-building game, rebuilt in C++ so that it runs natively on Linux (the Steam Deck
included), Windows and macOS at any resolution and is easy to mod. You need your own copy of the original game to play it.

The current version, 0.2.5, is a pre-release. Expect bugs, expect things to change between versions, and keep copies of
any city you care about.

## Status

The whole game is playable, from the region screen and the cities to disasters, My Sims, U-Drive-It missions and the
tutorials. It's ported from the PC release's own code and checked against that release. Small differences still turn up,
and we fix them as they're found.

Saves work in both directions: Open City Builder plays the PC release's regions and cities, and the PC release opens the
ones that Open City Builder saves. The exception is 512x512 cities, which the original doesn't support.

It draws with Vulkan or OpenGL (only OpenGL on macOS) and has optional
[visual effects](https://github.com/codingncaffeine/Open-City-Builder/wiki/Effects), such as anti-aliasing and ambient occlusion.

## Installing

Download a package from the [Releases](https://github.com/codingncaffeine/Open-City-Builder/releases) page. You need a
64-bit system and a graphics driver with Vulkan 1.1 or OpenGL 3.3.

| System | Package |
| --- | --- |
| Debian 12, Ubuntu 22.04 and newer, and their derivatives | `.deb` |
| Arch Linux and its derivatives | `open-city-builder-bin` from the AUR |
| Steam Deck and other Linux systems | `.AppImage` or `.tar.gz` |
| Windows 10 and 11 | `setup.exe` or `.zip` |
| macOS 13 and newer, Apple Silicon and Intel | `.dmg` (macOS blocks the app the first time you open it; the page below explains what to do) |

The first time you start it, a launcher looks for your copy of the game. Select it and press Play.

[Playing the Game](https://github.com/codingncaffeine/Open-City-Builder/wiki/Playing-the-Game) on the wiki has the
instructions for each system, the Steam Deck's controls, and where your saves, mods and logs are.

## You need your own copy

Open City Builder contains no game data, art, sound, text or executable code from the original. You need a legally
purchased copy of the PC release, version 1.1.641, which is the edition that Steam and GOG sell. Open City Builder reads
that copy and never changes it. The Mac edition's data isn't supported, so use the Windows release on a Mac too.

## Mods

Plugin folders load as they do in the PC release, and your own installs of the Network Addon Mod and the Colossus Addon
Mod work. There are also built-in mods, such as 512x512 cities, which are off until you turn them on in Play Options.
See [Modding](https://github.com/codingncaffeine/Open-City-Builder/wiki/Modding) for the details.

Easy building and texture replacement, 1024x1024 cities, free cloud saves and a web build are planned. The
[Roadmap](https://github.com/codingncaffeine/Open-City-Builder/wiki/Roadmap) has the full list.

## Reporting a problem

Open an [issue](https://github.com/codingncaffeine/Open-City-Builder/issues) and attach the zip that the launcher's
Diagnostics… button saves. If you're reporting a difference from the original, please compare against the Windows release,
version 1.1.641. It's the reference on every platform, including macOS.

## Building from source

On Linux, install the packages listed in
[Building on Linux](https://github.com/codingncaffeine/Open-City-Builder/wiki/Building-on-Linux), then run these from the folder you cloned:

```bash
native/scripts/build_linux_game.sh                # installs bin/open-city-builder-dev
bin/open-city-builder-dev /path/to/game/folder    # the folder that holds the game's .dat files
```

That page also covers the launcher and the Windows and macOS builds. The rest of the technical documentation is in the
[wiki](https://github.com/codingncaffeine/Open-City-Builder/wiki).

## Layout

- `native/`: the game itself. It got off the ground with the help of [DeSCAi4](https://github.com/CadenKalez/DeSCAi4) by
  CadenKalez and contributors (GPLv3).
- `launcher/` and `packaging/`: the launcher, and the scripts that build the packages.
- `src/`, `hook/` and `sdk/`: an earlier, byte-exact rewrite of the PC release, now retired.
- `tools/`: mostly the tools that compare the code with the PC release.
- `third_party/`: the open-source libraries the original was built with (STLport 4.6 and Lua 5.0.2), each under its own license.

## License

GNU General Public License v3.0 (see `LICENSE`).
