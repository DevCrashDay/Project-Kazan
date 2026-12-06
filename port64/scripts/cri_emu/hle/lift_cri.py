#!/usr/bin/env python3
"""Port64 CRI HLE lifter: recompiles the hot DSP functions of the original 32-bit
libcri_ware_unity.so (HCA decode stages, software mixer kernels) into native C.

The emulated CRI audio thread spends ~90% of a core in a handful of scalar-VFP
float loops, which Unicorn runs as one softfloat helper call per instruction.
These functions are lifted with port64/bcrecomp/lift.py's instruction emitter
(bit-for-bit vs Unicorn by that tool's own verification) and called natively
from the emulator through an import thunk patched over each function entry.

Usage: python lift_cri.py [--report] [--out cri_hle_gen.c] <hex entry> ...
Closure: every `bl` target reachable from an entry is lifted too. Calls into
the PLT are kept as calls: the lifted PLT stub returns the GOT target (an
armhost import thunk) and the runtime dispatches it as a host call.
"""
import argparse
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, "..", "..", "..", ".."))
sys.path.insert(0, os.path.join(REPO, "tools", "bcrecomp"))
import lift  # noqa: E402
from census import Elf32Image  # noqa: E402
from capstone import Cs, CS_ARCH_ARM, CS_MODE_ARM  # noqa: E402
from capstone.arm import (ARM_INS_B, ARM_INS_BL, ARM_INS_BX, ARM_INS_BLX, ARM_INS_POP,  # noqa: E402
                          ARM_INS_LDM, ARM_CC_AL, ARM_CC_INVALID, ARM_OP_IMM, ARM_OP_REG,
                          ARM_REG_PC, ARM_REG_LR)

CRI = os.path.join(REPO, "game", "decoded", "tekken", "lib", "armeabi-v7a", "libcri_ware_unity.so")
MARK_A, MARK_B = 0x5A000000, 0x3C000000


def plt_range(elf):
    # .plt lives below the first function; the lib's PLT entries are 12-byte ARM stubs
    # (add ip, pc, #..; add ip, ip, #..; ldr pc, [ip, #..]!). Found by scanning the
    # start of the exec segment for that pattern.
    lo, hi = elf.exec_ranges[0]
    md = Cs(CS_ARCH_ARM, CS_MODE_ARM)
    a = lo
    first = last = None
    while a < hi:
        ins = list(md.disasm(bytes(elf.mem[a:a + 12]), a))
        if len(ins) == 3 and ins[0].mnemonic == "add" and ins[1].mnemonic == "add" \
                and ins[2].mnemonic == "ldr" and ins[2].op_str.startswith("pc, [ip"):
            if first is None:
                first = a
            last = a + 12
            a += 12
            continue
        if first is not None:
            break
        a += 4
    return first, last


def uncond(ins):
    return ins.cc in (ARM_CC_AL, ARM_CC_INVALID)


def writes_pc(ins):
    if ins.id in (ARM_INS_POP, ARM_INS_LDM):
        return any(op.type == ARM_OP_REG and op.reg == ARM_REG_PC for op in ins.operands)
    if ins.operands and ins.operands[0].type == ARM_OP_REG and ins.operands[0].reg == ARM_REG_PC \
            and ins.id not in (ARM_INS_B, ARM_INS_BL, ARM_INS_BX, ARM_INS_BLX):
        return True
    return False


def descend(elf, md, entry, plt):
    """Instructions of the function at `entry`, its bl callees, its PLT calls."""
    seen, work, callees, pltcalls, problems = {}, [entry], set(), set(), []
    while work:
        a = work.pop()
        while a not in seen:
            ins = next(md.disasm(bytes(elf.mem[a:a + 4]), a, count=1), None)
            if ins is None:
                problems.append(f"undecodable at {a:#x}")
                break
            seen[a] = ins
            if ins.id == ARM_INS_B:
                t = ins.operands[0].imm
                if plt[0] <= t < plt[1]:
                    # tail call into the PLT (e.g. sqrtf's errno path): the lifted stub returns
                    # the GOT target and the runtime runs the import, then returns to lr
                    pltcalls.add(t)
                else:
                    work.append(t)
                if uncond(ins):
                    break
            elif ins.id == ARM_INS_BL:
                t = ins.operands[0].imm
                if plt[0] <= t < plt[1]:
                    pltcalls.add(t)
                else:
                    callees.add(t)
            elif ins.id == ARM_INS_BLX:
                problems.append(f"blx at {a:#x}: {ins.op_str}")
            elif ins.id == ARM_INS_BX:
                if not (ins.operands[0].type == ARM_OP_REG and ins.operands[0].reg == ARM_REG_LR):
                    problems.append(f"bx {ins.op_str} at {a:#x}")
                if uncond(ins):
                    break
            elif writes_pc(ins):
                if ins.id not in (ARM_INS_POP, ARM_INS_LDM):
                    problems.append(f"pc write at {a:#x}: {ins.mnemonic} {ins.op_str}")
                if uncond(ins):
                    break
            a += 4
    return seen, callees, pltcalls, problems


