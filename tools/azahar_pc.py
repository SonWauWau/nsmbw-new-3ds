"""Program counter samples of the 3DS program in the test Azahar, through its GDB port (runs with Windows Python):
  python.exe azahar_pc.py OUT SECONDS WAIT [PORT]     waits WAIT s after the connection (the game runs), then samples for SECONDS s
OUT: one line per sample and thread: sample thread pc lr sp   (hex; pc 0 = not readable)"""
import socket, sys, time
out, secs, wait = sys.argv[1], float(sys.argv[2]), float(sys.argv[3]); port = int(sys.argv[4]) if len(sys.argv) > 4 else 24689
t0 = time.time()
while True:
    try: s = socket.create_connection(('127.0.0.1', port), 2); break
    except OSError:
        if time.time() - t0 > 25: sys.exit('no GDB port')
        time.sleep(0.3)
s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1); s.settimeout(5); buf = b''
def send(p): s.sendall(b'$' + p + b'#%02x' % (sum(p) & 255))
def recv():
    global buf
    while True:
        i = buf.find(b'$'); j = buf.find(b'#', i + 1)
        if i >= 0 and j >= 0 and len(buf) >= j + 3: p = buf[i + 1:j]; buf = buf[j + 3:]; s.sendall(b'+'); return p
        d = s.recv(65536)
        if not d: raise EOFError
        buf += d
def ask(p): send(p); return recv()
print('connected after %.1f s' % (time.time() - t0)); print('?', ask(b'?')[:80])
def threads():
    l = []; r = ask(b'qfThreadInfo')
    while r[:1] == b'm': l += r[1:].split(b','); r = ask(b'qsThreadInfo')
    return l
print('threads', threads()[:20])
f = open(out, 'w'); n = 0
send(b'c'); time.sleep(wait); t1 = time.time()
while time.time() - t1 < secs:
    s.sendall(b'\x03')
    try: recv()
    except socket.timeout: print('no stop'); continue
    for t in threads():
        ask(b'Hg' + t); g = ask(b'g')
        w = lambda k: int.from_bytes(bytes.fromhex(g[k * 8:k * 8 + 8].decode()), 'little') if len(g) >= k * 8 + 8 and b'x' not in g[k * 8:k * 8 + 8] else 0
        f.write('%d %s %x %x %x\n' % (n, t.decode(), w(15), w(14), w(13)))
    n += 1; send(b'c'); time.sleep(0.004)
f.close(); print(n, 'samples in %.1f s' % (time.time() - t1))
try: ask(b'\x03')
except Exception: pass
s.close()
