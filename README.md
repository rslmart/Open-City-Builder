# Open City Builder

![Open City Builder](art/banner.jpg)

A decompilation of a classic 2003 city-building game, rebuilt in C++ so it runs natively on Linux, Windows and
macOS at any resolution and is easy to mod. Packages for Linux (including the Steam Deck), Windows and macOS are on the
[Releases](https://github.com/codingncaffeine/Open-City-Builder/releases) page. The Mac app is universal: the same app
runs natively on Apple Silicon (M1 and later) and on Intel Macs, macOS 13 and newer.

The current version, 0.2.4, is a pre-release: expect bugs, and expect things to change between versions, including the
save folder, the options and the built-in mods. Keep copies of any city you care about.

## Status

The whole retail game runs natively on Linux (the Steam Deck included), Windows and macOS. Everything a player reaches in the PC release has been ported from that
release's own code, and its behavior is checked against it: the intro, the region screen with new regions and
imported cities, and every city in it. The game loads the PC release's saved cities and regions, plays them and
saves them back, and the PC release opens the saves Open City Builder writes.

In the city, that covers:

- growth and decline with abandonment, farms and their fields, lots that merge and split, and ground leveled for new
  buildings
- traffic with cars, buses, trains, subways, ferries and boats, highways, bridges, tunnels, one-way roads and
  construction crews
- power, water with its pipes, landfills, airports, seaports and neighbor deals
- the budget and taxes, ordinances, advisors and their advice, the news ticker, data views, graphs and query dialogs
- fires, crime, riots, toxic spills, every disaster, and the emergency services dispatched to them
- personal sims who move in, commute and give their opinions, and driving any vehicle with its missions
- the game's own sound engine with the radio, city ambience, placed effects and the audio options
- the tutorials, cheats, snapshots and their album, and the loading screen

The display runs at any window size and interface scale, windowed, borderless fullscreen or fullscreen, on Vulkan or
OpenGL (macOS: OpenGL), with optional ambient occlusion, sharpening, color grading, bloom and anti-aliasing in Graphic Options.

## Mods

The Mods section of the options turns on changes the retail game never had. Out of the box the game plays as retail.

- Built-in mods, among them 512x512 cities (with combining and splitting large region tiles) and growth, demand and
  workforce rules in the spirit of the Colossus Addon Mod. Auto Save, in Play Options, saves into files of its own and
  never over your own save.
- The Network Addon Mod (version 50) installs from its own installer and plays as on Windows: what its NAM.dll adds is
  written natively.
- A player's own Colossus Addon Mod install works: SC4SIM.dll and the other DLLs it needs are written natively.
- Plug-in folders load as in the PC release, including loose advisor scripts. On Windows that is the PC release's own
  `Documents\SimCity 4\Plugins`; the folders on each system are on the
  [Modding](https://github.com/codingncaffeine/Open-City-Builder/wiki/Modding) page.

## Roadmap

- Replacing or adding buildings, props and textures from a model, a picture and a short text file.
- 1024x1024 cities, as a built-in mod beside the 512x512 one.
- Free cloud saves, so your regions and cities follow you between computers.
- A web build.

The phases and what each one did are on the wiki's [Roadmap](https://github.com/codingncaffeine/Open-City-Builder/wiki/Roadmap) page.

## You need your own copy

Open City Builder contains no game data, art, sound, text or executable code from the original. To play it you need
your own legally purchased copy of the game (the PC release, version 1.1.641, the current digital edition). The build
reads that copy's data folder and never changes it. Nothing from that copy may ever be added to this repository.
The Mac edition's data is not supported: on a Mac, use the Windows release from Steam or GOG.

The Windows release (version 1.1.641) is also the reference for how the game behaves on every platform, including macOS.
If you report a difference from the original, please compare against that version. You can examine its files on any system.

## Installing

Download a package from the [Releases](https://github.com/codingncaffeine/Open-City-Builder/releases) page. Every
package is 64-bit and needs a graphics driver with Vulkan 1.1 or OpenGL 3.3. The
[Playing the Game](https://github.com/codingncaffeine/Open-City-Builder/wiki/Playing-the-Game) page has the details,
the Steam Deck included.

| System | Package | How |
| --- | --- | --- |
| Debian, Ubuntu, Linux Mint, Pop!_OS | `open-city-builder_VERSION_amd64.deb` | `sudo apt install ./open-city-builder_VERSION_amd64.deb` |
| Arch Linux and derivatives | AUR: `open-city-builder-bin` | `yay -S open-city-builder-bin` (or any AUR helper) |
| Steam Deck, any other Linux | `Open_City_Builder-VERSION-x86_64.AppImage` | Make it executable and run it. On the Deck, add it to Steam as a non-Steam game to play in Game Mode. |
| Any Linux, by hand | `open-city-builder-VERSION-linux-x64.tar.gz` | Extract it and run `open-city-builder` from its folder. |
| Windows 10 and 11 | `open-city-builder-VERSION-windows-x64-setup.exe` | Run it. It installs for your user only and needs no administrator rights. |
| Windows, no installer | `open-city-builder-VERSION-windows-x64.zip` | Extract it and run `open-city-builder.exe`. |
| macOS 13 and newer (Apple Silicon and Intel) | `open-city-builder-VERSION-macos-universal.dmg` | Open it and drag Open City Builder into your Applications folder. It is not notarized: the first time, Control-click it and choose Open. |

### First start

Open City Builder starts with a small launcher that looks for your copy of the game: Steam libraries, Wine and Proton
prefixes (Lutris, Heroic, Bottles, PlayOnLinux), on macOS CrossOver and Whisky bottles, and on Windows the GOG,
Steam and disc install entries. Pick your copy, or use Browse… to point at the game's install folder (the one holding
its `.dat` files and the `Apps` folder), then Play.
The Language list shows the languages your copy has. The launcher remembers your choices and starts the game straight away
from then on.

To change the game folder, the save folder or the language later, open the launcher window: the "Game and Save Folders" action of the
desktop entry on Linux, the "Open City Builder Folders" Start menu entry on Windows, `open-city-builder --choose-game`,
or on macOS `open -a "Open City Builder" --args --choose-game` in Terminal.

### Where your cities are kept

| System | Default save folder |
| --- | --- |
| Linux | `~/.local/share/open-city-builder/SimCity 4/` |
| Windows | `Documents\SimCity 4\`, the folder the PC release uses, so its regions and cities show up as they are |
| macOS | `~/Library/Application Support/Open City Builder/SimCity 4/` |

Autosaves go into an `Autosaves` folder inside the save folder; Autosaves… in the launcher puts one back. Every file's
place on each system is listed under
[Where your files are](https://github.com/codingncaffeine/Open-City-Builder/wiki/Playing-the-Game#where-your-files-are).

Change… in the launcher's Saves row picks another folder, and Default goes back. When the new folder is empty, the
launcher offers to copy your regions, plug-ins and settings there; the old folder is left as it was.

### Reporting a problem

Each start writes a session log, and a crash writes a crash report. In the launcher, Diagnostics… saves them in one zip
with your user name, computer name and home folder removed; attach it to your
[issue](https://github.com/codingncaffeine/Open-City-Builder/issues). Logs Folder opens the folder they are in:

| System | Logs and crash reports |
| --- | --- |
| Linux | `~/.local/state/open-city-builder/` |
| Windows | `%LOCALAPPDATA%\Open City Builder\` |
| macOS | `~/Library/Logs/Open City Builder/` |

## Building from source (Linux)

Needs clang with libc++, SDL3, libepoxy, FreeType, libpng, libjpeg-turbo, libmpg123, the Vulkan headers and glslang
(for the Vulkan renderer's shaders). FFmpeg is optional (the intro movies play when it is installed). The packages:

```bash
# Arch Linux
sudo pacman -S --needed git clang libc++ pkgconf tinyxxd sdl3 libepoxy freetype2 libpng libjpeg-turbo mpg123 vulkan-headers glslang ffmpeg
# Debian 13, Ubuntu 26.04
sudo apt install git clang libc++-dev libc++abi-dev pkg-config xxd libsdl3-dev libepoxy-dev libfreetype-dev libpng-dev libjpeg-dev \
  libmpg123-dev libvulkan-dev glslang-tools libavformat-dev libavcodec-dev libswscale-dev libswresample-dev libavutil-dev
# Fedora
sudo dnf install git clang libcxx-devel libcxxabi-devel pkgconf-pkg-config xxd SDL3-devel libepoxy-devel freetype-devel libpng-devel \
  libjpeg-turbo-devel mpg123-devel vulkan-headers glslang ffmpeg-free-devel
```

Debian 12 and Ubuntu 24.04 have no SDL3 package: install the Debian line without `libsdl3-dev`, then SDL3's build
dependencies and SDL3 from source:

```bash
sudo apt install cmake ninja-build libx11-dev libxext-dev libxrandr-dev libxcursor-dev libxi-dev libxss-dev libxfixes-dev \
  libxtst-dev libxkbcommon-dev libwayland-dev wayland-protocols libdecor-0-dev libegl-dev libgl-dev libdrm-dev libgbm-dev \
  libdbus-1-dev libudev-dev libasound2-dev libpulse-dev libpipewire-0.3-dev
git clone --depth 1 --branch release-3.2.30 https://github.com/libsdl-org/SDL.git && cd SDL
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DSDL_TESTS=OFF && cmake --build build && sudo cmake --install build && sudo ldconfig
```

Then, from the folder you cloned:

```bash
native/scripts/build_linux_game.sh                # incremental; installs bin/open-city-builder-dev
bin/open-city-builder-dev /path/to/game/folder    # the install folder: its .dat files, Fonts/, Regions/ ...
```

The launcher (`bin/open-city-builder`: it finds your copy of the game, keeps the settings and starts the game) needs the
.NET 10 SDK:

```bash
dotnet build -c Release launcher/                 # installs bin/open-city-builder beside the game
bin/open-city-builder
```

## Documentation

Architecture, graphics settings, the keyboard map, modding, testing, the roadmap and what has been checked against the
PC release are in the [wiki](https://github.com/codingncaffeine/Open-City-Builder/wiki).

## Layout

- `native/`: the playable native build, a decompilation of the PC release. See [native/README.md](native/README.md).
  The project got off the ground with the help of [DeSCAi4](https://github.com/CadenKalez/DeSCAi4) by CadenKalez and
  contributors (GPLv3).
- `src/`, `hook/`, `tools/`: the first route, a byte-exact rewrite of the PC release, since retired; the compare and
  inventory tools are still used, along with the seam and naming tools in `tools/`.
- `third_party/`: the open-source libraries the original was built with (STLport 4.6, Lua 5.0.2), each under its own
  license.

## License

GNU General Public License v3.0 (see `LICENSE`), as `native/` is GPLv3.
