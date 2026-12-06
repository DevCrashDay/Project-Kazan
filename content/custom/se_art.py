"""Summer Eliza artwork from one transparent cut-out (RGBA) image:

  portrait  common/portraits/227 sprite 227_Elz_03 (1024x1024): detail screen, versus, events
  avatar    common/smallportraits new sprite 227_Elz_04_avatar (256x256, atlas Portraits_small_03):
            fighter cards, inventory badges (Fighters 4079 smallPortraitName, see se_avatar_meta.py)
  banner    common/spritesheets/live_events sprite event_016 (910x512): event card / detail / home
            carousel background, scenery only (Summer Lili's seaside event_004 graded to night)

  py -3.13 se_art.py <cut-out.png/webp> [--preview <dir>]       (work dir game/custom)

Inputs are the ORIGINAL bundles (se_out/orig/common.portraits.227, tree-orig live_events, the
tree's untouched smallportraits); outputs go to se_out/.
"""
import copy, os, subprocess, sys
import numpy as np
sys.path.insert(0, (os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '../..')) + r'\toolchain\pylibs'))
import UnityPy
from PIL import Image, ImageFilter
from UnityPy.enums import TextureFormat

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..'))
WORK = os.path.join(ROOT, 'game', 'custom')
SE_OUT = os.path.join(WORK, 'se_out')
AVATAR, AV_ATLAS, AV_CELL = '227_Elz_04_avatar', 'Portraits_small_03', (512, 0)   # free bottom-row cell


def cutout(path):
    im = Image.open(path).convert('RGBA')
    a = np.asarray(im)[..., 3]
    ys, xs = np.nonzero(a > 8)
    return im.crop((xs.min(), ys.min(), xs.max() + 1, ys.max() + 1))


