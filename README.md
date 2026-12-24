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

## Building

These steps come from the development machine (Ubuntu 24.04 in WSL2) and have not been tried on a fresh one.
You need clang, CMake, Ninja, Python 3, [devkitPro](docs/INSTALL_DEVKITPRO.md) and
[XenonRecomp](https://github.com/hedge-dev/XenonRecomp) cloned to `~/XenonRecomp`.

```sh
./setup.sh && cd build/tree                      # puts the sources side by side
python3 disc_import.py <extracted data partition>
python3 nand_import.py "<Dolphin Emulator>/Wii"
cp private_disc/sys/main.dol .                   # check where your extraction put main.dol
./rerun_all.sh                                   # patch XenonRecomp, run the tests, translate the game
python3 tools/ppc_opt.py
PPC=ppc_opt 3ds/launcher/build_3ds.sh            # -> build/3ds/nsmbw.cia
3ds/launcher/make_sd.sh <SD card root>           # game files -> SD:/nsmbw/
```

Install the CIA with FBI. For sound, dump the DSP firmware once (Rosalina menu, Miscellaneous options).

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
| `tests/` | `./run_all_tests.sh` inside `build/tree` |
| `docs/` | [how the recompiler works](docs/RECOMPILER.md) |

## Credits

[XenonRecomp](https://github.com/hedge-dev/XenonRecomp), [devkitPro](https://devkitpro.org), [Azahar](https://azahar-emu.org)
and [Dolphin](https://dolphin-emu.org). Developed with Claude Code.

Not affiliated with Nintendo. New Super Mario Bros. Wii is a trademark of Nintendo.
