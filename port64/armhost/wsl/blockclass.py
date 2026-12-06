#!/usr/bin/env python3
"""Round 157b analysis (no device): classify the block samples the 157 captures
already contain.

The thread dump prints, per thread, a ring of the last 12 translated-block start
addresses ("blocks: c6a779d4 ...") and the thread's counters. Pairing those with
the on-disk libunity.so gives the *static* shape of the blocks each thread was
actually running: how many contain a guest load/store, how many call a host thunk,
and how long the block is.

Usage: python3 port64/armhost/wsl/blockclass.py <log> <so-dir>
"""
import re
import struct
import sys
from collections import Counter, defaultdict

ARM_BX_LR = 0xE12FFF1E


def load_elf(path):
    with open(path, "rb") as f:
        data = f.read()
    assert data[:4] == b"\x7fELF" and data[4] == 1, "not ELF32"
    e_phoff = struct.unpack_from("<I", data, 28)[0]
    e_phentsize = struct.unpack_from("<H", data, 42)[0]
    e_phnum = struct.unpack_from("<H", data, 44)[0]
    segs = []
    for i in range(e_phnum):
        off = e_phoff + i * e_phentsize
        p_type, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz = \
            struct.unpack_from("<IIIIII", data, off)
        if p_type == 1:                     # PT_LOAD
            segs.append((p_vaddr, p_offset, p_filesz, p_memsz))
    return data, segs


def vaddr_to_off(segs, vaddr):
    for p_vaddr, p_offset, p_filesz, _ in segs:
        if p_vaddr <= vaddr < p_vaddr + p_filesz:
            return p_offset + (vaddr - p_vaddr)
    return None


def word_at(data, segs, vaddr):
    off = vaddr_to_off(segs, vaddr)
    if off is None or off + 4 > len(data):
        return None
    return struct.unpack_from("<I", data, off)[0]


def is_mem_arm(w):
    """ARM32: single data transfer (01), LDM/STM (100), LDC/STC (110)."""
    if (w >> 26) & 3 == 1:
        # 01xxxxxx: LDR/STR/PLD. PLD is 0xF55xxxxx (cond=1111) - still a memory
        # hint, count it as a touch (it does not fault, it warms the TLB).
        return True
    top3 = (w >> 25) & 7
    return top3 == 4 or top3 == 6


def is_call_arm(w):
    return (w >> 25) & 7 == 5 and (w >> 24) & 1 == 1     # BL


def branch_target(w, pc):
    off = w & 0xFFFFFF
    if off & 0x800000:
        off -= 0x1000000
    return (pc + 8 + (off << 2)) & 0xFFFFFFFF


def block_end_arm(w):
    if (w >> 25) & 7 == 5:                     # B/BL
        return True
    if (w >> 4) & 0x0FFFFFF == 0x012FFF1:      # BX
        return True
    if (w >> 4) & 0x0FFFFFF == 0x012FFF3:      # BLX reg
        return True
    if (w >> 26) & 3 == 0 and ((w >> 12) & 0xF) == 15 and ((w >> 16) & 0xF) != 15:
        # data processing with Rd=15: PC write (pop {pc} is caught by LDM below)
        return True
    top3 = (w >> 25) & 7
    if top3 == 4:                              # LDM/STM
        rlist = w & 0xFFFF
        load = (w >> 20) & 1
        if load and (rlist >> 15) & 1:         # LDM ... {pc}
            return True
    return False


def classify_block(data, segs, vaddr, thunk_lo, thunk_hi, libs, max_insn=120):
    """Decode one ARM block from the image and return its shape."""
    n = mem = call = alu = br = 0
    mem_kind = Counter()
    pc = vaddr
    thunk_calls = 0
    for _ in range(max_insn):
        w = word_at(data, segs, pc)
        if w is None:
            break
        n += 1
        if is_mem_arm(w):
            mem += 1
            mem_kind["ldr" if (w >> 20) & 1 else "str"] += 1
        if is_call_arm(w):
            call += 1
            tgt = branch_target(w, pc)
            if thunk_lo <= tgt < thunk_hi:
                thunk_calls += 1
        elif (w >> 25) & 7 == 5:
            br += 1
        else:
            alu += 1
        if block_end_arm(w):
            break
        pc += 4
    return dict(insn=n, mem=mem, ldr=mem_kind["ldr"], str=mem_kind["str"],
                call=call, thunk=thunk_calls, br=br, alu=alu)


