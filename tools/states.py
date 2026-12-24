import re, sys, struct, collections
import numpy as np
ram = open(sys.argv[1], 'rb').read()
MEM1_MAP = 0x01E00000
def va(off): return 0x80000000 + off if off < MEM1_MAP else 0x90000000 + (off - MEM1_MAP)
# 1. name strings "X::StateID_Y\0"
names = {}
for m in re.finditer(rb'[A-Za-z0-9_]+::StateID_[A-Za-z0-9_]+\x00', ram):
    names[va(m.start())] = m.group()[:-1].decode()
print('state names:', len(names))
w = np.frombuffer(ram[:len(ram) // 4 * 4], '>u4')
name_set = np.array(sorted(names), dtype=np.uint32)
hit = np.isin(w, name_set)
idx = np.nonzero(hit)[0]
# StateID object: name pointer field; record object = the word address (and -4)
objs = {}
for i in idx:
    objs[va(i * 4)] = names[int(w[i])]
print('words pointing at names:', len(objs))
# 3. words pointing at (name-field address - 4) or the name-field address itself
cand = {}
for off in (-4, 0, -8):
    for a, n in objs.items(): cand[a + off] = (n, off)
cset = np.array(sorted(cand), dtype=np.uint32)
hit2 = np.nonzero(np.isin(w, cset))[0]
by = collections.Counter()
rows = []
for i in hit2:
    a = va(i * 4); t = int(w[i]); n, off = cand[t]
    if 0x80440000 <= a < 0x81800000 or a >= 0x90000000:   # heaps (MEM1 above the DOL, MEM2), not module or DOL data
        rows.append((a, n, off))
print('pointers to StateID objects outside module data:', len(rows))
offs = collections.Counter(o for _, _, o in rows); print('object offset used:', offs)
for a, n, off in sorted(rows):
    if any(k in n for k in sys.argv[2:]) or len(sys.argv) == 2: print(f'{a:08X} {n} (+{off})')
