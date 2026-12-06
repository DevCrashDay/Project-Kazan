"""Portrait (1024x1024 RGBA, like common/portraits/<id>) of the Summer Eliza model: simple pose by
linear-blend skinning (arms down, a slight head tilt), 3/4 view, head to knees, transparent
background, 2x supersampled.
  py -3.13 se_portrait.py out.png"""
import sys
import numpy as np
from PIL import Image, ImageFilter
import summer_eliza as se
from se_lib import texture


def rot(axis, deg):
    a = np.radians(deg); axis = np.asarray(axis, float); axis /= np.linalg.norm(axis)
    x, y, z = axis; c, s = np.cos(a), np.sin(a); C = 1 - c
    return np.array([[c + x * x * C, x * y * C - z * s, x * z * C + y * s],
                     [y * x * C + z * s, c + y * y * C, y * z * C - x * s],
                     [z * x * C - y * s, z * y * C + x * s, c + z * z * C]])


POSE = {   # bone: (axis in mesh space, degrees). mesh: z up, front -y, character's left = -x
    'L_Arm': ([0, 1, 0], -68), 'R_Arm': ([0, 1, 0], 62),
    'L_ForeArm': ([0, 0, 1], -35), 'R_ForeArm': ([0, 0, 1], 50),
    'R_Hand': ([1, 0, 0], 20),
    'Head': ([0, 1, 0], 6), 'Spine2': ([0, 1, 0], -3),
    'L_UpLeg': ([0, 1, 0], -4), 'R_UpLeg': ([0, 1, 0], 6),
}


def bone_mats(e):
    M = {}

    def get(b):
        if b in M:
            return M[b]
        p = e.parent.get(b)
        Mp = get(p) if p is not None and p in e.G else np.eye(4)
        L = np.eye(4)
        if b in POSE:
            piv = e.G[b][:3, 3]
            R = rot(*POSE[b])
            L[:3, :3] = R; L[:3, 3] = piv - R @ piv
        M[b] = Mp @ L
        return M[b]
    for b in e.G:
        get(b)
    return M


def pose(d, M):
    V = np.zeros_like(d['V']); N = np.zeros_like(d['N'])
    Vh = np.c_[d['V'], np.ones(len(d['V']))]
    for k in range(4):
        w = d['W'][:, k:k + 1]
        Mk = np.array([M.get(b, np.eye(4)) if b is not None else np.eye(4) for b in d['B'][:, k]])
        V += w * np.einsum('nij,nj->ni', Mk, Vh)[:, :3]
        N += w * np.einsum('nij,nj->ni', Mk[:, :3, :3], d['N'])
    return V / np.maximum(d['W'].sum(1, keepdims=True), 1e-9), N


