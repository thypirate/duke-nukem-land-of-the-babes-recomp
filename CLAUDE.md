# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## What this repo is

A static-recompilation project for **Duke Nukem: Land of the Babes (USA), SLUS-01002** (one disc, 2000, n-Space and
Infogrames with 3D Realms), built on the [PSXRecomp](https://github.com/mstan/psxrecomp) framework (PolyForm
Noncommercial 1.0.0). Its features are Smooth Motion,
widescreen, Steady Geometry, the right-stick camera, quick controls, weapon change with Select, full models and
clean climbing. Its goals, in order:

1. **Understand** how the shipped game works (boot EXE, `ZOVR` overlays, level data, loader, main loop) from the
   original bytes. Findings go to `scratchpad.md` with addresses and evidence.
2. **Reproduce and test**: recompile it with PSXRecomp, check the native build against the Beetle PSX reference
   running the same disc.
3. **Keep the original feel.** Stable and complete first. Then 60 fps, widescreen and other options, each with a
   switch back to the original look.

The layout is PSXRecomp's New Project Layout: game code and config at the root, `psxrecomp/` as a submodule on the
owner's fork `thypirate/psxrecomp`, branch `main`, and `recomp-ui/` (the launcher) on the fork
`thypirate/recomp-ui`, branch `master`. The repository is `thypirate/duke-nukem-land-of-the-babes-recomp`.

Other ports use other engines. Their framework work, build recipe, launcher and release process carry over; their
hook sites, byte patterns and addresses do not.

## Status

On 1 January 2027: playable on Windows. The newest release is 0.1.1, as build kits only.

- The training level, levels 1 to 14 and the six arenas start and run on Windows. The owner has played parts, not a full
  playthrough.
- All eight option packages are on by default. Builds with and without the framework's speed switches run exactly alike.
- In play, the interpreter handles no overlay code, only seven known addresses in the EXE.
- Most levels update about 30 times a second, versus about 20 in Beetle PSX. Compiled code is charged fewer cycles
  (`PSX_NATIVE_CPU_SPANS`); the owner keeps this. Level 11 can run a little below 60 pictures a second in 0.1.0.
- The Windows build kit is tested with the disc. The release workflow passes for all three kits, but GitHub has no disc:
  nobody has built the game from the Linux or macOS kit. Also not tested: RecompLauncher, a real second controller,
  fullscreen, and the Software and Vulkan renderers.

## Smooth Motion

`src/dnlb_smooth.c` (plugin), `src/dnlb_blend.h` (calculations), option package `dnlb.enhancement.smooth-motion`.

- The game runs its logic once per update and then calls Draw 0x800CAC94. The hook there first makes one extra picture,
  with cameras, players and objects halfway between this update and the last one, and puts the game state back.
- Each picture then takes one field instead of two. That needs `[timing] guest_cycle_scale`, which the plugin opens only
  outside Flip.
- No extra picture on pages and right after a load.
- The logic step draws messages and hints before Draw, into the picture that is flipped first. The plugin copies those
  packets into the second picture too. Without that the texts flicker, for example the weapon name while L1 is held.
- Scenes made with the 3D engine (the opening of level 1) have their own loop, 0x800B0900, and never call Draw. The disc
  delivers camera, positions and the rotation of every limb 18.75 times a second. The hook at the world renderer
  0x8004BB28 (return address 0x800B0A3C) draws up to three extra pictures per scene frame, a third of the way each. A camera
  jump or a turn of more than about 20 degrees is a cut and is not blended. The hook at 0x800AFFFC opens the CPU gate
  after the wait for the disc.
- The plugin closes the gate after two fields without a new picture. The game then waits for the disc in a loop, and with an
  open gate that loop costs the PC eight times the work: at the start and end of a scene the game ran at 7 to 20 fps, and
  the sound broke up.
- A skeleton (pointer at character +60) has the number of limbs in its first byte and the limbs from +68 on, 40 bytes
  each, with the rotation as four words at +4. Duke's limb matrices come from 0x800403CC, the others' while they are drawn.
