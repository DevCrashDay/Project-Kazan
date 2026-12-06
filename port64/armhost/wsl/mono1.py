import os
import struct
import sys

L = (os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../..')) + "/game/decoded/tekken/lib/armeabi-v7a/libmono.so")
d = open(L, "rb").read()


def rd(off):
    return struct.unpack_from("<I", d, off)[0]


for base in (0x10efb4, 0x127740, 0x126968):
    print("=== around", hex(base))
    for a in range(base - 8, base + 24, 4):
        w = rd(a)
        print(" ", hex(a), hex(w))
