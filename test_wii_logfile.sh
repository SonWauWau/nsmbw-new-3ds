#!/bin/sh
# wii_logfile.c on the host (test_wii_logfile.c), then tools/log_unwrap.py on the file it left behind: every line whole, the start
# kept, the newest text up to the last line, each writer's lines in order without a gap after the cut.
cd "$(dirname "$0")" || exit 1
D=$(mktemp -d) || exit 1; trap 'rm -rf "$D"' EXIT
gcc -std=c11 -O2 -Wall -Wextra -I. test_wii_logfile.c wii_logfile.c -lpthread -o "$D/t" && "$D/t" "$D" || exit 1
python3 tools/log_unwrap.py "$D/log_b.txt" "$D/log_u.txt" && python3 - "$D/log_u.txt" <<'PY'
import re, sys
t = open(sys.argv[1]).read(); a, b = t.split("\n=== log: text is missing here (the file went round) ===\n")
assert len(a) == 20000, len(a)
last = {}
bad = 0
for part, lines in (("head", a.split("\n")[1:-1]), ("rest", b.split("\n")[:-1])):
    seen = {}
    for l in lines:
        m = re.fullmatch(r"([AB]) (\d{7}) \.*", l)
        if not m: bad += 1; continue
        w, i = m[1], int(m[2])
        if w in seen and i != seen[w] + 1: bad += 1
        if w not in seen and part == "head" and i != 0: bad += 1
        seen[w] = i
    last = seen
assert bad == 0, f"{bad} lines are wrong"
assert last and all(i == 19999 for i in last.values()), last      # a writer that was through early may have no line left
print(f"log_unwrap.py: {len(a)} bytes of the start, {len(b)} of the end, every line whole and in order")
PY
