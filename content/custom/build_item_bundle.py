import os
"""Build bnsi/customizeitem with one customization item prefab: Lili's Tekken 5 DR Dress Hat.

  py -3.13 build_item_bundle.py <chr508 bundle (template)> <chr210 bundle (Lili, for the head)> \
        <T5 Lili_base.glb> <out bundle> --item <glb>=<prefab>=<bone> [--item ...] [--preview prefix]

How the game shows an item (BCInterfaceUnity.createItemModel): the engine asks for "item/<name>",
C# loads GameObject <name> from bnsi/customizeitem, instantiates it, parents it to the bone named
in customize_items_connect_data (here Head) and applies that record's local pos/rot/scale.
The connect record for this item uses pos 0, rot identity, scale 1, so the mesh is written directly
in Lili's Head-bone space.

The bundle is a copy of chr508 (it has every class a static prop needs and the same shader
dependency, bnsi/shaders) with everything removed except the new objects:
GameObject + Transform + MeshFilter + MeshRenderer (layer 10 like the fighters), a static Mesh with
two submeshes (opaque / alpha-tested), the character Opaque and Punch Through materials and their
textures (atlas; flat normal map; uniform roughness).
Placement: the T5 hat is in T5 Lili's character space; T5 head (above the neck) is fitted to
Tekken Mobile Lili's head (skin + hair above the neck) by bounding box (uniform scale, centre).
"""
import sys, copy, hashlib, argparse, struct
import numpy as np
from PIL import Image
sys.path.insert(0, (os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '../..')) + r'\toolchain\t5dr-scripts'))
from se_lib import Char, UnityPy
from UnityPy.enums import TextureFormat
from render_glb import load as load_glb
from build_lili_bundle import build_atlas

LAYER = 10
HAIR_ROOT = 'ATH_Head_Top'      # hair items (replace the hair) hang here; see hair_rig.py


def t5_to_tm(P):
    """T5 glTF (x, y up, z front) -> Unity mesh space (z up, front -y, x mirrored)"""
    return np.stack([-P[:, 0], -P[:, 2], P[:, 1]], 1)


def head_fit(t5_base, lili):
    """similarity (scale, offset) mapping the T5 head (tm axes) onto TM Lili's head.
    Scale = body height ratio (T5 export units -> metres). Both models are symmetric, so x stays
    centred (a bounding box of everything near the head is not: T5 Lili_base has a prop beside
    the head, which used to push the hat off to one side). Front/back: head centres; height: top of
    the head (T5 head + hair top -> TM top hair 'har1')."""
    P = t5_to_tm(np.concatenate([p['pos'] for p in t5_base]))
    B_all = np.concatenate([d['V'] for (part, lod), d in lili.parts.items() if lod == 0])
    s = float((B_all[:, 2].max() - B_all[:, 2].min()) / (P[:, 2].max() - P[:, 2].min()))
    A = P[(P[:, 2] > P[:, 2].max() - 0.1) & (np.abs(P[:, 0]) < 0.07)]
    neck = lili.G['Neck'][2, 3]
    B = np.concatenate([d['V'] for (part, lod), d in lili.parts.items() if lod == 0 and part in ('skn', 'har1')])
    B = B[(B[:, 2] > neck + 0.03) & (np.abs(B[:, 0]) < 0.12)]
    cy_a, cy_b = (A[:, 1].max() + A[:, 1].min()) / 2, (B[:, 1].max() + B[:, 1].min()) / 2
    off = np.array([0.0, cy_b - s * cy_a, B[:, 2].max() - s * A[:, 2].max()])
    return s, off


def tangents(P, N, UV, F):
    t = np.zeros_like(P); b = np.zeros_like(P)
    e1, e2 = P[F[:, 1]] - P[F[:, 0]], P[F[:, 2]] - P[F[:, 0]]
    d1, d2 = UV[F[:, 1]] - UV[F[:, 0]], UV[F[:, 2]] - UV[F[:, 0]]
    r = d1[:, 0] * d2[:, 1] - d2[:, 0] * d1[:, 1]
    r = np.where(np.abs(r) < 1e-12, 1e-12, r)
    sd = (e1 * d2[:, 1:2] - e2 * d1[:, 1:2]) / r[:, None]
    td = (e2 * d1[:, 0:1] - e1 * d2[:, 0:1]) / r[:, None]
    for k in range(3):
        np.add.at(t, F[:, k], sd); np.add.at(b, F[:, k], td)
    t -= N * np.sum(N * t, 1, keepdims=True)
    bad = np.linalg.norm(t, axis=1) < 1e-9
    t[bad] = np.cross(N[bad], [0, 0, 1]) + 1e-6
    t /= np.linalg.norm(t, axis=1, keepdims=True)
    w = np.where(np.sum(np.cross(N, t) * b, 1) < 0, -1.0, 1.0)
    return np.c_[t, w]


