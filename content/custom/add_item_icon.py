import os
"""Add an item icon sprite to common/spritesheets/customized_items (one 2048x2048 atlas,
ETC2_RGBA8): the image goes into a free cell of the atlas, plus a new Sprite (clone of
cmn_oph_classy_hat, rect moved, full-rect quad mesh) registered under customized_items.png.
  py -3.13 add_item_icon.py <icon.png> <sprite name> <in bundle> <out bundle>"""
import sys, copy, struct
import numpy as np
sys.path.insert(0, (os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '../..')) + r'\toolchain\pylibs'))
import UnityPy
from PIL import Image
from UnityPy.enums import TextureFormat

PAD = 4


def main(icon, name, src, dst):
    ic = Image.open(icon).convert('RGBA')
    w, h = ic.size
    env = UnityPy.load(src)
    sf = list(env.file.files.values())[0]
    tex = next(o for o in env.objects if o.type.name == 'Texture2D')
    sprites = [o for o in env.objects if o.type.name == 'Sprite']
    if any(o.read().m_Name == name for o in sprites):
        sys.exit(f'{name} already in the bundle')
    t = tex.read()
    atlas = t.image.convert('RGBA')
    W, H = atlas.size
    A = np.asarray(atlas)[::-1, :, 3]                     # rows bottom-up like Unity rects
    occ = A > 0
    for o in sprites:
        r = o.read_typetree()['m_Rect']
        occ[int(r['y']) - PAD:int(r['y'] + r['height']) + PAD, int(r['x']) - PAD:int(r['x'] + r['width']) + PAD] = True
    cell = next(((x, y) for y in range(PAD, H - h - PAD, 4) for x in range(PAD, W - w - PAD, 4)
                 if not occ[y - PAD:y + h + PAD, x - PAD:x + w + PAD].any()), None)
    assert cell, 'no free space in the atlas'
    x, y = cell
    atlas.paste(ic, (x, H - y - h))
    t.set_image(atlas, target_format=TextureFormat(t.m_TextureFormat), mipmap_count=1)
    t.save()

    tmpl = next(o for o in sprites if o.read().m_Name == 'cmn_oph_classy_hat')
    st = copy.deepcopy(tmpl.read_typetree())
    st['m_Name'] = name
    st['m_Rect'] = {'x': float(x), 'y': float(y), 'width': float(w), 'height': float(h)}
    rd = st['m_RD']
    rd['textureRect'] = dict(st['m_Rect'])
    ppu = st['m_PixelsToUnits']
    rd['uvTransform'] = {'x': ppu, 'y': x + w * st['m_Pivot']['x'], 'z': ppu, 'w': y + h * st['m_Pivot']['y']}
    hx, hy = w / ppu / 2, h / ppu / 2                       # full-rect quad around the centre pivot
    verts = [(-hx, -hy), (hx, -hy), (-hx, hy), (hx, hy)]
    rd['m_VertexData']['m_VertexCount'] = 4
    rd['m_VertexData']['m_DataSize'] = b''.join(struct.pack('<5f', vx, vy, 0, 0, 0) for vx, vy in verts)
    rd['m_IndexBuffer'] = list(struct.pack('<6H', 0, 2, 1, 1, 2, 3))
    rd['m_SubMeshes'][0].update(indexCount=6, vertexCount=4)
    if 'm_PhysicsShape' in st:
        st['m_PhysicsShape'] = []
    st['m_Border'] = {'x': 0.0, 'y': 0.0, 'z': 0.0, 'w': 0.0}
    pid = max(sf.objects) + 1
    o2 = copy.copy(tmpl); o2.path_id = pid; sf.objects[pid] = o2
    o2.save_typetree(st)

    ab = next(o for o in env.objects if o.type.name == 'AssetBundle')
    at = ab.read_typetree()
    key = next(k for k, v in at['m_Container'] if v['asset']['m_PathID'] == tex.path_id)
    pre = at['m_PreloadTable']; i = len(pre)
    pre += [{'m_FileID': 0, 'm_PathID': pid}, {'m_FileID': 0, 'm_PathID': tex.path_id}]
    at['m_Container'].append((key, {'preloadIndex': i, 'preloadSize': 2, 'asset': {'m_FileID': 0, 'm_PathID': pid}}))
    ab.save_typetree(at)
    open(dst, 'wb').write(env.file.save(packer='lz4'))

    e2 = UnityPy.load(dst)
    sp = next(o.read() for o in e2.objects if o.type.name == 'Sprite' and o.read().m_Name == name)
    sp.image.save(dst + '_check.png')
    print('ok', name, 'cell', cell, 'size', (w, h), '->', dst)


if __name__ == '__main__':
    main(*sys.argv[1:5])
