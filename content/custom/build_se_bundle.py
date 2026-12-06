"""Write the Summer Eliza model (summer_eliza.assemble) into the cloned chr706 bundle.

  py -3.13 build_se_bundle.py <in chr706 bundle (clone of chr227)> <out bundle>

Every costume variant (Char_706, _01, _02, _03) and LOD (0, 1) gets the same model. Each renderer
gets the bones its vertices use (transforms of that variant's prefab), bind poses from the prefab
(exact renderer bind poses where Eliza had them) and Unity's bone-name hashes (CRC32 of the path
below the root). All variants' materials point at variant 00's textures, which are replaced by the
atlases (ETC2, like the originals).
"""
import sys, zlib
import numpy as np
from PIL import Image
from se_lib import Char, UnityPy
from UnityPy.enums import TextureFormat
import summer_eliza as se

PARTS = ('skn', 'cos', 'har1', 'har2', 'trs')


def tangents(P, N, UV, F):
    t = np.zeros_like(P); b = np.zeros_like(P)
    p0, p1, p2 = P[F[:, 0]], P[F[:, 1]], P[F[:, 2]]
    u0, u1, u2 = UV[F[:, 0]], UV[F[:, 1]], UV[F[:, 2]]
    e1, e2 = p1 - p0, p2 - p0
    d1, d2 = u1 - u0, u2 - u0
    r = d1[:, 0] * d2[:, 1] - d2[:, 0] * d1[:, 1]
    r = np.where(np.abs(r) < 1e-12, 1e-12, r)
    sd = (e1 * d2[:, 1:2] - e2 * d1[:, 1:2]) / r[:, None]
    td = (e2 * d1[:, 0:1] - e1 * d2[:, 0:1]) / r[:, None]
    for k in range(3):
        np.add.at(t, F[:, k], sd); np.add.at(b, F[:, k], td)
    t = t - N * np.sum(N * t, 1, keepdims=True)
    bad = np.linalg.norm(t, axis=1) < 1e-9
    t[bad] = np.cross(N[bad], [0, 0, 1]) + 1e-6
    t /= np.linalg.norm(t, axis=1, keepdims=True)
    w = np.where(np.sum(np.cross(N, t) * b, 1) < 0, -1.0, 1.0)
    return np.concatenate([t, w[:, None]], 1)


def remap_missing(d, c, c0):
    """bones absent from this variant's prefab -> nearest ancestor (variant 00 hierarchy) it has"""
    def m(b):
        while b is not None and b not in c.tobj:
            b = c0.parent.get(b)
        return b
    B = d['B'].copy()
    miss = {b for b in B.ravel() if b is not None and b not in c.tobj}
    if miss:
        print('   remap', sorted(miss), '->', [m(b) for b in sorted(miss)])
        for b in miss:
            B[B == b] = m(b)
    return dict(d, B=B)


def write_mesh(mobj, d, bones, bind, hashes):
    t = mobj.read_typetree()
    P, N, UV, F = d['V'], d['N'], d['UV'], d['F']
    N = N / np.maximum(np.linalg.norm(N, axis=1, keepdims=True), 1e-9)
    n = len(P)
    lo, hi = P.min(0), P.max(0)
    aabb = {'m_Center': dict(zip('xyz', ((lo + hi) / 2).tolist())), 'm_Extent': dict(zip('xyz', ((hi - lo) / 2).tolist()))}
    idx = np.asarray(F, np.uint16).reshape(-1)
    t['m_SubMeshes'] = [dict(firstByte=0, indexCount=int(idx.size), topology=0, baseVertex=0, firstVertex=0,
                             vertexCount=n, localAABB=aabb)]
    t['m_BindPose'] = bind
    t['m_BoneNameHashes'] = hashes
    t['m_RootBoneNameHash'] = t.get('m_RootBoneNameHash', 0)
    t['m_IndexFormat'] = 0
    t['m_IndexBuffer'] = list(idx.tobytes())
    pos = {b: i for i, b in enumerate(bones)}
    J = np.vectorize(lambda b: pos.get(b, 0))(d['B']).astype(int)
    W = d['W'] * (d['B'] != None)
    W = W / np.maximum(W.sum(1, keepdims=True), 1e-9)
    t['m_Skin'] = [{'weight[0]': float(w[0]), 'weight[1]': float(w[1]), 'weight[2]': float(w[2]), 'weight[3]': float(w[3]),
                    'boneIndex[0]': int(j[0]), 'boneIndex[1]': int(j[1]), 'boneIndex[2]': int(j[2]), 'boneIndex[3]': int(j[3])}
                   for j, w in zip(J, W)]
    vd = t['m_VertexData']
    ch = [(c['stream'], c['offset'], c['format'], c['dimension']) for c in vd['m_Channels']]
    assert ch[0] == (0, 0, 0, 3) and ch[1] == (0, 12, 0, 3) and ch[7] == (0, 24, 0, 4) and ch[3] == (1, 0, 0, 2), ch
    s0 = np.zeros((n, 10), np.float32)
    s0[:, 0:3] = P; s0[:, 3:6] = N; s0[:, 6:10] = tangents(P, N, UV, F)
    a = s0.tobytes()
    a += b'\0' * ((-len(a)) % 16)
    vd['m_VertexCount'] = n
    vd['m_DataSize'] = a + UV.astype(np.float32).tobytes()
    t['m_LocalAABB'] = aabb
    t['m_Shapes'] = dict(vertices=[], shapes=[], channels=[], fullWeights=[])
    mobj.save_typetree(t)


