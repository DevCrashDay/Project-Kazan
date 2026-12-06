#!/usr/bin/env python3
"""Parse ELF32 metadata of libBattleCore.so and perform a Ghidra + Capstone
instruction census across all 5,043 functions / 382,293 instructions.
"""
import collections
import json
import os
import struct
from capstone import Cs, CS_ARCH_ARM, CS_MODE_ARM, CS_MODE_THUMB
from capstone.arm import (
    ARM_CC_EQ, ARM_CC_NE, ARM_CC_HS, ARM_CC_LO,
    ARM_CC_MI, ARM_CC_PL, ARM_CC_VS, ARM_CC_VC,
    ARM_CC_HI, ARM_CC_LS, ARM_CC_GE, ARM_CC_LT,
    ARM_CC_GT, ARM_CC_LE,
)

SO_PATH = os.path.abspath(os.path.join(
    os.path.dirname(__file__), "..", "..", "game", "decoded", "tekken", "lib", "armeabi-v7a", "libBattleCore.so"
))

CC_SFX = {
    ARM_CC_EQ: "eq", ARM_CC_NE: "ne", ARM_CC_HS: "hs", ARM_CC_LO: "lo",
    ARM_CC_MI: "mi", ARM_CC_PL: "pl", ARM_CC_VS: "vs", ARM_CC_VC: "vc",
    ARM_CC_HI: "hi", ARM_CC_LS: "ls", ARM_CC_GE: "ge", ARM_CC_LT: "lt",
    ARM_CC_GT: "gt", ARM_CC_LE: "le",
}


class Elf32Image:
    def __init__(self, path):
        with open(path, "rb") as f:
            self.raw = f.read()
        d = self.raw
        assert d[:4] == b"\x7fELF" and d[4] == 1 and d[5] == 1
        (self.e_type, self.e_machine, _, self.e_entry, self.e_phoff, _,
         _, _, self.e_phentsize, self.e_phnum, _, _, _) = struct.unpack_from("<HHIIIIIHHHHHH", d, 16)
        self.phdrs = []
        self.max_vaddr = 0
        for i in range(self.e_phnum):
            p_type, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_flags, p_align = \
                struct.unpack_from("<8I", d, self.e_phoff + i * self.e_phentsize)
            self.phdrs.append(dict(type=p_type, offset=p_offset, vaddr=p_vaddr,
                                   filesz=p_filesz, memsz=p_memsz, flags=p_flags, align=p_align))
            if p_type == 1:
                self.max_vaddr = max(self.max_vaddr, p_vaddr + p_memsz)

        self.mem = bytearray(self.max_vaddr)
        self.exec_ranges = []
        self.exidx_vaddr = 0
        self.exidx_size = 0
        self.dynamic = {}
        for ph in self.phdrs:
            if ph["type"] == 1:
                v = ph["vaddr"]
                fsz = ph["filesz"]
                self.mem[v:v + fsz] = d[ph["offset"]:ph["offset"] + fsz]
                if ph["flags"] & 1:
                    self.exec_ranges.append((v, v + fsz))
            elif ph["type"] == 2:
                off = ph["offset"]
                while True:
                    tag, val = struct.unpack_from("<iI", d, off)
                    off += 8
                    if tag == 0:
                        break
                    self.dynamic.setdefault(tag, val)
            elif ph["type"] == 0x70000001:
                self.exidx_vaddr = ph["vaddr"]
                self.exidx_size = ph["filesz"]

        strtab = self.dynamic[5]
        symtab = self.dynamic[6]
        _, nsyms = struct.unpack_from("<II", self.mem, self.dynamic[4])
        self.syms = []
        for i in range(nsyms):
            st_name, st_value, st_size, st_info, st_other, st_shndx = \
                struct.unpack_from("<IIIBBH", self.mem, symtab + i * 16)
            end = self.mem.find(0, strtab + st_name)
            name = bytes(self.mem[strtab + st_name:end]).decode("ascii", "replace") if st_name else ""
            self.syms.append(dict(idx=i, name=name, value=st_value, size=st_size,
                                  info=st_info, bind=st_info >> 4, stype=st_info & 0xf,
                                  shndx=st_shndx))

        self.relocs = []
        for rtag, stag in ((17, 18), (23, 2)):
            if rtag in self.dynamic:
                raddr = self.dynamic[rtag]
                rcount = self.dynamic.get(stag, 0) // 8
                for i in range(rcount):
                    roff, rinfo = struct.unpack_from("<II", self.mem, raddr + i * 8)
                    self.relocs.append((roff, rinfo & 0xff, rinfo >> 8))

    def is_exec(self, rva):
        return any(lo <= rva < hi for lo, hi in self.exec_ranges)


def normalize_mnem(ins):
    m = ins.mnemonic
    if m.endswith(".w"):
        m = m[:-2]
    sfx = CC_SFX.get(ins.cc, "")
    if sfx:
        if m == "b" + sfx:
            return "b_cond"
        if m.startswith("it"):
            return "it"
        # e.g. vmoveq.f32 -> vmov.f32, addeq -> add, addeqs/addseq -> adds
        parts = m.split(".", 1)
        stem = parts[0]
        rest = ("." + parts[1]) if len(parts) > 1 else ""
        if stem.endswith(sfx):
            stem = stem[:-len(sfx)]
        m = stem + rest
    elif m.startswith("it"):
        return "it"
    return m


def main():
    elf = Elf32Image(SO_PATH)
    map_path = os.path.join(os.path.dirname(__file__), "code_map.json")
    with open(map_path, "r") as f:
        cmap = json.load(f)

    md_arm = Cs(CS_ARCH_ARM, CS_MODE_ARM)
    md_arm.detail = True
    md_thumb = Cs(CS_ARCH_ARM, CS_MODE_THUMB)
    md_thumb.detail = True

    base_mnems = collections.Counter()
    undec = []
    total = 0
    for start_rva, byte_len, is_thumb, _cnt in cmap["insn_runs"]:
        md = md_thumb if is_thumb else md_arm
        chunk = bytes(elf.mem[start_rva:start_rva + byte_len])
        off = 0
        while off < byte_len:
            insns = list(md.disasm(chunk[off:], start_rva + off))
            if not insns:
                undec.append((hex(start_rva + off), is_thumb, chunk[off:off + 4].hex()))
                off += 2 if is_thumb else 4
                continue
            for ins in insns:
                total += 1
                base_mnems[normalize_mnem(ins)] += 1
                off += ins.size

    print(f"Total decoded: {total} / {cmap['total_instructions']}, undecoded_sites={len(undec)}")
    if undec:
        print("Sample undecoded:", undec[:15])
    print(f"Unique normalized mnemonics: {len(base_mnems)}")
    out_path = os.path.join(os.path.dirname(__file__), "base_mnemonics.json")
    with open(out_path, "w") as out:
        json.dump(base_mnems.most_common(), out, indent=2)
    for k, v in base_mnems.most_common():
        print(f"  {k:24s} {v:7d}")


if __name__ == "__main__":
    main()
