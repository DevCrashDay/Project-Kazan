"""Summer Eliza: assemble the costume model in Eliza's (chr227) Unity mesh space.

Sources (Tekken Mobile bundles):
  Eliza (227, costume 00)        head + neck skin, eyelashes/brows (har1), hair (har2), eyes (trs),
                                 horns (cos)
  Summer Lili (701, costume 00)  body skin below the neck, frilled bikini top + ruffle skirt (cos)
  Summer Asuka (702, costume 00) flip-flops (cos)
Lili/Asuka geometry is refitted to Eliza's skeleton per bone (bone-anchored offsets, global scale
from the hip height) and re-weighted to Eliza's bones by name (missing bones -> nearest ancestor).
A black choker with a red stone covers the neck seam. Textures: per renderer an atlas of the
source textures; bikini recoloured black with crimson lace/bows, body skin matched to Eliza's tone.

assemble(lod) -> {part: dict(V, N, UV, F, B (n,4 bone names), W (n,4))}, {part: dict(dif, nor)}
"""
import collections, colorsys
import numpy as np
from PIL import Image
from se_lib import Char, texture, components

NECK_CUT = 1.465         # Eliza mesh-space z of the head/body seam (Neck bone at 1.433, Head 1.547)
NECK_R = 0.115           # radius around the neck axis that belongs to the neck/head
OVERLAP = 0.012

_cache = {}


def char(cid):
    if cid not in _cache:
        _cache[cid] = Char(cid)
    return _cache[cid]


# ---------------------------------------------------------------- refit
def refit(src, dst, d, keep_v):
    """src part d (vertices keep_v) -> dst space. Returns V, N, B (bone names in dst), W"""
    s = (dst.G['Hip'][2, 3]) / (src.G['Hip'][2, 3])
    common = set(src.G) & set(dst.G)

    def anchor(b):
        while b is not None and b not in common:
            b = src.parent.get(b)
        return b or 'Hip'

    def dst_bone(b):
        while b is not None and b not in dst.G:
            b = src.parent.get(b)
        return b or 'Hip'
    V, N, B, W = d['V'][keep_v], d['N'][keep_v], d['B'][keep_v], d['W'][keep_v]
    out = np.zeros_like(V)
    for k in range(B.shape[1]):
        a = [anchor(b) for b in B[:, k]]
        pL = np.array([src.G[x][:3, 3] for x in a])
        pE = np.array([dst.G[x][:3, 3] for x in a])
        out += W[:, k:k + 1] * (pE + s * (V - pL))
    out /= np.maximum(W.sum(1, keepdims=True), 1e-9)
    B2 = np.vectorize(dst_bone, otypes=[object])(B)
    return out, N, B2, W


def submesh(d, keep_v):
    """faces of d whose 3 vertices are all kept, re-indexed"""
    idx = -np.ones(len(d['V']), np.int64)
    idx[keep_v] = np.arange(keep_v.sum() if keep_v.dtype == bool else len(keep_v))
    F = idx[d['F']]
    return F[(F >= 0).all(1)]


def neck_axis(e):
    hp, np_ = e.G['Head'][:3, 3], e.G['Neck'][:3, 3]
    return (hp[:2] + np_[:2]) / 2


# ---------------------------------------------------------------- textures
def recolor_bikini(img):
    """Lili's navy/white bikini -> gothic: black fabric, crimson lace, bows and trims"""
    a = img.astype(np.float32) / 255
    rgb, al = a[..., :3], a[..., 3:]
    mx, mn = rgb.max(-1), rgb.min(-1)
    sat = (mx - mn) / np.maximum(mx, 1e-6)
    lum = rgb @ np.array([0.3, 0.59, 0.11])
    white = (sat < 0.28) & (mx > 0.55)
    out = np.empty_like(rgb)
    # fabric: deep black with a faint wine undertone, keeping the shading
    shade = (lum / max(np.percentile(lum[~white], 95), 1e-3)).clip(0, 1.2)[..., None]
    out[:] = np.array([0.075, 0.035, 0.045]) * (0.45 + 0.9 * shade)
    # lace/bows/trim: crimson, keep the lace detail through the luminance
    v = (lum[..., None] - 0.45) / 0.55
    red = np.array([0.62, 0.03, 0.07]) * (0.55 + 0.6 * v.clip(0, 1)) + np.array([0.12, 0, 0.01]) * v.clip(0, 1) ** 4
    out = np.where(white[..., None], red, out)
    return (np.concatenate([out.clip(0, 1), al], -1) * 255).astype(np.uint8)


