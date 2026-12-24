#!/usr/bin/env python3
"""Where wii_gx.c's instructions go: thousand x86 instructions per frame by function, from the 6th frame on (no first-time decoding).
tools/gx_hot.py NAME [OTHER_GX_REPLAY]   NAME: build/gx_t_NAME.bin + build/ram_NAME.bin; OTHER: an older build of tools/gx_replay.c to compare with"""
import subprocess,os,sys,bisect,numpy as np
from collections import Counter
os.chdir('/home/user/wii_recomp'); n=sys.argv[1]
subprocess.run('cc -O2 -shared -fPIC -o build/rip.so tools/rip.c',shell=True,check=True)
def prof(bin_):
    out='build/wp/rip.bin'
    subprocess.run([bin_,f'build/gx_t_{n}.bin',f'build/ram_{n}.bin','/dev/null','--null','32','--xf-null','--vcache','6'],env=dict(os.environ,LD_PRELOAD=os.path.abspath('build/rip.so'),RIP_OUT=out),stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
    a=np.fromfile(out,np.uint64)
    sy=sorted((int(l[0],16),l[3]) for l in (x.split() for x in subprocess.run(['nm','-S',bin_],capture_output=True,text=True).stdout.splitlines()) if len(l)==4 and l[2] in 'tTwW')
    ad=[s[0] for s in sy]; c=Counter()
    for v in a.tolist():
        i=bisect.bisect_right(ad,v)-1
        c[sy[i][1].split('.')[0] if 0<=i and v<0x200000 else 'libc']+=1
    return c
o=prof(sys.argv[2]) if len(sys.argv)>2 else Counter(); w=prof('build/gx_replay')
k=.211/7
print(f'{"all":26s} {sum(o.values())*k:8.0f} {sum(w.values())*k:8.0f}')
rows=sorted(set(o)|set(w),key=lambda f:-(w[f]))
for f in rows[:34]: print(f'{f:26s} {o[f]*k:8.0f} {w[f]*k:8.0f}  {(w[f]-o[f])*k:+7.0f}')
