import os
"""Make a character's hair hideable by a 'replace' customization item (hair items that replace the hair).

  py -3.13 hair_rig.py <in bnsi.character.chrXXX> <out bundle> [hair root bone=ATH_Head_Top] [new name=HairRoot]

How the game hides a replaced bone (ModelTest.UpdateModelMatrix): every frame the engine sets each
engine-driven bone's world pose and its scale relative to its parent, then
`localScale /= 1000` for every bone in the replace list; the item under it is scaled x1000
(BCInterfaceUnity.createItemModel). Everything else under that bone collapses to its origin.
The hair is skinned mostly to Head (like the face), so it cannot be hidden on its own. This script:
  1. moves the hair meshes' (har*) weights, except those on the swing chains (SWG_*), to the hair
     root bone (ATH_Head_Top: engine-driven, child of Head, nothing else skinned to it), with a bind
     pose derived from Head's (the fringe loses its small brow/eyelid follow; otherwise it would
     stay half visible when hidden);
  2. moves the hair swing-chain helpers (parents of the SWG_Hair_* chains, e.g. transform21/22 under
     Head and transform33/34 under Neck) under the hair root, keeping their world matrix in the prefab
     pose (the swing bones are engine-driven: their world pose is set every frame, only the inherited
     scale matters).
Without a replace item nothing changes visually: the hair root follows Head rigidly.
  3. renames the hair root to HairRoot (engine skeletons chrmdl*.drp + Transforms): the item record's
     bone name reaches C# as a 10-byte field, 'ATH_Head_Top' does not fit (rename_bone()).
Done for every prefab in the bundle (Char_210, Char_210_01, ...).
"""
import sys, zlib, copy, struct
import numpy as np
sys.path.insert(0, (os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '../..')) + r'\toolchain\pylibs'))
import UnityPy



def trs(t):
    p, q, s = t['m_LocalPosition'], t['m_LocalRotation'], t['m_LocalScale']
    x, y, z, w = q['x'], q['y'], q['z'], q['w']
    R = np.array([[1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)],
                  [2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)],
                  [2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)]])
    M = np.eye(4); M[:3, :3] = R * np.array([s['x'], s['y'], s['z']]); M[:3, 3] = [p['x'], p['y'], p['z']]
    return M


def decompose(M):
    s = np.linalg.norm(M[:3, :3], axis=0)
    assert np.allclose(s, s.mean(), rtol=1e-3), s
    R = M[:3, :3] / s
    tr = R[0, 0] + R[1, 1] + R[2, 2]
    if tr > 0:
        k = 2 * np.sqrt(1 + tr)
        w, x, y, z = k / 4, (R[2, 1] - R[1, 2]) / k, (R[0, 2] - R[2, 0]) / k, (R[1, 0] - R[0, 1]) / k
    elif R[0, 0] > R[1, 1] and R[0, 0] > R[2, 2]:
        k = 2 * np.sqrt(1 + R[0, 0] - R[1, 1] - R[2, 2])
        w, x, y, z = (R[2, 1] - R[1, 2]) / k, k / 4, (R[0, 1] + R[1, 0]) / k, (R[0, 2] + R[2, 0]) / k
    elif R[1, 1] > R[2, 2]:
        k = 2 * np.sqrt(1 + R[1, 1] - R[0, 0] - R[2, 2])
        w, x, y, z = (R[0, 2] - R[2, 0]) / k, (R[0, 1] + R[1, 0]) / k, k / 4, (R[1, 2] + R[2, 1]) / k
    else:
        k = 2 * np.sqrt(1 + R[2, 2] - R[0, 0] - R[1, 1])
        w, x, y, z = (R[1, 0] - R[0, 1]) / k, (R[0, 2] + R[2, 0]) / k, (R[1, 2] + R[2, 1]) / k, k / 4
    n = np.sqrt(w * w + x * x + y * y + z * z)
    return M[:3, 3], (x / n, y / n, z / n, w / n), s.mean()


def mat(bp):
    return np.array([[bp[f'e{r}{c}'] for c in range(4)] for r in range(4)])


