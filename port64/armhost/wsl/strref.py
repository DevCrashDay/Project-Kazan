import os
import struct

L = (os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../..')) + "/game/decoded/tekken/lib/armeabi-v7a/libunity.so")
d = open(L, "rb").read()


def rd(off):
    return struct.unpack_from("<I", d, off)[0]


# (instruction address, literal-pool address) pairs from the function at 0x5280e0
pairs = [
    (0x5280e4, 0x5289bc), (0x5280e8, 0x5289c0), (0x5280ec, 0x5289c4),
    (0x528108, 0x5289c8), (0x528120, 0x5289cc), (0x528124, 0x5289d0),
    (0x528134, 0x5289d4), (0x528144, 0x5289d8), (0x528180, 0x5289dc),
    (0x5281c0, 0x5289e0), (0x5281ac, 0x0),
]
for insn, lit in pairs:
    if not lit:
        continue
    v = rd(lit)
    addr = insn + 8 + v
    if 0 <= addr < len(d):
        s = d[addr:addr + 90].split(b"\x00")[0]
        print(hex(insn), "->", hex(addr), repr(s[:80]))
