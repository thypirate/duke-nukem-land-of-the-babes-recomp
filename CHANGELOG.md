# Changelog

This file lists notable changes to the Duke Nukem: Land of the Babes port, for
players and contributors.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/).
Releases are build kits on the GitHub Releases page.

## [Unreleased]

### Added

- The launcher tells you when a new version is out. It asks GitHub at most once a day and downloads nothing. You can
  turn it off under Settings, General.

## [0.1.1] - 2027-01-01

### Fixed

- **Black gaps beside walls.** In widescreen, a wall close to the camera could
  be drawn too small and leave a black area next to it. It now has its full
  shape. Needs OpenGL.

## [0.1.0] - 2027-01-01

First release.

### Added

- **Build kits.** Build from your disc with `DukeNukemLOTB.exe` or
  `Build_From_Disc.cmd` on Windows, or `build_from_disc.sh` on Linux and macOS.
  The game code made from your disc stays on your PC.
- **Smooth Motion.** Up to 60 pictures a second in play and 3D scenes. On by
  default; needs OpenGL.
- **Widescreen.** See more of the level: 16:9 by default, with 4:3, 21:9 and
  fit to window as choices. Menus and split screen stay 4:3.
- **Steady Geometry.** Steadier walls and characters as the camera moves.
- **Right Stick Camera.** Turn and aim with the right stick. Walk at half tilt
  of the left stick and run at full tilt.
- **Quick Controls.** Duke turns and aims sooner after a button press.
- **Select Weapon.** A short Select press takes the next weapon. Holding Select
  opens inventory in single player.
- **Full Models.** Keeps full models for characters that lose detail at a
  distance in the original game.
- **Clean Climbing.** Keeps Duke in front of the fence he climbs. In the
  original game the wire can cover parts of him.
- **In-game menu and save states.** F10 or Select + L3 opens the menu.
  F7 opens 12 save state slots with pictures. Save states load only in the
  build that made them; memory cards always carry over.

### Known limits

- Nobody has finished a full playthrough yet.
- Level 11 can run a little below 60 pictures a second.
- The story movies keep their 15 pictures a second.
- VSync is off by default so that buttons respond sooner. If the picture tears,
  turn VSync on in the display settings.
- The port does not shorten loading from the disc. From the main menu to
  the opening of level 1 it takes 16 to 17 seconds.
- Not tested yet: a real second controller, fullscreen, the Software and
  Vulkan renderers, and the game on Linux and macOS.
