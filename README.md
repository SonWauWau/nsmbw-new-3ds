# New Super Mario Bros. Wii on the New 3DS

A static-recompilation port: the game's PowerPC code is translated to C++ and built for the New 3DS / New 2DS XL, with its own
runtime for the Wii system calls, graphics (GX to citro3d), sound and input. You need your own dumped copy of the game.
**No game data or translated code is in this repository.**

| | |
|:-:|:-:|
| ![Title screen](docs/screenshots/title.png) | ![World 1 map](docs/screenshots/map.png) |
| ![Level](docs/screenshots/level-hills.png) | ![Level with coins](docs/screenshots/level-coins.png) |

*Captured in the Azahar emulator from the 3DS build. Game graphics © Nintendo.*

**Status:** work in progress. CIA 44 ran on a New 2DS XL without a crash, some scenes below 60 FPS.
CIA 45 (faster) has not been run on hardware yet.

---

# NSMBW 3DS port: Wii support for a XenonRecomp fork

Everything the recompiler side needs to turn a Wii `main.dol` (+ RELs) into C++, and the tools to
check the result against Dolphin. `./run_all_tests.sh` runs every suite (all pass).

**What the tests prove:** the code matches independent reference implementations (Python encoders,
interpreters and relocators written separately from the C), and the fork patch applies, compiles and runs
against a mock built from upstream XenonRecomp's real source lines.
**What they don't prove:** that my reading of Broadway/CodeWarrior matches hardware, or that the patch
applies to today's upstream. Dolphin validation (below) is the real test.

## Pipeline

1. **Patch + build the fork.** `git clone --recursive https://github.com/hedge-dev/XenonRecomp`, then
   `python3 apply_wii_patch.py XenonRecomp`, then build with clang + CMake as upstream says.
   The script stops without writing anything if an upstream line it anchors on has changed.
2. **Prelink the RELs** at fixed addresses (see "RELs"): `rel_prelink layout.txt out/`
3. **Analyse:** `wii_analyse main.dol --modules out/modules.toml --switch wii_switch_tables.toml --functions wii_functions.toml`
4. **Recompile:** copy `wii_config.example.toml`, paste the functions list, then
   `XenonRecomp wii_config.toml XenonUtils/ppc_context.h`.
5. **Build the game:** generated sources + `XenonUtils/wii/*.c`, with `XenonUtils` on the include path.
   For 3DS use `-DWII_PS_FAST_MADD`, never `-ffast-math`.
   At startup: `wii_mem_init(mem1, mem2)` and `wii_funcs_init_from_mappings(PPCFuncMappings)`.
6. **Validate against Dolphin** (see "Validation").

## Subtasks

| Subtask | Files |
|---|---|
| Fork + baseline | `apply_wii_patch.py`, `dol_image.h/.cpp`, `wii_config.example.toml` |
| DOL input | `wii_dol.h/.c`, `dol_dump.c` |
| Memory map | `wii_mem.h/.c` (MEM1, MEM2, mirrors, locked cache 0xE0000000, MMIO hooks) |
| Broadway instructions | `wii_ps.h`, `wii_ps_emit.h/.cpp` |
| Control flow + ABI | `wii_funcs.h/.c`, `wii_analyse.cpp`, `wii_hle.h/.c`, CodeWarrior ops in `wii_ps_emit.cpp` |
| RELs | `wii_rel.h/.c`, `rel_prelink.c`, `wii_rel_runtime.c` |
| Dolphin validation | `wii_validate.h`, `wii_validate_main.cpp`, `memdiff.cpp` |

### What apply_wii_patch.py changes
- `ppc_context.h`: includes the Wii runtime (memory macros, indirect-call lookup), turns `f0-f31` into
  paired-single `WiiPS`, adds `gqr[8]`, adds 32-bit ARM FPSCR support, and adds GCC fallbacks for the
  clang-only `__builtin_assume`/`__builtin_debugtrap`
- `recompiler.cpp`: loads `.dol` (+ modules), makes `.pdata` optional, hooks `wii_emit` in front of the
  Xenon instruction switch (mid-asm hooks still work), and makes jump tables switch on `.u32`
