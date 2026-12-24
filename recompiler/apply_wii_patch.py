#!/usr/bin/env python3
"""Apply the Wii changes to a XenonRecomp checkout.

usage: python3 apply_wii_patch.py <XenonRecomp checkout> [--dry-run]

Every edit is anchored on upstream text. If an anchor is missing (upstream changed),
the script stops before writing anything and says which one. Safe to run twice.
"""
import os, re, shutil, sys

HERE = os.path.dirname(os.path.abspath(__file__))
RUNTIME = ['wii_mem.h', 'wii_mem.c', 'wii_wgpipe.h', 'wii_ps.h', 'wii_funcs.h', 'wii_funcs.c', 'wii_hle.h', 'wii_hle.c',
           'wii_dol.h', 'wii_dol.c', 'wii_rel.h', 'wii_rel.c', 'wii_rel_runtime.c', 'wii_validate.h']
TOOL = ['wii_ps_emit.h', 'wii_ps_emit.cpp', 'dol_image.h', 'dol_image.cpp', 'wii_dol.h', 'wii_dol.c', 'wii_mem.h', 'wii_mem.c', 'wii_wgpipe.h']
MARK = 'WII-PATCH'

ARM32_FPSCR = r'''#elif defined(__arm__) // WII-PATCH: 32-bit ARM VFP (3DS ARM11)
    static constexpr size_t RoundShift = 22;
    static constexpr size_t RoundMask = 3 << RoundShift;
    static constexpr size_t FlushMask = (1 << 24);
    static constexpr size_t GuestToHost[] = { 0 << RoundShift, 3 << RoundShift, 1 << RoundShift, 2 << RoundShift };

    inline uint32_t getcsr() noexcept
    {
        uint32_t csr;
        __asm__ __volatile__("vmrs %0, fpscr" : "=r"(csr));
        return csr;
    }

    inline void setcsr(uint32_t csr) noexcept
    {
        __asm__ __volatile__("vmsr fpscr, %0" : : "r"(csr));
    }
'''

HOOK = r'''    // WII-PATCH: Broadway-specific instructions (paired singles, psq, CodeWarrior ABI ops)
    {
        std::string wiiCode, wiiDis;
        const uint32_t wiiRaw = ByteSwap(*data);
        const WiiEmitStatus wiiStatus = wii_emit(wiiRaw, base, WiiEmitNames{}, wiiCode, wiiDis);
        if (wiiStatus != WiiEmitStatus::NotWii)
        {
            if (wiiStatus == WiiEmitStatus::Invalid)
                fmt::println("WARNING: unknown Broadway instruction 0x{:08X} at 0x{:X}", wiiRaw, base);
            println("\t// {}", wiiDis);
            println("\t{}", wiiCode);
            if (midAsmHook != config.midAsmHooks.end() && midAsmHook->second.afterInstruction)
                printMidAsmHook();
            return true;
        }
    }

'''

