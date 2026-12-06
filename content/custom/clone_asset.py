import os
"""Add a copy of one named asset (TextAsset etc.) to an asset bundle under a new name.
  py -3.13 clone_asset.py <in bundle> <src name> <new name> <out bundle>
e.g. clone_asset.py bnsi.mothead chrcmn227.drp chrcmn706.drp out  (BattleCore asks for chrcmn<id>)
The container key is the source key with the name replaced; the new object gets a fresh path id."""
import sys, copy
sys.path.insert(0, (os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '../..')) + r'\toolchain\pylibs'))
import UnityPy

src_b, src, new, out = sys.argv[1:5]
env = UnityPy.load(src_b)
sf = list(env.file.files.values())[0]
obj = next(o for o in env.objects if o.type.name != 'AssetBundle' and getattr(o.read(), 'm_Name', None) == src)
assert not any(getattr(o.read(), 'm_Name', None) == new for o in env.objects if o.type.name != 'AssetBundle'), 'exists'
t = obj.read_typetree()
pid = max(o.path_id for o in env.objects) + 1
o2 = copy.copy(obj); o2.path_id = pid
sf.objects[pid] = o2
t['m_Name'] = new
o2.save_typetree(t)
ab = next(o for o in env.objects if o.type.name == 'AssetBundle')
at = ab.read_typetree()
k_src, v_src = next((k, v) for k, v in at['m_Container'] if v['asset']['m_PathID'] == obj.path_id)
stem_src, stem_new = src.split('.')[0], new.split('.')[0]
key = k_src.replace(stem_src, stem_new)
pre = at['m_PreloadTable']
deps = pre[v_src['preloadIndex']:v_src['preloadIndex'] + v_src['preloadSize']]
deps = [{'m_FileID': 0, 'm_PathID': pid} if d['m_PathID'] == obj.path_id and d['m_FileID'] == 0 else d for d in deps]
idx = len(pre); pre.extend(deps)
at['m_Container'].append((key, {'preloadIndex': idx, 'preloadSize': len(deps), 'asset': {'m_FileID': 0, 'm_PathID': pid}}))
ab.save_typetree(at)
open(out, 'wb').write(env.file.save(packer='lz4'))
e2 = UnityPy.load(out)
chk = [o for o in e2.objects if o.type.name == obj.type.name and o.read().m_Name == new]
assert chk and key in e2.container
print('added', new, 'as', key, 'pid', pid)