def set_texture(tobj, rgba, alpha):
    tex = tobj.read()
    tex.set_image(Image.fromarray(rgba, 'RGBA'),
                  target_format=TextureFormat.ETC2_RGBA8 if alpha else TextureFormat.ETC2_RGB, mipmap_count=1)
    tex.save()


def clone_object(env, obj, name=None):
    """copy of an object (same type/data) under a new path id, optionally renamed"""
    import copy as _c
    sf = list(env.file.files.values())[0]
    pid = max(o.path_id for o in env.objects) + 1
    o2 = _c.copy(obj); o2.path_id = pid
    sf.objects[pid] = o2
    t = obj.read_typetree()
    if name:
        t['m_Name'] = name
    o2.save_typetree(t)
    return o2


def main(src, dst, cid='227', variants=('03',)):
    """Writes the model into costume variant(s) `variants` of Char_<cid>. skn/cos get NEW texture
    objects (the game's variants share textures, e.g. 03 uses 00's skin), hair/eyes/lashes point
    at variant 00's textures (the model uses Eliza 00's hair UVs)."""
    env = UnityPy.load(src)
    models = {lod: se.assemble(lod) for lod in (0, 1)}
    tex = models[0][1]
    c00 = Char(cid, '00', env=env)
    base_tex = {}                                   # (part, slot) -> variant 00 texture path id
    for (part, lod), info in c00.parts.items():
        for name, te in info['mat_obj'].read_typetree()['m_SavedProperties']['m_TexEnvs']:
            if te['m_Texture']['m_FileID'] == 0 and te['m_Texture']['m_PathID']:
                base_tex.setdefault((part, name), te['m_Texture']['m_PathID'])
    objs = {o.path_id: o for o in env.objects}
    for var in variants:
        c = Char(cid, var, env=env)
        new_tex = {}
        for lod in (0, 1):
            geo = models[lod][0]
            for part in PARTS:
                d = remap_missing(geo[part], c, c00)
                info = c.parts[(part, lod)]
                bones = sorted({b for b in d['B'].ravel() if b is not None})
                missing = [b for b in bones if b not in c.tobj]
                assert not missing, missing
                bind = [{f'e{i}{j}': float(c.bind[b][i, j]) for i in range(4) for j in range(4)} for b in bones]
                hashes = [zlib.crc32('/'.join(c.ancestors(b)[::-1][1:]).encode()) for b in bones]
                write_mesh(info['mesh_obj'], d, bones, bind, hashes)
                smr = info['smr_obj']
                rt = smr.read_typetree()
                rt['m_Bones'] = [{'m_FileID': 0, 'm_PathID': c.tobj[b].object_reader.path_id} for b in bones]
                rt['m_UpdateWhenOffscreen'] = True
                rt['m_AABB']['m_Extent'] = {'x': 2.0, 'y': 2.0, 'z': 2.0}
                rt['m_AABB']['m_Center'] = {'x': 0.0, 'y': 0.0, 'z': 0.0}
                smr.save_typetree(rt)
                mat = info['mat_obj']
                mt = mat.read_typetree()
                for name, te in mt['m_SavedProperties']['m_TexEnvs']:
                    if te['m_Texture']['m_FileID'] != 0 or not te['m_Texture']['m_PathID']:
                        continue
                    slot = {'_MainTex': 'dif', '_NormalMap': 'nor', '_RoughnessMap': 'rgh'}.get(name)
                    if part in tex and slot in tex[part]:
                        if (part, slot) not in new_tex:
                            o2 = clone_object(env, objs[te['m_Texture']['m_PathID']], f'T_CH_{cid}_{var}_se_{part}_{slot}')
                            set_texture(o2, tex[part][slot], alpha=False)
                            new_tex[(part, slot)] = o2.path_id
                            print('  new texture', part, slot, tex[part][slot].shape)
                        te['m_Texture']['m_PathID'] = new_tex[(part, slot)]
                    elif (part, name) in base_tex:
                        te['m_Texture']['m_PathID'] = base_tex[(part, name)]
                if part == 'cos':          # matte fabric
                    fl = {'_F0': 0.08, '_Metallic': 0.0, '_Roughness': 0.45}
                    mt['m_SavedProperties']['m_Floats'] = [(k2, fl.get(k2, v)) for k2, v in mt['m_SavedProperties']['m_Floats']]
                mat.save_typetree(mt)
        print('variant', var, 'written')
    data = env.file.save(packer='lz4')
    open(dst, 'wb').write(data)
    print('wrote', dst, len(data))


if __name__ == '__main__':
    main(sys.argv[1], sys.argv[2], *(sys.argv[3:4] or ['227']), variants=tuple((sys.argv[4] if len(sys.argv) > 4 else '03').split(',')))
