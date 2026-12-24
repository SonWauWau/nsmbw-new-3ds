#!/usr/bin/env python3
"""Checks recorded game sound (launcher --wav) against the game's own music files: decodes a .brstm here, independent of
wii_ax.c, and looks for it in the recording by cross-correlation, window by window. Prints where in the track each second of the
recording lies (the offsets must grow in step with time = tempo and pitch right) and how well it correlates.
  brstm_match.py rec.wav track.brstm [start_s end_s [channels like 2+3]]   Private files in, numbers out."""
import sys, struct, wave
import numpy as np
def decode(path, maxs=120):
    d = open(path, 'rb').read()
    u16 = lambda o: struct.unpack_from('>H', d, o)[0]; u32 = lambda o: struct.unpack_from('>I', d, o)[0]
    assert d[:4] == b'RSTM'
    head, data = u32(0x10), u32(0x20)
    b = head + 8
    h1 = b + u32(b + 4); h3 = b + u32(b + 20)
    codec, loop, nch = d[h1], d[h1 + 1], d[h1 + 2]
    rate = u16(h1 + 4)
    loopstart, total = u32(h1 + 8), u32(h1 + 12)
    blocks, bsize, bsamp, lsize, lsamp, lpad = [u32(h1 + 0x14 + 4 * i) for i in range(6)]
    adata = u32(h1 + 0x10)
    out = []
    for c in range(nch):
        ci = b + u32(h3 + 4 + 8 * c + 4); ap = b + u32(ci + 4)
        co = struct.unpack_from('>16h', d, ap); y1, y2 = struct.unpack_from('>2h', d, ap + 0x24)
        pcm = []
        for k in range(blocks):
            last = k == blocks - 1
            o = adata + k * bsize * nch + c * (lpad if last else bsize)
            n = lsamp if last else bsamp
            got = 0
            while got < n:
                ps = d[o]; c1, c2 = co[2 * (ps >> 4)], co[2 * (ps >> 4) + 1]; sh = ps & 15
                for j in range(14):
                    if got >= n: break
                    v = d[o + 1 + j // 2]; v = v & 15 if j & 1 else v >> 4
                    if v > 7: v -= 16
                    s = (((v << sh) << 11) + c1 * y1 + c2 * y2 + 1024) >> 11
                    s = 32767 if s > 32767 else -32768 if s < -32768 else s
                    y2, y1 = y1, s; pcm.append(s); got += 1
                o += 8
            if len(pcm) > maxs * rate: break
        out.append(np.array(pcm, dtype=np.float64))
    print(f'{path.split("/")[-1]}: {nch} channels, {rate} Hz, {total / rate:.1f} s, loop {loop} from {loopstart / rate:.1f} s')
    return rate, out
def main():
    w = wave.open(sys.argv[1]); a = np.frombuffer(w.readframes(w.getnframes()), dtype='<i2').reshape(-1, 2).astype(np.float64)
    rate, ch = decode(sys.argv[2])
    s0 = float(sys.argv[3]) if len(sys.argv) > 3 else 0; s1 = float(sys.argv[4]) if len(sys.argv) > 4 else len(a) / 32000
    pick = [int(x) for x in sys.argv[5].split('+')] if len(sys.argv) > 5 else list(range(min(2, len(ch))))   # channels to add up
    ref = sum(ch[i] for i in pick)
    if rate != 32000:
        t = np.arange(int(len(ref) * 32000 / rate)) * rate / 32000
        ref = np.interp(t, np.arange(len(ref)), ref)
    mono = a[:, 0] + a[:, 1]
    N = 1 << int(np.ceil(np.log2(len(ref) + 32000)))
    F = np.fft.rfft(ref, N); cs = np.concatenate(([0], np.cumsum(ref * ref)))
    t = s0
    while t + 1 <= s1:
        seg = mono[int(t * 32000):int(t * 32000) + 32000]
        e = np.dot(seg, seg)
        if e > 0:
            c = np.fft.irfft(F * np.conj(np.fft.rfft(seg, N)), N)[:len(ref) - 32000]
            en = np.sqrt(np.maximum(cs[32000:32000 + len(c)] - cs[:len(c)], 1) * e)
            r = c / en; k = int(np.argmax(r))
            print(f'rec {t:6.1f} s = track {k / 32000:8.3f} s  (lag {t - k / 32000:8.4f})  corr {r[k]:.3f}')
        t += 1
main()
