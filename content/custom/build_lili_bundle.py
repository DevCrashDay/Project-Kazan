"""Put the Tekken 5 DR (PSP) Lili mesh into Tekken Mobile's Lili bundle (bnsi.character.chr210).

  py -3.13 build_lili_bundle.py <in bundle> <T5 Lili_bind.glb> <out bundle> [--preview out.png]

For every costume variant (00..03) and LOD (0, 1) of Char_210:
  cos renderer  <- the opaque T5 parts, texture = atlas of the T5 textures
  trs renderer  <- the alpha-masked T5 parts (lace, hair ends, feathers); trs is the premultiplied-
                   alpha material, the atlas is premultiplied
  skn, har1, har2 <- empty meshes (nothing drawn)
Both used renderers get the union of the variant's bones, so the T5 mesh can follow body, hair
(swing physics) and bust bones. Weights: inverse-distance blend of the 4 nearest Tekken Mobile
vertices after aligning the two T-poses (per-axis scale: arm span, shoulder height). The hat region
(T5 y > HAT_Y) is rigid on Head; facial bones are folded into Head so expressions don't tear the
T5 face. Normal maps -> flat, roughness maps -> their mean value (the originals follow the TM UVs).
"""
import sys, io, argparse, collections
import numpy as np
from PIL import Image
from tmlib import variants, mesh_arrays, t5_mesh, UnityPy
from UnityPy.enums import TextureFormat

HAT_Y = 0.64            # T5 units: everything above is hat / top of the head
SCALE_TEX = 2           # nearest upscale of the tiny PSP textures inside the atlas
PAD = 4
MATERIAL_FLOATS = {'_NonMetalF0': 0.04, '_MetalF0': 0.04, '_F0': 0.04, '_SpecularMultiply': 1.0}
FACE_BONES = ('Jaw', 'Lip', 'Eye', 'Mayu', 'Hoho', 'Hana', 'Kobana', 'Mabuta', 'Eyelid', 'Chobo', 'Eyecorner')


# ------------------------------------------------------------------ hair
HAIR_SCALE = 4           # hair strand textures: smooth 4x upscale (SCALE_TEX for the rest)


def is_hair(tex):
    """blonde alpha-masked strand texture (lace is white/grey, ribbons red)"""
    a = tex[:, :, 3] > 0
    if a.sum() < 16:
        return False
    r, g, b = tex[a][:, :3].astype(float).mean(0)
    return r > 120 and r - b > 30 and g - b > 15 and r - g < 45


def hair_texture(tex):
    """The PSP strand texture is 1-2 texel strands with transparent gaps, which reads as dense
    hair at 480x272 but as a see-through zigzag at 1080p. Thicken the strands (alpha dilated one
    texel sideways), fill their colour from the strand, binarise alpha for the cutout shader and
    upscale smoothly so strand edges are not stepped."""
    from PIL import Image as _I
    rgb = tex[:, :, :3].astype(np.float32)
    a = tex[:, :, 3].astype(np.float32) / 255
    # colour bleed into transparent texels (nearest strand horizontally) so dilation keeps hair colour
    filled = rgb.copy()
    known = a > 0.1
    for _ in range(4):
        for s in (1, -1):
            sh = np.roll(filled, s, 1); shk = np.roll(known, s, 1)
            take = ~known & shk
            filled[take] = sh[take]; known = known | take
    a2 = np.maximum(a, np.maximum(np.roll(a, 1, 1), np.roll(a, -1, 1)))      # 1-texel sideways dilation
    h, w = a.shape
    big_rgb = np.asarray(_I.fromarray(filled.clip(0, 255).astype(np.uint8)).resize((w * HAIR_SCALE, h * HAIR_SCALE), _I.BICUBIC))
    big_a = np.asarray(_I.fromarray((a2 * 255).astype(np.uint8)).resize((w * HAIR_SCALE, h * HAIR_SCALE), _I.BILINEAR))
    big_a = np.where(big_a >= 96, 255, 0).astype(np.uint8)
    return np.dstack([big_rgb, big_a])


