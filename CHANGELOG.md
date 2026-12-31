# Changelog

This file lists notable changes to the Duke Nukem: Land of the Babes port, for
players and contributors.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/).
Releases are build kits on the GitHub Releases page.

## [Unreleased]

### Added

- **Build kits.** Releases build the game on a player's PC from an owned disc.
  Windows uses `DukeNukemLOTB.exe` or `Build_From_Disc.cmd`; Linux and macOS
  use `build_from_disc.sh`. The build uses `aot/overlays.json` and keeps
  generated game C on the player's computer.
- **Smooth Motion.** Adds in-between pictures during play and in 3D scenes.
  It is on by default and uses the OpenGL renderer.
- **Widescreen.** 16:9 is the default; 4:3, 21:9 and fit-to-window are choices.
  Menus and split screen stay 4:3.
- **Steady Geometry.** Keeps walls and characters steadier as the camera moves.
- **Right Stick Camera.** Turns the view and aims with the right stick.
  Half-tilt left-stick movement walks and full tilt runs.
- **Quick Controls.** Duke turns and aims sooner after a button press.
- **Select Weapon.** A short Select press takes the next weapon. Holding Select
  opens inventory in single player.
- **Full Models.** Keeps distant characters on their full models.
- **In-game menu and save states.** F10 or Select + L3 opens the menu.
  F7 opens 12 save-state slots with pictures.
