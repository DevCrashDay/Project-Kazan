import struct, sys
path = r"game/decoded/tekken/lib/armeabi-v7a/libunity.so"
data = open(path,'rb').read()
hits = []
for i in range(0, len(data)-4, 4):
    w = struct.unpack_from('<I', data, i)[0]
    # movw rd, #0x0c0c : e3000c0c | rd<<12 ; movt rd, #0x0c0c : e3400c0c | rd<<12
    if (w & 0xFFF0F000) == 0xE3000000 and (w & 0xFFF) == 0xC0C:
        hits.append((i, w, 'movw'))
    if (w & 0xFFF0F000) == 0xE3400000 and (w & 0xFFF) == 0xC0C:
        hits.append((i, w, 'movt'))
    # mvn rd, #0x0c0c... no
print("hits", len(hits))
for a,w,k in hits[:40]:
    print(hex(a), hex(w), k)
