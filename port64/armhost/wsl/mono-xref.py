#!/usr/bin/env python3
import os
"""Function boundaries and address xrefs for an ARM32 .so with no .symtab.

This library exports a handful of symbols and nothing else, and its code is a
mix of ARM and Thumb, so "nearest export + 0x1234" is not an identification.
Real function starts come from .ARM.exidx; the linker emits one entry per
function, which is what `fn` reports.

  mono-xref.py fn  <vaddr>            function start containing vaddr
  mono-xref.py refs <target-vaddr>    every site that materialises target
  mono-xref.py sec <vaddr>            section containing vaddr
  mono-xref.py words <vaddr> [n]      dump n words at vaddr
"""
import struct
import sys

LIB = (os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../..')) + "/game/decoded/tekken/lib/armeabi-v7a/libmono.so")
d = open(LIB, "rb").read()
SH = struct.unpack_from("<I", d, 0x20)[0]
SHN = struct.unpack_from("<H", d, 0x30)[0]
SHSTR = struct.unpack_from("<H", d, 0x32)[0]
shstr_off = struct.unpack_from("<I", d, SH + SHSTR * 40 + 16)[0]
sections = []
for i in range(SHN):
    o = SH + i * 40
    name_off = struct.unpack_from("<I", d, o)[0]
    end = d.index(b"\0", shstr_off + name_off)
    sections.append(dict(
        name=d[shstr_off + name_off:end].decode(),
        type=struct.unpack_from("<I", d, o + 4)[0],
        addr=struct.unpack_from("<I", d, o + 12)[0],
        off=struct.unpack_from("<I", d, o + 16)[0],
        size=struct.unpack_from("<I", d, o + 20)[0],
    ))
by_name = {s["name"]: s for s in sections}


def off_of(vaddr):
    """File offset of a vaddr, or None when it is NOBITS / not in the file."""
    for s in sections:
        if s["type"] == 8 or s["size"] == 0:
            continue
        if s["addr"] <= vaddr < s["addr"] + s["size"]:
            return s["off"] + (vaddr - s["addr"])
    return None


def rd(vaddr):
    o = off_of(vaddr)
    if o is None or o + 4 > len(d):
        return None
    return struct.unpack_from("<I", d, o)[0]


def prel31(word, at):
    v = word & 0x7FFFFFFF
    if v & 0x40000000:
        v -= 0x80000000
    return at + v


ex = by_name[".ARM.exidx"]
funcs = []
for i in range(0, ex["size"], 8):
    at = ex["addr"] + i
    w0 = rd(at)
    if w0 is None or w0 == 1:
        continue
    funcs.append(prel31(w0, at))
funcs = sorted(set(funcs))


def fn_of(vaddr):
    lo, hi, best = 0, len(funcs) - 1, None
    while lo <= hi:
        mid = (lo + hi) // 2
        if funcs[mid] <= vaddr:
            best = funcs[mid]
            lo = mid + 1
        else:
            hi = mid - 1
    return best


def code_ranges():
    return [s for s in sections if s["type"] == 1]


def is_code(v):
    return any(s["addr"] <= v < s["addr"] + s["size"] for s in code_ranges())


def relocs():
    """(offset, type, symbol) for every relocation, REL-style addend in place."""
    out = []
    for name in (".rel.dyn", ".rel.plt"):
        s = by_name.get(name)
        if not s:
            continue
        for i in range(0, s["size"], 8):
            o = s["off"] + i
            out.append((struct.unpack_from("<I", d, o)[0],
                        struct.unpack_from("<I", d, o + 4)[0], name))
    return out


REL = relocs()


def scan_refs(target):
    """Every site that puts `target` in a register or a memory slot."""
    hits = []
    for s in code_ranges():
        base, size = s["addr"], s["size"]
        o = base
        while o < base + size - 8:
            w = rd(o)
            if w is None:
                o += 2
                continue
            # ARM: ldr Rd,[pc,#imm] (+ optional add Rd,pc,Rd) / data word
            if (w & 0xFFFF0000) == 0xE59F0000:
                rd_ = (w >> 12) & 0xF
                lit = o + 8 + (w & 0xFFF)
                val = rd(lit)
                if val is not None:
                    nxt = rd(o + 4)
                    if nxt is not None and (nxt & 0xFFFFF000) == (0xE08F0000 | (rd_ << 12)) \
                            and (nxt & 0xF) == rd_ and ((o + 12 + val) & 0xFFFFFFFF) == target:
                        hits.append((o, "arm ldr+add pc-rel", lit))
                    if val == target:
                        hits.append((o, "arm ldr abs word", lit))
            # ARM movw/movt
            if ((w >> 16) & 0xFFF0) == 0xE300:
                rd_ = (w >> 12) & 0xF
                imm16 = ((w >> 4) & 0xF000) | (w & 0xFFF)
                nxt = rd(o + 4)
                if nxt is not None and ((nxt >> 16) & 0xFFF0) == 0xE340 and ((nxt >> 12) & 0xF) == rd_:
                    imm2 = ((nxt >> 4) & 0xF000) | (nxt & 0xFFF)
                    if ((imm2 << 16) | imm16) == target:
                        hits.append((o, "arm movw/movt", o))
            # Thumb16 ldr Rt,[pc,#imm] / add Rt,pc,#imm
            if (w & 0xF800) == 0x4800:
                rt = (w >> 8) & 7
                lit = ((o + 4) & ~3) + (w & 0xFF) * 4
                val = rd(lit)
                if val is not None:
                    if val == target:
                        hits.append((o, "thumb ldr abs word", lit))
                    nxt = rd(o + 2)
                    if nxt is not None and (nxt & 0xF800) == 0xA000 and \
                            ((nxt >> 8) & 7) == rt and ((o + 6 + val) & 0xFFFFFFFF) == target:
                        hits.append((o, "thumb ldr+add pc-rel", lit))
            # Thumb32 movw/movt
            if (w & 0xFBF08000) == 0xF2400000:
                rd_ = (w >> 8) & 0xF
                imm16 = (((w >> 16) & 0xF) << 12) | (((w >> 26) & 1) << 11) | \
                        (((w >> 12) & 7) << 8) | (w & 0xFF)
                n2 = rd(o + 4)
                if n2 is not None and (n2 & 0xFBF08000) == 0xF2C00000 and ((n2 >> 8) & 0xF) == rd_:
                    imm2 = (((n2 >> 16) & 0xF) << 12) | (((n2 >> 26) & 1) << 11) | \
                           (((n2 >> 12) & 7) << 8) | (n2 & 0xFF)
                    if ((imm2 << 16) | imm16) == target:
                        hits.append((o, "thumb movw/movt", o))
            o += 2
    # absolute pointers in data sections (GOT slots, .data.rel.ro entries)
    for s in sections:
        if s["type"] == 8 or s["size"] == 0 or s["type"] == 1:
            continue
        for o in range(s["addr"], s["addr"] + s["size"] - 4, 4):
            if rd(o) == target:
                kind = [f"reloc type {t & 0xFF} ({n})" for off, t, n in REL if off == o]
                hits.append((o, "data word == target", s["name"] + " " + ",".join(kind)))
    return hits


def main():
    cmd = sys.argv[1]
    if cmd == "fn":
        v = int(sys.argv[2], 16)
        f = fn_of(v)
        print(f"{v:#x} is in function {f:#x} (+{v - f:#x}); "
              f"{len(funcs)} exidx function starts")
    elif cmd == "sec":
        v = int(sys.argv[2], 16)
        for s in sections:
            if s["addr"] <= v < s["addr"] + s["size"]:
                print(f"{v:#x} in {s['name']} (+{v - s['addr']:#x}) type={s['type']}")
    elif cmd == "words":
        v = int(sys.argv[2], 16)
        n = int(sys.argv[3]) if len(sys.argv) > 3 else 4
        for i in range(n):
            print(f"{v + 4 * i:#010x} {rd(v + 4 * i):#010x}")
    elif cmd == "fref":
        start = int(sys.argv[2], 16)
        i = funcs.index(start) if start in funcs else None
        end = int(sys.argv[3], 16) if len(sys.argv) > 3 else (
            funcs[i + 1] if i is not None and i + 1 < len(funcs) else start + 0x400)
        print(f"fn {start:#x} .. {end:#x}")
        o = start
        while o < end - 8:
            w = rd(o)
            if w is None:
                o += 4
                continue
            if (w & 0xFFFF0000) == 0xE59F0000:
                rd_ = (w >> 12) & 0xF
                lit = o + 8 + (w & 0xFFF)
                val = rd(lit)
                nxt = rd(o + 4)
                if val is not None and nxt is not None and \
                        (nxt & 0xFFFFF000) == (0xE08F0000 | (rd_ << 12)) and (nxt & 0xF) == rd_:
                    tgt = (o + 12 + val) & 0xFFFFFFFF
                    s = off_of(tgt)
                    txt = ""
                    if s is not None:
                        e = d.index(b"\0", s, s + 120)
                        raw = d[s:e]
                        if len(raw) >= 3 and all(32 <= c < 127 for c in raw):
                            txt = repr(raw)
                        else:
                            for sec in sections:
                                if sec["addr"] <= tgt < sec["addr"] + sec["size"]:
                                    txt = f"{sec['name']}+{tgt - sec['addr']:#x}"
                    print(f"{o:#010x} add {rd_}: {tgt:#010x} {txt}")
                o += 8
                continue
            o += 4
    elif cmd == "callers":
        t = int(sys.argv[2], 16)
        for s in code_ranges():
            o = s["addr"]
            while o < s["addr"] + s["size"] - 4:
                w = rd(o)
                if w is not None and (w >> 24) == 0xEB:
                    imm = w & 0xFFFFFF
                    if imm & 0x800000:
                        imm -= 0x1000000
                    if (o + 8 + imm * 4) & 0xFFFFFFFF == t:
                        f = fn_of(o)
                        print(f"{o:#010x} bl from fn {f:#x} (+{o - f:#x})")
                o += 4
        print(f"-- callers of {t:#x} listed")
    elif cmd == "plt":
        # ARM PLT: 20-byte header at .plt start, then 12-byte entries in .rel.plt order
        rp = by_name[".rel.plt"]
        ds = by_name[".dynsym"]
        st = by_name[".dynstr"]
        plt = by_name[".plt"]
        base = plt["addr"] + 20
        for a in sys.argv[2:]:
            v = int(a, 16)
            k = (v - base) // 12
            o = rp["off"] + k * 8
            off, info = struct.unpack_from("<II", d, o)
            sym = info >> 8
            so = ds["off"] + sym * 16
            nm = struct.unpack_from("<I", d, so)[0]
            end = d.index(b"\0", st["off"] + nm)
            print(f"{v:#x} -> plt entry {k} reloc offset {off:#x} "
                  f"{d[st['off'] + nm:end].decode()}")
    elif cmd == "flist":
        lo = int(sys.argv[2], 16)
        hi = int(sys.argv[3], 16)
        for f in funcs:
            if lo <= f <= hi:
                print(f"{f:#010x}")
    elif cmd == "syms":
        lo = int(sys.argv[2], 16) if len(sys.argv) > 2 else 0
        hi = int(sys.argv[3], 16) if len(sys.argv) > 3 else 0xFFFFFFFF
        ds = by_name[".dynsym"]
        st = by_name[".dynstr"]
        n = ds["size"] // 16
        out = []
        for i in range(n):
            o = ds["off"] + i * 16
            nm, val, sz, info, other, shndx = struct.unpack_from("<IIIBBH", d, o)
            if val == 0:
                continue
            f = off_of(val)
            if f is None or not (lo <= val <= hi):
                continue
            end = d.index(b"\0", st["off"] + nm)
            out.append((val, d[st["off"] + nm:end].decode(), sz))
        for val, name, sz in sorted(out):
            print(f"{val:#010x} size={sz:#x} {name}")
    elif cmd == "strs":
        lo = int(sys.argv[2], 16)
        hi = int(sys.argv[3], 16)
        o = off_of(lo)
        end = off_of(hi)
        i = o
        while i < end:
            if 32 <= d[i] < 127:
                j = i
                while j < end and 32 <= d[j] < 127:
                    j += 1
                if j - i >= 3:
                    print(f"{lo + (i - o):#010x} {d[i:j]!r}")
                i = j
            else:
                i += 1
    elif cmd == "str":
        v = int(sys.argv[2], 16)
        o = off_of(v)
        end = d.index(b"\0", o) if o is not None else None
        print(f"{v:#x}: {d[o:end]!r}" if o is not None else "not in file")
    elif cmd == "refs":
        t = int(sys.argv[2], 16)
        hits = scan_refs(t)
        for site, kind, extra in hits:
            if is_code(site):
                f = fn_of(site)
                where = f"fn {f:#x} (+{site - f:#x})"
            else:
                where = "data"
            print(f"{site:#010x} {kind:24s} {where} extra={extra}")
        print(f"-- {len(hits)} refs to {t:#x}")
    else:
        raise SystemExit(__doc__)


main()