def render(prims, size, yaw, pitch, center, span):
    img = np.zeros((size, size, 3)); A = np.zeros((size, size)); zb = np.full((size, size), -1e18)
    a, e_ = np.radians(yaw), np.radians(pitch)
    Ry = np.array([[np.cos(a), 0, np.sin(a)], [0, 1, 0], [-np.sin(a), 0, np.cos(a)]])
    Rx = np.array([[1, 0, 0], [0, np.cos(e_), -np.sin(e_)], [0, np.sin(e_), np.cos(e_)]])
    R = Rx @ Ry
    key = np.array([-0.45, 0.55, 0.7]); key /= np.linalg.norm(key)
    fill = np.array([0.6, 0.1, 0.5]); fill /= np.linalg.norm(fill)
    s = size / span
    for pr in prims:
        P = (pr['pos'] - center) @ R.T
        X, Y, Z = P[:, 0] * s + size / 2, -P[:, 1] * s + size / 2, P[:, 2]
        N = pr['nrm'] @ R.T
        tex = pr['tex']; th, tw = tex.shape[:2]
        for tri in pr['idx']:
            xs, ys = X[tri], Y[tri]
            x0, x1 = int(max(np.floor(xs.min()), 0)), int(min(np.ceil(xs.max()), size - 1))
            y0, y1 = int(max(np.floor(ys.min()), 0)), int(min(np.ceil(ys.max()), size - 1))
            if x1 < x0 or y1 < y0:
                continue
            den = (ys[1] - ys[2]) * (xs[0] - xs[2]) + (xs[2] - xs[1]) * (ys[0] - ys[2])
            if abs(den) < 1e-12:
                continue
            gx, gy = np.meshgrid(np.arange(x0, x1 + 1) + .5, np.arange(y0, y1 + 1) + .5)
            w0 = ((ys[1] - ys[2]) * (gx - xs[2]) + (xs[2] - xs[1]) * (gy - ys[2])) / den
            w1 = ((ys[2] - ys[0]) * (gx - xs[2]) + (xs[0] - xs[2]) * (gy - ys[2])) / den
            w2 = 1 - w0 - w1
            m = (w0 >= 0) & (w1 >= 0) & (w2 >= 0)
            if not m.any():
                continue
            z = w0 * Z[tri[0]] + w1 * Z[tri[1]] + w2 * Z[tri[2]]
            sub = zb[y0:y1 + 1, x0:x1 + 1]
            m &= z > sub
            if not m.any():
                continue
            T = pr['uv'][tri]
            u = w0 * T[0, 0] + w1 * T[1, 0] + w2 * T[2, 0]
            v = w0 * T[0, 1] + w1 * T[1, 1] + w2 * T[2, 1]
            t = tex[np.clip((v * th).astype(int), 0, th - 1), np.clip((u * tw).astype(int), 0, tw - 1)].astype(float)
            col, al = t[..., :3] / 255, t[..., 3] / 255
            if pr['mask']:
                m &= al >= 0.5
            n = w0[..., None] * N[tri[0]] + w1[..., None] * N[tri[1]] + w2[..., None] * N[tri[2]]
            n /= np.maximum(np.linalg.norm(n, axis=2, keepdims=True), 1e-9)
            n = np.where((n[..., 2:3] < 0), -n, n)                 # double-sided
            dk = np.clip(n @ key, 0, 1)[..., None]; df = np.clip(n @ fill, 0, 1)[..., None]
            rim = (1 - np.abs(n[..., 2:3])) ** 3
            h = key + np.array([0, 0, 1.0]); h /= np.linalg.norm(h)
            spec = np.clip(n @ h, 0, 1)[..., None] ** 40 * pr['spec']
            c = col * (0.30 + 0.85 * dk + 0.25 * df) + spec + rim * np.array([0.55, 0.12, 0.16]) * 0.6
            img[y0:y1 + 1, x0:x1 + 1][m] = c[m]
            A[y0:y1 + 1, x0:x1 + 1][m] = 1
            sub[m] = z[m]
    return img, A


def main(out_png, size=1024, ss=2):
    geo, tex = se.assemble(0)
    e = se.char('227')
    M = bone_mats(e)
    prims = []
    for part, d in geo.items():
        V, N = pose(d, M)
        t = tex[part]['dif'] if part in tex else texture(e.parts[(part, 0)]['mat_obj'])[1]
        P = np.stack([-V[:, 0], V[:, 2], -V[:, 1]], 1)
        Nn = np.stack([-N[:, 0], N[:, 2], -N[:, 1]], 1)
        Nn /= np.maximum(np.linalg.norm(Nn, axis=1, keepdims=True), 1e-9)
        UV = d['UV'].copy(); UV[:, 1] = 1 - UV[:, 1]
        prims.append(dict(pos=P, nrm=Nn, uv=UV, idx=d['F'], tex=t, mask=part not in ('skn', 'cos'),
                          spec=0.25 if part == 'skn' else (0.35 if part == 'cos' else 0.1)))
    # head to knees: y from ~0.45 to 1.80, centred on the body
    center = np.array([0.02, 1.16, 0.0]); span = 1.42
    img, A = render(prims, size * ss, yaw=-28, pitch=4, center=center, span=span)
    rgba = np.dstack([np.clip(img, 0, 1) * 255, A * 255]).astype(np.uint8)
    im = Image.fromarray(rgba, 'RGBA').resize((size, size), Image.LANCZOS)
    # fade out at the bottom like the game's portraits
    a = np.asarray(im).astype(float)
    fade = np.clip((size - np.arange(size)) / (size * 0.18), 0, 1)[:, None]
    a[..., 3] *= fade
    Image.fromarray(a.astype(np.uint8), 'RGBA').save(out_png)
    print('saved', out_png)


if __name__ == '__main__':
    main(sys.argv[1])