# ------------------------------------------------------------------ atlas
def build_atlas(prims, premultiply):
    cells = []
    for p in prims:
        tex = p['tex'] if p['tex'] is not None else np.full((4, 4, 4), 255, np.uint8)
        uv = p['uv'] if p['uv'] is not None else np.zeros((len(p['pos']), 2))
        rng = []
        for ax in (0, 1):
            if p['wrap'][ax] == 33071:
                rng.append((0, 1))
            else:
                n0 = int(np.floor(uv[:, ax].min() + 1e-4)); n1 = int(np.ceil(uv[:, ax].max() - 1e-4))
                rng.append((n0, max(n1, n0 + 1)))
        nu, nv = rng[0][1] - rng[0][0], rng[1][1] - rng[1][0]
        if premultiply and is_hair(tex):
            img = np.tile(hair_texture(tex), (nv, nu, 1))
        else:
            img = np.tile(tex, (nv, nu, 1))
            img = img.repeat(SCALE_TEX, 0).repeat(SCALE_TEX, 1)
        modes = ['edge' if p['wrap'][1] == 33071 else 'wrap', 'edge' if p['wrap'][0] == 33071 else 'wrap']
        img = np.pad(img, ((PAD, PAD), (0, 0), (0, 0)), mode=modes[0])
        img = np.pad(img, ((0, 0), (PAD, PAD), (0, 0)), mode=modes[1])
        cells.append(dict(img=img, rng=rng, uv=uv))
    # shelf packing, tallest first
    W = max(1024, 1 << int(np.ceil(np.log2(max(c['img'].shape[1] for c in cells)))))
    order = sorted(range(len(cells)), key=lambda i: -cells[i]['img'].shape[0])
    x = y = shelf = 0
    for i in order:
        h, w = cells[i]['img'].shape[:2]
        if x + w > W:
            x, y, shelf = 0, y + shelf, 0
        cells[i]['xy'] = (x, y)
        x += w; shelf = max(shelf, h)
    H = 1 << int(np.ceil(np.log2(max(y + shelf, 1))))
    atlas = np.zeros((H, W, 4), np.uint8)
    out_uv = []
    for c in cells:
        h, w = c['img'].shape[:2]; x0, y0 = c['xy']
        atlas[y0:y0 + h, x0:x0 + w] = c['img']
        t = np.empty_like(c['uv'])
        for ax in (0, 1):
            a, b = c['rng'][ax]
            t[:, ax] = (np.clip(c['uv'][:, ax], 0, 1) - a) / (b - a) if (a, b) == (0, 1) else (c['uv'][:, ax] - a) / (b - a)
        cw, ch = w - 2 * PAD, h - 2 * PAD
        u = (x0 + PAD + t[:, 0] * cw) / W
        v_img = (y0 + PAD + t[:, 1] * ch) / H
        out_uv.append(np.stack([u, 1.0 - v_img], 1))          # Unity: V up
    if premultiply:
        a = atlas[:, :, 3:4].astype(np.float32) / 255
        atlas[:, :, :3] = (atlas[:, :, :3] * a).astype(np.uint8)
    return atlas, out_uv


# ------------------------------------------------------------------ geometry
def t5_to_tm(P, s_side, s_up, s_depth, off):
    """T5 glTF space (x, y up, z front) -> Unity mesh space (z up, front -y, left-handed: x mirrored)"""
    return np.stack([-P[:, 0] * s_side, -P[:, 2] * s_depth, P[:, 1] * s_up], 1) + off


def shoulder_and_span(X, up, side):
    h = X[:, up]
    tips = X[np.abs(X[:, side]) > 0.95 * np.abs(X[:, side]).max()]
    return tips[:, up].mean() - h.min(), np.abs(X[:, side]).max()