def edits():
    E = []   # (relative path, description, function(text) -> new text or None if anchor missing)
    def sub_once(pattern, repl, flags=0):
        def f(t):
            new, n = re.subn(pattern, repl, t, count=1, flags=flags)
            return new if n == 1 else None
        return f
    def sub_count(pattern, repl, expect):
        def f(t):
            new, n = re.subn(pattern, repl, t)
            return new if n == expect else None
        return f

    ctx = 'XenonUtils/ppc_context.h'
    E.append((ctx, 'include Wii runtime after the ppc_config check',
              sub_once(r'(#error "ppc_config\.h must be included before ppc_context\.h"\s*\n#endif\s*\n)',
                       r'\1\n// WII-PATCH: Wii runtime overrides PPC_LOAD_*/PPC_STORE_*/PPC_CALL_INDIRECT_FUNC\n'
                       r'#include <wii/wii_ps.h>\n#include <wii/wii_funcs.h>\n#include <wii/wii_hle.h>\n'
                       r'#if !defined(__clang__)\n#define __builtin_debugtrap() __builtin_trap()\n#endif\n')))
    E.append((ctx, 'PPC_FUNC_PROLOGUE without clang-only __builtin_assume',
              sub_once(r'#define PPC_FUNC_PROLOGUE\(\) __builtin_assume\(\(\(size_t\)base & 0x1F\) == 0\)',
                       '#if defined(__clang__) // WII-PATCH\n#define PPC_FUNC_PROLOGUE() __builtin_assume(((size_t)base & 0x1F) == 0)\n'
                       '#else\n#define PPC_FUNC_PROLOGUE() ((void)base)\n#endif')))
    E.append((ctx, 'FPRs become paired-single registers (32 of them)', sub_count(r'\bPPCRegister (f(?:[0-9]|[12][0-9]|3[01]));', r'WiiPS \1;', 32)))
    E.append((ctx, 'add GQR0-7 to the context', sub_once(r'(PPCFPSCRRegister fpscr;)', r'\1\n    uint32_t gqr[8]; // WII-PATCH')))
    E.append((ctx, 'FPSCR support for 32-bit ARM', sub_once(r'(#else\s*\n\s*#\s*error "Missing implementation for FPSCR\.")',
                                                          ARM32_FPSCR.replace('\\', '\\\\') + r'\1')))

    rc = 'XenonRecomp/recompiler.cpp'
    E.append((rc, 'include emitter + DOL loader', sub_once(r'(#include "recompiler\.h"\n)',
                                                          r'\1#include "wii/wii_ps_emit.h" // WII-PATCH\n#include "wii/dol_image.h"\n')))
    E.append((rc, 'load .dol files (+ prelinked RELs)',
              sub_once(r'([ \t]*)image = Image::ParseImage\(file\.data\(\), file\.size\(\)\);',
                       r'\1if (IsDolPath(config.filePath)) // WII-PATCH\n\1{\n'
                       r'\1    image = DolLoadImage(file.data(), file.size());\n'
                       r'\1    if (!config.wiiModulesPath.empty() && !DolAddPrelinkedModules(image, config.directoryPath + config.wiiModulesPath))\n'
                       r'\1        return false;\n\1}\n\1else\n\1    image = Image::ParseImage(file.data(), file.size());')))
    E.append((rc, '.pdata is optional (DOLs have none)',
              sub_once(r'auto& pdata = \*image\.Find\("\.pdata"\);\s*\n(\s*)size_t count = pdata\.size / sizeof\(IMAGE_CE_RUNTIME_FUNCTION\);\s*\n(\s*)auto\* pf = \(IMAGE_CE_RUNTIME_FUNCTION\*\)pdata\.data;',
                       r'const Section* pdataSection = image.Find(".pdata"); // WII-PATCH\n'
                       r'\1size_t count = pdataSection ? pdataSection->size / sizeof(IMAGE_CE_RUNTIME_FUNCTION) : 0;\n'
                       r'\2auto* pf = pdataSection ? (IMAGE_CE_RUNTIME_FUNCTION*)pdataSection->data : nullptr;')))
    E.append((rc, 'hook wii_emit before the Xenon switch', sub_once(r'(\n)([ \t]*int id = insn\.opcode->id;)', lambda m: m.group(1) + HOOK + m.group(2))))
    E.append((rc, 'jump tables switch on the 32-bit index', sub_once(r'println\("\\tswitch \(\{\}\.u64\) \{\{", r\(switchTable->second\.r\)\);',
                                                                      r'println("\\tswitch ({}.u32) {{", r(switchTable->second.r)); // WII-PATCH')))

    E.append(('XenonRecomp/recompiler_config.h', 'config field for modules.toml',
              sub_once(r'(std::string switchTableFilePath\s*(?:\{\})?;)', r'\1\n    std::string wiiModulesPath; // WII-PATCH')))
    E.append(('XenonRecomp/recompiler_config.cpp', 'parse wii_modules_path',
              sub_once(r'([ \t]*)(switchTableFilePath = main\["switch_table_file_path"\][^;]*;)',
                       r'\1\2\n\1wiiModulesPath = main["wii_modules_path"].value_or(std::string()); // WII-PATCH')))
    E.append(('XenonRecomp/CMakeLists.txt', 'build the Wii sources',
              sub_once(r'("recompiler_config\.cpp"\))',
                       '"recompiler_config.cpp"\n    "wii/wii_ps_emit.cpp" "wii/dol_image.cpp" "wii/wii_dol.c" "wii/wii_mem.c") # WII-PATCH\n'
                       'set_source_files_properties("wii/wii_dol.c" "wii/wii_mem.c" PROPERTIES LANGUAGE CXX)\n'
                       'set_source_files_properties("wii/wii_ps_emit.cpp" "wii/dol_image.cpp" "wii/wii_dol.c" "wii/wii_mem.c"\n'
                       '    PROPERTIES SKIP_PRECOMPILE_HEADERS ON)')))
    return E

def main():
    if len(sys.argv) < 2:
        print(__doc__); return 2
    root = sys.argv[1]; dry = '--dry-run' in sys.argv
    originals, pending, skipped = {}, {}, set()
    for rel, desc, fn in edits():
        if rel not in originals:
            path = os.path.join(root, rel)
            if not os.path.exists(path):
                print(f'MISSING FILE {rel}'); return 1
            originals[rel] = pending[rel] = open(path, encoding='utf-8').read()
            if MARK in originals[rel]:
                print(f'already patched, skipping: {rel}'); skipped.add(rel)
        if rel in skipped: continue
        new = fn(pending[rel])
        if new is None:
            print(f'ANCHOR NOT FOUND in {rel}: {desc}\nNothing was written. Upstream probably changed; fix the pattern in apply_wii_patch.py.')
            return 1
        pending[rel] = new
        print(f'ok   {rel}: {desc}')
    if dry:
        print('dry run, nothing written'); return 0
    for rel, text in pending.items():
        if rel not in skipped: open(os.path.join(root, rel), 'w', encoding='utf-8').write(text)
    for sub, files in (('XenonUtils/wii', RUNTIME), ('XenonRecomp/wii', TOOL)):
        os.makedirs(os.path.join(root, sub), exist_ok=True)
        for f in files: shutil.copy(os.path.join(HERE, f), os.path.join(root, sub, f))
    print('copied Wii sources into XenonUtils/wii and XenonRecomp/wii')
    return 0

if __name__ == '__main__':
    sys.exit(main())
