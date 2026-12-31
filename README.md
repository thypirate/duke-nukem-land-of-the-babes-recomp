# Duke Nukem: Land of the Babes Recompiled

Static recompilation of **Duke Nukem: Land of the Babes** (USA, SLUS-01002) built on
[psxrecomp](https://github.com/mstan/psxrecomp), using the fork
[thypirate/psxrecomp](https://github.com/thypirate/psxrecomp).

> [!NOTE]
> Unofficial port. **In development, not ready to play.** You need your own copy of the game, which is not included.

| Game detail | Value |
| --------- | ---------- |
| Players   | 1-2        |
| Region    | USA        |
| Discs     | 1          |
| Developer | n-Space    |
| Publisher | Infogrames |
| Year      | 2000       |

# Status

- **First Windows build works.** With an SCPH-1001 BIOS, with OpenBIOS and with the fast boot, the game reaches the
  title and the main menu.
- With OpenBIOS and with the fast boot, it also entered the opening scene of the first level (Earth Defense Force
  Base).
- **Not tested yet**: playing a level, the other levels, sound, Dukematch, a comparison with the Beetle PSX emulator,
  Linux and macOS.
- **Disc**: USA (SLUS-01002), one data track and no CD audio.
- **Smooth Motion**: draws extra pictures between two game updates, for up to 60 pictures a second in play and in the
  scenes made with the 3D engine, such as the opening of level 1. It is on by default; `Original` on the Mods page
  switches it off. Menus and the story movies keep their own rhythm. Heavy scenes may run slower.
- **Widescreen**: shows more of the level at the sides, 16:9 by default, up to 21:9; `4:3 (original)` on the Mods page
  switches it off. Menus and split screen stay 4:3. Story movies are enlarged to the full height of the screen without
  cutting anything off; `Movies in widescreen` switches that off. In a wide view the walls beside the camera that the
  original leaves out are drawn too; `Fill gaps beside the camera` switches that off. Both need the OpenGL renderer.
- **Steady Geometry**: walls and characters no longer jitter as the camera moves, and textures bend less. It is on by
  default; `Original` on the Mods page switches it off. It is tested with the OpenGL renderer only.
- **Right Stick Camera**: the right stick turns the view around Duke and tilts it. The view stays where you leave it, and
  Duke turns into it when he walks. Hold R1 to aim: the camera stands behind his shoulder, he stays in sight, and the
  right stick aims. Speed, inverted axes and the original aim view are options. The game's own analog movement on the
  left stick is on: walk at half tilt, run at full tilt.
- **Quick Controls**: Duke reacts about one and a half times as fast when he turns and aims. His full turning speed is
  unchanged. `Original` on the Mods page switches it off.
- **Select Weapon**: a short press of Select takes the next weapon. Hold Select to open the inventory page, which exists in
  single player only. `Original` on the Mods page opens the inventory at once, as on the PlayStation.
- **Full Models**: a few characters lose detail when they are far away in the original game. This keeps their full model.
  It is on by default; `Original` on the Mods page switches it off.
- **In-game menu, save states and launcher** in one look, drawn after the game's own green and yellow. F10 or Select + L3
  opens the menu with the settings of this port. F7 opens 12 save state slots with pictures. They are tested in windows
  with the OpenGL renderer; fullscreen and real controllers are not tested yet.
- The build uses `aot/overlays.json` to compile 25 overlays and one EXE function that the game patches at startup.
  In cold runs on levels 1, 2 and 5, all overlay calls and calls to that function ran natively through frame 4,200.
  Other levels remain untested.
- **No build kit has been released yet.**

# What is planned

Stable and complete first. Then more options, each with a switch back to the original look.
The game keeps its original feel. No AI art, no new effects, no new models, no official art and no online play.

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
├── VERSION                        base version, 0.1.0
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
dumps are not redistributed and no C derived from one may be committed. Future releases will use the bundled MIT OpenBIOS.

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
  planned for future releases.
- **[Duke Nukem: Time to Kill - Recompiled](https://github.com/MusicMonsterMod/duke-nukem-time-to-kill-recomp)**
  by MusicMonsterMod (MIT): its public notes on the level and collision formats. No code was copied.
- **[SDL3](https://github.com/libsdl-org/SDL)**, libchdr, zlib, libwebp, toml11, stb_image, xxHash, json11,
  TinyCC, the Python embeddable package (overlay toolchain) and the other libraries listed in
  [psxrecomp/THIRD_PARTY_ATTRIBUTION.md](psxrecomp/THIRD_PARTY_ATTRIBUTION.md).

# Disclaimer

The owner directs the work and uses AI for most of the code and analysis.
The owner tests builds before release. Nobody has tested a full playthrough yet.

This project has no connection to the game's makers or owners.
