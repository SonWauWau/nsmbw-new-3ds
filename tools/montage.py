import sys, zlib, struct, numpy as np
sys.path.insert(0, __import__('os').path.dirname(__import__('os').path.dirname(__import__('os').path.abspath(__file__))))
from gx_render import write_png
def read_png(p):   # only the PNGs gx_render writes: RGBA8, filter 0, one IDAT
    b = open(p, 'rb').read(); w, h = struct.unpack('>II', b[16:24])
    o, idat = 8, b''
    while o < len(b):
        n = struct.unpack('>I', b[o:o+4])[0]; t = b[o+4:o+8]
        if t == b'IDAT': idat += b[o+8:o+8+n]
        o += 12 + n
    raw = np.frombuffer(zlib.decompress(idat), np.uint8).reshape(h, w * 4 + 1)
    return raw[:, 1:].reshape(h, w, 4)
out, cols, files = sys.argv[1], int(sys.argv[2]), sys.argv[3:]
imgs = [read_png(f)[::2, ::2] for f in files]
h, w = imgs[0].shape[:2]
rows = (len(imgs) + cols - 1) // cols
m = np.zeros((rows * (h + 4), cols * (w + 4), 4), np.uint8); m[..., 3] = 255
for i, im in enumerate(imgs):
    r, c = divmod(i, cols); m[r*(h+4):r*(h+4)+im.shape[0], c*(w+4):c*(w+4)+im.shape[1]] = im
write_png(out, m)