- The story movies are video at 15 pictures a second. This method cannot make them smoother.
- A change of `mod_function_entry_funcs` in `game.toml` needs `generate` and a rebuild.
- Test without the disc, in the project folder:

```bash
clang -std=c11 -O1 -Wall -Wextra -Werror -Ipsxrecomp/runtime/include -Isrc tests/dnlb_smooth_test.c -o build-win/dnlb_smooth_test.exe
build-win/dnlb_smooth_test.exe
```

## Widescreen

`src/dnlb_widescreen.c` (plugin), option package `dnlb.enhancement.widescreen`: 4:3, 16:9 (default), 21:9 or fit to window.

- The game leaves out everything outside its view rectangle (0x8010B558). The hook at the world renderer 0x8004BB28
  widens it, and the first routine after the world (0x800549E0) or Flip puts it back, so the HUD keeps its place.
- Only a full single-player view is widened, with its pause page. Split screens and menus stay 4:3.
- Movies, option `movie_fit` (framework function `psx_mod_set_movie_fit`): the story movies are 320x208 in a 320x240
  24-bit picture. "full" enlarges them until they reach the top and bottom, which is 87 % of the width at 16:9. Filling
  the width would cut off 13.5 % of the height. The logos are 320x240 and keep their size. `DNLB_MOVIE_FIT=original`
  switches it off for test runs. The `CINEPAKx.BIN` files are not movies: the 3D engine draws those scenes.
- The wide view costs the game more CPU time, so the plugin opens the `guest_cycle_scale` gate for the world draw. When
  Smooth Motion already holds the gate open, it stays open.
- Inside the world draw the game can wait for the GPU: routine 0x80013C08, called by both renderers when the packet memory
  is full. The plugin closes the gate for that wait and opens it again behind it (0x80013C7C). With an open gate the wait
  costs the PC eight times the work: level 11 ran at 26 fps without Smooth Motion.
- While the game loads, the last picture stays on screen and no world is drawn. The plugin then keeps the shape of that
  picture (`psx_mod_set_retained_scene_predicate`). Without it the picture fell back to 4:3 at the start and end of a
  scene. The shape ends when Flip shows a picture without a world, or when another routine than Flip shows a picture (hook
  at PutDispEnv 0x8005C700).
- An option change needs a restart of the game.
- Near clip, `src/dnlb_near_clip.c`, option `fill_gaps`: the game leaves out a room wall when one corner is behind the
  camera, which shows as a black area at the side of a wide view. The hooks at the room renderer's tests (0x80011FE0
  triangle, 0x80012100 quad) answer "draw" for such a wall, and the hook at the link routine (0x80012344) gives the
  framework its true corners. The wall goes into draw order slot 0x7FE, behind everything, so it only fills empty
  areas. The mark on its packet is taken off at the Flip after it is shown, or a later normal polygon at that address
  could be missing.
  A near wall with all corners in front of the camera is drawn by the game, but with corners pulled in by the screen
  limits, so it was too small and left a black gap beside it. The same hooks give it its true corners, in one piece. It
  keeps the game's draw order slot: in slot 0x7FE the rooms behind it would show through. Without OpenGL clipping the
  game's own version stays. Rooms only, not objects. OpenGL renderer only. `DNLB_NEAR_CLIP=0` switches it off for test runs.
- In a mod manifest the default of a boolean option must be a string: `default = "true"`. A bare `true` counts as off.
- Test without the disc: the two commands above with `dnlb_widescreen_test` and with `dnlb_near_clip_test`.

## Steady Geometry

`src/dnlb_geometry.c` (plugin), option package `dnlb.enhancement.geometry`: `steady` (default) or `original`.

- The console rounds every corner to a whole pixel. The hooks 0x800101E8 (objects) and 0x80011EA8 (rooms) keep the exact
  corners when the game stores them in its table. The link hooks 0x8001070C (objects) and 0x80012344 (rooms) attach them
  to the finished packet.
- It uses the light tracking of the framework (`pgxp_set_manual_transport`). The general tracking costs 60 to 77 % more
  CPU time here, and the near clip switches it off.
- The game splits close room walls into 4 or 16 pieces, in the packets after the whole wall. The plugin works out the
  corners of the pieces from the exact corners of the wall.
