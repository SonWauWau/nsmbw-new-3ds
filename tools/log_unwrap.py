#!/usr/bin/env python3
"""log_unwrap.py LOG [OUT] - puts a log.txt of the 3DS launcher (wii_logfile.h) in order: the start of the run, then - if the file went
round - the oldest text that is left, then the newest; unwritten line feeds at the end are dropped. A log of an older CIA stays as it is."""
import sys
MARK = b"\n=== the newest line is above, the oldest that is left below ===\n"
CUT = b"\n=== log: text is missing here (the file went round) ===\n"
def unwrap(b, head=None):
    k = b.rfind(MARK)
    if k < 0: return b.rstrip(b"\n") + b"\n"
    if head is None:                                    # the launcher prints it: "log.txt: S bytes, the first H are kept"
        i = b.find(b"log.txt: "); head = int(b[i:i + 200].split(b"the first ")[1].split()[0]) if i >= 0 else 0
    old = b[k + len(MARK):]
    old = old[old.find(b"\n") + 1:]                     # its first line is cut off
    return b[:head] + CUT + old + b[head:k].rstrip(b"\n") + b"\n"          # the text runs on from the file's end to `head`
if __name__ == "__main__":
    d = unwrap(open(sys.argv[1], "rb").read())
    if len(sys.argv) > 2: open(sys.argv[2], "wb").write(d)
    else: sys.stdout.buffer.write(d)