def recolor_sandals(img):
    """Asuka's pink flip-flops -> black soles, red straps"""
    a = img.astype(np.float32) / 255
    rgb, al = a[..., :3], a[..., 3:]
    lum = (rgb @ np.array([0.3, 0.59, 0.11]))[..., None]
    h = np.array([colorsys.rgb_to_hsv(*p)[0] for p in rgb.reshape(-1, 3)[::1]]).reshape(lum.shape)
    pinkish = (rgb[..., 0:1] > rgb[..., 1:2] + 0.12)
    red = np.array([0.6, 0.02, 0.06]) * (0.5 + 0.7 * lum)
    blk = np.array([0.06, 0.04, 0.045]) * (0.6 + 0.8 * lum)
    out = np.where(pinkish, red, blk)
    return (np.concatenate([out.clip(0, 1), al], -1) * 255).astype(np.uint8)


def match_skin(img, ref, mask_img=None):
    """per-channel mean/std transfer of img's skin colours onto ref's skin tone"""
    a = img[..., :3].astype(np.float32)
    r = ref[..., :3].astype(np.float32)

    def skin(x):
        m = (x[..., 0] > 90) & (x[..., 0] > x[..., 2] + 15) & (x[..., 0] >= x[..., 1])
        return x[m]
    sa, sr = skin(a), skin(r)
    out = (a - sa.mean(0)) / (sa.std(0) + 1e-3) * sr.std(0) + sr.mean(0)
    out = np.concatenate([out.clip(0, 255), img[..., 3:].astype(np.float32)], -1)
    return out.astype(np.uint8)