- A polygon at the screen limit (-1024 or 1023), or larger than 1023x511, stays rounded. With exact corners the framework
  would draw it in full size: in level 5 a beam at the camera then covered the picture.
- Flip only sets a mark. The first hook of the next picture removes the points of the picture before the last one.
- Thin dashed lines between some walls belong to the game. They are there with `original` too.
- A change of `mod_instruction_sites` in `game.toml` needs `generate` and a rebuild. `DNLB_GEOMETRY=0` switches the plugin
  off for test runs.
- Test without the disc: the two commands above with `dnlb_geometry_test`.

## Right Stick Camera

`src/dnlb_camera.c` (plugin), option package `dnlb.enhancement.right-stick-camera`: `mode`, `speed`, `invert_x`, `invert_y`,
`aim_view`.

- The game ignores the right stick in normal play. The hook at the camera routine 0x8004E394 (a0 camera, a1 player) adds
  an offset to the player's follow angles (player record 0x800E9D00 + 0x96C per player, yaw +0x890, pitch +0x892). The hook
  at its end, 0x8004EA30, puts the angles back. The game does its own wall test.
- The view stays where the stick left it. When the left stick or a direction button is used, Duke's heading (+0x1C, target
  +0x24) takes over half of the offset per update, so he walks into the view and the view does not move.
- Option `aim_view`, `shoulder` (default) or `original`: in the aim view (byte +0x24A = 1, R1) the hook puts its own look
  point (+0x84) and eye point (+0x94) into the camera record during the camera routine. The right stick turns Duke and his
  aim direction, a vector at +0x120 with a copy at +0x140.
- The game draws Duke see-through while he aims, for two reasons. 0x80022CE0: he is closer than 1024 to his camera.
  0x80022D70: the mark 0x200000 in the word at +0x240. The hooks there change only the register, in the shoulder view.
- `[controller] default_mode = "analog"`: the game has its own analog movement and needs an analog pad for it.
- No mouse control in this port (owner, 30 December 2026).
- The debug server's `set_input` with `port: 2` moves no stick, so pad 2's stick needs a real controller to test.
- A change of the hook lines in `game.toml` needs `generate` and a rebuild. `DNLB_CAMERA=0` switches the plugin off
  for test runs.
- Test without the disc: the two commands above with `dnlb_camera_test`.

## Quick Controls

`src/dnlb_response.c` (plugin), option package `dnlb.enhancement.response`: `quick` (default) or `original`.

- The game moves Duke's heading, aim height and lean a quarter of the way to their target per update, in the routine
  0x8002D47C (a1 divisor). The hook there sets the divisor to 3 for three callers in 0x8009B300.
- The turn settings at 0x80072868, 0x8007286E and 0x8007287A hold the time to full speed, the first speed and the full
  speed. Quick takes two thirds of the time and one and a half times the first speed. The full speed stays the same.
  Twice as fast was too much for the owner (30 December 2026).
- The settings are in the game's RAM and so in its savestates. The hook checks them at every update, also with `original`.
- A change of the hook line in `game.toml` needs `generate` and a rebuild. `DNLB_RESPONSE=0` switches it off for test runs.
- Test without the disc: the two commands above with `dnlb_response_test`.

## Select Weapon

`src/dnlb_select.c` (plugin), option package `dnlb.enhancement.select-weapon`: `weapon` (default) or `original`.

- The routine 0x80082194 (a0 player) runs once per player inside Draw 0x800CAC94, so also for the extra picture of Smooth
  Motion. The plugin does nothing there (`dnlb_smooth_extra_picture`), because what Draw changes in it is put back.
- The hook at that routine watches the state of Select (pointer table 0x801091A8). A press shorter than 18 fields (0.3 s)
  takes the next weapon when Select is released.
- The next weapon is found with the game's own routines, as in its quick bar (Circle): owned (player +0x308, 8 bytes per
  weapon) and usable (0x800362C0). The chosen weapon goes to +0x47E, and bit 4 of the word at +0x240 asks for the draw.