def gizmo(L=0.25, w=0.012):
    """debug geometry in bone space: +x red, +y green, +z blue bars (length L), white cube at the
    origin, yellow cube at ATH_Head_Top (0, 0, 0.176)"""
    atlas = np.zeros((8, 8, 4), np.uint8); atlas[..., 3] = 255
    cols = [(255, 0, 0), (0, 255, 0), (0, 80, 255), (255, 255, 255), (255, 230, 0)]
    for k, c in enumerate(cols):
        atlas[:, k:k + 1, :3] = c
    boxes = [((0, -w, -w), (L, w, w), 0), ((-w, 0, -w), (w, L, w), 1), ((-w, -w, 0), (w, w, L), 2),
             ((-.03,) * 3, (.03,) * 3, 3), ((-.02, -.02, .156), (.02, .02, .196), 4)]
    V, N, U, F = [], [], [], []
    for lo, hi, k in boxes:
        lo, hi = np.array(lo, float), np.array(hi, float)
        for ax in range(3):
            for sgn in (-1, 1):
                n = np.zeros(3); n[ax] = sgn
                u_ax, v_ax = [i for i in range(3) if i != ax]
                quad = []
                for a_, b_ in ((0, 0), (1, 0), (1, 1), (0, 1)):
                    p = lo.copy(); p[ax] = hi[ax] if sgn > 0 else lo[ax]
                    p[u_ax] = hi[u_ax] if a_ else lo[u_ax]; p[v_ax] = hi[v_ax] if b_ else lo[v_ax]
                    quad.append(p)
                b = len(V)
                V += quad; N += [n] * 4; U += [((k + .5) / 8, .5)] * 4
                f = [(b, b + 1, b + 2), (b, b + 2, b + 3)]
                if np.dot(np.cross(quad[1] - quad[0], quad[2] - quad[0]), n) < 0:
                    f = [(x, z, y) for x, y, z in f]
                F += f
    return [('opaque', np.array(V), np.array(N), np.array(U), np.array(F))], {'opaque': atlas}


def new_object(env, template, typetree=None):
    sf = list(env.file.files.values())[0]
    pid = max(sf.objects) + 1
    o = copy.copy(template); o.path_id = pid
    sf.objects[pid] = o
    o.save_typetree(typetree if typetree is not None else template.read_typetree())
    return o


def pptr(o):
    return {'m_FileID': 0, 'm_PathID': o.path_id}


def scalp_cap(lili, prims, inflate=1.03):
    """hair-coloured cap from Tekken Mobile Lili's own scalp (skin above the brows + back of the head,
    forehead excluded), pushed out a little: T5 wigs are open at the crown (in T5 the head mesh had hair
    painted on). Colour = mean texel of the wig's biggest opaque part. Returned in TM mesh space."""
    d = lili.parts[('skn', 0)]
    V = d['V']; head = lili.G['Head'][:3, 3]
    eye_z = lili.G['L_Eye_Joint'][2, 3]
    sel = ((V[:, 2] > eye_z + 0.04) | ((V[:, 2] > head[2]) & (V[:, 1] > 0.0))) & ~((V[:, 1] < -0.10) & (V[:, 2] < eye_z + 0.075))
    F = d['F'][sel[d['F']].all(1)]
    c = head + np.array([0, 0, 0.07])
    big = max((p for p in prims if p['alpha'] == 'OPAQUE' and p['tex'] is not None), key=lambda p: len(p['pos']))
    th, tw = big['tex'].shape[:2]
    px = np.clip((big['uv'] % 1 * [tw, th]).astype(int), 0, [tw - 1, th - 1])
    col = big['tex'][px[:, 1], px[:, 0], :3].mean(0) * 0.85
    tex = np.zeros((8, 8, 4), np.uint8); tex[..., :3] = col; tex[..., 3] = 255
    return dict(pos=c + (V - c) * inflate, nrm=d['N'], uv=np.full((len(V), 2), 0.5), idx=F, tex=tex,
                wrap=(33071, 33071), alpha='OPAQUE', cutoff=0.5, tm=True)


