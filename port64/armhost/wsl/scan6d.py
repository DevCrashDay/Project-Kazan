import struct
import glob
import os

root = (os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../..')) + "/game/decoded/tekken/lib/armeabi-v7a")
files = sorted(glob.glob(root + "/*.so"))

for path in files:
    d = open(path, "rb").read()
    hits = []
    for i in range(0, len(d) - 4, 4):
        w = struct.unpack_from("<I", d, i)[0]
        if (w & 0xFFF0F000) == 0xE3000000 and (w & 0xFFF) in (0x6D73, 0x6F68):
            hits.append((i, w))
        if (w & 0xFFF0F000) == 0xE3400000 and (w & 0xFFF) in (0x6D73, 0x6F68):
            hits.append((i, w))
    if hits:
        print(os.path.basename(path), [(hex(a), hex(w)) for a, w in hits[:10]])

# also: does the 32-bit value 0x6f686d73 appear as data anywhere in the libraries?
for path in files:
    d = open(path, "rb").read()
    needle = struct.pack("<I", 0x6F686D73)
    i = d.find(needle)
    if i >= 0:
        print("data hit", os.path.basename(path), hex(i))
