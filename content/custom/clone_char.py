import os
"""Clone a Tekken Mobile character bundle under a new character id.

  py -3.13 clone_char.py <in bundle> <src id> <dst id> <out bundle>

Renames everything the game and BattleCore look up by id: the bundle name, the container paths
(char_<id>*.prefab, packfile/<id>/chr*<id>*.drp, icons), the root GameObjects (Char_<id>*), the
TextAssets (chrmot/chrmdl/chrcam<id>, se_Chr_<id>.acb) and the icon sprites/textures. The CAB
(serialized file) name gets a new hash so both bundles can be loaded at the same time.
"""
import sys, hashlib, collections
sys.path.insert(0, (os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '../..')) + r'\toolchain\pylibs'))
import UnityPy


def clone(src_path, src, dst, out_path):
    env = UnityPy.load(src_path)
    bf = env.file
    rep = lambda s: s.replace(src, dst)
    n = collections.Counter()
    for o in env.objects:
        tn = o.type.name
        if tn == 'AssetBundle':
            t = o.read_typetree()
            t['m_Name'] = rep(t['m_Name'])
            t['m_AssetBundleName'] = rep(t['m_AssetBundleName'])
            t['m_Container'] = [(rep(k), v) for k, v in t['m_Container']]
            o.save_typetree(t); n[tn] += 1
        elif tn in ('GameObject', 'TextAsset', 'Sprite', 'Texture2D'):
            t = o.read_typetree()
            nm = t['m_Name']
            if src in nm and (tn != 'GameObject' or nm.startswith('Char_')):
                t['m_Name'] = rep(nm)
                o.save_typetree(t); n[tn] += 1
    # new CAB name (unique serialized-file name inside the bundle)
    old = list(bf.files.keys())
    new_files = collections.OrderedDict()
    for k in old:
        if k.upper().startswith('CAB-'):
            h = hashlib.md5(f'tm-clone-chr{dst}-{k}'.encode()).hexdigest()
            nk = 'CAB-' + h
            sf = bf.files[k]
            sf.name = nk
            new_files[nk] = sf
        else:
            new_files[k] = bf.files[k]
    bf.files = new_files
    data = bf.save(packer='lz4')
    open(out_path, 'wb').write(data)
    print('renamed', dict(n), 'cab', old, '->', list(new_files), 'bytes', len(data))


if __name__ == '__main__':
    clone(*sys.argv[1:5])