- An animation can forbid the change (table 0x8006E1AC, bit 0x20). The plugin asks again until the animation ends.
- The hook at 0x80082408 (`andi s1,v0,3`) answers the game's question whether Select was just pressed. It says yes after
  18 fields, once. The game opens the inventory page with one player only.
- L3 or Start during the press cancels it: Select + L3 opens the menu of this port.
- A change of the two hook lines in `game.toml` needs `generate` and a rebuild. `DNLB_SELECT=0` switches it off for test
  runs.
- Test without the disc: the two commands above with `dnlb_select_test`.

## Full Models

`src/dnlb_full_models.c` (plugin), option package `dnlb.enhancement.full-models`: `full` (default) or `original`.

- The routine 0x80041600 (a0 character) runs once per character and update. It reads the type record (0x8004F9CC): model
  ids at +16, +18 and +20, limits at +22 and +23, in units of 1024. Beyond a limit plus 256 it takes the next model.
- The distance is the halfword at character +0x25C. The hook at the start sets it to 0, so the game itself goes back to the
  full model. The hook at the end, 0x80041744, puts the distance back. The current model is in bits 27-28 of character +20.
- Five characters have simpler models, in the training level, levels 1, 2, 3, 5, 10 and 14 and arena 30. Objects and rooms
  have none.
- A change of the two hook lines in `game.toml` needs `generate` and a rebuild. `DNLB_FULL_MODELS=0` switches the plugin
  off for test runs.
- Test without the disc: the two commands above with `dnlb_full_models_test`.

## Clean Climbing

`src/dnlb_climb.c` (plugin), option package `dnlb.enhancement.climb`: `front` (default) or `original`.

- The game sorts a polygon by its middle. A fence panel is much larger than a limb, so the wire can cover Duke. The same
  happens with every option of this port off.
- The object renderer 0x80010000 draws one model. When it returns to 0x80023104, the model is a limb and s4 is the
  character's record. The hook at 0x8001070C then takes 16 places off the depth in s5.
- This happens only for players 1 and 2, only while the halfword at player +0x17C is not -1 (he holds on to a surface),
  and only when the camera of that view is on his side of the surface.
- A change of the hook line in `game.toml` needs `generate` and a rebuild. `DNLB_CLIMB=0` switches the plugin off for test
  runs.
- Test without the disc: the two commands above with `dnlb_climb_test`.

## Game menu, save states and launcher

`src/dnlb_game_menu.c` registers the look `duke_nukem` from `port-common/menu/` (`look_duke_nukem*.cpp`, font Michroma).

- The rows of the pages Game and Controls, and "Steady Geometry", "Far characters" and "Duke on a fence" on the page Graphics, are in `dnlb_game_menu.c`.
  Their package, feature, option and value ids must match `mods/preloaded/packages/`. All other rows come from
  `port-common/menu/menu_look.cpp`.
- "Steady Geometry" names the key `graphics.pgxp`. So it takes the place of the common row "PGXP precision".
- The owner approved the design on 30 December 2026. Everything is drawn from plain shapes, with no game art.
- A change of the look goes into `thypirate/psx-port-common`, on its own branch. Push that repo before this one.
- `port-common/tests/menu_preview.sh` draws every screen as a picture, without the game.
- The launcher keeps recomp-ui's own boxes and texts. Its brand mark, controller and memory card pictures are original art
  since recomp-ui 65d1b18. Never go back to an older pin: those pictures show Sony marks.

## Disc facts

- One data track (MODE2/2352), 300,941 sectors, 707,813,232 bytes. No CD audio. 445 files. The checksums are in
  `game.toml`.
- Boot EXE `SLUS_010.02`: load address 0x80010000, text size 0x67800, entry 0x80059A64.
- The game supports one or two players. The main menu has New Game, Training, Dukematch, Load Game and Options.
- The game draws 512x240 in the menu and in the level that was seen.
- Level data: `LEVELxx.BIN` (rooms, portals, geometry), `LEVELxx.COL` (collision), `LEVELxx.TBX` (textures).
  The formats of `.BIN` and `.COL` match the public notes on *Duke Nukem: Time to Kill*, an earlier game of the same
  studio: all 23 `.COL` files and all 23 `.BIN` files parse with them. The frame loop and the camera and player
  records have the same design at other addresses, so it is most likely the same engine. Not compared: the player's
  animation, deltas and states. **No address from Time to Kill applies here.**