def closure(elf, entries, plt):
    md = Cs(CS_ARCH_ARM, CS_MODE_ARM)
    md.detail = True
    funcs, todo = {}, list(entries)
    while todo:
        f = todo.pop()
        if f in funcs:
            continue
        seen, callees, pltcalls, problems = descend(elf, md, f, plt)
        funcs[f] = dict(insns=seen, callees=callees, plt=pltcalls, problems=problems)
        todo.extend(callees)
    return funcs


def extra_insn(ins, rva):
    """Instructions bcrecomp's emitter does not cover (libBattleCore never used them)."""
    nm = ins.mnemonic.split(".")[0] if ins.mnemonic.startswith("stm") else ins.mnemonic
    nm = re.sub(r"(eq|ne|hs|cs|lo|cc|mi|pl|vs|vc|hi|ls|ge|lt|gt|le)$", "", nm) if nm.startswith("stmib") else nm
    if nm == "stmib":
        ops = ins.operands
        rn = lift.gpr_idx(ins, ops[0])
        n = len(ops) - 1
        L = [f"uint32_t _p = cpu->r[{rn}] + 4u;"]
        for i, o in enumerate(ops[1:]):
            L.append(f"bcr_st32(arena, _p + {i * 4}u, {lift.read_gpr(ins, o, rva, False)});")
        if ins.writeback:
            L.append(f"cpu->r[{rn}] = cpu->r[{rn}] + {n * 4}u;")
        return L
    if re.match(r"ssat(eq|ne|hs|lo|mi|pl|hi|ls|ge|lt|gt|le)?$", ins.mnemonic):
        ops = ins.operands
        rd = lift.gpr_idx(ins, ops[0])
        bits = ops[1].imm
        src, _, pre = lift.eval_shifted_op(ins, ops[2], rva, False)
        hi, lo = (1 << (bits - 1)) - 1, -(1 << (bits - 1))
        # the Q flag is not modelled (nothing in the lifted set reads it)
        return list(pre) + [f"int32_t _v = (int32_t)({src});",
                f"cpu->r[{rd}] = (uint32_t)(_v > {hi} ? {hi} : (_v < {lo} ? {lo} : _v));"]
    if ins.mnemonic == "vnmul.f64" or re.match(r"vnmul(eq|ne|hs|lo|mi|pl|hi|ls|ge|lt|gt|le)?\.f64$", ins.mnemonic):
        ops = ins.operands
        _, dd = lift.parse_vfp_reg(ins.reg_name(ops[0].reg))
        _, dn = lift.parse_vfp_reg(ins.reg_name(ops[1].reg))
        _, dm = lift.parse_vfp_reg(ins.reg_name(ops[2].reg))
        return [f"cpu->vfp.df[{dd}] = -(cpu->vfp.df[{dn}] * cpu->vfp.df[{dm}]);"]
    return None


