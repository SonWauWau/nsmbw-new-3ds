#!/usr/bin/env python3
"""WII-PATCH 6: words XenonRecomp's disassembler cannot decode were dropped silently.
usage: python3 fix_undecodable.py ~/XenonRecomp      (idempotent, needs apply_wii_patch.py first)

Upstream Recompiler::Recompile(Function) prints only `// .long 0x...` when ppc::Disassemble returns
no opcode, and never calls Recompile(insn), where the WII-PATCH wii_emit hook lives. On NSMBW that
dropped every psq_st (opcode 60, 3535 sites) without a single line of code.
Now: an undecodable word goes to wii_emit first. If wii_emit has no code for it (opcode 0 padding,
data in code, unknown encodings) the function gets a loud trap at that address, never nothing:
    { ctx.lr = 0xADDR; __builtin_trap(); }   // same convention as WII-PATCH 5 (lr = guest address)
Non-zero words are logged one per line ("WII-PATCH: undecodable ..."); zero words (illegal opcode 0
on Broadway as well) are counted per function to keep the log readable.
A mid-asm hook on an undecodable address would be skipped, so that aborts the recompile."""
import os, sys
p = os.path.join(sys.argv[1] if len(sys.argv) > 1 else '.', 'XenonRecomp', 'recompiler.cpp')
s = open(p).read()
if 'WII-PATCH 6' in s: print('already patched'); sys.exit(0)
if '#include "wii/wii_ps_emit.h" // WII-PATCH' not in s: print('run apply_wii_patch.py first'); sys.exit(1)

ANCHOR = '''        if (insn.opcode == nullptr)
        {
            println("\\t// {}", insn.op_str);
#if 1
            if (*data != 0)
                fmt::println("Unable to decode instruction {:X} at {:X}", *data, base);
#endif
        }'''
NEW = '''        if (insn.opcode == nullptr)
        {   // WII-PATCH 6: never drop an undecodable word; Broadway-only ones (psq_st...) go to wii_emit
            std::string wiiCode, wiiDis;
            const uint32_t wiiRaw = ByteSwap(*data);
            if (config.midAsmHooks.find(base) != config.midAsmHooks.end())
            {
                fmt::println("WII-PATCH: mid-asm hook on undecodable word {:08X} at {:X}, refusing", wiiRaw, base);
                std::exit(1);
            }
            const WiiEmitStatus wiiStatus = wii_emit(wiiRaw, base, WiiEmitNames{}, wiiCode, wiiDis);
            if (wiiStatus == WiiEmitStatus::Ok)
            {
                println("\\t// {}", wiiDis);
                println("\\t{}", wiiCode);
            }
            else
            {
                println("\\t// .long 0x{:08X} (undecodable, trap)", wiiRaw);
                println("\\t{{ ctx.lr = 0x{:X}; __builtin_trap(); }}", base);
                if (wiiRaw != 0)
                    fmt::println("WII-PATCH: undecodable word {:08X} at {:X} -> trap", wiiRaw, base);
                else
                    ++wiiZeroWords;
            }
        }'''
ANCHOR2 = '''    ppc_insn insn;
    while (base < end)
    {'''
NEW2 = '''    ppc_insn insn;
    size_t wiiZeroWords = 0; // WII-PATCH 6
    while (base < end)
    {'''
ANCHOR3 = '''    println("}}\\n");

#ifndef XENON_RECOMP_USE_ALIAS'''
NEW3 = '''    if (wiiZeroWords != 0) // WII-PATCH 6
        fmt::println("WII-PATCH: {} zero word(s) in {} -> trap", wiiZeroWords, name);

    println("}}\\n");

#ifndef XENON_RECOMP_USE_ALIAS'''
for name, a in (('decode failure', ANCHOR), ('loop start', ANCHOR2), ('function end', ANCHOR3)):
    n = s.count(a)
    if n != 1: print(f'ANCHOR NOT FOUND (count {n}):', name); sys.exit(1)
s = s.replace(ANCHOR, NEW).replace(ANCHOR2, NEW2).replace(ANCHOR3, NEW3)
open(p, 'w').write(s); print('ok decode failure, loop start, function end\npatched', p)
