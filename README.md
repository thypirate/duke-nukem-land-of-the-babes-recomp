# Duke Nukem: Land of the Babes Recompiled

![The recompiled port in widescreen: Duke faces the Mechape boss on level 12](assets/dnlb-mechape-boss.jpg)

Static recompilation of **Duke Nukem: Land of the Babes** (USA, SLUS-01002) built on
[psxrecomp](https://github.com/mstan/psxrecomp), using the fork
[thypirate/psxrecomp](https://github.com/thypirate/psxrecomp).

> [!NOTE]
> Unofficial port. **The game is playable on Windows, but nobody has finished a full playthrough yet.** You need your
> own copy of the game. It is not included. A BIOS dump from your own console is optional; otherwise the free OpenBIOS
> is used.

# Status

- **Disc**: USA (SLUS-01002), one data track and no CD audio. The build checks the disc and refuses other versions.
- **Game code**: the boot program and the 25 code files in the disc's `ZOVR` folder run as native code. A few small boot
  program routines that the game changes while it runs are interpreted.
- **Levels**: the training level, all 14 levels and the six Dukematch arenas start and run on Windows.
- **Dukematch**: a two-player match starts in all three split-screen layouts, tested with a simulated second controller.
- **Speed**: most levels have fewer slowdowns than in the Beetle PSX emulator. The busiest level, 11, can run a little
  below 60 pictures a second.
- **Compared with Beetle PSX**: the menus, start places on levels 1 to 14 and split-screen pictures match.
- **Not tested yet**: a full playthrough, a real second controller, fullscreen, the Software and Vulkan renderers.
- **Linux and macOS**: nobody has built or played the game there yet.

# Features

All eight features are on by default. Switch each back to the original on the launcher's Mods page or in the game menu.
Smooth Motion, Widescreen and the full game menu need the OpenGL renderer, the default.

- **Smooth Motion**: up to 60 pictures a second in play and 3D scenes, such as the opening of level 1, without changing
  game speed. Menus keep their own rhythm, and story movies stay at 15 pictures a second.
- **Widescreen**: see more at the sides. 16:9 is the default; 21:9 and fit to window are choices. Menus and split screen
  stay 4:3. Story movies fill the height without cropping. In wide views, the walls beside the camera that the original
  leaves out are drawn too.
- **Steady Geometry**: walls and characters jitter less as the camera moves, and textures bend less. Tested with
  OpenGL only.
- **Right Stick Camera**: turn and tilt the view; it stays where you leave it, and Duke turns into it when he walks.
  Hold R1 to aim from behind his shoulder, with Duke visible and the right stick aiming. Speed, inverted axes and the
  original aim view are options.
- **Quick Controls**: Duke reacts about one and a half times as fast when he turns and aims. His full turning speed is
  unchanged.
- **Select Weapon**: a short press of Select takes the next weapon. Hold Select to open the single-player inventory.
- **Full Models**: keeps the full model for the few characters that lose detail at a distance in the original game.
- **Clean Climbing**: keeps Duke in front of the fence he climbs. In the original game the wire can cover parts of him.

Also in this port:

- **In-game menu**: F10 or Select + L3 opens this port's settings in the game's green and yellow.
- **Save states**: F7 opens 12 slots with pictures. A save state loads only in the build that made it. Memory cards
  always carry over.
- **Analog movement**: the game's left-stick analog movement is on. Walk at half tilt, run at full tilt.
- **Notice of a new version** in the launcher. The launcher tells you when a new version is out. It asks GitHub at most
  once a day and downloads nothing. GitHub sees your internet address, as with every visit. You can turn it
  off under Settings, General.

| Game detail | Value |
| --------- | ---------- |
| Players   | 1-2        |
| Region    | USA        |
| Discs     | 1          |
| Developer | n-Space    |
| Publisher | Infogrames |
| Year      | 2000       |

# How to play

You need:

- **Your own copy of Duke Nukem: Land of the Babes** (PlayStation, USA, SLUS-01002), dumped as BIN + CUE.
- **Optional: an SCPH-1001 BIOS** from your own console. Otherwise, the bundled
  [OpenBIOS](https://github.com/grumpycoders/pcsx-redux) (a free PS1 BIOS) is used.
- Windows 10 or later (64-bit) and about 3 GB of disk space.

Get the newest **build kit** from [Releases](../../releases) (on Windows,
`DukeNukemLOTB-vX.Y.Z-windows-x64-build-kit.zip`). The kit is not the game: it builds the game on your computer from
your own disc. It holds no game code, disc data or Sony BIOS.

1. Extract the kit to a short folder, such as `C:\Duke`.
2. Double-click **`DukeNukemLOTB.exe`**. The first start downloads about 200 MB of build tools.
3. Press **Browse** and pick your disc's `.cue` file. A BIOS is optional.
4. Press **Generate & rebuild**. It checks the disc, builds the game and starts it. This took about 3 minutes on a fast
   PC (16 threads); slower PCs need longer.
5. Double-click `DukeNukemLOTB.exe` to play again.

A different disc dump stops the build. `Build_From_Disc.cmd` does the same build in a console window.
`BUILD_FROM_DISC.txt` has the full Windows, Linux and macOS steps; `HOW_TO_RUN.txt` lists every option. The first start
with an SCPH-1001 BIOS after a build with OpenBIOS takes a few minutes once.

# Report a bug

[Open a bug report](https://github.com/thypirate/duke-nukem-land-of-the-babes-recomp/issues/new?template=bug_report.yml)
with the kit version, system, settings and level. A screenshot, short video or save state helps. For a crash or freeze,
attach `psx_last_run_report.json` from the kit or `build-release` folder. Replace your user name in its folder paths
first.

# Build from source

For development. On Windows, in Git Bash, with the retcomm `cmake-clang-v1` toolchain pack:

```bash
git submodule update --init --recursive
source ~/.local/share/retcomm/toolchains/cmake-clang-v1/latest/env.sh
./psxrecomp/tools/ci/build_emitters.sh --build-dir build-win-recompiler
export PSXRECOMP_GAME="$PWD/build-win-recompiler/psxrecomp-game.exe" PSXRECOMP_BIOS="$PWD/build-win-recompiler/psxrecomp-bios.exe"
python psxrecomp/psxrecomp_cli.py generate --config game.toml --project-root . \
  --disc "disc/Duke Nukem - Land of the Babes (USA).cue" --bios bios/SCPH1001.BIN
# Configures, builds, and stages overlay_toolchain/ beside the runtime so
# streamed overlays can be compiled to native code (a bare cmake build
# skips that stage and leaves every overlay gap interpreted).
python psxrecomp/psxrecomp_cli.py rebuild --config game.toml --project-root . --build-dir build-win --no-pgo
build-win/Duke_Nukem_Land_of_the_Babes_Recompiled.exe
```

Put your dumps in `disc/` and `bios/` first (both are gitignored). `generated/`, the game code recompiled from
your disc, stays on your machine and is never committed.

# Folder structure

```text
duke-nukem-land-of-the-babes-recomp/
├── game.toml, game_options.toml   title config: disc identity and video defaults
├── symbols.toml, psx_symbols.h    names of identified game routines and addresses
├── seeds/, codegen_setup.*        recompiler inputs (function entry points)
├── catalog_identity.json, disc_probe.json, .recomp.json   disc identity from the scaffold's probe
├── framework_pins.txt             scaffold snapshot of the framework pins
├── mods/preloaded/                option packages for the launcher
├── assets/, tools/icon/            the app icon and the script that draws it
├── packaging/                     values, build options and texts of the build kit
├── scripts/                       build kit commands, boot test, savestate library
├── src/                           the plugins of this port
├── docs/                          release guide, test runs
├── CHANGELOG.md                   what changed, for players
├── aot/                           overlay list for the build
├── tests/                         checks the list with synthetic files
├── tools/make_overlay_list.py     generates the list from disc files
├── tools/sync_symbols.py          syncs symbols.toml into psx_symbols.h
├── psxrecomp/                     the framework (submodule: thypirate/psxrecomp fork)
├── recomp-ui/                     the launcher (submodule: thypirate/recomp-ui fork)
├── port-common/                   shared code of these ports, with the menu (submodule: thypirate/psx-port-common)
├── CMakeLists.txt                 build file
├── VERSION                        version of the newest release
├── LICENSE                        MIT license for this port's own code
└── LICENSE-PolyForm.md            PSXRecomp template files, PolyForm Noncommercial 1.0.0
```

# Legal

This port's original code is licensed under the [MIT License](LICENSE). The exceptions are the files that come
from the [PSXRecomp](https://github.com/mstan/psxrecomp) project template, listed in
[LICENSE-PolyForm.md](LICENSE-PolyForm.md): they stay under the PolyForm Noncommercial License 1.0.0, like
[PSXRecomp](psxrecomp/LICENSE) itself. `recomp-ui/` has its own [MIT license](recomp-ui/LICENSE).

Builds and build kits include PSXRecomp, so they are for noncommercial use only. PSXRecomp's
[additional permissions](psxrecomp/PERMISSIONS.md) (free access, voluntary donations) apply to them. Releases must be
free to download and play.

Duke Nukem: Land of the Babes and its artwork belong to their respective owners. This project is not affiliated with
or endorsed by them. No game data is included.

You must own the original game. Disc images under `disc/` are gitignored and must never be committed. Retail BIOS
dumps are not redistributed and no C derived from one may be committed. Releases run on the bundled MIT OpenBIOS.

# Credits

- **Duke Nukem: Land of the Babes**: developed by n-Space and published by Infogrames, with 3D Realms. No game data
  is included in this project (see the disclaimer below).
- **[PSXRecomp](https://github.com/mstan/psxrecomp)** by mstan: the static recompilation framework this port is
  built on. The port uses the [thypirate/psxrecomp](https://github.com/thypirate/psxrecomp)
  fork.
- **[recomp-ui](https://github.com/RetroPortingToolKit/recomp-ui)**: the launcher, used through the
  [thypirate/recomp-ui](https://github.com/thypirate/recomp-ui) fork.
- **[Michroma](https://github.com/googlefonts/Michroma-font)** by the Michroma Project Authors (SIL Open Font License
  1.1): the font of the in-game menu, the save states screen and the launcher.
- **[OpenBIOS](https://github.com/grumpycoders/pcsx-redux)** from the PCSX-Redux project: the free PS1 BIOS
  bundled with releases.
- **[Beetle PSX](https://github.com/libretro/beetle-psx-libretro)** (Mednafen): the reference emulator the
  recompiled game is tested against.
- **[Duke Nukem: Time to Kill - Recompiled](https://github.com/MusicMonsterMod/duke-nukem-time-to-kill-recomp)**
  by MusicMonsterMod (MIT): its public notes on the level and collision formats. No code was copied.
- **[SDL3](https://github.com/libsdl-org/SDL)**, libchdr, zlib, libwebp, toml11, stb_image, xxHash, json11,
  TinyCC, the Python embeddable package (overlay toolchain) and the other libraries listed in
  [psxrecomp/THIRD_PARTY_ATTRIBUTION.md](psxrecomp/THIRD_PARTY_ATTRIBUTION.md).

# Disclaimer

The owner directs the work and uses AI for most of the code and analysis.
The owner tests builds before release. Nobody has tested a full playthrough yet.

This project has no connection to the game's makers or owners.
