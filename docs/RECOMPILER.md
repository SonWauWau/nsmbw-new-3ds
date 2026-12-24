# How the recompiler works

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