def main():
    log, sodir = sys.argv[1], sys.argv[2]
    text = open(log, "r", errors="replace").read().splitlines()

    mods = {}
    for line in text:
        m = re.search(r"(\S+lib\S*\.so) loaded at (0x[0-9a-f]+) \(span (0x[0-9a-f]+)", line)
        if m:
            mods[m.group(1)] = (int(m.group(2), 16), int(m.group(3), 16))
    images = {}
    for k, (b, s) in mods.items():
        path = sodir + "/" + k.rsplit("/", 1)[-1]
        try:
            images[k] = load_elf(path)
        except Exception:
            pass
    # The thunk page is the fixed 0x80000000 mapping (emu.h EMU_THUNK_BASE).
    thunk_lo, thunk_hi = 0x80000000, 0x80200000

    def which(a):
        for k, (b, s) in mods.items():
            if b <= a < b + s and k in images:
                return k, a - b
        return None, None

    threads = defaultdict(list)
    cur = None
    for line in text:
        m = re.search(r"thread (\d+): \w+ pc=0x[0-9a-f]+ .* blocks=(\d+)", line)
        if m:
            cur = int(m.group(1))
            continue
        m = re.search(r"blocks: ((?:[0-9a-f]{8} ?)+)", line)
        if m and cur is not None:
            threads[cur].append([int(x, 16) for x in m.group(1).split()])

    name = {2: "thread 2 (Unity main/render)"}
    for tid in (2,):
        if tid not in threads:
            continue
        rows = threads[tid]
        agg = Counter()
        per_mod = Counter()
        tot = memblocks = callblocks = thunkblocks = unclassified = 0
        for ring in rows:
            for a in ring:
                if thunk_lo <= a < thunk_hi:
                    tot += 1
                    per_mod["thunk page"] += 1
                    thunkblocks += 1
                    agg["insn"] += 1
                    agg["call"] += 1
                    continue
                k, off = which(a)
                if k is None:
                    unclassified += 1
                    continue
                data, segs = images[k]
                sh = classify_block(data, segs, off, thunk_lo, thunk_hi, mods)
                tot += 1
                per_mod[k.rsplit("/", 1)[-1]] += 1
                if sh["mem"]:
                    memblocks += 1
                if sh["call"]:
                    callblocks += 1
                if sh["thunk"]:
                    thunkblocks += 1
                for kk, v in sh.items():
                    agg[kk] += v
        if not tot:
            continue
        pure = agg["insn"] - agg["mem"] - agg["call"] - agg["br"]
        print(f"== {name.get(tid, 'thread %d' % tid)}: {len(rows)} dumps, "
              f"{tot} block samples ({unclassified} not in a loaded module)")
        print("   by image: " + ", ".join(f"{k} {v}" for k, v in
                                          per_mod.most_common()))
        print(f"   blocks with >=1 load/store: {memblocks} ({100.0*memblocks/tot:.1f}%)")
        print(f"   blocks with >=1 call (BL):  {callblocks} ({100.0*callblocks/tot:.1f}%)"
              f"  of which a host thunk: {thunkblocks} ({100.0*thunkblocks/tot:.1f}%)")
        print(f"   per block: {agg['insn']/tot:.2f} insn = {agg['mem']/tot:.2f} mem "
              f"({agg['ldr']/tot:.2f} ldr + {agg['str']/tot:.2f} str) + "
              f"{agg['call']/tot:.2f} call + {agg['br']/tot:.2f} branch + "
              f"{pure/tot:.2f} alu")
        print(f"   memory ops per block: {agg['mem']/tot:.2f}")


if __name__ == "__main__":
    main()