def knn_weights(Q, S, SJ, SW, nbones, k=4, chunk=512):
    out = np.zeros((len(Q), nbones))
    for i in range(0, len(Q), chunk):
        q = Q[i:i + chunk]
        d = ((q[:, None, :] - S[None]) ** 2).sum(2)
        nn = np.argpartition(d, k, axis=1)[:, :k]
        dd = np.sqrt(np.take_along_axis(d, nn, 1)) + 1e-4
        wnn = 1 / dd; wnn /= wnn.sum(1, keepdims=True)
        for kk in range(k):
            src = nn[:, kk]
            for s in range(SJ.shape[1]):
                np.add.at(out, (np.arange(len(q)) + i, SJ[src, s]), wnn[:, kk] * SW[src, s])
    return out


def top4(Wfull):
    idx = np.argsort(-Wfull, 1)[:, :4]
    w = np.take_along_axis(Wfull, idx, 1)
    w /= np.maximum(w.sum(1, keepdims=True), 1e-9)
    return idx, w


# ------------------------------------------------------------------ unity writing
def vertex_blob(P, N, UV):
    n = len(P)
    s0 = np.zeros((n, 10), np.float32)
    s0[:, 0:3] = P; s0[:, 3:6] = N; s0[:, 6:10] = (1, 0, 0, 1)   # tangent unused with a flat normal map
    a = s0.tobytes()
    a += b'\0' * ((-len(a)) % 16)
    return a + UV.astype(np.float32).tobytes()


def write_mesh(mobj, P, N, UV, F, J, W, bindposes, hashes):
    t = mobj.read_typetree()
    n = len(P)
    if n:
        lo, hi = P.min(0), P.max(0)
    else:
        lo = hi = np.zeros(3)
    aabb = {'m_Center': dict(zip('xyz', ((lo + hi) / 2).tolist())), 'm_Extent': dict(zip('xyz', ((hi - lo) / 2).tolist()))}
    idx = np.asarray(F, np.uint16).reshape(-1)
    t['m_SubMeshes'] = [dict(firstByte=0, indexCount=int(idx.size), topology=0, baseVertex=0, firstVertex=0,
                             vertexCount=n, localAABB=aabb)]
    t['m_BindPose'] = bindposes
    t['m_BoneNameHashes'] = hashes
    t['m_IndexFormat'] = 0
    t['m_IndexBuffer'] = list(idx.tobytes())
    t['m_Skin'] = [{'weight[0]': float(w[0]), 'weight[1]': float(w[1]), 'weight[2]': float(w[2]), 'weight[3]': float(w[3]),
                    'boneIndex[0]': int(j[0]), 'boneIndex[1]': int(j[1]), 'boneIndex[2]': int(j[2]), 'boneIndex[3]': int(j[3])}
                   for j, w in zip(J, W)]
    vd = t['m_VertexData']
    vd['m_VertexCount'] = n
    vd['m_DataSize'] = vertex_blob(P, N, UV) if n else b''
    t['m_LocalAABB'] = aabb
    t['m_Shapes'] = dict(vertices=[], shapes=[], channels=[], fullWeights=[])
    mobj.save_typetree(t)


def set_texture(tobj, rgba):
    tex = tobj.read()
    tex.set_image(Image.fromarray(rgba, 'RGBA'), target_format=TextureFormat.RGBA32, mipmap_count=1)
    tex.save()