## Overlays

Most game code is in overlays, in the folder `ZOVR`: 25 files at two fixed addresses.

- Slot 0, 0x800771F8: `GAME.OVR` (513,660 bytes, most of the game), `MENU.OVR` or `MOVIE.OVR`.
- Slot 1, 0x800F4878: the level's `LEVELxx.OVR`, or `BASEOVR.OVR` when a level has no file of its own.
- Loader: slot table 0x80015D8C, read routine 0x800448F0, load by index 0x80044990, load by level number
  0x80044A30. Index of the loaded file: 0x800703C8 + 2 * slot.
- `GAME.OVR` calls level code through three tables, with the level number (0x8006E1A4) as the index: 0x800E7534,
  0x800E75B4, 0x800E7638.
- `[runtime] overlay_region_floor` is not set. A test on 29 December 2026 showed no gain from it.
- `aot/overlays.json` is made from the disc files by `tools/make_overlay_list.py`. Change the script, not the list.
  `tests/test_make_overlay_list.py` tests it with made-up data.
- The game patches its own EXE code. The start-up routine 0x80017254 always changes two words, 0x8005F104 and
  0x8005F108. The list declares both as `runtime_patches` and adds a dispatch entry at 0x8005F104.
- The routine 0x8004F53C rewrites ten more words, at 0x8005B144 and 0x8005B62C to 0x8005B64C. Two of them depend on its
  arguments, so the list does not declare them. The interpreter still handles that code.

## Windows build (primary)

Native build with the retcomm `cmake-clang-v1` pack (llvm-mingw clang 22, UCRT; ships cmake, ninja, zlib, SDL3 and
Python 3.12). Work in Git Bash and source the pack's `env.sh` first in every shell: Git Bash puts its own
`/mingw64/bin` ahead of the toolchain, and a foreign `libstdc++`/`libc++` DLL makes tools exit non-zero with no
output (`psxrecomp/docs/WINDOWS_TOOLCHAIN_TRAPS.md`). Use the pack's `python` (or `py -3`); a bare `python` or
`python3` outside it is the Microsoft Store stub.

```bash
source ~/.local/share/retcomm/toolchains/cmake-clang-v1/latest/env.sh
./psxrecomp/tools/ci/build_emitters.sh --build-dir build-win-recompiler
export PSXRECOMP_GAME="$PWD/build-win-recompiler/psxrecomp-game.exe" PSXRECOMP_BIOS="$PWD/build-win-recompiler/psxrecomp-bios.exe"
python psxrecomp/psxrecomp_cli.py generate --config game.toml --project-root . \
  --disc "disc/Duke Nukem - Land of the Babes (USA).cue" --bios bios/SCPH1001.BIN
python psxrecomp/psxrecomp_cli.py rebuild --config game.toml --project-root . --build-dir build-win --no-pgo
build-win/Duke_Nukem_Land_of_the_Babes_Recompiled.exe
```

- `--bios` on `generate` builds the retail BIOS backend, needed for the full LLE boot.
- For a first build or after `generate`, use `rebuild`, not a bare `cmake --build`: only `rebuild` stages
  `overlay_toolchain/`, without which overlay gaps stay interpreted.
- Export `PSXRECOMP_GAME`/`PSXRECOMP_BIOS` so the CLI never picks stale emitters from another build folder.
- CMake caches hold absolute paths: after moving the project, delete the build folders and rebuild.
- Symlinks need admin on Windows, so `disc/` and `bios/` hold copies of the user's dump and BIOS.
- Don't switch branches in a checkout while a build runs in it.
- Build choices: `MAX_PLAYERS 2` and the PGXP build flavor are on from the start, because both are part of the
  savestate format. PGXP does nothing until a mod switches it on. `generated/` is never committed.
