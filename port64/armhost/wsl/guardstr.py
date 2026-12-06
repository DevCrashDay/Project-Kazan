import os
import struct

L = (os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../..')) + "/game/decoded/tekken/lib/armeabi-v7a/libunity.so")
d = open(L, "rb").read()


def rd(off):
    return struct.unpack_from("<I", d, off)[0]


# The two log sites inside the guard at 0x5253d8.  Each is
#   ldr rX, [pc, #imm]  ; add rX, pc, rX  ; ... ; mov r0,#6 ; bl __android_log_print
# so the string address is (insn + 8) + literal.
pairs = [
    (0x5253ec, 0x525450), (0x5253f0, 0x52544c),   # first log: tag / format
    (0x525418, 0x525458), (0x52541c, 0x52545c),   # second log
]
for insn, lit in pairs:
    v = rd(lit)
    addr = insn + 8 + v
    if 0 <= addr < len(d):
        s = d[addr:addr + 120].split(b"\x00")[0]
        print(hex(insn), "->", hex(addr), repr(s[:110]))

print("--- return values around 0x525404..0x525460")
for a in range(0x525404, 0x525464, 4):
    print(hex(a), hex(rd(a)))