def unmat(M):
    return {f'e{r}{c}': float(M[r, c]) for r in range(4) for c in range(4)}


def main(src, dst, root_name='ATH_Head_Top', new_name='HairRoot'):
    env = UnityPy.load(src)
    objs = {o.path_id: o for o in env.objects}
    T = {pid: o.read_typetree() for pid, o in objs.items() if o.type.name == 'Transform'}
    GO = {pid: objs[t['m_GameObject']['m_PathID']].read_typetree()['m_Name'] for pid, t in T.items()}
    par = {pid: (t['m_Father']['m_PathID'] or None) for pid, t in T.items()}

    def world(pid):
        M = np.eye(4)
        while pid:
            M = trs(T[pid]) @ M; pid = par[pid]
        return M

    def top(pid):
        while par[pid]:
            pid = par[pid]
        return pid

    def path(pid):
        p = []
        while par[pid]:
            p.append(GO[pid]); pid = par[pid]
        return '/'.join(reversed(p))

    changed = set()
    edited = {}                     # mesh path id -> typetree as edited (re-reading returns the original)
    for prefab in [pid for pid in T if par[pid] is None]:
        members = [pid for pid in T if top(pid) == prefab]
        byname = {GO[pid]: pid for pid in members}
        if root_name not in byname or 'Head' not in byname:
            continue
        root = byname[root_name]
        assert GO[par[root]] == 'Head', 'hair root must be a child of Head'
        # 2. swing-chain helpers -> under the hair root (world-preserving)
        helpers = sorted({par[pid] for pid in members if GO[pid].startswith('SWG_Hair') and not GO[par[pid]].startswith('SWG_Hair')})
        Wr = world(root)
        for h in helpers:
            if par[h] == root:
                continue
            old = par[h]
            p, q, s = decompose(np.linalg.inv(Wr) @ world(h))
            T[h]['m_LocalPosition'] = dict(zip('xyz', map(float, p)))
            T[h]['m_LocalRotation'] = dict(zip('xyzw', map(float, q)))
            T[h]['m_LocalScale'] = {'x': float(s), 'y': float(s), 'z': float(s)}
            T[h]['m_Father'] = {'m_FileID': 0, 'm_PathID': root}
            T[old]['m_Children'] = [c for c in T[old]['m_Children'] if c['m_PathID'] != h]
            T[root]['m_Children'] = T[root]['m_Children'] + [{'m_FileID': 0, 'm_PathID': h}]
            par[h] = root
            changed |= {h, old, root}
            print(f'{GO[prefab]}: {GO[h]} {GO[old]} -> {root_name} (scale {s:.4f})')
        # 1. hair skin weights
        L_root = trs(T[root])                       # hair root relative to Head (prefab pose)
        for o in env.objects:
            if o.type.name != 'SkinnedMeshRenderer':
                continue
            st = o.read_typetree()
            go = st['m_GameObject']['m_PathID']
            gt = objs[go].read_typetree()
            tr_pid = next(c['component']['m_PathID'] for c in gt['m_Component'] if c['component']['m_PathID'] in T)
            if top(tr_pid) != prefab or not gt['m_Name'].startswith('har'):
                continue
            bones = [b['m_PathID'] for b in st['m_Bones']]
            mo = objs[st['m_Mesh']['m_PathID']]
            mt = mo.read_typetree()
            assert len(mt['m_BindPose']) == len(bones)
            names = [GO[b] for b in bones]
            hi = names.index('Head')
            # always a new entry: an existing hair-root bind pose may not match the prefab pose
            ri = len(bones)
            st['m_Bones'].append({'m_FileID': 0, 'm_PathID': root})
            mt['m_BindPose'].append(unmat(np.linalg.inv(L_root) @ mat(mt['m_BindPose'][hi])))
            mt['m_BoneNameHashes'].append(zlib.crc32(path(root).encode()))
            o.save_typetree(st)
            # every weight except the swing chains (incl. brow/eyelid joints on the fringe and Neck)
            src_idx = {i for i, n in enumerate(names) if not n.startswith('SWG_')}
            moved = 0
            for sk in mt['m_Skin']:
                for k in range(4):
                    if sk[f'boneIndex[{k}]'] in src_idx and sk[f'weight[{k}]'] > 0:
                        sk[f'boneIndex[{k}]'] = ri; moved += 1
            mo.save_typetree(mt)
            edited[mo.path_id] = mt
            print(f'{GO[prefab]}: {gt["m_Name"]} {moved} weights -> {root_name} (bone {ri})')
    for pid in changed:
        objs[pid].save_typetree(T[pid])
    if new_name:
        rename_bone(env, objs, T, GO, par, path, root_name, new_name, edited)
    open(dst, 'wb').write(env.file.save(packer='lz4'))
    print('wrote', dst)


