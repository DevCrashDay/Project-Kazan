import os
"""Put an image into Summer Eliza's portrait bundle (sprite 706_Elz_00, 1024x1024).
  py -3.13 se_set_portrait.py <image> <in common.portraits.706> <out common.portraits.706>
The image is scaled to fit 1024 high, centred; the rest stays transparent. The bottom fades out
like the game's own portraits."""
import sys
import numpy as np
sys.path.insert(0, (os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '../..')) + r'\toolchain\pylibs'))
import UnityPy
from PIL import Image
from UnityPy.enums import TextureFormat

img, src, dst = sys.argv[1:4]
SPRITE = sys.argv[4] if len(sys.argv) > 4 else '706_Elz_00'
im = Image.open(img).convert('RGBA')
S = 1024
im = im.resize((round(im.width * S / im.height), S), Image.LANCZOS) if im.height != S else im
canvas = Image.new('RGBA', (S, S), (0, 0, 0, 0))
canvas.alpha_composite(im, ((S - im.width) // 2, 0))
a = np.asarray(canvas).astype(float)
a[..., 3] *= np.clip((S - np.arange(S)) / (S * 0.12), 0, 1)[:, None]
canvas = Image.fromarray(a.astype(np.uint8))
env = UnityPy.load(src)
for o in env.objects:
    if o.type.name == 'Texture2D' and o.read().m_Name == SPRITE:
        t = o.read(); t.set_image(canvas, target_format=TextureFormat.ETC2_RGBA8, mipmap_count=1); t.save()
        print('portrait replaced')
open(dst, 'wb').write(env.file.save(packer='lz4'))
