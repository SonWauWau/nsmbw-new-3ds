#!/usr/bin/env python3
"""line_model.py ELF PPCDIR IDS OUT TRACE..: the tables for tools/line_model.cpp (2026-12-23).
ELF: a 3DS build whose recompiled files have line tables (-g1, build/w/build_3ds_g.sh); PPCDIR: the source it was built from; IDS: branch_ids.txt
of the counting copy the traces come from (tools/branch_hints.py count, tools/call_order.h). For every function in the traces: its source lines
(what each one does) and the machine instructions that belong to it."""
import array, glob, os, re, subprocess, sys, bisect
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import branch_hints as B
elf, ppc, ids, out, traces = sys.argv[1], sys.argv[2], sys.argv[3], sys.argv[4], sys.argv[5:]
used = set()
for t in traces:
    a = array.array('I'); a.frombytes(open(t, 'rb').read()); used |= {v for v in set(a) if v >= 0x80000000}
used = {'sub_%08X' % v for v in used}
P = os.environ['DEVKITARM'] + '/bin/arm-none-eabi-'
nm = subprocess.run([P + 'nm', '-S', '--special-syms', '-n', elf], capture_output=True, text=True).stdout.split('\n')
part, ctxs, marks = {}, {}, []          # ctxs: sub_X; where there is a fast_sub_X, the way into it for calls through a pointer
for l in nm:
    w = l.split()
    if len(w) >= 3 and w[-1] in ('$a', '$d'): marks.append((int(w[0], 16), w[-1]))
    if len(w) == 4:
        m = re.match(r'(__imp__|fast_)(sub_[0-9A-F]{8})$', w[3])
        if m and m[2] in used: (part if m[1] == 'fast_' else ctxs).setdefault(m[2], []).append((int(w[0], 16), int(w[1], 16)))
for n in ctxs:
    if n not in part: part[n] = ctxs[n]
    else: ctxs[n] = (ctxs[n],)
mk = [m[0] for m in marks]
def code(a):
    i = bisect.bisect_right(mk, a) - 1
    return i < 0 or marks[i][1] == '$a'
adr = [a for p in part.values() for s, n in p for a in range(s, s + n, 4) if code(a)]
sym = subprocess.run(['llvm-symbolizer-18', '--obj=' + elf, '--inlines', '--no-demangle', '--functions=none'], input='\n'.join(hex(a) for a in adr) + '\n', capture_output=True, text=True).stdout.split('\n\n')
own = {}
for a, s in zip(adr, sym):
    w = re.findall(r'ppc_recomp\.(\d+)\.cpp:(\d+)', s)
    own[a] = (int(w[-1][0]), int(w[-1][1])) if w else None
num = {}; n = 0
for l in open(ids):
    f, k = l.split(); num[f, int(k)] = n; n += 1
CALL = re.compile(r'^\t+(?:\{ )?.*?\b(?:__imp__|fast_|inl_)?sub_([0-9A-F]{8})\('); IND = re.compile(r'PPC_CALL_INDIRECT_FUNC|WII_CALL_PTR')
o = open(out, 'w'); lost = tot = 0
for p in sorted(glob.glob(ppc + '/ppc_recomp.*.cpp'), key=lambda s: int(s.split('.')[-2])):
    fi = int(p.split('.')[-2]); L = open(p).read().split('\n'); i = 0
    plain = [re.sub(r'if \(WII_USUALLY\((.*), [01], [0-9.]+\)\)', r'if (\1)', l) for l in L]
    while i < len(L):
        m = B.FUNC.match(L[i])
        if not m or m[1] not in part: i += 1; continue
        f = m[1]; s = i
        while not L[i].startswith('}'): i += 1
        e = i; lab = {plain[j].strip().rstrip(':;'): j - s for j in range(s, e) if plain[j].strip().startswith('loc_')}
        at = {}
        for a0, z in sorted(part[f]):
            for a in range(a0, a0 + z, 4):
                if a not in own: continue
                tot += 1; w = own[a]
                if not w or w[0] != fi or not s < w[1] <= e + 1: lost += 1; w = (fi, last) if a > a0 else (fi, s + 1)
                last = w[1]; at.setdefault(w[1] - 1 - s, []).append(a)
        o.write(f'F {f[4:]} {e - s + 1}\n'); k = 0
        for j in range(s, e + 1):
            t = plain[j]; kind, arg = 'p', 0
            mm = B.IF.match(t)
            if mm:
                g = re.search(r'goto (loc_[0-9A-F]+)', mm[3]); kind = 'b'; arg = f'{num[f, k]} {lab[g[1]] if g else -1}'; k += 1
            elif re.match(r'^\t+goto loc_', t): kind = 'g'; arg = lab[re.search(r'loc_[0-9A-F]+', t)[0]]
            elif re.match(r'^\t+return[^;]*;', t) or j == e: kind = 'r'
            elif 'switch (' in t: kind = 's'
            elif t.strip().startswith('loc_'): kind = 'l'
            elif IND.search(t): kind = 'c'
            elif CALL.match(t): kind = 'i' if 'inl_sub_' in t else 'c'; arg = int(CALL.match(t)[1], 16)      # i: the function's text is here
            ins = at.get(j - s, [])
            o.write(f'{kind} {arg} {len(ins)}' + ''.join(' %x' % a for a in ins) + '\n')
        if f in ctxs and isinstance(ctxs[f], tuple): w = [a for a0, z in ctxs[f][0] for a in range(a0, a0 + z, 4) if code(a)]; o.write(f'w 0 {len(w)}' + ''.join(' %x' % a for a in w) + '\n')
o.close()
print(f'{len(used)} functions in the traces, {len(part)} in the ELF, {tot} instructions, {lost} without a line of their function')
