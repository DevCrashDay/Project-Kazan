import os
"""Add the live-event banner sprite 'event_016' (910x512) for Summer Eliza to
common/spritesheets/live_events: drawn into the free cell (910, 1024) of atlas live_event_03,
as a new Sprite object (clone of event_015) registered as a sub-asset of live_event_03.png.
  py -3.13 se_event_banner.py <image 16:9> <in bundle> <out bundle>"""
import sys, copy
import numpy as np
sys.path.insert(0, (os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '../..')) + r'\toolchain\pylibs'))
import UnityPy
from PIL import Image
from UnityPy.enums import TextureFormat

NAME, CELL = 'event_016', (910, 1024)
img, src, dst = sys.argv[1:4]
env = UnityPy.load(src)
sf = list(env.file.files.values())[0]
objs = {o.path_id: o for o in env.objects}
tex = next(o for o in env.objects if o.type.name == 'Texture2D' and o.read().m_Name == 'live_event_03')
spr = next(o for o in env.objects if o.type.name == 'Sprite' and o.read().m_Name == 'event_015')
st = spr.read_typetree()
assert st['m_RD']['texture']['m_PathID'] == tex.path_id
taken = [o.read() for o in env.objects if o.type.name == 'Sprite' and o.read().m_RD.texture.path_id == tex.path_id]
for s in taken:
    r = s.m_Rect
    assert not (r.x == CELL[0] and r.y == CELL[1]), f'cell taken by {s.m_Name}'

# --- pixels: Unity rects are bottom-left based; PIL rows top-down
t = tex.read()
atlas = t.image.convert('RGBA')
W, H = atlas.size
ban = Image.open(img).convert('RGBA')
s = max(910 / ban.width, 512 / ban.height)
ban = ban.resize((round(ban.width * s), round(ban.height * s)), Image.LANCZOS)
ban = ban.crop(((ban.width - 910) // 2, (ban.height - 512) // 2, (ban.width - 910) // 2 + 910, (ban.height - 512) // 2 + 512))
atlas.paste(ban, (CELL[0], H - CELL[1] - 512))
t.set_image(atlas, target_format=TextureFormat(t.m_TextureFormat), mipmap_count=1)
t.save()

# --- new sprite object
new_pid = max(objs) + 1
o2 = copy.copy(spr)
o2.path_id = new_pid
sf.objects[new_pid] = o2
st = copy.deepcopy(st)
st['m_Name'] = NAME
dx, dy = CELL[0] - st['m_Rect']['x'], CELL[1] - st['m_Rect']['y']
st['m_Rect']['x'], st['m_Rect']['y'] = float(CELL[0]), float(CELL[1])
tr = st['m_RD']['textureRect']
tr['x'] += dx; tr['y'] += dy
# vertex data / uvs: event_015 uses a full-rect quad; uv shift by (dx/W, dy/H) if UVs are stored
o2.save_typetree(st)

# --- container: register as sub-asset of live_event_03.png
ab = next(o for o in env.objects if o.type.name == 'AssetBundle')
at = ab.read_typetree()
key = next(k for k, v in at['m_Container'] if v['asset']['m_PathID'] == tex.path_id)
entries = [v for k, v in at['m_Container'] if k == key]
pre = at['m_PreloadTable']
idx = len(pre)
pre.append({'m_FileID': 0, 'm_PathID': new_pid})
pre.append({'m_FileID': 0, 'm_PathID': tex.path_id})
at['m_Container'].append((key, {'preloadIndex': idx, 'preloadSize': 2, 'asset': {'m_FileID': 0, 'm_PathID': new_pid}}))
ab.save_typetree(at)
open(dst, 'wb').write(env.file.save(packer='lz4'))

# --- verify by reloading
e2 = UnityPy.load(dst)
sp = [o.read() for o in e2.objects if o.type.name == 'Sprite' and o.read().m_Name == NAME]
assert sp, 'sprite missing after reload'
sp[0].image.save(dst + '_check.png')
print('ok', NAME, 'pid', new_pid, 'container key', key, 'rect', sp[0].m_Rect.x, sp[0].m_Rect.y)