- The CMake option `DNLB_FAST_CODE` (on) turns on three framework speed switches: `PSX_DIRECT_GUEST_MEMORY`,
  `PSX_NATIVE_STATIC_CALLS` and `PSX_NATIVE_TAIL_CHAINS`. They are part of the savestate format too: a build without
  them refuses the savestates of a build with them, and the other way round. They need the generated game C, so the
  setup build without it leaves them off.

## Test runs

- Release builds open the debug TCP server only with `PSX_DEBUG_SERVER=1`. It takes one JSON command per
  connection. Runtime flags: `--headless`, `--no-launcher`, `--bios`, `--disc`, `--debug-port`; there is no
  `--help`, and an unknown flag launches the game. `PSX_BIOS_HLE=0` gives the full LLE BIOS boot.
- **Ports: this project uses 5200-5299.** Codex 5250-5269, Copilot 5270-5279, OpenCode 5280-5289; Claude uses the
  rest. Other ports: Spider-Man 4900-4999, Circuit Breakers 4800-4899, Porsche Challenge 4700-4799, SF1 4600-4699,
  SF2 4500-4599, SF3 43xx/44xx on this PC. Give each agent or worktree its own port, and check that the listener is
  the process you started.
- **Muted, controller-blocked test runs.** Set `SDL_AUDIO_DRIVER=dummy` and `SDL_AUDIODRIVER=dummy`, and block a
  connected pad from feeding hidden runs: `SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS=0 SDL_XINPUT_ENABLED=0
  SDL_JOYSTICK_RAWINPUT=0 SDL_JOYSTICK_HIDAPI=0 SDL_JOYSTICK_WGI=0 SDL_DIRECTINPUT_ENABLED=0
  SDL_JOYSTICK_DIRECTINPUT=0 SDL_JOYSTICK_GAMEINPUT=0`.
- At most two copies of the game at once. Only stop processes you started.
- The run report (`psx_last_run_report.json` beside the exe) has `overlay_loader.disp_native` / `disp_interp`: the
  quick measure of how much game code ran interpreted. Read it from a default (HLE) boot: a full LLE boot counts
  mostly BIOS kernel code. `screenshot_file` (`path`) saves the native frame.
- For headless runs add `internal_resolution = "1x"` under `[video]` in the `game.toml` of a copied run folder
  (the key is not there by default): about 5 times faster than the 4x default.
- `press` takes `port: 2` and `connected: 1`, which plugs in a second pad for two-player tests.

## Beetle PSX reference

The Beetle PSX reference is set up on the owner's PC, in `analysis/oracle` (gitignored, with the framework's patches). The
driver is `analysis/tools/beetle_run.py`. `psxrecomp/beetle-psx` is a junction to it: remove the junction with `rmdir`
before you delete the folder.

## Layout

- `disc/` and `bios/` (gitignored): the disc's `.cue` and `.bin` dump, the boot EXE the probe extracted, and
  `bios/SCPH1001.BIN`.
- `game.toml`, `game_options.toml`, `catalog_identity.json`, `disc_probe.json`, `.recomp.json`, `seeds/`,
  `symbols.toml`, `psx_symbols.h`, `codegen_setup.c`, `codegen_setup.h`, `CMakeLists.txt`: title config,
  scaffold-generated; edit by hand as evidence comes in. `game_options.toml` has no entries yet.
- `framework_pins.txt`: scaffold snapshot of the framework pins. Submodule gitlinks are authoritative; bump
  submodules deliberately and record why in `scratchpad.md`.
- `tools/sync_symbols.py`: syncs `symbols.toml` into `psx_symbols.h`.
- `generated/` (gitignored): recompiled game C, produced locally from the player's own disc. Never committed,
  never hand-edited.
- `mods/preloaded/`: option packages for the launcher's Mods page.
- `src/`: the plugins of this port. `tests/`: tests that need no disc.
- `assets/`: the app icon, drawn by `tools/icon/draw_icon.py` (see `assets/ICON_SOURCE.md`).
- `packaging/`: the build kit's values (`port.env`), build options and player texts. `scripts/`: thin wrappers around
  `port-common/kit/`, the boot test (`smoke_boot.py`) and the savestate library (`make_level_saves.py`).