def rename_bone(env, objs, T, GO, par, path, old, new, edited=None):
    """The item record's bone name reaches C# as ByValTStr SizeConst=10 (ItemInstanciateEventData), so a
    replace bone needs a name of at most 9 characters. Rename the bone in every engine skeleton
    (chrmdl*.drp: fixed name fields, the per-bone hash next to the name is kept, so lookups by hash
    still work; GetBoneName then returns the new name) and the matching Transforms (ModelTest maps
    engine bones to Transforms by name); fix the meshes' bone-name hashes (crc32 of the path)."""
    import drp
    from build_item_data import rebuild_block
    assert len(new) <= 9 and len(new) <= len(old)
    a, b = old.encode(), new.encode() + b'\0' * (len(old) - len(new))
    hashes = {}
    for pid in T:
        if GO[pid] == old:
            h_old = zlib.crc32(path(pid).encode())
            go = objs[T[pid]['m_GameObject']['m_PathID']]
            g = go.read_typetree(); g['m_Name'] = new; go.save_typetree(g)
            GO[pid] = new
            hashes[h_old] = zlib.crc32(path(pid).encode())
    for o in env.objects:
        if o.type.name == 'Mesh':
            # use the edited typetree for meshes changed above: read_typetree() would return the
            # bundle's original data and saving it would undo the re-weighting
            mt = (edited or {}).get(o.path_id) or o.read_typetree()
            if any(h in hashes for h in mt['m_BoneNameHashes']):
                mt['m_BoneNameHashes'] = [hashes.get(h, h) for h in mt['m_BoneNameHashes']]
                o.save_typetree(mt)
        if o.type.name != 'TextAsset':
            continue
        t = o.read_typetree()
        if not t['m_Name'].startswith('chrmdl'):
            continue
        enc = t['m_Script'].encode('utf-8', 'surrogateescape') if isinstance(t['m_Script'], str) else bytes(t['m_Script'])
        dec = drp.decrypt(enc)
        hsize = struct.unpack_from('<I', dec, 0xc)[0]
        out = bytearray(dec[:4 + hsize]); n = 0
        for off, w1, p in drp.blocks(dec):
            seed = struct.unpack_from('<I', dec, off)[0]
            zi = p.index(b'x\xda')
            raw = zlib.decompress(p[zi:])
            if a + b'\0' in raw:
                assert raw.count(a + b'\0') == 1
                raw = raw.replace(a + b'\0', b + b'\0')
                p = rebuild_block(p, zi, raw); seed = zlib.crc32(raw); n += 1
            out += struct.pack('<III', seed, w1, 12 + len(p)) + p
        if n:
            new_enc = drp.encrypt(bytes(out), enc)
            chk = drp.decrypt(new_enc)
            assert any(b + b'\0' in zlib.decompress(q[q.index(b'x\xda'):]) for _, _, q in drp.blocks(chk))
            t['m_Script'] = new_enc.decode('utf-8', 'surrogateescape') if isinstance(t['m_Script'], str) else new_enc
            o.save_typetree(t)
            print(f"{t['m_Name']}: engine bone {old} -> {new}")
    print(f'{len(hashes)} transforms renamed {old} -> {new}')


if __name__ == '__main__':
    main(*sys.argv[1:5])