def item_geometry(lili, fit, glb, bone, grow=1.0, cap=False):
    """T5 item -> (submeshes, atlases) in the space of Lili's bone `bone`; grow: extra uniform scale
    about the Head bone (wigs must cover Tekken Mobile Lili's higher skull); cap: add scalp_cap()"""
    head = lili.G['Head'][:3, 3]
    s, off = fit
    Ginv = np.linalg.inv(lili.G[bone])
    prims = load_glb(glb)
    if cap:
        prims.append(scalp_cap(lili, prims))
    groups = {'opaque': [p for p in prims if p['alpha'] == 'OPAQUE'], 'alpha': [p for p in prims if p['alpha'] != 'OPAQUE']}
    sub, atlases = [], {}
    for g, ps in groups.items():
        if not ps:
            continue
        atlas, uvs = build_atlas(ps, premultiply=(g == 'alpha'))
        atlases[g] = atlas
        V, N, U, F, base = [], [], [], [], 0
        for p, uv in zip(ps, uvs):
            if p.get('tm'):                      # already in TM mesh space (scalp cap)
                q = p['pos'].copy()
            else:
                q = t5_to_tm(p['pos']) * s + off
                q = (q - head) * grow + head
            q = (Ginv[:3, :3] @ q.T).T + Ginv[:3, 3]
            n = (p['nrm'] if p.get('tm') else t5_to_tm(p['nrm'])) @ np.linalg.inv(Ginv[:3, :3])
            n /= np.maximum(np.linalg.norm(n, axis=1, keepdims=True), 1e-9)
            f = p['idx'].copy()
            fn = np.cross(q[f[:, 1]] - q[f[:, 0]], q[f[:, 2]] - q[f[:, 0]])
            if (np.sum(fn * (n[f[:, 0]] + n[f[:, 1]] + n[f[:, 2]]), 1) > 0).mean() < 0.5:
                f = f[:, [0, 2, 1]]
            V.append(q); N.append(n); U.append(uv); F.append(f + base); base += len(q)
        sub.append((g, np.concatenate(V), np.concatenate(N), np.concatenate(U), np.concatenate(F)))
    return sub, atlases


def main():
    ap = argparse.ArgumentParser(description='bnsi/customizeitem with one prefab per --item glb=prefab=bone')
    for a in ('template', 'lili_bundle', 't5_base', 'out'):
        ap.add_argument(a)
    ap.add_argument('--item', action='append', required=True, help='glb=prefab name=parent bone (Head / ATH_Head_Top)[=extra scale about Head[=cap]]')
    ap.add_argument('--preview', help='render each item on Lili: <prefix>_<prefab>.png')
    ap.add_argument('--gizmo', action='store_true', help='debug: axis bars in bone space instead of the items')
    a = ap.parse_args()

    lili = Char('210', env=UnityPy.load(a.lili_bundle))
    fit = head_fit(load_glb(a.t5_base), lili)
    print(f'head fit: scale {fit[0]:.3f} offset {np.round(fit[1], 3)}')
    items = []
    for spec in a.item:
        glb, name, bone, *opt = spec.split('=')
        grow = float(opt[0]) if opt else 1.0
        cap = len(opt) > 1 and opt[1] == 'cap'
        sub, atlases = gizmo() if a.gizmo else item_geometry(lili, fit, glb, bone, grow, cap)
        items.append((name, bone, sub, atlases))

    env = UnityPy.load(a.template)
    sf = list(env.file.files.values())[0]
    by = lambda tn, name: next(o for o in env.objects if o.type.name == tn and o.read().m_Name == name)
    t_go = by('GameObject', 'Disciple_sphere0')
    gt0 = t_go.read_typetree()
    comps = {sf.objects[c['component']['m_PathID']].type.name: sf.objects[c['component']['m_PathID']] for c in gt0['m_Component']}
    t_mesh = by('Mesh', 'hadron')
    mats = {'opaque': by('Material', 'M_CH_508_cos'), 'alpha': by('Material', 'M_CH_508_trs')}
    ab = next(o for o in env.objects if o.type.name == 'AssetBundle')
    keep = {ab.path_id}
    preload, container = [], []
    for name, bone, sub, atlases in items:
        made = add_prefab(env, sf, t_go, comps, t_mesh, mats, name, sub, atlases)
        keep |= {o.path_id for o in made}
        shaders = [o.read_typetree()['m_Shader'] for o in made if o.type.name == 'Material']
        pre = [pptr(o) for o in made] + shaders
        container.append((f'assets/bnsfight/bundledata/item/{name.lower()}.prefab',
                          {'preloadIndex': len(preload), 'preloadSize': len(pre), 'asset': pptr(made[0])}))
        preload += pre
        print(f'{name} ({bone}): verts {sum(len(x[1]) for x in sub)}')
    at = ab.read_typetree()
    at['m_PreloadTable'] = preload
    at['m_Container'] = container
    at['m_Name'] = at['m_AssetBundleName'] = 'bnsi/customizeitem'
    at['m_MainAsset'] = {'preloadIndex': 0, 'preloadSize': 0, 'asset': {'m_FileID': 0, 'm_PathID': 0}}
    ab.save_typetree(at)
    for pid in list(sf.objects):
        if pid not in keep:
            del sf.objects[pid]
    newk = 'CAB-' + hashlib.md5(b'tm-customizeitem').hexdigest()
    sf.name = newk
    env.file.files = {newk: sf}
    data = env.file.save(packer='lz4')
    open(a.out, 'wb').write(data)
    print('wrote', a.out, len(data), 'bytes; objects', len(sf.objects))

    e2 = UnityPy.load(a.out)
    names = sorted(o.read().m_Name for o in e2.objects if o.type.name == 'GameObject')
    assert names == sorted(n for n, *_ in items), names
    print('container', sorted(e2.container))
    if a.preview:
        for name, bone, sub, atlases in items:
            render_preview(lili, sub, atlases, f'{a.preview}_{name}.png', bone)


