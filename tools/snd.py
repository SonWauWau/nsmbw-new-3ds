import sys, struct
sys.path.insert(0, __import__('os').path.dirname(__import__('os').path.dirname(__import__('os').path.abspath(__file__))))
from gx_render import Ram
r = Ram(sys.argv[1])
def rd(a): return struct.unpack('>I', r.read(a, 4))[0]
o = rd(0x8042A488); sap = o + 248
X = rd(sap + 1220); pl = rd(X + 64); n = rd(X + 60)
print('snd mgr', hex(o), 'players', n, 'at', hex(pl))
for i in range(n):
    p = pl + i * 100
    head = p + 4; node = rd(head); k = 0
    while node != head and node and k < 50:
        s = node - 248
        print(f' player {i} sound {s:08X} id {rd(s+156)} words', ' '.join(f'{rd(s+j):08X}' for j in range(0, 0x100, 4)))
        node = rd(node); k += 1