def portrait(im, S=1024):
    """Height-fit like the game's portraits (horns at the top, overflowing arms cut), bottom fade."""
    s = S / im.height
    im = im.resize((round(im.width * s), S), Image.LANCZOS)
    if im.width > S:
        x = (im.width - S) // 2
        im = im.crop((x, 0, x + S, S))
    canvas = Image.new('RGBA', (S, S), (0, 0, 0, 0))
    canvas.alpha_composite(im, ((S - im.width) // 2, 0))
    a = np.asarray(canvas).astype(float)
    a[..., 3] *= np.clip((S - np.arange(S)) / (S * 0.12), 0, 1)[:, None]
    return Image.fromarray(a.astype(np.uint8))


def avatar(im, S=256):
    """Head and shoulders: square of 0.58 x height from the top, centred on the head (the topmost
    third's alpha mass), like the game's small portraits."""
    side = round(im.height * 0.58)
    a = np.asarray(im)[: im.height // 3, :, 3].astype(float)
    cx = int((a.sum(0) * np.arange(im.width)).sum() / a.sum())
    x0 = min(max(cx - side // 2, 0), im.width - side)
    return im.crop((x0, 0, x0 + side, side)).resize((S, S), Image.LANCZOS)


def banner(live_events_bundle, src='event_004', W=910, H=512):
    """Scenery only, like the game's own boss banners (event_004/005/015): the UI draws the
    fighter portrait over the banner everywhere (event card, detail, home carousel), so a figure in
    the banner shows twice. Summer Lili's seaside banner graded to night = "Midnight Beach"."""
    env = UnityPy.load(live_events_bundle)
    spr = next(o.read() for o in env.objects if o.type.name == 'Sprite' and o.read().m_Name == src)
    r = spr.m_Rect
    at = spr.m_RD.texture.read().image.convert('RGB')          # straight from the atlas (rect, y up)
    img = at.crop((int(r.x), at.height - int(r.y + r.height), int(r.x + r.width), at.height - int(r.y)))
    rgb = np.asarray(img.resize((W, H), Image.LANCZOS)).astype(float)
    m = rgb.max(-1) > 6
    # holes (atlas neighbours cut out by the sprite mesh) -> normalized-convolution fill
    mm = m.astype(float)[..., None]
    num = np.asarray(Image.fromarray((rgb * mm).clip(0, 255).astype(np.uint8)).filter(ImageFilter.GaussianBlur(25))).astype(float)
    den = np.asarray(Image.fromarray((mm[..., 0] * 255).astype(np.uint8)).filter(ImageFilter.GaussianBlur(25))).astype(float)[..., None] / 255
    rgb = np.where(mm > 0, rgb, num / np.maximum(den, 1e-3))
    # night grade: luminance down, blue-violet tint, a moon-ish glow upper right, darker edges
    lum = rgb @ np.array([0.3, 0.59, 0.11])
    night = lum[..., None] * np.array([0.42, 0.46, 0.78]) + rgb * 0.12
    yy, xx = np.mgrid[0:H, 0:W]
    glow = np.exp(-(((xx - W * 0.78) / (W * 0.25)) ** 2 + ((yy - H * 0.18) / (H * 0.3)) ** 2))
    night += glow[..., None] * np.array([40, 30, 70])
    vig = 1 - 0.45 * (((xx - W / 2) / (W / 2)) ** 2 * 0.6 + ((yy - H / 2) / (H / 2)) ** 2 * 0.4)
    night *= vig[..., None]
    return Image.fromarray(night.clip(0, 255).astype(np.uint8)).convert('RGBA')


def set_texture(bundle_in, bundle_out, name, img, fmt=None):
    env = UnityPy.load(bundle_in)
    t = next(o.read() for o in env.objects if o.type.name == 'Texture2D' and o.read().m_Name == name)
    t.set_image(img, target_format=fmt or TextureFormat(t.m_TextureFormat), mipmap_count=1)
    t.save()
    open(bundle_out, 'wb').write(env.file.save(packer='lz4'))


def add_sprite(bundle_in, bundle_out, atlas, template, name, cell, img):
    """Draw img into atlas at cell (Unity rect, bottom-left origin) and add Sprite <name> as a clone
    of <template>, registered as a sub-asset of the atlas (same as se_event_banner.py)."""
    env = UnityPy.load(bundle_in)
    sf = list(env.file.files.values())[0]
    objs = {o.path_id: o for o in env.objects}
    tex = next(o for o in env.objects if o.type.name == 'Texture2D' and o.read().m_Name == atlas)
    spr = next(o for o in env.objects if o.type.name == 'Sprite' and o.read().m_Name == template)
    sprites = [o.read() for o in env.objects if o.type.name == 'Sprite']
    assert not any(s.m_Name == name for s in sprites), name + ' exists'
    w, h = img.size
    for s in sprites:
        if s.m_RD.texture.path_id == tex.path_id:
            r = s.m_Rect
            assert r.x + r.width <= cell[0] or r.x >= cell[0] + w or r.y + r.height <= cell[1] or r.y >= cell[1] + h, \
                'cell overlaps ' + s.m_Name
    t = tex.read()
    at = t.image.convert('RGBA')
    at.paste(img, (cell[0], at.height - cell[1] - h))
    t.set_image(at, target_format=TextureFormat(t.m_TextureFormat), mipmap_count=1)
    t.save()
    st = copy.deepcopy(spr.read_typetree())
    assert st['m_RD']['texture']['m_PathID'] == tex.path_id
    new_pid = max(objs) + 1
    o2 = copy.copy(spr)
    o2.path_id = new_pid
    sf.objects[new_pid] = o2
    st['m_Name'] = name
    dx, dy = cell[0] - st['m_Rect']['x'], cell[1] - st['m_Rect']['y']
    st['m_Rect'].update(x=float(cell[0]), y=float(cell[1]), width=float(w), height=float(h))
    tr = st['m_RD']['textureRect']
    tr.update(x=tr['x'] + dx, y=tr['y'] + dy, width=float(w), height=float(h))
    o2.save_typetree(st)
    ab = next(o for o in env.objects if o.type.name == 'AssetBundle')
    a = ab.read_typetree()
    key = next(k for k, v in a['m_Container'] if v['asset']['m_PathID'] == tex.path_id)
    pre = a['m_PreloadTable']
    idx = len(pre)
    pre.append({'m_FileID': 0, 'm_PathID': new_pid})
    pre.append({'m_FileID': 0, 'm_PathID': tex.path_id})
    a['m_Container'].append((key, {'preloadIndex': idx, 'preloadSize': 2, 'asset': {'m_FileID': 0, 'm_PathID': new_pid}}))
    ab.save_typetree(a)
    open(bundle_out, 'wb').write(env.file.save(packer='lz4'))
    e2 = UnityPy.load(bundle_out)
    sp = [o.read() for o in e2.objects if o.type.name == 'Sprite' and o.read().m_Name == name]
    assert sp, 'sprite missing after reload'
    return sp[0].image


def main():
    src = sys.argv[1]
    prev = sys.argv[sys.argv.index('--preview') + 1] if '--preview' in sys.argv else None
    im = cutout(src)
    p, av = portrait(im), avatar(im)
    bn = banner(os.path.join(WORK, 'tree-orig', 'assets', 'tekkenoffline', 'ab', 'common.spritesheets.live_events'))
    if prev:
        os.makedirs(prev, exist_ok=True)
        p.save(os.path.join(prev, 'portrait.png')); av.save(os.path.join(prev, 'avatar.png')); bn.save(os.path.join(prev, 'banner.png'))
        if '--only-preview' in sys.argv:
            return
    orig_tree = os.path.join(WORK, 'tree-orig', 'assets', 'tekkenoffline', 'ab')
    tree = os.path.join(ROOT, 'game', 'decoded', 'tekken', 'assets', 'tekkenoffline', 'ab')
    # portrait: same as se_set_portrait.py (ETC2_RGBA8)
    set_texture(os.path.join(SE_OUT, 'orig', 'common.portraits.227'), os.path.join(SE_OUT, 'common.portraits.227'),
                '227_Elz_03', p, TextureFormat.ETC2_RGBA8)
    print('portrait 227_Elz_03 replaced')
    # avatar: smallportraits is not changed by anything else; keep its original in se_out/orig
    sp_orig = os.path.join(SE_OUT, 'orig', 'common.smallportraits')
    if not os.path.exists(sp_orig):
        import shutil
        shutil.copyfile(os.path.join(tree, 'common.smallportraits'), sp_orig)
    chk = add_sprite(sp_orig, os.path.join(SE_OUT, 'common.smallportraits'), AV_ATLAS, '227_Elz_02_avatar', AVATAR, AV_CELL, av)
    print('avatar', AVATAR, chk.size)
    # banner: re-run se_event_banner.py on the original live_events bundle
    bpng = os.path.join(SE_OUT, 'summer_eliza_banner_cutout.png')
    bn.save(bpng)
    subprocess.run([sys.executable, os.path.join(os.path.dirname(os.path.abspath(__file__)), 'se_event_banner.py'), bpng,
                    os.path.join(orig_tree, 'common.spritesheets.live_events'),
                    os.path.join(SE_OUT, 'common.spritesheets.live_events')], check=True)


if __name__ == '__main__':
    main()
