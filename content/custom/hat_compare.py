import os
"""Head close-ups: T5 Lili + hat (top row) vs Tekken Mobile Lili + fitted hat (bottom row).
  py -3.13 hat_compare.py <chr210 bundle> <T5 Lili_base.glb> <hat glb> <out.png> [scale_mul dx dy dz rx ry rz]
dx..: extra offset (m, TM mesh space: x Lili's left?, y back, z up) / rotation (deg) applied after the fit"""
import sys, numpy as np
from PIL import Image
sys.path.insert(0, (os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '../..')) + r'\toolchain\t5dr-scripts'))
from se_lib import Char, UnityPy, texture
from render_glb import load, render
from build_item_bundle import head_fit, t5_to_tm


def crop(p, keep):
    F = p['idx'][keep[p['idx']].all(1)]
    used = np.unique(F)
    if not len(used):
        return None
    rm = -np.ones(len(p['pos']), int); rm[used] = np.arange(len(used))
    return dict(p, pos=p['pos'][used], nrm=p['nrm'][used], uv=p['uv'][used], idx=rm[F])


def euler(rx, ry, rz):
    """rotation matrix Rz @ Ry @ Rx (degrees)"""
    a, b, c = np.radians([rx, ry, rz])
    X = np.array([[1, 0, 0], [0, np.cos(a), -np.sin(a)], [0, np.sin(a), np.cos(a)]])
    Y = np.array([[np.cos(b), 0, np.sin(b)], [0, 1, 0], [-np.sin(b), 0, np.cos(b)]])
    Z = np.array([[np.cos(c), -np.sin(c), 0], [np.sin(c), np.cos(c), 0], [0, 0, 1]])
    return Z @ Y @ X


def main(lb, base, hatf, out, *adj):
    t5 = load(base); hat = load(hatf)
    top = [q for q in (crop(p, (p['pos'][:, 1] > 0.56) & (np.abs(p['pos'][:, 0]) < 0.11)) for p in t5) if q] + hat
    lili = Char('210', env=UnityPy.load(lb))
    s, off = head_fit(t5, lili)
    conv = lambda V: np.stack([-V[:, 0], V[:, 2], -V[:, 1]], 1)       # TM mesh -> glTF-like view space
    bot = []
    for (part, lod), d in lili.parts.items():
        if lod or part not in ('skn', 'har1', 'har2', 'cos'):
            continue
        UV = d['UV'].copy(); UV[:, 1] = 1 - UV[:, 1]
        p = dict(pos=conv(d['V']), nrm=conv(d['N']), uv=UV, idx=d['F'], tex=texture(d['mat_obj'])[1],
                 wrap=(33071, 33071), alpha='OPAQUE' if part in ('skn', 'cos') else 'MASK', cutoff=0.5)
        q = crop(p, (d['V'][:, 2] > 1.5) & (np.abs(d['V'][:, 0]) < 0.3))
        if q:
            bot.append(q)
    adj = [float(x) for x in adj] + [1, 0, 0, 0, 0, 0, 0][len(adj):]
    for p in hat:
        q = t5_to_tm(p['pos']) * s + off
        piv = q.mean(0)
        q = (q - piv) @ euler(*adj[4:7]).T * adj[0] + piv + adj[1:4]
        bot.append(dict(p, pos=conv(q), nrm=conv(t5_to_tm(p['nrm']))))
    rows = [np.concatenate([render(r, y, size=360, pitch=5) for y in (0, 60, 90, 180)], 1) for r in (top, bot)]
    Image.fromarray(np.concatenate(rows, 0).astype(np.uint8)).save(out)
    print('fit', round(s, 3), off.round(3), '->', out)


if __name__ == '__main__':
    main(*sys.argv[1:])