- `recompiler_config.*`: new `wii_modules_path` key. `CMakeLists.txt`: builds the Wii sources

### Instructions the emitter takes over from XenonRecomp
- **Paired singles:** every `ps_*`, `psq_l/lu/lx/lux/st/stu/stx/stux`, `dcbz_l`
- **Single precision:** `fadds fsubs fmuls fdivs fres fmadds fmsubs fnmadds fnmsubs frsp lfs lfsu lfsx lfsux`
  (on Broadway these write both slots)
- **CodeWarrior ABI:** `lmw stmw lswi stswi`, all 8 CR logical ops (`crxor 6,6,6` precedes every varargs call), `mcrf`
- **System:** `dcbz` (32-byte lines), `mfmsr mtmsr mftb sc sync eieio isync`, cache ops (no-ops),
  `mtspr/mfspr` for every SPR except XER/LR/CTR. GQRs go to the context, the rest to `wii_hle`
  (HID2, SPRGs, and locked-cache DMA via DMAU/DMAL, which completes instantly)
- `rfi` emits a trap, because exception handlers must be HLE'd

### Control flow
- **Indirect calls** (`bctr/bctrl`) go through a sorted host-side table plus a cache (`wii_funcs`), replacing
  XenonRecomp's lookup trick that needs a flat 4 GB mapping
- **`wii_analyse`** finds CodeWarrior jump tables (`cmplwi`/`bgt` or `bge`/`lis`/`addi`/`slwi`/`lwzx`/`mtctr`/`bctr`, any
  order of the middle part) in the DOL and prelinked RELs. It writes them in XenonRecomp's switch-table
  format and reports what it skipped and why (vtable calls, unbounded or clobbered indices, tables loaded
  from memory)
- **`wii_analyse`** also finds `_savegpr_/_restgpr_/_savefpr_/_restfpr_` and emits one function per entry point.
  It suggests boundaries for functions that contain jump tables. Those are heuristics, so verify them

### RELs
Static recompilation bakes every `lis/addi` address pair into the C, so a REL can't move at runtime.
`rel_prelink` links each module at a fixed address you pick. It applies all OSLink relocation types and
imports from the DOL and other modules, and refuses overlapping or misaligned layouts. The linked images
then get recompiled together with the DOL.

At runtime you override the game's module load (the call into `OSLink`) so it calls `wii_rel_install()`
and then the module's prolog. That hook is game-specific and not written yet. You also need to keep the
game's heap away from those addresses (lower the arena in the OS HLE).

`layout.txt`, one line per module: `<id> <file.rel> <load_addr> <bss_addr>`

### Validation
- **Function level:** in Dolphin (Options, Show Debugging UI), break at a function and write an entry snapshot
  (registers the function reads, plus a MEM1 dump from the Memory panel). Step out and write the exit
  snapshot (registers it returns, plus a MEM1 dump). Then run `wii_validate entry.snap exit.snap --map
  symbols.map`, built into your recompiled game. It runs the recompiled function and prints every
  mismatching register and memory range with symbol names. The format is in `wii_validate.h`
- **Whole program:** `memdiff dolphin_mem1.raw ours_mem1.raw --map symbols.map --ignore <stack range>`

## Known gaps
- **Untested parts:** the patch anchors and the `Image`/`Section` API come from upstream files I read, but I
  never compiled against a real checkout. The `recompiler_config.h` anchor is a guess. The ARM32 FPSCR
  code is only syntax-checked (no 3DS compiler here)
- **Approximations:** `ps_res`, `ps_rsqrte` and `fres` use exact math (hardware uses lookup tables). The
  ps_mul operand-C 25-bit rounding quirk and FPSCR exception flags are not modelled. Rc=1 clears CR1
- **Not handled:** `lswx`/`stswx`, `tw`/`twi` and exceptions are left to XenonRecomp or not handled
- **Not built yet:** the OS HLE (threads, interrupts, OSLink override, DVD), GX and audio. Those are the
  runtime tasks (graphics, input/audio), not the recompiler
- **Memory:** MEM1 + MEM2 = 88 MB. Tight on New 3DS