def atlas(tiles, H=512):
    """tiles: list of (rgba, uv_rect name). Horizontal strip of equal-height tiles (all resized to
    the tallest height). Returns image and {name: (u0, u1)} in [0,1] (V is unchanged)."""
    imgs = []
    for t, _ in tiles:
        if t.shape[0] != H:
            t = np.asarray(Image.fromarray(t).resize((t.shape[1] * H // t.shape[0], H), Image.LANCZOS))
        imgs.append(t)
    Wt = sum(i.shape[1] for i in imgs)
    W2 = 1 << int(np.ceil(np.log2(Wt)))
    out = np.zeros((H, W2, 4), np.uint8)
    rect, x = {}, 0
    for (t, name), im in zip(tiles, imgs):
        out[:, x:x + im.shape[1]] = im
        rect[name] = (x / W2, (x + im.shape[1]) / W2)
        x += im.shape[1]
    return out, rect


def remap_u(UV, r):
    """UVs (may tile outside 0..1? clamp to the cell) into an atlas column"""
    U = UV.copy()
    U[:, 0] = r[0] + np.clip(U[:, 0], 0, 1) * (r[1] - r[0])
    return U


# ---------------------------------------------------------------- choker
def choker(e, n_seg=48):
    """band ring around the neck at the seam + a small red stone at the front.
    UVs point into the 'choker' cell of the cos atlas (left half black velvet, right half red)."""
    c = neck_axis(e)
    sk = e.parts[('skn', 0)]
    V = sk['V']
    band = V[(np.abs(V[:, 2] - NECK_CUT) < 0.012) & (np.hypot(V[:, 0] - c[0], V[:, 1] - c[1]) < NECK_R)]
    ang = np.arctan2(band[:, 1] - c[1], band[:, 0] - c[0])
    rad = np.hypot(band[:, 0] - c[0], band[:, 1] - c[1])
    th = np.linspace(-np.pi, np.pi, n_seg, endpoint=False)
    # max radius per angular sector (neck is not round), smoothed, plus clearance
    rr = np.array([rad[np.abs(((ang - t + np.pi) % (2 * np.pi)) - np.pi) < 0.35].max() for t in th])
    rr = np.convolve(np.r_[rr[-2:], rr, rr[:2]], np.ones(5) / 5, 'valid') + 0.004
    z0, z1 = NECK_CUT - 0.016, NECK_CUT + 0.016
    P, Nn, UV = [], [], []
    for z, flare in ((z0, 0.003), (z1, 0.0)):
        for t, r in zip(th, rr):
            P.append([c[0] + np.cos(t) * (r + flare), c[1] + np.sin(t) * (r + flare), z])
            Nn.append([np.cos(t), np.sin(t), 0])
            UV.append([0.25, 0.5])
    n = n_seg
    F = []
    for i in range(n):
        j = (i + 1) % n
        F += [[i, j, n + i], [j, n + j, n + i]]
    P, Nn, UV, F = np.array(P), np.array(Nn), np.array(UV), np.array(F)
    # stone: an octahedron at the front (front is -y)
    k = np.argmin(np.abs(th - (-np.pi / 2)))
    front = np.array([c[0], c[1] - rr[k] - 0.004, NECK_CUT - 0.004])
    sz = np.array([0.008, 0.005, 0.011])
    oct_v = np.array([[1, 0, 0], [-1, 0, 0], [0, 1, 0], [0, -1, 0], [0, 0, 1], [0, 0, -1]], float)
    oct_f = np.array([[0, 2, 4], [2, 1, 4], [1, 3, 4], [3, 0, 4], [2, 0, 5], [1, 2, 5], [3, 1, 5], [0, 3, 5]])
    SP = front + oct_v * sz
    SN = oct_v
    SUV = np.tile([0.75, 0.5], (6, 1))
    F = np.concatenate([F, oct_f + len(P)])
    P = np.concatenate([P, SP]); Nn = np.concatenate([Nn, SN]); UV = np.concatenate([UV, SUV])
    # winding: outward
    fn = np.cross(P[F[:, 1]] - P[F[:, 0]], P[F[:, 2]] - P[F[:, 0]])
    ctr = np.r_[c, NECK_CUT]
    out = (np.sum(fn * (P[F].mean(1) - ctr), 1) > 0)
    F[~out] = F[~out][:, [0, 2, 1]]
    B = np.array([['Neck', 'Spine2', 'Neck', 'Neck']] * len(P), object)
    W = np.tile([0.7, 0.3, 0, 0], (len(P), 1)).astype(float)
    return dict(V=P, N=Nn, UV=UV, F=F, B=B, W=W)


def choker_tile():
    t = np.zeros((64, 64, 4), np.uint8)
    t[..., 3] = 255
    t[:, :32, :3] = (16, 10, 12)        # black velvet
    t[:, 32:, :3] = (150, 8, 20)        # crimson stone
    return t


# ---------------------------------------------------------------- assembly
def assemble(lod=0):
    e, l, a = char('227'), char('701'), char('702')
    out, tex = {}, {}
    c = neck_axis(e)

    # ---------------- skin: Eliza head/neck + Lili body
    de = e.parts[('skn', lod)]
    r_e = np.hypot(de['V'][:, 0] - c[0], de['V'][:, 1] - c[1])
    keep_e = (de['V'][:, 2] > NECK_CUT - OVERLAP) & ((r_e < NECK_R) | (de['V'][:, 2] > NECK_CUT + 0.06))
    dl = l.parts[('skn', lod)]
    Vl, Nl, Bl, Wl = refit(l, e, dl, np.ones(len(dl['V']), bool))
    r_l = np.hypot(Vl[:, 0] - c[0], Vl[:, 1] - c[1])
    keep_l = ~((Vl[:, 2] > NECK_CUT + OVERLAP) & (r_l < NECK_R))
    tn_e, td_e = texture(de['mat_obj']); _, tnor_e = texture(de['mat_obj'], '_NormalMap')
    tn_l, td_l = texture(dl['mat_obj']); _, tnor_l = texture(dl['mat_obj'], '_NormalMap')
    td_l2 = match_skin(td_l, td_e)
    dif, rect = atlas([(td_e, 'e'), (td_l2, 'l')])
    nor, _ = atlas([(tnor_e, 'e'), (tnor_l, 'l')])
    Fe = submesh(de, keep_e)
    Fl = submesh(dict(V=Vl, F=dl['F']), keep_l)
    ke = np.where(keep_e)[0]; kl = np.where(keep_l)[0]
    out['skn'] = dict(
        V=np.concatenate([de['V'][ke], Vl[kl]]), N=np.concatenate([de['N'][ke], Nl[kl]]),
        UV=np.concatenate([remap_u(de['UV'][ke], rect['e']), remap_u(dl['UV'][kl], rect['l'])]),
        F=np.concatenate([Fe, Fl + len(ke)]),
        B=np.concatenate([de['B'][ke], Bl[kl]]), W=np.concatenate([de['W'][ke], Wl[kl]]))
    tex['skn'] = dict(dif=dif, nor=nor)

    # ---------------- costume: Lili bikini + Asuka flip-flops + Eliza horns + choker
    dc = l.parts[('cos', lod)]
    Vb, Nb, Bb, Wb = refit(l, e, dc, np.ones(len(dc['V']), bool))
    _, cos_l = texture(dc['mat_obj']); _, cosn_l = texture(dc['mat_obj'], '_NormalMap')
    da = a.parts[('cos', lod)]
    feet = np.isin(da['B'][:, 0], ['L_Foot__offset', 'R_Foot__offset', 'L_Toe__offset', 'R_Toe__offset']) \
        & (da['V'][:, 2] < 0.12)
    lab = components(da['V'], da['F'])
    feet = np.isin(lab, np.unique(lab[feet]))
    feet &= np.isin(lab, [x for x in np.unique(lab) if da['V'][lab == x][:, 2].max() < 0.15])
    Va, Na, Ba, Wa = refit(a, e, da, feet)
    Fa = submesh(da, feet)
    _, cos_a = texture(da['mat_obj']); _, cosn_a = texture(da['mat_obj'], '_NormalMap')
    dh = e.parts[('cos', lod)]
    labh = components(dh['V'], dh['F'])
    horn_lab = [x for x in np.unique(labh) if (dh['B'][labh == x, 0] == 'Head').mean() > 0.9
                and dh['V'][labh == x][:, 2].min() > 1.5]
    horns = np.isin(labh, horn_lab)
    Fh = submesh(dh, horns)
    _, cos_e = texture(dh['mat_obj']); _, cosn_e = texture(dh['mat_obj'], '_NormalMap')
    ch = choker(e)
    flat = np.zeros((64, 64, 4), np.uint8); flat[..., :] = (128, 128, 255, 255)
    dif, rect = atlas([(recolor_bikini(cos_l), 'l'), (recolor_sandals(cos_a), 'a'), (cos_e, 'e'), (choker_tile(), 'c')])
    nor, _ = atlas([(cosn_l, 'l'), (cosn_a, 'a'), (cosn_e, 'e'), (flat, 'c')])
    rg = [texture(m, '_RoughnessMap')[1] for m in (dc['mat_obj'], da['mat_obj'], dh['mat_obj'])]
    rg = [x if x is not None else np.full((64, 64, 4), 128, np.uint8) for x in rg]
    rgc = np.zeros((64, 64, 4), np.uint8); rgc[..., :3] = 150; rgc[:, 32:, :3] = 60; rgc[..., 3] = 255
    rgh, _ = atlas([(rg[0], 'l'), (rg[1], 'a'), (rg[2], 'e'), (rgc, 'c')])
    hk = np.where(horns)[0]; fk = np.where(feet)[0]
    parts = [
        (Vb, Nb, remap_u(dc['UV'], rect['l']), dc['F'], Bb, Wb),
        (Va, Na, remap_u(da['UV'][fk], rect['a']), Fa, Ba, Wa),
        (dh['V'][hk], dh['N'][hk], remap_u(dh['UV'][hk], rect['e']), Fh, dh['B'][hk], dh['W'][hk]),
        (ch['V'], ch['N'], remap_u(ch['UV'], rect['c']), ch['F'], ch['B'], ch['W']),
    ]
    out['cos'] = merge(parts)
    tex['cos'] = dict(dif=dif, nor=nor, rgh=rgh)

    # ---------------- Eliza's own hair, lashes/brows, eyes
    for part in ('har1', 'har2'):
        d = e.parts[(part, lod)]
        out[part] = dict(V=d['V'], N=d['N'], UV=d['UV'], F=d['F'], B=d['B'], W=d['W'])
    d = e.parts[('trs', lod)]
    eyes = d['B'][:, 0] == 'Head'
    lab = components(d['V'], d['F'])
    eyes = np.isin(lab, [x for x in np.unique(lab) if d['V'][lab == x][:, 2].min() > 1.5])
    k = np.where(eyes)[0]
    out['trs'] = dict(V=d['V'][k], N=d['N'][k], UV=d['UV'][k], F=submesh(d, eyes), B=d['B'][k], W=d['W'][k])
    return out, tex


def merge(parts):
    V, N, UV, F, B, W, base = [], [], [], [], [], [], 0
    for v, n, uv, f, b, w in parts:
        V.append(v); N.append(n); UV.append(uv); F.append(f + base); B.append(b); W.append(w); base += len(v)
    return dict(V=np.concatenate(V), N=np.concatenate(N), UV=np.concatenate(UV), F=np.concatenate(F),
                B=np.concatenate(B), W=np.concatenate(W))