# ------------------------------------------------------------------ main
def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('bundle'); ap.add_argument('glb'); ap.add_argument('out')
    ap.add_argument('--atlas-dir')
    a = ap.parse_args()
    env = UnityPy.load(a.bundle)
    var = variants(env)
    prims = t5_mesh(a.glb)
    opaque = [p for p in prims if p['alpha'] == 'OPAQUE']
    alpha = [p for p in prims if p['alpha'] != 'OPAQUE']
    atlasA, uvA = build_atlas(opaque, False)
    atlasB, uvB = build_atlas(alpha, True)
    if a.atlas_dir:
        Image.fromarray(atlasA).save(f'{a.atlas_dir}/atlas_opaque.png')
        Image.fromarray(atlasB).save(f'{a.atlas_dir}/atlas_alpha.png')
    print('atlas', atlasA.shape, atlasB.shape)

    # T5 geometry, merged per group
    def merge(ps, uvs):
        P, N, U, F, base = [], [], [], [], 0
        for p, uv in zip(ps, uvs):
            P.append(p['pos']); N.append(p['nrm']); U.append(uv); F.append(p['idx'] + base); base += len(p['pos'])
        return np.concatenate(P), np.concatenate(N), np.concatenate(U), np.concatenate(F)
    PA, NA, UA, FA = merge(opaque, uvA)
    PB, NB, UB, FB = merge(alpha, uvB)
    P5 = np.concatenate([PA, PB])

    done_tex = set()
    done_mats = set()
    written_meshes = set()
    for var_id in sorted({v for v, _ in var}):
        parts0 = var[(var_id, 0)]
        # union of bones over this variant's LOD0 renderers
        union, bind, hashes = [], [], []
        pos_of = {}
        for part in ('cos', 'skn', 'har1', 'har2', 'trs'):
            o, r, mesh = parts0[part]
            mt = r.m_Mesh.deref().read_typetree()
            for bi, b in enumerate(r.m_Bones):
                if b.path_id not in pos_of:
                    pos_of[b.path_id] = len(union)
                    union.append(b.path_id); bind.append(mt['m_BindPose'][bi]); hashes.append(mt['m_BoneNameHashes'][bi])
        names = [env.objects[0].assets_file.objects[pid].read().m_GameObject.read().m_Name for pid in union]
        head = names.index('Head')
        face = np.array([any(f in nm for f in FACE_BONES) for nm in names])
        # Tekken Mobile source vertices (LOD0 of the variant) with union bone ids
        S, SJ, SW = [], [], []
        for part in ('skn', 'cos', 'har1', 'har2', 'trs'):
            o, r, mesh = parts0[part]
            V, J, W = mesh_arrays(mesh)
            remap = np.array([pos_of[b.path_id] for b in r.m_Bones])
            S.append(V); SJ.append(remap[J[:, :4]]); SW.append(W[:, :4])
        S, SJ, SW = np.concatenate(S), np.concatenate(SJ), np.concatenate(SW)
        # alignment: per-axis scale from shoulder height and arm span, feet on the TM floor
        tm_sh, tm_span = shoulder_and_span(S, 2, 0)
        t5_sh, t5_span = shoulder_and_span(P5, 1, 0)
        s_up, s_side = tm_sh / t5_sh, tm_span / t5_span
        s_depth = s_up
        off = np.array([0.0, 0.0, S[:, 2].min() - P5[:, 1].min() * s_up])
        band_tm = S[(S[:, 2] > S[:, 2].min() + 0.4 * tm_sh) & (S[:, 2] < S[:, 2].min() + 0.6 * tm_sh)]
        Q = t5_to_tm(P5, s_side, s_up, s_depth, off)
        band_q = Q[(Q[:, 2] > Q[:, 2].min() + 0.4 * tm_sh) & (Q[:, 2] < Q[:, 2].min() + 0.6 * tm_sh)]
        off[1] += band_tm[:, 1].mean() - band_q[:, 1].mean()
        print(f'variant {var_id}: bones={len(union)} scale side={s_side:.3f} up={s_up:.3f} off={np.round(off, 3)}')

        def convert(P, N, UV, F):
            Q = t5_to_tm(P, s_side, s_up, s_depth, off)
            NN = np.stack([-N[:, 0] / s_side, -N[:, 2] / s_depth, N[:, 1] / s_up], 1)
            NN /= np.maximum(np.linalg.norm(NN, axis=1, keepdims=True), 1e-9)
            Wf = knn_weights(Q, S, SJ, SW, len(union))
            Wf[:, head] += Wf[:, face].sum(1); Wf[:, face] = 0
            hat = P[:, 1] > HAT_Y
            Wf[hat] = 0; Wf[hat, head] = 1
            J, W = top4(Wf)
            F = F.copy()
            fn = np.cross(Q[F[:, 1]] - Q[F[:, 0]], Q[F[:, 2]] - Q[F[:, 0]])
            agree = (np.sum(fn * (NN[F[:, 0]] + NN[F[:, 1]] + NN[F[:, 2]]), 1) > 0).mean()
            if agree < 0.5:
                F = F[:, [0, 2, 1]]
            return Q, NN, UV, F, J, W, agree
        cA = convert(PA, NA, UA, FA)
        cB = convert(PB, NB, UB, FB)
        print(f'  winding agreement before fix: opaque {cA[6]:.3f} alpha {cB[6]:.3f}')
        bones_pptr = [{'m_FileID': 0, 'm_PathID': pid} for pid in union]
        for lod in (0, 1):
            parts = var[(var_id, lod)]
            for part, (o, r, mesh) in parts.items():
                mobj = r.m_Mesh.deref()
                key = (mobj.path_id, var_id)
                if mobj.path_id in written_meshes:
                    print('  WARNING mesh shared across variants:', mesh.m_Name)
                written_meshes.add(mobj.path_id)
                if part == 'cos':
                    Q, NN, UV, F, J, W, _ = cA
                elif part == 'trs':
                    Q, NN, UV, F, J, W, _ = cB
                else:
                    Q, NN, UV, F, J, W = (np.zeros((0, 3)), np.zeros((0, 3)), np.zeros((0, 2)),
                                          np.zeros((0, 3), int), np.zeros((0, 4), int), np.zeros((0, 4)))
                write_mesh(mobj, Q, NN, UV, F, J, W, bind, hashes)
                rt = o.read_typetree()
                rt['m_Bones'] = bones_pptr
                rt['m_UpdateWhenOffscreen'] = True
                rt['m_AABB']['m_Extent'] = {'x': 2.0, 'y': 2.0, 'z': 2.0}
                o.save_typetree(rt)
                # material textures
                mat = r.m_Materials[0].deref()
                mt = mat.read_typetree()
                if part in ('cos', 'trs') and mat.path_id not in done_mats:
                    # Tekken Mobile's satin costume uses a very high reflectance (F0 0.56, specular x2.5);
                    # on the flat PSP textures that washes everything out to white. Plain dielectric.
                    fl = dict(MATERIAL_FLOATS)
                    mt['m_SavedProperties']['m_Floats'] = [(k, fl.get(k, v)) for k, v in mt['m_SavedProperties']['m_Floats']]
                    mat.save_typetree(mt)
                    done_mats.add(mat.path_id)
                for name, te in mt['m_SavedProperties']['m_TexEnvs']:
                    pid = te['m_Texture']['m_PathID']
                    if (pid == 0 or te['m_Texture']['m_FileID'] != 0 or pid in done_tex or part not in ('cos', 'trs')
                            or name not in ('_MainTex', '_NormalMap', '_RoughnessMap')):
                        continue
                    tobj = mat.assets_file.objects[pid]
                    if name == '_MainTex':
                        set_texture(tobj, atlasA if part == 'cos' else atlasB)
                    elif name == '_NormalMap':
                        set_texture(tobj, np.full((4, 4, 4), (128, 128, 255, 255), np.uint8))
                    elif name == '_RoughnessMap':
                        img = np.asarray(tobj.read().image.convert('RGBA'))
                        set_texture(tobj, np.tile(img.reshape(-1, 4).mean(0).astype(np.uint8), (4, 4, 1)))
                    else:
                        continue
                    done_tex.add(pid)
                    print(f'  texture {name} of {mt["m_Name"]} replaced')
    data = env.file.save(packer='lz4')
    open(a.out, 'wb').write(data)
    print('wrote', a.out, len(data), 'bytes')


if __name__ == '__main__':
    main()
