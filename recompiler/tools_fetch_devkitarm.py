"""(copy of ~/devkitpro_dl/fetch.py) Download devkitpro/devkitarm:20260610 (linux/amd64) layers from Docker Hub (official image)."""
import json, urllib.request, os, sys
REPO, TAG = 'devkitpro/devkitarm', '20260610'
out = os.path.dirname(os.path.abspath(__file__))
def tok():
    return json.load(urllib.request.urlopen(f'https://auth.docker.io/token?service=registry.docker.io&scope=repository:{REPO}:pull'))['token']
def get(url, accept, t):
    return urllib.request.urlopen(urllib.request.Request(url, headers={'Authorization': 'Bearer ' + t, 'Accept': accept}))
t = tok()
idx = json.load(get(f'https://registry-1.docker.io/v2/{REPO}/manifests/{TAG}', 'application/vnd.oci.image.index.v1+json', t))
dg = [m['digest'] for m in idx['manifests'] if m['platform'].get('architecture') == 'amd64'][0]
man = json.load(get(f'https://registry-1.docker.io/v2/{REPO}/manifests/{dg}', 'application/vnd.oci.image.manifest.v1+json', t))
json.dump(man, open(os.path.join(out, 'manifest.json'), 'w'), indent=1)
for i, l in enumerate(man['layers']):
    p = os.path.join(out, f'layer{i}.tar.gz')
    if os.path.exists(p) and os.path.getsize(p) == l['size']: print('have', p); continue
    t = tok()
    r = get(f'https://registry-1.docker.io/v2/{REPO}/blobs/{l["digest"]}', '*/*', t)
    with open(p, 'wb') as f:
        while True:
            b = r.read(1 << 20)
            if not b: break
            f.write(b)
    print('got', p, os.path.getsize(p), 'expected', l['size'])
