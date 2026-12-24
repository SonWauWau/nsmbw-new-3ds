#!/usr/bin/env python3
"""cia_sysmode.py CIA: prints the memory-mode fields of the first content's NCCH exheader.
Layout FROM MEMORY of 3dbrew (CIA, NCCH, ExHeader pages); cross-checked only against makerom's own output
(build with SystemModeExt Legacy / 124MB / 178MB and see the byte change 0 / 1 / 2).
  exheader + 0x200: ARM11 local system caps: program id u64, core version u32,
    +0x0C flag1 (bit0 L2 cache, bit1 804 MHz), +0x0D flag2 (bits0-3 New 3DS system mode),
    +0x0E flag0 (bits4-7 Old 3DS system mode)."""
import struct, sys

N3DS = {0: "Legacy", 1: "124MB (Prod)", 2: "178MB (Dev1)"}

def align(x, a=64):
    return (x + a - 1) & ~(a - 1)

def read(path):
    d = open(path, "rb").read()
    hdr, _typ, _ver, cert, tik, tmd, _meta, _csize = struct.unpack_from("<IHHIIIIQ", d, 0)
    off = align(hdr) + align(cert) + align(tik) + align(tmd)
    if d[off + 0x100:off + 0x104] != b"NCCH":
        raise SystemExit(f"no NCCH at content offset {off:#x}")
    ex = off + 0x200
    caps = ex + 0x200
    flag1, flag2, flag0 = d[caps + 0x0C], d[caps + 0x0D], d[caps + 0x0E]
    return {"program_id": struct.unpack_from("<Q", d, caps)[0], "n3ds_mode": flag2 & 0xF,
            "o3ds_mode": flag0 >> 4, "l2": flag1 & 1, "804mhz": (flag1 >> 1) & 1}

if __name__ == "__main__":
    r = read(sys.argv[1])
    print(f"program id {r['program_id']:016X}  New 3DS mode {r['n3ds_mode']} = {N3DS.get(r['n3ds_mode'], '?')}"
          f"  Old 3DS mode {r['o3ds_mode']}  L2 {r['l2']}  804MHz {r['804mhz']}")
