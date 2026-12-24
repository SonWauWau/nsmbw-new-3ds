#!/usr/bin/env python3
"""heap_split.py CIA ELF: the 3DS memory split the CIA will get at start, checked before it ever runs.
Exit 1 if the heap would run into the initial stack or the linear heap gets less than LINEAR_MIN.

Why (2026-12-12, 2nd Azahar run): libctru 2.7.0 __system_allocateHeaps (read from its disassembly) takes
  free = (COMMIT limit - COMMIT used) & ~0xFFF, and if __ctru_heap_size is 0: heap = free - __ctru_linear_heap_size;
  if __ctru_linear_heap_size is 0: linear = free - heap. The heap is mapped at 0x08000000 and must end below the
  initial main-thread stack (0x10000000 - exheader stack size). With 12 MB linear and ~38 MB of code in the 178 MB mode
  the automatic heap was 0x07FEE000 -> into the stack -> "Trying to allocate already allocated memory" + panic.
COMMIT used at start, model: (text + ro + data pages) * 4 KB + bss rounded up to 4 KB + stack size. It reproduces
  Azahar's number for that CIA exactly (automatic heap 0x07FEE000 = R3 at the panic; test_3ds_launcher.sh checks it).
  Heap end checked on hardware (New 2DS XL): 0x0E000000. Mode sizes: 178 MB (New 3DS "Dev1", confirmed in Azahar: commit limit 178.0 MB), 124 MB."""
import os, struct, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import cia_code

MB = 1 << 20
MODE_BYTES = {1: 124 * MB, 2: 178 * MB}       # exheader New 3DS system mode -> APPLICATION commit limit
HEAP_BASE, HEAP_TOP = 0x08000000, 0x10000000
HEAP_HW_END = 0x0E000000                       # New 2DS XL, 2026-12-14: svcControlMemory OUT_OF_RANGE (0xE0E01BFD) past
                                               # 96 MB of heap; Azahar does not have this limit
LINEAR_MIN = 30 * MB                           # GPU ~15 MB + REL module buffers 11.6 + GX ring 1 (main.c LINEAR_MIN_MB)

def pages(n): return (n + 0xFFF) & ~0xFFF

def split(commit_limit, text_pages, ro_pages, data_pages, bss, stack, heap, linear):
    """libctru 2.7.0's sizing for the given exheader numbers -> (heap, linear, stack_base, free, problems)"""
    used = (text_pages + ro_pages + data_pages) * 0x1000 + pages(bss) + pages(stack)
    free = (commit_limit - used) & ~0xFFF
    problems = []
    if heap + linear > free:
        problems.append(f'heap {heap:#x} + linear {linear:#x} > free {free:#x}: libctru panics')
    elif heap == 0 and linear != 0: heap = free - linear
    elif heap != 0 and linear == 0: linear = free - heap
    elif heap == 0 and linear == 0: problems.append('both sizes 0: libctru splits by its own rule (not modelled)')
    stack_base = HEAP_TOP - pages(stack)
    if HEAP_BASE + heap > stack_base:
        problems.append(f'heap 0x08000000+{heap:#x} ends at {HEAP_BASE + heap:#x}, inside the initial stack '
                        f'({stack_base:#x}-0x10000000): "already allocated memory", libctru panics')
    if HEAP_BASE + heap > HEAP_HW_END:
        problems.append(f'heap 0x08000000+{heap:#x} ends at {HEAP_BASE + heap:#x}, past 0x0E000000: real hardware refuses it '
                        f'(OUT_OF_RANGE; Azahar allows it)')
    if linear < LINEAR_MIN:
        problems.append(f'linear heap {linear / MB:.2f} MB < {LINEAR_MIN // MB} MB')
    return heap, linear, stack_base, free, problems

def elf_u32(path, name):
    """value of a 4-byte data symbol in the linked ELF (0 for .bss)"""
    d = open(path, 'rb').read()
    shoff, = struct.unpack_from('<I', d, 0x20); shentsize, shnum = struct.unpack_from('<HH', d, 0x2E)
    sh = [struct.unpack_from('<10I', d, shoff + i * shentsize) for i in range(shnum)]
    for s in sh:
        if s[1] != 2: continue                                 # SHT_SYMTAB
        strtab = sh[s[6]]
        for k in range(s[5] // 16):
            st_name, value, _sz, _info, _oth, _shndx = struct.unpack_from('<IIIBBH', d, s[4] + k * 16)
            end = d.index(b'\0', strtab[4] + st_name)
            if d[strtab[4] + st_name:end].decode() != name: continue
            for t in sh:
                if t[3] <= value < t[3] + t[5] and t[2] & 2:   # SHF_ALLOC section holding it
                    return 0 if t[1] == 8 else struct.unpack_from('<I', d, t[4] + value - t[3])[0]
    raise SystemExit(f'{path}: symbol {name} not found')

def exheader(cia):
    d = open(cia, 'rb').read()
    _c, segs, _code = cia_code.cia_code(cia)
    hdr, _t, _v, cert, tik, tmd, _m, _cs = struct.unpack_from('<IHHIIIIQ', d, 0)
    ex = cia_code.align(hdr) + cia_code.align(cert) + cia_code.align(tik) + cia_code.align(tmd) + 0x200
    stack, = struct.unpack_from('<I', d, ex + 0x1C); bss, = struct.unpack_from('<I', d, ex + 0x3C)
    mode = d[ex + 0x200 + 0x0D] & 0xF
    return mode, [s[1] for s in segs], bss, stack

if __name__ == '__main__':
    mode, (tp, rp, dp), bss, stack = exheader(sys.argv[1])
    if mode not in MODE_BYTES: raise SystemExit(f'New 3DS system mode {mode}: not a 124/178 MB build')
    heap0, lin0 = elf_u32(sys.argv[2], '__ctru_heap_size'), elf_u32(sys.argv[2], '__ctru_linear_heap_size')
    heap, linear, sb, free, problems = split(MODE_BYTES[mode], tp, rp, dp, bss, stack, heap0, lin0)
    print(f'{MODE_BYTES[mode] // MB} MB mode: code {(tp + rp + dp) * 4 / 1024:.1f} MB + bss + stack -> free {free / MB:.2f} MB; '
          f'heap {heap / MB:.2f} MB (0x08000000-{HEAP_BASE + heap:#010x}, stack from {sb:#010x}), linear {linear / MB:.2f} MB')
    for p in problems: print('FAIL:', p)
    sys.exit(1 if problems else 0)