def emit(elf, funcs, plt, mark):
    lift.LOAD_BASE = mark
    lift.mode_for_rva = lambda rva: 0
    md = Cs(CS_ARCH_ARM, CS_MODE_ARM)
    md.detail = True
    out, unhandled = [], []
    # one chunk per function plus one per PLT stub actually called
    pieces = [(f, sorted(d["insns"])) for f, d in sorted(funcs.items())]
    stubs = sorted({p for d in funcs.values() for p in d["plt"]})
    for p in stubs:
        pieces.append((p, [p, p + 4, p + 8]))
    for f, rvas in pieces:
        insns = {}
        for a in rvas:
            insns[a] = funcs[f]["insns"][a] if f in funcs else \
                next(md.disasm(bytes(elf.mem[a:a + 4]), a, count=1))
        cset = set(rvas)
        L = [f"static uint32_t hle_{f:06x}(BCRCpu * __restrict cpu, uint8_t * __restrict arena, uint32_t pc) {{",
             "    (void)arena;",
             "    switch ((pc & ~1u) - HB) {"]
        for a in rvas:
            L.append(f"        case 0x{a:06x}u: goto L_{a:06x};")
        L.append("        default: return pc;")
        L.append("    }")
        for i, a in enumerate(rvas):
            ins = insns[a]
            stmts = extra_insn(ins, a) or lift.emit_insn_body(ins, a, False, cset)
            if any("UNHANDLED:" in s for s in stmts):
                unhandled.append((a, ins.mnemonic, ins.op_str))
            body = " ".join(stmts)
            cc = lift.CC_EXPR.get(ins.cc)
            L.append(f"L_{a:06x}: if ({cc}) {{ {body} }}" if cc else f"L_{a:06x}: {{ {body} }}")
            nxt = a + 4
            term = uncond(ins) and (body.startswith("return ") or body.startswith("goto ")
                                    or "; return " in body)
            if not term and not (i + 1 < len(rvas) and rvas[i + 1] == nxt):
                L.append(f"    return 0x{mark + nxt:08x}u;")
        L.append("}\n")
        out.append("\n".join(L))
    text = "\n".join(out)
    hx = f"{mark >> 24:02x}"
    text, n = re.subn(r"0x" + hx + r"([0-9a-f]{6})u", r"(HB + 0x\1u)", text)
    return text, n, unhandled, pieces


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("entries", nargs="+")
    ap.add_argument("--out", default=os.path.join(HERE, "cri_hle_gen.c"))
    ap.add_argument("--report", action="store_true")
    a = ap.parse_args()
    entries = [int(x, 16) for x in a.entries]
    elf = Elf32Image(CRI)
    plt = plt_range(elf)
    print(f"plt {plt[0]:#x}..{plt[1]:#x}")
    funcs = closure(elf, entries, plt)
    bad = False
    for f, d in sorted(funcs.items()):
        tag = "entry" if f in entries else "callee"
        print(f"{tag} {f:#x}: {len(d['insns'])} insns, callees={[hex(c) for c in sorted(d['callees'])]}, "
              f"plt={[hex(p) for p in sorted(d['plt'])]}")
        for p in d["problems"]:
            print("   PROBLEM:", p)
            bad = True
        # the entry patch overwrites the first two words: nothing may branch to entry+4
        for g in funcs.values():
            for ins in g["insns"].values():
                if ins.id == ARM_INS_B and ins.operands[0].imm == f + 4:
                    print(f"   PROBLEM: branch into patched word {f + 4:#x} from {ins.address:#x}")
                    bad = True
    ta, na, ua, pieces = emit(elf, funcs, plt, MARK_A)
    tb, nb, _, _ = emit(elf, funcs, plt, MARK_B)
    print(f"base-relative constants: {na} (check {nb}), identical={ta == tb}, unhandled={len(ua)}")
    for u in ua[:20]:
        print("   UNHANDLED", hex(u[0]), u[1], u[2])
    if ta != tb or ua:
        bad = True
    if a.report or bad:
        return 1 if bad else 0
    with open(a.out, "w", newline="\n") as fo:
        fo.write("// GENERATED by port64/scripts/cri_emu/hle/lift_cri.py - do not edit\n")
        fo.write(f"// entries: {' '.join(hex(e) for e in entries)}\n")
        fo.write(ta)
        # exact instruction -> chunk index (functions share tail code, so address ranges overlap)
        order = sorted(pieces)
        fo.write("\nstatic const BCRChunkFn hle_chunk_fns[] = {\n")
        for f, _ in order:
            fo.write(f"    hle_{f:06x},\n")
        fo.write("};\n")
        idx = {}
        for ci, (f, rvas) in enumerate(order):
            for r in rvas:
                idx.setdefault(r, ci)
        fo.write("static const struct { uint32_t rva; uint16_t chunk; } hle_index[] = {\n")
        for r in sorted(idx):
            fo.write(f"    {{ 0x{r:06x}u, {idx[r]} }},\n")
        fo.write("};\n")
        fo.write("static const struct { uint32_t rva; uint32_t w0, w1; } hle_entries[] = {\n")
        for e in entries:
            w0 = int.from_bytes(elf.mem[e:e + 4], "little")
            w1 = int.from_bytes(elf.mem[e + 4:e + 8], "little")
            fo.write(f"    {{ 0x{e:06x}u, 0x{w0:08x}u, 0x{w1:08x}u }},\n")
        fo.write("};\n")
    print("wrote", a.out)
    return 0


if __name__ == "__main__":
    sys.exit(main())
