import os
"""Quick preview of summer_eliza.assemble(): front / side / back panels (+ head close-up).
  py -3.13 se_preview.py out.png [--head]"""
import sys
import numpy as np
from PIL import Image
sys.path.insert(0, (os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '../..')) + r'\toolchain\t5dr-scripts'))
from render_glb import render
import summer_eliza as se
from se_lib import texture


def prims_for(out, tex):
    e = se.char('227')
    prims = []
    for part, d in out.items():
        if part in tex:
            t = tex[part]['dif']
        else:
            t = texture(e.parts[(part, 0)]['mat_obj'])[1]
        V = d['V']
        P = np.stack([-V[:, 0], V[:, 2], -V[:, 1]], 1)          # Unity mesh (z up, front -y) -> y up, front +z
        N = np.stack([-d['N'][:, 0], d['N'][:, 2], -d['N'][:, 1]], 1)
        UV = d['UV'].copy(); UV[:, 1] = 1 - UV[:, 1]
        prims.append(dict(pos=P, nrm=N, uv=UV, idx=d['F'], tex=t, wrap=(33071, 33071),
                          alpha='OPAQUE' if part in ('skn', 'cos') else 'MASK', cutoff=0.5))
    return prims


if __name__ == '__main__':
    out, tex = se.assemble(0)
    for p, d in out.items():
        print(p, len(d['V']), 'verts', len(d['F']), 'tris')
    prims = prims_for(out, tex)
    head = '--head' in sys.argv
    if head:
        sel = []
        for p in prims:
            keep = (p['pos'][:, 1] > 1.3) & (np.abs(p['pos'][:, 0]) < 0.25)
            idx = p['idx'][keep[p['idx']].all(1)]
            if len(idx):
                sel.append(dict(p, idx=idx, pos=p['pos']))
        # restrict bbox by passing only head vertices' extent: render uses all pos -> crop pos
        for p in sel:
            used = np.unique(p['idx'])
            m = np.zeros(len(p['pos']), bool); m[used] = True
            remap = -np.ones(len(m), int); remap[used] = np.arange(len(used))
            p['idx'] = remap[p['idx']]; p['pos'] = p['pos'][used]; p['nrm'] = p['nrm'][used]; p['uv'] = p['uv'][used]
        prims = sel
    panels = [render(prims, y, size=560, pitch=5) for y in (0, 35, 90, 180)]
    Image.fromarray(np.concatenate(panels, 1)).save(sys.argv[1])
    for p, t in tex.items():
        Image.fromarray(t['dif']).save(sys.argv[1].replace('.png', f'_{p}_dif.png'))
    print('saved', sys.argv[1])