- `psxrecomp/`: the framework (submodule: `thypirate/psxrecomp`, branch `main`).
- `recomp-ui/`: the launcher (submodule: `thypirate/recomp-ui`, branch `master`).
- `port-common/`: shared code of these ports (submodule: `thypirate/psx-port-common`, MIT, branch `main`). This port uses
  the menu and the build kit scripts from it.
- `VERSION`: the version of the newest release, and the only version source.
- `LICENSE`: MIT for this port's own code. `LICENSE-PolyForm.md`: the files from the PSXRecomp project template,
  under the PolyForm Noncommercial License 1.0.0.
- `scratchpad.md`, `plan.md` (local, gitignored): running notes and next steps.
- `docs/` holds the release and test guides. `CHANGELOG.md` lists player-facing changes.

## Build kit

- Kit names and disc details live in `packaging/port.env`. Run `python -I -B tests/test_kit_values.py` after edits.
- The build flavor is `packaging/kit/cmake_options.txt`. It is shared by the player scripts,
  setup launcher and Windows kit cache.
- After a change to the options or to a path that uses them: `python scripts/check_kit_options.py`.
- To build a Windows kit, follow `port-common/docs/RELEASING.md`, "The kit": setup launcher, a kit without it, the kit
  cache, then the full kit, in this order. Test it with a real disc.
- The speed switches (`DNLB_FAST_CODE`) check the generated game code when CMake configures. So the stand-in files in
  `port-common/kit/build_kit_cache.sh` must satisfy both `psx_static_calls.cmake` and `psx_direct_guest_memory.cmake`.

## Rules

- **Never commit** disc images, the BIOS, files extracted or unpacked from the disc, runtime dumps, savestates,
  `generated/`, `evidence/`, `analysis/`, build trees, zips, `scratchpad.md`, `plan.md`, `why.md` or
  `SKILL-FEEDBACK.md`. Committed paths are repo-relative, never absolute.
- **Framework rules apply** (`psxrecomp/CLAUDE.md`): faithful core over per-game hacks, no printf debugging or log
  files (use the debug server), unknown is acceptable, guessing is not. `psxrecomp/AGENTS.md` (Beads, `F:/` paths)
  is the upstream author's machine setup and does not apply here. Framework fixes go only to the fork
  `thypirate/psxrecomp`, on their own branch with a PR into `main`, never upstream, never as patch files here.
- **Evidence over inference.** A finding cites an address plus a debug-server observation or a disassembly
  reference; mark each line O (observed) or I (inferred). Anything else is an open question.
- **Same feel.** Stable and complete first; options come later, each with a switch back to the original look.
  Features clean up or smooth what the game already shows. No new effects, no AI art or upscales, no new models,
  no online play, no change to how the game plays. No official art (logo, cover, box art) in the repo, README or
  builds.
- **Roles.** Claude and Codex plan and review. Only Codex refines. GitHub Copilot, OpenCode, Claude and Codex can
  implement. The owner tests and gives every OK for a commit, push, merge or release. Copilot and OpenCode get no
  disc data: Claude does all work that needs the disc and writes the facts into the brief.
- **Branches and commits.** Every fix, feature or chore gets its own new branch from `main`. Commit only after the
  owner has tested and OK'd the change; push and open PRs only when asked (push the fork first when the submodule
  pointer moved). Subjects `feat: …`, `fix: …`, `chore: …`; the body says why and gives the evidence. Commits use
  the GitHub noreply address. PRs are merged with merge commits; afterwards, offer to delete the branch.
- **Non-commercial use only.** Players supply their own disc and BIOS.

## Conventions

- `scratchpad.md` (local) is the running log: baseline facts, findings, decisions, open questions, and a "Session
  handoff" at the top. `plan.md` (local) holds the phases and the next steps. Read both first; update both after
  every change or decision.
- **Agent skills.** Load `ps1-recomp` before PSXRecomp work. It is a copy from `thypirate/psx-recomp-skills` in
  `.claude/skills/` and `.agents/skills/` (gitignored). Re-copy it after each skills release. A new worktree doesn't
  get it from git, so copy it in too, and name it in every Codex brief.
- Python that reads disc data runs with `-I`; extractor output goes in `analysis/`, never next to scripts.