def add_prefab(env, sf, t_go, comps, t_mesh, mats, name, sub, atlases):
    """GameObject + Transform + MeshFilter + MeshRenderer + Mesh + materials + textures; returns the
    new objects, GameObject first"""
    made = []

    def tex_new(tmpl_pid, rgba, tname, alpha):
        o = new_object(env, sf.objects[tmpl_pid])
        t = o.read(); t.m_Name = tname
        t.set_image(Image.fromarray(rgba, 'RGBA'), target_format=TextureFormat.ETC2_RGBA8 if alpha else TextureFormat.ETC2_RGB, mipmap_count=1)
        t.save(); made.append(o)
        return o

    flat = np.full((4, 4, 4), (128, 128, 255, 255), np.uint8)
    rough = np.full((4, 4, 4), (150, 150, 150, 255), np.uint8)
    new_mats = []
    for g, *_ in sub:
        mt = mats[g].read_typetree()
        mt['m_Name'] = f'M_{name}_{g}'
        for k, (slot, te) in enumerate(mt['m_SavedProperties']['m_TexEnvs']):
            pid = te['m_Texture']['m_PathID']
            if te['m_Texture']['m_FileID'] != 0 or not pid:
                continue
            img = {'_MainTex': atlases[g], '_NormalMap': flat, '_RoughnessMap': rough}.get(slot)
            if img is None:
                te['m_Texture'] = {'m_FileID': 0, 'm_PathID': 0}
                continue
            te['m_Texture'] = pptr(tex_new(pid, img, f'T_{name}_{g}{slot}', alpha=(g == 'alpha' and slot == '_MainTex')))
        fl = {'_F0': 0.04, '_NonMetalF0': 0.04, '_MetalF0': 0.04, '_SpecularMultiply': 1.0, '_Metallic': 0.0}
        mt['m_SavedProperties']['m_Floats'] = [(k2, fl.get(k2, v)) for k2, v in mt['m_SavedProperties']['m_Floats']]
        mo = new_object(env, mats[g], mt); made.append(mo); new_mats.append(mo)

    # mesh: single interleaved stream pos(12) nrm(12) uv(8) tangent(16), uint16 indices, 1 submesh per group
    mt = t_mesh.read_typetree()
    P = np.concatenate([x[1] for x in sub]); N = np.concatenate([x[2] for x in sub])
    U = np.concatenate([x[3] for x in sub])
    assert len(P) < 65536
    Fs, base, idx_all, submeshes = [], 0, [], []
    lo, hi = P.min(0), P.max(0)
    aabb = {'m_Center': dict(zip('xyz', ((lo + hi) / 2).tolist())), 'm_Extent': dict(zip('xyz', ((hi - lo) / 2).tolist()))}
    for g, v, n, u, f in sub:
        ff = (f + base).astype(np.uint16).reshape(-1)
        submeshes.append(dict(firstByte=len(idx_all) * 2, indexCount=int(ff.size), topology=0, baseVertex=0,
                              firstVertex=int(base), vertexCount=len(v), localAABB=aabb))
        idx_all.extend(ff.tolist()); Fs.append(f + base); base += len(v)
    T = tangents(P, N, U, np.concatenate(Fs))
    blob = np.zeros((len(P), 12), np.float32)
    blob[:, 0:3] = P; blob[:, 3:6] = N; blob[:, 6:8] = U; blob[:, 8:12] = T
    ch = [(c['stream'], c['offset'], c['format'], c['dimension']) for c in mt['m_VertexData']['m_Channels']]
    assert ch[0] == (0, 0, 0, 3) and ch[1] == (0, 12, 0, 3) and ch[3] == (0, 24, 0, 2) and ch[7] == (0, 32, 0, 4), ch
    mt['m_Name'] = name
    mt['m_SubMeshes'] = submeshes
    mt['m_IndexFormat'] = 0
    mt['m_IndexBuffer'] = list(np.asarray(idx_all, np.uint16).tobytes())
    mt['m_VertexData']['m_VertexCount'] = len(P)
    mt['m_VertexData']['m_DataSize'] = blob.tobytes()
    mt['m_LocalAABB'] = aabb
    mt['m_Skin'] = []; mt['m_BindPose'] = []; mt['m_BoneNameHashes'] = []
    mt['m_Shapes'] = dict(vertices=[], shapes=[], channels=[], fullWeights=[])
    if 'm_MeshUsageFlags' in mt:
        mt['m_MeshUsageFlags'] = 0
    mesh = new_object(env, t_mesh, mt); made.append(mesh)

    go = new_object(env, t_go)
    tr_t = comps['Transform'].read_typetree()
    tr_t.update(m_GameObject=pptr(go), m_LocalRotation={'x': 0.0, 'y': 0.0, 'z': 0.0, 'w': 1.0},
                m_LocalPosition={'x': 0.0, 'y': 0.0, 'z': 0.0}, m_LocalScale={'x': 1.0, 'y': 1.0, 'z': 1.0},
                m_Children=[], m_Father={'m_FileID': 0, 'm_PathID': 0})
    tr = new_object(env, comps['Transform'], tr_t)
    mf_t = comps['MeshFilter'].read_typetree(); mf_t.update(m_GameObject=pptr(go), m_Mesh=pptr(mesh))
    mf = new_object(env, comps['MeshFilter'], mf_t)
    mr_t = comps['MeshRenderer'].read_typetree()
    mr_t.update(m_GameObject=pptr(go), m_Materials=[pptr(m) for m in new_mats], m_CastShadows=1)
    mr_t['m_StaticBatchInfo'] = {'firstSubMesh': 0, 'subMeshCount': 0}
    mr = new_object(env, comps['MeshRenderer'], mr_t)
    gt = t_go.read_typetree()
    gt.update(m_Component=[{'component': pptr(x)} for x in (tr, mf, mr)], m_Layer=LAYER, m_Name=name)
    go.save_typetree(gt)
    return [go, tr, mf, mr] + made


