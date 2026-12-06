import os
"""Item icon from a GLB: software render (4x supersampled, transparent background), cropped to the
item, fitted into max W x H pixels.
  py -3.13 make_item_icon.py <item.glb> <out.png> [yaw pitch maxw maxh]"""
import sys
import numpy as np
from PIL import Image
sys.path.insert(0, (os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '../..')) + r'\toolchain\t5dr-scripts'))
from render_glb import load, render

BG = 40


def icon(glb, yaw=60.0, pitch=20.0, maxw=210, maxh=200, ss=4):
    prims = load(glb)
    big = max(maxw, maxh) * ss
    a = render(prims, yaw, size=big, pitch=pitch).astype(np.float64)
    b = render(prims, yaw, size=big, pitch=pitch)            # same view; mask = pixels not background
    mask = np.any(b != BG, axis=2)
    ys, xs = np.nonzero(mask)
    a, mask = a[ys.min():ys.max() + 1, xs.min():xs.max() + 1], mask[ys.min():ys.max() + 1, xs.min():xs.max() + 1]
    # brighten a little (the software shading is darker than the game's icon renders)
    a = np.clip((a - 0) * 1.12 + 8, 0, 255)
    rgba = np.dstack([a * mask[..., None], mask * 255.0])      # premultiplied for the downscale
    h, w = mask.shape
    s = min(maxw / w, maxh / h)
    W, H = max(1, round(w * s)), max(1, round(h * s))
    im = Image.fromarray(rgba.astype(np.float32)[..., 0], 'F')
    ch = [np.asarray(Image.fromarray(rgba[..., k].astype(np.float32), 'F').resize((W, H), Image.BOX)) for k in range(4)]
    al = ch[3]
    rgb = np.stack([np.where(al > 0, c * 255.0 / np.maximum(al, 1e-6), 0) for c in ch[:3]], 2)
    return Image.fromarray(np.dstack([np.clip(rgb, 0, 255), al]).astype(np.uint8), 'RGBA')


if __name__ == '__main__':
    args = [float(x) for x in sys.argv[3:]]
    keys = ['yaw', 'pitch', 'maxw', 'maxh']
    kw = dict(zip(keys, args))
    for k in ('maxw', 'maxh'):
        if k in kw:
            kw[k] = int(kw[k])
    im = icon(sys.argv[1], **kw)
    im.save(sys.argv[2]); print(sys.argv[2], im.size)
