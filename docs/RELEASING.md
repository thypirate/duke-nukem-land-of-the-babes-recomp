# Releasing

Follow the [shared guide](https://github.com/thypirate/psx-port-common/blob/main/docs/RELEASING.md) with these changes.

## This port's values

The names the guide writes as `<PRODUCT>`, `<ENV_PREFIX>` and so on are in `packaging/port.env`.

| | |
|---|---|
| Disc | one: Duke Nukem: Land of the Babes (USA), SLUS-01002, one data track, no CD audio |
| Setup launcher | `DukeNukemLOTB.exe`, built with `-DDNLB_SETUP_HOST=ON` |
| Game | `Duke_Nukem_Land_of_the_Babes_Recompiled.exe` |
| Developer build folder | `build-aot` |

Part of the game's code is in 25 overlay files on the disc. `generate` compiles them ahead of time from the player's
disc (`aot/overlays.json`) into `generated/overlays_static*.c`. Like the rest of `generated/`, they never leave the
player's machine.

## No playtest zip

This port has no `scripts/release_zip.sh`, no `scripts/test_build.sh` and no `.githooks/`: skip those parts of the
guide. Check the working build first instead (it needs the disc and a BIOS, so it runs on the developer's machine only):

```bash
python scripts/smoke_boot.py                 # starts build-aot hidden and muted, checks for logos, movies or title
python -I port-common/tools/audit_exe.py build-aot/Duke_Nukem_Land_of_the_Babes_Recompiled.exe \
  --disc "disc/Duke Nukem - Land of the Babes (USA).bin" --against bios/SCPH1001.BIN
```

`audit_exe.py` compares every 32-byte run of the exe with the disc's data track and the BIOS. The exe is compiled from
translated code, so a match means that disc or BIOS bytes were copied into it: do not release that build.
It needs numpy.

## Kit test

Build the kit both ways: with `DukeNukemLOTB.exe`, and in another fresh folder with `Build_From_Disc.cmd`, the disc and
the BIOS named. Each build must reach the title and the menus, start a level, and load a save state it made itself.
The owner tests the kit and OKs it before anything is published.
