"""Tekken Mobile .drp container (magic 'FPRD'): decrypt / encrypt.

Format (from libBattleCore FUN_000d4d48 / FUN_000d4e34, arm32 build):
  u32 'FPRD'
  header block @4:  u32 seed, u32 tag^R ('rdhf' when decrypted), u32 size^R (header block size),
                    then (size-12) bytes ^R: u32 block count, 128-byte key table @0x14 ...
                    (the key table used for decryption is the RAW bytes at 0x14..0x94; the header
                    seed is crc32 of the decrypted bytes 0x10..0x94)
  data blocks from 4 + header size, `count` of them:
                    u32 seed (raw) = crc32 of the block's zlib-DECOMPRESSED payload (engine check), u32 w1^R, u32 size^R (whole block incl. these 12 bytes),
                    payload (size-12 bytes) ^R
  R: per block a xorshift128 PRNG seeded (4 LCG steps, 0x41c64e6d/0x3039) with the 4 key-table
     bytes key[(seed>>0)&0x7f], key[(seed>>8)&0x7f], key[(seed>>16)&0x7f], key[(seed>>24)&0x7f];
     each 32-bit value = uniform_int(0, 0xffffffff) = low 31-bit draw + (draw//2^30 retried <= 1) << 31.
Decrypted files keep 'FPRD' at 0 and 'rdhf' at 8 (the engine skips files already marked).
"""
import struct, zlib, sys

M = 0xffffffff


def _s32(x):
    return x - (1 << 32) if x & 0x80000000 else x


class Rng:
    def __init__(self, seed):
        s = []
        v = seed & M
        for _ in range(4):
            v = (v * 0x41c64e6d + 0x3039) & M
            s.append(v)
        self.s = s

    def next31(self):
        s = self.s
        u1, u2 = s[0], s[3]
        s[3] = s[2]; s[2] = s[1]
        u2 = (u2 ^ (u2 << 11)) & M
        s[1] = u1
        u1 = (u1 ^ (_s32(u1) >> 19) ^ u2 ^ (_s32(u2) >> 8)) & M
        s[0] = u1
        return u1 & 0x7fffffff

    def next32(self):
        lo = self.next31()
        while True:
            hi = self.next31() // 0x40000000
            if hi <= 1:
                break
        return (hi << 31) + lo & M


def _rng_for(seed, key):
    b = [key[(seed >> sh) & 0x7f] for sh in (0, 8, 16, 24)]
    return Rng(b[0] | b[1] << 8 | b[2] << 16 | b[3] << 24)


def _xor_block(buf, off, key, end, decrypt=True):
    """block at off: returns size (decrypted). decrypt=False: encrypt (size taken plain first)."""
    seed = struct.unpack_from('<I', buf, off)[0]
    r = _rng_for(seed, key)
    w1, size = struct.unpack_from('<II', buf, off + 4)
    k1, k2 = r.next32(), r.next32()
    plain_size = (size ^ k2) if decrypt else size
    struct.pack_into('<II', buf, off + 4, w1 ^ k1, size ^ k2)
    assert off + plain_size <= end and plain_size >= 12 and plain_size % 4 == 0, (off, plain_size)
    for p in range(off + 12, off + plain_size, 4):
        v = struct.unpack_from('<I', buf, p)[0]
        struct.pack_into('<I', buf, p, v ^ r.next32())
    return plain_size


def decrypt(data):
    buf = bytearray(data)
    assert buf[:4] == b'FPRD', buf[:4]
    if buf[8:12] == b'rdhf':
        return bytes(buf)
    key = bytes(buf[0x14:0x94])
    hdr = bytearray(buf[:0x94])
    hsize = _xor_block(hdr, 4, key, 0x94)
    assert hdr[8:12] == b'rdhf', 'bad header'
    count = struct.unpack_from('<I', hdr, 0x10)[0]
    buf[4:0x14] = hdr[4:0x14]
    assert zlib.crc32(bytes(buf[0x10:0x94])) == struct.unpack_from('<I', buf, 4)[0], 'header crc'
    off = 4 + hsize
    for _ in range(count):
        off += _xor_block(buf, off, key, len(buf))
    return bytes(buf)


def blocks(dec):
    """yield (offset, w1, payload) of a decrypted file"""
    hsize, count = struct.unpack_from('<II', dec, 0xc)
    off = 4 + hsize
    for _ in range(count):
        seed, w1, size = struct.unpack_from('<III', dec, off)
        yield off, w1, dec[off + 12:off + size]
        off += size


def encrypt(dec, orig):
    """re-encrypt a decrypted file using the header (seeds, key) of the original encrypted file
    `orig` (same block count; sizes may differ, seeds are reused per block index)"""
    buf = bytearray(dec)
    key = bytes(buf[0x14:0x94])
    hsize, count = struct.unpack_from('<II', buf, 0xc)
    off = 4 + hsize
    for _ in range(count):
        off += _xor_block(buf, off, key, len(buf), decrypt=False)
    # header: restore the encrypted header words of the original (same key table, count)
    o = bytearray(orig[:0x14])
    hdr = bytearray(buf[:0x94])
    struct.pack_into('<I', hdr, 8, 0x66686472)
    _xor_block(hdr, 4, key, 0x94, decrypt=False)
    buf[4:0x14] = hdr[4:0x14]
    return bytes(buf)


if __name__ == '__main__':
    d = decrypt(open(sys.argv[1], 'rb').read())
    open(sys.argv[2], 'wb').write(d)
    for off, w1, p in blocks(d):
        print(hex(off), hex(w1), len(p), p[:32])