def render_preview(lili, sub, atlases, out, bone='Head'):
    """hat in Head space -> back to Lili mesh space, rendered with Lili (front / side)"""
    from render_glb import render
    from se_lib import texture
    G = lili.G[bone]
    prims = []
    conv = lambda V: np.stack([-V[:, 0], V[:, 2], -V[:, 1]], 1)
    for (part, lod), d in lili.parts.items():
        shown = ('skn', 'cos') if bone == HAIR_ROOT else ('skn', 'har1', 'har2', 'cos')   # replace items hide the hair
        if lod or part not in shown:
            continue
        keep = (d['V'][:, 2] > 1.45) & (np.abs(d['V'][:, 0]) < 0.25)
        F = d['F'][keep[d['F']].all(1)]
        UV = d['UV'].copy(); UV[:, 1] = 1 - UV[:, 1]
        prims.append(dict(pos=conv(d['V']), nrm=conv(d['N']), uv=UV, idx=F, tex=texture(d['mat_obj'])[1],
                          wrap=(33071, 33071), alpha='OPAQUE' if part in ('skn', 'cos') else 'MASK', cutoff=0.5))
    for g, V, N, U, F in sub:
        W = (G[:3, :3] @ V.T).T + G[:3, 3]
        UV = U.copy(); UV[:, 1] = 1 - UV[:, 1]
        prims.append(dict(pos=conv(W), nrm=conv(N @ G[:3, :3].T), uv=UV, idx=F, tex=atlases[g], wrap=(33071, 33071),
                          alpha='OPAQUE' if g == 'opaque' else 'MASK', cutoff=0.5))
    sel = []
    for p in prims:
        used = np.unique(p['idx'])
        if not len(used):
            continue
        rm = -np.ones(len(p['pos']), int); rm[used] = np.arange(len(used))
        sel.append(dict(p, pos=p['pos'][used], nrm=p['nrm'][used], uv=p['uv'][used], idx=rm[p['idx']]))
    panels = [render(sel, y, size=480, pitch=8) for y in (0, 45, 90, 200)]
    Image.fromarray(np.concatenate(panels, 1)).save(out)
    print('preview', out)


if __name__ == '__main__':
    main()
