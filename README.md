# New Super Mario Bros. Wii on New 3DS

A static recompilation of the Wii game for the New 3DS and New 2DS XL. The game's PowerPC code is translated to C++ and runs
with its own runtime for the Wii system calls, graphics (GX to citro3d), sound and input. It is not an emulator.

> **No game included.** You need your own dumped copy (USA, `SMNE01`). Never share extracted files, translated code or a
> built `.cia`: they contain the game.

| | |
|:-:|:-:|
| ![Title screen](docs/screenshots/title.png) | ![World 1 map](docs/screenshots/map.png) |
| ![Level](docs/screenshots/level-hills.png) | ![Level with coins](docs/screenshots/level-coins.png) |

*Captured in the Azahar emulator from the 3DS build. Game graphics © Nintendo.*

## Status

Work in progress. Numbers are from a New 2DS XL with an earlier build (CIA 43 / 44):

| | |
|---|---|
| Picture, sound, saves, controls, tilt | working |
| Early levels | close to 60 FPS |
| Heavy scenes | slower, e.g. 27 FPS at the fish school in 1-4, 36-45 in World 2 |
| Newest changes (CIA 45) | tested on PC and in Azahar, not on hardware yet |

The old 3DS and 2DS are not supported.

## Get it running

**You need:** a New 3DS or New 2DS XL with Luma3DS and FBI, your own game in [Dolphin](https://dolphin-emu.org), and Ubuntu
(on Windows: WSL2).

**1. Install the tools** (once)

```sh
sudo apt install git clang gcc g++ cmake ninja-build python3
```

Also [devkitPro](docs/INSTALL_DEVKITPRO.md) with `3ds-dev`, and
[makerom](https://github.com/3DSGuy/Project_CTR/releases) in your PATH.

**2. Extract your game.** In Dolphin: right-click the game > Properties > Filesystem > Data Partition > Extract Entire Partition.

**3. Build**

```sh
git clone https://github.com/SonWauWau/nsmbw-new-3ds && cd nsmbw-new-3ds
./build.sh <extracted partition> "<Dolphin Emulator>/Wii" <SD card>
```

That makes `nsmbw.cia` and copies the game files to the SD card. Install the CIA with FBI.

For sound, once: Rosalina menu (L + Down + Select) > Miscellaneous options > Dump DSP firmware.

*The script was run from a clean copy on the development machine, not yet on a second computer.*

## Controls

| 3DS | Game |
|---|---|
| D-pad, circle pad | move |
| A, B | jump, OK |
| X, Y | run, back |
| R | shake (spin) |
| Tilt the console | tilt platforms |
| START | pause |
| START + SELECT | stop |

## Layout

| Folder | What is in it |
|---|---|
| `runtime/` | Wii system, graphics, sound and input code |
| `recompiler/` | XenonRecomp patches, analysis, REL linking, data import |
| `3ds/` | 3DS launcher, shaders, CIA build |
| `tools/` | profiling, optimizer, test helpers |
| `tests/` | run `./setup.sh`, then `./run_all_tests.sh` in `build/tree` |
| `docs/` | [how the recompiler works](docs/RECOMPILER.md) |

## Credits

[XenonRecomp](https://github.com/hedge-dev/XenonRecomp), [devkitPro](https://devkitpro.org), [Azahar](https://azahar-emu.org)
and [Dolphin](https://dolphin-emu.org). Developed with Claude Code.

Not affiliated with Nintendo. New Super Mario Bros. Wii is a trademark of Nintendo.
