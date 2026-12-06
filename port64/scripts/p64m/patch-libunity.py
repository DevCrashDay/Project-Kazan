"""port64: patch libunity.so (arm64) so its heap comes from libp64m.so (see p64m.c).

- renames the imports malloc/free/realloc/calloc/memalign in .dynstr to same-length names
  exported by libp64m.so (in place; refuses if another symbol shares those string bytes);
- sets their .gnu.version entries to 1 (global): they were bound to version LIBC of libc.so;
- rewrites the NEEDED string "libstdc++.so" to "libp64m.so" (libp64m.so needs libstdc++.so).
Usage: python3 patch-libunity.py <in libunity.so> <out libunity.so>
"""
import struct, sys

REN = {b"malloc": b"p64mlc", b"free": b"p64f", b"realloc": b"p64rall",
       b"calloc": b"p64cal", b"memalign": b"p64malgn"}
NEEDED_OLD, NEEDED_NEW = b"libstdc++.so", b"libp64m.so"


def main(src, dst):
    d = bytearray(open(src, "rb").read())
    assert d[:4] == b"\x7fELF" and d[4] == 2, "not ELF64"
    e_shoff, = struct.unpack_from("<Q", d, 0x28)
    e_shentsize, e_shnum, e_shstrndx = struct.unpack_from("<HHH", d, 0x3A)
    secs = []
    for i in range(e_shnum):
        o = e_shoff + i * e_shentsize
        name, typ, flags, addr, off, size, link, info, align, entsize = struct.unpack_from("<IIQQQQIIQQ", d, o)
        secs.append(dict(name=name, type=typ, off=off, size=size, link=link, entsize=entsize, addr=addr))
    shstr = secs[e_shstrndx]
    nm = lambda s: d[shstr["off"] + s["name"]: d.index(b"\0", shstr["off"] + s["name"])].decode()
    by = {nm(s): s for s in secs}
    dynsym, dynstr, versym, dyn = by[".dynsym"], by[".dynstr"], by[".gnu.version"], by[".dynamic"]

    def cstr(off):
        a = dynstr["off"] + off
        return bytes(d[a:d.index(b"\0", a)])

    nsym = dynsym["size"] // 24
    starts = []
    targets = {}
    for i in range(nsym):
        st_name, = struct.unpack_from("<I", d, dynsym["off"] + i * 24)
        starts.append((st_name, i))
        s = cstr(st_name)
        if s in REN:
            shndx, = struct.unpack_from("<H", d, dynsym["off"] + i * 24 + 6)
            assert shndx == 0, f"{s} is defined, not imported"
            targets[s] = (st_name, i)
    assert set(targets) == set(REN), f"missing imports: {set(REN) - set(targets)}"
    for s, (off, idx) in targets.items():
        lo, hi = off, off + len(s)
        for st_name, j in starts:  # nobody else may point into these bytes
            if j != idx and lo <= st_name < hi + 1:
                raise SystemExit(f"string of {s} is shared by symbol #{j}")
        a = dynstr["off"] + off
        d[a:a + len(s)] = REN[s]
        struct.pack_into("<H", d, versym["off"] + idx * 2, 1)
        print(f"import {s.decode()} -> {REN[s].decode()} (sym #{idx}, version -> global)")

    # NEEDED rewrite
    done = False
    for k in range(dyn["size"] // 16):
        tag, val = struct.unpack_from("<qQ", d, dyn["off"] + k * 16)
        if tag == 1 and cstr(val) == NEEDED_OLD:
            a = dynstr["off"] + val
            d[a:a + len(NEEDED_OLD)] = NEEDED_NEW + b"\0" * (len(NEEDED_OLD) - len(NEEDED_NEW))
            done = True
    assert done, "NEEDED libstdc++.so not found"
    # verneed may name libstdc++.so as a file; make sure no version requirement points at it
    vn = by.get(".gnu.version_r")
    if vn:
        o = vn["off"]
        while True:
            ver, cnt, file, aux, nxt = struct.unpack_from("<HHIII", d, o)
            assert cstr(file) != NEEDED_NEW, "a version requirement referenced libstdc++.so"
            if not nxt: break
            o += nxt
    print(f"NEEDED {NEEDED_OLD.decode()} -> {NEEDED_NEW.decode()}")
    open(dst, "wb").write(d)


if __name__ == "__main__":
    main(*sys.argv[1:3])
