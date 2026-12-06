#!/usr/bin/env python3
"""bcrecomp static lifter: translates 32-bit ARM / Thumb-2 / VFPv3 / NEON
machine code from libBattleCore.so into native 64-bit C translation units.

Outputs in <out_dir>:
  - lifted_00.c .. lifted_15.c   (all ~402k instructions grouped in chunks)
  - dispatch_table.c             (O(1) RVA -> chunk function lookup table)
  - elf_image.c                  (embedded ELF32 image for self-contained .so)
  - exports_shim.c               (163 type-accurate 64-bit Android/Linux exports)
"""
import argparse
import collections
import json
import os
import re
import struct
import sys

from capstone import Cs, CS_ARCH_ARM, CS_MODE_ARM, CS_MODE_THUMB
from capstone.arm import (
    ARM_OP_REG, ARM_OP_IMM, ARM_OP_MEM, ARM_OP_FP,
    ARM_SFT_INVALID, ARM_SFT_ASR, ARM_SFT_LSL, ARM_SFT_LSR, ARM_SFT_ROR, ARM_SFT_RRX,
    ARM_SFT_ASR_REG, ARM_SFT_LSL_REG, ARM_SFT_LSR_REG, ARM_SFT_ROR_REG, ARM_SFT_RRX_REG,
    ARM_CC_INVALID, ARM_CC_EQ, ARM_CC_NE, ARM_CC_HS, ARM_CC_LO,
    ARM_CC_MI, ARM_CC_PL, ARM_CC_VS, ARM_CC_VC,
    ARM_CC_HI, ARM_CC_LS, ARM_CC_GE, ARM_CC_LT,
    ARM_CC_GT, ARM_CC_LE, ARM_CC_AL,
)

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, SCRIPT_DIR)
from census import Elf32Image, SO_PATH, normalize_mnem  # noqa: E402

LOAD_BASE = 0x40000000
CODE_LIMIT = 0x00150000
CHUNK_SIZE = 1024
NUM_SHARDS = 16

GPR_MAP = {
    "r0": 0, "r1": 1, "r2": 2, "r3": 3, "r4": 4, "r5": 5, "r6": 6, "r7": 7,
    "r8": 8, "r9": 9, "sb": 9, "r10": 10, "sl": 10, "r11": 11, "fp": 11,
    "r12": 12, "ip": 12, "r13": 13, "sp": 13, "r14": 14, "lr": 14, "r15": 15, "pc": 15,
}

CC_EXPR = {
    ARM_CC_EQ: "cpu->z",
    ARM_CC_NE: "!cpu->z",
    ARM_CC_HS: "cpu->c",
    ARM_CC_LO: "!cpu->c",
    ARM_CC_MI: "cpu->n",
    ARM_CC_PL: "!cpu->n",
    ARM_CC_VS: "cpu->v",
    ARM_CC_VC: "!cpu->v",
    ARM_CC_HI: "cpu->c && !cpu->z",
    ARM_CC_LS: "!cpu->c || cpu->z",
    ARM_CC_GE: "cpu->n == cpu->v",
    ARM_CC_LT: "cpu->n != cpu->v",
    ARM_CC_GT: "!cpu->z && (cpu->n == cpu->v)",
    ARM_CC_LE: "cpu->z || (cpu->n != cpu->v)",
}


def mode_for_rva(rva):
    if 0x017E84 <= rva < 0x0198A0:
        return 0  # .plt (ARM)
    if 0x0198A0 <= rva < 0x14AA00:
        return 1  # .text (Thumb-2)
    if 0x14AA00 <= rva < 0x14D5C8:
        return 0  # libgcc (ARM)
    return None


def collect_literal_pool_addrs(ins_map):
    """Find literal-pool data words referenced by PC-relative loads so recursive
    descent never disassembles inline constants after noreturn calls."""
    data_addrs = set()
    for rva, (ins, is_thumb) in ins_map.items():
        nm = normalize_mnem(ins)
        if nm in ("ldr", "ldrb", "ldrh", "ldrsb", "ldrsh", "ldrd", "vldr"):
            for o in ins.operands:
                if o.type == ARM_OP_MEM and o.mem.index == 0 and ins.reg_name(o.mem.base) == "pc":
                    pc_base = ((rva + 4) & ~3) if is_thumb else (rva + 8)
                    target = (pc_base + o.mem.disp) & 0xFFFFFFFF
                    sz = 8 if (nm == "ldrd" or (nm == "vldr" and ins.reg_name(ins.operands[0].reg).startswith("d"))) else 4
                    for b in range(0, sz, 2):
                        data_addrs.add(target + b)
    return data_addrs


def build_insn_map(elf, cmap):
    md_arm = Cs(CS_ARCH_ARM, CS_MODE_ARM)
    md_arm.detail = True
    md_thumb = Cs(CS_ARCH_ARM, CS_MODE_THUMB)
    md_thumb.detail = True

    ins_map = {}

    # 1. Decode all Ghidra-discovered instruction runs in [0x17e84, 0x14d5c8)
    for start_rva, byte_len, _ghidra_thumb, _ in cmap["insn_runs"]:
        if start_rva < 0x017E84 or start_rva >= 0x14D5C8:
            continue
        off = 0
        while off < byte_len:
            rva = start_rva + off
            m = mode_for_rva(rva)
            if m is None:
                break
            md = md_thumb if m else md_arm
            insns = list(md.disasm(bytes(elf.mem[rva:start_rva + byte_len]), rva))
            if not insns:
                off += 2 if m else 4
                continue
            for ins in insns:
                if mode_for_rva(ins.address) != m:
                    break
                ins_map[ins.address] = (ins, m)
                off += ins.size

    # 2. Decode linker veneers in [0x14d5c8, 0x14daa8)
    for slot in range(0x14D5C8, 0x14DAA8, 16):
        if bytes(elf.mem[slot:slot + 4]) == b"\x78\x47\xc0\x46":
            for ins in md_thumb.disasm(bytes(elf.mem[slot:slot + 4]), slot):
                ins_map[ins.address] = (ins, 1)
            for ins in md_arm.disasm(bytes(elf.mem[slot + 4:slot + 12]), slot + 4):
                ins_map[ins.address] = (ins, 0)

    data_addrs = collect_literal_pool_addrs(ins_map)

    # Known noreturn internal functions (std::__throw_*, __cxa_throw, abort PLTs)
    noreturn_targets = set()
    for s in elf.syms:
        if ("throw" in s["name"] or "abort" in s["name"] or "__stack_chk_fail" in s["name"]) and s["value"]:
            noreturn_targets.add(s["value"] & ~1)
    # Also find PLT stubs for abort / __stack_chk_fail
    plt_by_sym = {}
    for roff, rtype, rsym in elf.relocs:
        if rtype == 22:
            nm = elf.syms[rsym]["name"]
            if nm in ("abort", "__stack_chk_fail", "longjmp"):
                plt_by_sym[roff] = nm
    for rva, (ins, m) in ins_map.items():
        if 0x017E84 <= rva < 0x0198A0 and normalize_mnem(ins) == "add" and ins.reg_name(ins.operands[0].reg) == "ip":
            pass

    # 3. Seed recursive descent with .ARM.exidx, relocs, exports, init_array, branch targets
    work = collections.deque()

    def push_seed(rva):
        m = mode_for_rva(rva)
        if m is not None and rva not in ins_map and rva not in data_addrs:
            work.append(rva)

    for off in range(elf.exidx_vaddr, elf.exidx_vaddr + elf.exidx_size, 8):
        w0, _ = struct.unpack_from("<II", elf.mem, off)
        s31 = (w0 - 0x80000000) if (w0 & 0x40000000) else (w0 & 0x7FFFFFFF)
        fn_rva = (off + s31) & 0xFFFFFFFF
        push_seed(fn_rva & ~1)

    for roff, rtype, _rsym in elf.relocs:
        cur = struct.unpack_from("<I", elf.mem, roff)[0]
        if rtype == 23:
            if (cur & 1) and 0x0198A0 <= (cur & ~1) < 0x14AA00:
                push_seed(cur & ~1)
            elif (cur & 3) == 0 and 0x14AA00 <= cur < 0x14D5C8:
                push_seed(cur)

    for s in elf.syms:
        if s["shndx"] != 0 and s["stype"] == 2 and s["value"]:
            push_seed(s["value"] & ~1)

    for rva, (ins, m) in list(ins_map.items()):
        nm = normalize_mnem(ins)
        if nm in ("b", "b_cond", "bl", "blx", "cbz", "cbnz"):
            last = ins.operands[-1]
            if last.type == ARM_OP_IMM:
                tgt = last.imm & 0xFFFFFFFF
                if 0x017E84 <= tgt < 0x14D5C8:
                    push_seed(tgt & ~1)

    # port64 (2026-11-10, King grab crash): functions reached only through a function pointer
    # that the code computes PC-relative (ldr rX,[pc,#lit]; add rX, pc -> std::function invokers,
    # throw callbacks) have no exidx entry, relocation or direct branch. The throw callback at
    # 0x8fe04 was never lifted and bcr_run aborted mid-fight with "Unmapped RVA jump". When the
    # work list runs dry, two extra seed passes run until they find nothing new:
    #   (a) PC-relative pointer pairs whose target is an odd (Thumb) address inside .text;
    #   (b) push-with-lr prologues that directly follow the end of lifted code (optionally after
    #       0x0000 / nop padding), i.e. a function sitting between two known functions.
    def _is_term(ins):
        nm = normalize_mnem(ins)
        if ins.cc not in (ARM_CC_INVALID, ARM_CC_AL):
            return False
        if nm in ("b", "bx", "udf", "tbb", "tbh"):
            return True
        if nm in ("pop", "ldm", "ldmia"):
            return any(o.type == ARM_OP_REG and ins.reg_name(o.reg) == "pc" for o in ins.operands)
        return False

    sweep = [False, False]   # gap sweep on, final prologue pass done

    def _more_seeds():
        n0 = len(work)
        for rva, (ins, m) in list(ins_map.items()):
            if not m or normalize_mnem(ins) != "ldr" or len(ins.operands) != 2:
                continue
            o = ins.operands[1]
            if o.type != ARM_OP_MEM or o.mem.index != 0 or ins.reg_name(o.mem.base) != "pc":
                continue
            rd = ins.reg_name(ins.operands[0].reg)
            lit = struct.unpack_from("<I", elf.mem, ((rva + 4) & ~3) + o.mem.disp)[0]
            a = rva + ins.size
            for _ in range(8):
                if a not in ins_map:
                    break
                ins2, _m2 = ins_map[a]
                if normalize_mnem(ins2) == "add" and len(ins2.operands) == 2 \
                        and ins2.operands[0].type == ARM_OP_REG and ins2.reg_name(ins2.operands[0].reg) == rd \
                        and ins2.operands[1].type == ARM_OP_REG and ins2.reg_name(ins2.operands[1].reg) == "pc":
                    tgt = (lit + a + 4) & 0xFFFFFFFF
                    if (tgt & 1) and 0x0198A0 <= (tgt & ~1) < 0x14AA00:
                        push_seed(tgt & ~1)
                    break
                if ins2.operands and ins2.operands[0].type == ARM_OP_REG \
                        and ins2.reg_name(ins2.operands[0].reg) == rd:
                    break   # rd overwritten before any add rd, pc
                a += ins2.size
        for rva, (ins, m) in list(ins_map.items()):
            if not m or not _is_term(ins):
                continue
            a = rva + ins.size
            while 0x0198A0 <= a < 0x14AA00 and a not in ins_map \
                    and struct.unpack_from("<H", elf.mem, a)[0] in (0x0000, 0xBF00):
                a += 2
            if a in ins_map or not (0x0198A0 <= a < 0x14AA00) or mode_for_rva(a) != 1:
                continue
            h0, h1 = struct.unpack_from("<HH", elf.mem, a)
            if (h0 == 0xE92D and (h1 & 0x4000)) or (h0 & 0xFF00) == 0xB500:
                push_seed(a)
        if len(work) > n0:
            return True
        if sweep[0]:
            if sweep[1]:
                return False
            # (d) last: every push-with-lr prologue in Thumb .text. A data word decoded as a 32-bit
            # instruction by the sweep can straddle the first halfword of a real function; keying by
            # address, the real function decodes independently of the overlapping junk.
            sweep[1] = True
            for a in range(0x0198A0, 0x14AA00, 2):
                if a in ins_map or a in data_addrs:
                    continue
                h0, h1 = struct.unpack_from("<HH", elf.mem, a)
                if (h0 == 0xE92D and (h1 & 0x4000)) or (h0 & 0xFF00) == 0xB500:
                    push_seed(a)
            return len(work) > n0
        # (c) gap sweep, switched on once (a)/(b) found nothing new: from then on the descent keeps
        # decoding past every terminator (skipping known literal-pool words), so one pass covers
        # each gap. Whole groups of small methods (setters without a push, std::function thunks)
        # sit back to back behind literal pools and are only reached through pointers; (b) needs a
        # prologue and stops at the first of them. Data decoded this way only becomes dead code:
        # nothing ever dispatches to it.
        sweep[0] = True
        for rva, (ins, m) in list(ins_map.items()):
            if not m:
                continue
            a = rva + ins.size
            while a in data_addrs:
                a += 2
            if a not in ins_map and 0x0198A0 <= a < 0x14AA00 and mode_for_rva(a) == 1:
                push_seed(a)
        return len(work) > n0

    while work or _more_seeds():
        rva = work.popleft()
        if rva in ins_map or rva in data_addrs:
            continue
        m = mode_for_rva(rva)
        if m is None:
            continue
        md = md_thumb if m else md_arm
        insns = list(md.disasm(bytes(elf.mem[rva:rva + 4]), rva, count=1))
        if not insns:
            continue
        ins = insns[0]
        nm = normalize_mnem(ins)
        ins_map[rva] = (ins, m)

        # Record any new literal-pool load target immediately!
        if nm in ("ldr", "ldrb", "ldrh", "ldrsb", "ldrsh", "ldrd", "vldr"):
            for o in ins.operands:
                if o.type == ARM_OP_MEM and o.mem.index == 0 and ins.reg_name(o.mem.base) == "pc":
                    pc_base = ((rva + 4) & ~3) if m else (rva + 8)
                    target = (pc_base + o.mem.disp) & 0xFFFFFFFF
                    sz = 8 if (nm == "ldrd" or (nm == "vldr" and ins.reg_name(ins.operands[0].reg).startswith("d"))) else 4
                    for b in range(0, sz, 2):
                        data_addrs.add(target + b)

        uncond_stop = False
        if ins.cc in (ARM_CC_INVALID, ARM_CC_AL):
            if nm in ("b", "bx", "udf", "tbb", "tbh"):
                uncond_stop = True
            elif nm in ("bl", "blx") and ins.operands[-1].type == ARM_OP_IMM:
                if (ins.operands[-1].imm & ~1) in noreturn_targets:
                    uncond_stop = True
            elif nm in ("pop", "ldm", "ldmia", "ldmdb", "ldmib", "ldr", "mov", "add"):
                for idx, o in enumerate(ins.operands):
                    if o.type == ARM_OP_REG and ins.reg_name(o.reg) == "pc":
                        if nm.startswith("ldm") or nm == "pop" or idx == 0:
                            uncond_stop = True
        if not uncond_stop:
            push_seed(rva + ins.size)
        elif sweep[0] and m:
            # gap sweep (see _more_seeds (c)): keep decoding past the terminator, over literal pools
            nxt = rva + ins.size
            while nxt in data_addrs:
                nxt += 2
            if 0x0198A0 <= nxt < 0x14AA00:
                push_seed(nxt)
        if nm in ("b", "b_cond", "bl", "blx", "cbz", "cbnz"):
            last = ins.operands[-1]
            if last.type == ARM_OP_IMM:
                tgt = last.imm & 0xFFFFFFFF
                if 0x017E84 <= tgt < 0x14D5C8:
                    push_seed(tgt & ~1)

    return ins_map


# ============================================================================
# Instruction -> C Emitter
# ============================================================================

def gpr_idx(ins, op):
    return GPR_MAP[ins.reg_name(op.reg)]


def read_gpr(ins, op, rva, is_thumb):
    idx = gpr_idx(ins, op)
    if idx == 15:
        pc_val = LOAD_BASE + rva + (4 if is_thumb else 8)
        return f"0x{pc_val:08x}u"
    return f"cpu->r[{idx}]"


def mod_imm_carry(ins, is_thumb, imm_u32):
    """ARMv7 ExpandImm_C carry-out for logical immediate instructions."""
    if is_thumb:
        if ins.size == 2:
            return None  # 16-bit Thumb movs Rd, #imm8 leaves C unchanged
        hw1, hw2 = struct.unpack_from("<HH", ins.bytes, 0)
        i = (hw1 >> 10) & 1
        imm3 = (hw2 >> 12) & 7
        imm8 = hw2 & 0xFF
        imm12 = (i << 11) | (imm3 << 8) | imm8
        if (imm12 >> 10) == 0:
            return None
        return (imm_u32 >> 31) & 1
    else:
        w = struct.unpack_from("<I", ins.bytes, 0)[0]
        rot = (w >> 8) & 0xF
        if rot == 0:
            return None
        return (imm_u32 >> 31) & 1


def ror32(val, rot):
    rot &= 31
    val &= 0xFFFFFFFF
    if rot == 0:
        return val
    return ((val >> rot) | (val << (32 - rot))) & 0xFFFFFFFF


def eval_rot_imm_pair(ins, imm_op, rot_op, is_thumb, want_carry=False):
    imm = ror32(imm_op.imm & 0xFF, rot_op.imm & 31)
    c_out = mod_imm_carry(ins, is_thumb, imm) if want_carry else None
    c_expr = f"{c_out}u" if c_out is not None else None
    return f"0x{imm:08x}u", c_expr, []


def eval_shifted_op(ins, op, rva, is_thumb, want_carry=False):
    """Returns (val_c_expr, carry_c_expr_or_None, preamble_lines)."""
    pre = []
    if op.type == ARM_OP_IMM:
        imm = op.imm & 0xFFFFFFFF
        c_out = mod_imm_carry(ins, is_thumb, imm) if want_carry else None
        c_expr = f"{c_out}u" if c_out is not None else None
        return f"0x{imm:08x}u", c_expr, pre

    assert op.type == ARM_OP_REG
    base = read_gpr(ins, op, rva, is_thumb)
    st = op.shift.type
    sv = op.shift.value
    if st == ARM_SFT_INVALID:
        return base, None, pre

    if st in (ARM_SFT_LSL, ARM_SFT_LSR, ARM_SFT_ASR, ARM_SFT_ROR):
        n = sv & 0x3F
        pre.append(f"uint32_t _sv = {base};")
        if st == ARM_SFT_LSL:
            if n == 0:
                return "_sv", None, pre
            return f"(_sv << {n})", (f"((_sv >> {32 - n}) & 1u)" if want_carry else None), pre
        if st == ARM_SFT_LSR:
            if n == 0 or n == 32:
                return "0u", ("((_sv >> 31) & 1u)" if want_carry else None), pre
            return f"(_sv >> {n})", (f"((_sv >> {n - 1}) & 1u)" if want_carry else None), pre
        if st == ARM_SFT_ASR:
            if n == 0 or n == 32:
                return "((_sv & 0x80000000u) ? 0xFFFFFFFFu : 0u)", ("((_sv >> 31) & 1u)" if want_carry else None), pre
            return f"((uint32_t)((int32_t)_sv >> {n}))", (f"((_sv >> {n - 1}) & 1u)" if want_carry else None), pre
        if st == ARM_SFT_ROR:
            n &= 31
            if n == 0:
                return "_sv", None, pre
            pre.append(f"uint32_t _sr = (_sv >> {n}) | (_sv << {32 - n});")
            return "_sr", ("((_sr >> 31) & 1u)" if want_carry else None), pre

    if st == ARM_SFT_RRX:
        pre.append(f"uint32_t _sv = {base};")
        pre.append("uint32_t _sr = ((uint32_t)cpu->c << 31) | (_sv >> 1);")
        return "_sr", ("(_sv & 1u)" if want_carry else None), pre

    if st in (ARM_SFT_LSL_REG, ARM_SFT_LSR_REG, ARM_SFT_ASR_REG, ARM_SFT_ROR_REG):
        rs_idx = GPR_MAP[ins.reg_name(sv)]
        fn = {
            ARM_SFT_LSL_REG: "bcr_lsl_reg",
            ARM_SFT_LSR_REG: "bcr_lsr_reg",
            ARM_SFT_ASR_REG: "bcr_asr_reg",
            ARM_SFT_ROR_REG: "bcr_ror_reg",
        }[st]
        pre.append("uint8_t _sc = cpu->c;")
        pre.append(f"uint32_t _sr = {fn}({base}, cpu->r[{rs_idx}], &_sc);")
        return "_sr", ("_sc" if want_carry else None), pre

    raise ValueError(f"Unsupported shift type {st} at 0x{rva:x}")


def parse_vfp_reg(name):
    """Returns (kind 's'|'d'|'q', index)."""
    return name[0], int(name[1:])


def parse_lane_from_opstr(op_str, op_index):
    """Extract [lane] from operand text when Capstone leaves neon_lane == -1."""
    # Split top-level commas outside {...}
    parts = []
    depth = 0
    cur = []
    for ch in op_str:
        if ch == "{":
            depth += 1
        elif ch == "}":
            depth -= 1
        if ch == "," and depth == 0:
            parts.append("".join(cur).strip())
            cur = []
        else:
            cur.append(ch)
    if cur:
        parts.append("".join(cur).strip())
    if op_index < len(parts):
        m = re.search(r"\[(\d+)\]", parts[op_index])
        if m:
            return int(m.group(1))
    return 0


def write_pc_expr(val_expr, is_thumb, interwork):
    if interwork:
        return f"return {val_expr};"
    if is_thumb:
        return f"return (({val_expr}) & ~1u) | 1u;"
    return f"return ({val_expr}) & ~3u;"


def emit_branch_target(tgt_rva, tgt_thumb, chunk_rvas):
    if tgt_rva in chunk_rvas:
        return f"goto L_{tgt_rva:06x};"
    pc_val = ((LOAD_BASE + tgt_rva) & 0xFFFFFFFF) | (1 if tgt_thumb else 0)
    return f"return 0x{pc_val:08x}u;"


def emit_insn_body(ins, rva, is_thumb, chunk_rvas):
    """Emit list of C statements for one instruction (excluding condition wrapper)."""
    nm = normalize_mnem(ins)
    ops = ins.operands
    lines = []

    # 1. No-ops, barriers, IT
    if nm in ("nop", "it"):
        return [";"]
    if nm == "dmb":
        return ["__atomic_thread_fence(__ATOMIC_SEQ_CST);"]

    # 2. Traps / dead WMMX / coprocessor stubs
    if nm in ("udf", "svc", "bxns", "ldcl", "stcl", "ldc2", "stc2", "stc2l", "stc", "fldmiax", "fstmiax", "mcrr2"):
        desc = f"{ins.mnemonic} {ins.op_str}".replace('"', "'")
        return [f'return bcr_trap(cpu, 0x{rva:06x}u, "{desc}");']

    # 3. Branches & Calls
    if nm in ("b", "b_cond"):
        tgt_rva = ops[0].imm & 0xFFFFFFFF
        tgt_m = mode_for_rva(tgt_rva)
        if tgt_m is None:
            tgt_m = is_thumb
        return [emit_branch_target(tgt_rva, tgt_m, chunk_rvas)]

    if nm in ("cbz", "cbnz"):
        rn = read_gpr(ins, ops[0], rva, is_thumb)
        tgt_rva = ops[1].imm & 0xFFFFFFFF
        op_cmp = "==" if nm == "cbz" else "!="
        br = emit_branch_target(tgt_rva, 1, chunk_rvas)
        return [f"if ({rn} {op_cmp} 0u) {{ {br} }}"]

    if nm == "bl":
        ret_pc = (LOAD_BASE + rva + ins.size) | (1 if is_thumb else 0)
        tgt_rva = ops[0].imm & 0xFFFFFFFF
        tgt_m = mode_for_rva(tgt_rva)
        if tgt_m is None:
            tgt_m = is_thumb
        tgt_pc = ((LOAD_BASE + tgt_rva) & 0xFFFFFFFF) | (1 if tgt_m else 0)
        return [f"cpu->r[14] = 0x{ret_pc:08x}u;", f"return 0x{tgt_pc:08x}u;"]

    if nm == "blx":
        ret_pc = (LOAD_BASE + rva + ins.size) | (1 if is_thumb else 0)
        if ops[0].type == ARM_OP_IMM:
            tgt_rva = ops[0].imm & 0xFFFFFFFF
            tgt_m = 0 if is_thumb else 1
            m_override = mode_for_rva(tgt_rva)
            if m_override is not None:
                tgt_m = m_override
            tgt_pc = ((LOAD_BASE + tgt_rva) & 0xFFFFFFFF) | (1 if tgt_m else 0)
            return [f"cpu->r[14] = 0x{ret_pc:08x}u;", f"return 0x{tgt_pc:08x}u;"]
        else:
            rm = read_gpr(ins, ops[0], rva, is_thumb)
            return [f"uint32_t _t = {rm};", f"cpu->r[14] = 0x{ret_pc:08x}u;", "return _t;"]

    if nm == "bx":
        if gpr_idx(ins, ops[0]) == 15:
            # Thumb `bx pc` switches to ARM at Align(PC, 4)!
            tgt_rva = (rva + 4) & ~3
            return [emit_branch_target(tgt_rva, 0, chunk_rvas)]
        rm = read_gpr(ins, ops[0], rva, is_thumb)
        return [f"return {rm};"]

    if nm in ("tbb", "tbh"):
        m = ops[0].mem
        base_idx = GPR_MAP[ins.reg_name(m.base)]
        idx_idx = GPR_MAP[ins.reg_name(m.index)]
        base_expr = f"0x{LOAD_BASE + rva + 4:08x}u" if base_idx == 15 else f"cpu->r[{base_idx}]"
        pc_plus_4 = LOAD_BASE + rva + 4
        if nm == "tbb":
            lines.append(f"uint32_t _off = bcr_ld8(arena, {base_expr} + cpu->r[{idx_idx}]);")
        else:
            lines.append(f"uint32_t _off = bcr_ld16(arena, {base_expr} + (cpu->r[{idx_idx}] << 1));")
        lines.append(f"return (0x{pc_plus_4:08x}u + (_off << 1)) | 1u;")
        return lines

    # 4. PC-relative ADR & MOVW / MOVT
    if nm == "adr":
        rd = gpr_idx(ins, ops[0])
        pc_aligned = ((LOAD_BASE + rva + 4) & ~3) if is_thumb else (LOAD_BASE + rva + 8)
        val = (pc_aligned + ops[1].imm) & 0xFFFFFFFF
        return [f"cpu->r[{rd}] = 0x{val:08x}u;"]

    if nm == "movw":
        rd = gpr_idx(ins, ops[0])
        imm = ops[1].imm & 0xFFFF
        return [f"cpu->r[{rd}] = 0x{imm:04x}u;"]

    if nm == "movt":
        rd = gpr_idx(ins, ops[0])
        imm = ops[1].imm & 0xFFFF
        return [f"cpu->r[{rd}] = (cpu->r[{rd}] & 0x0000FFFFu) | 0x{imm << 16:08x}u;"]

    # 5. Standalone shift instructions (lsl/lsls, lsr/lsrs, asr/asrs, ror/rors, rrx/rrxs)
    if nm in ("lsl", "lsls", "lsr", "lsrs", "asr", "asrs", "ror", "rors", "rrx", "rrxs"):
        set_f = nm.endswith("s")
        stem = nm[:-1] if set_f else nm
        rd = gpr_idx(ins, ops[0])
        if stem == "rrx":
            rm = read_gpr(ins, ops[1], rva, is_thumb)
            lines.append(f"uint32_t _sv = {rm};")
            lines.append("uint32_t _res = ((uint32_t)cpu->c << 31) | (_sv >> 1);")
            if set_f:
                lines.append("bcr_nzc_flags(cpu, _res, (uint8_t)(_sv & 1u));")
            lines.append(f"cpu->r[{rd}] = _res;")
            return lines

        if len(ops) == 2 and ops[1].shift.type != ARM_SFT_INVALID:
            # ARM standalone immediate shift (e.g. `lsr r1, r1, #4`) is decoded by
            # Capstone as 2 operands: ops[0]=Rd, ops[1]=Rm with ops[1].shift=(LSR, 4).
            val_e, c_e, pre = eval_shifted_op(ins, ops[1], rva, is_thumb, want_carry=set_f)
            lines.extend(pre)
            lines.append(f"uint32_t _res = {val_e};")
            if set_f:
                if c_e is not None:
                    lines.append(f"bcr_nzc_flags(cpu, _res, (uint8_t)({c_e}));")
                else:
                    lines.append("bcr_nz_flags(cpu, _res);")
            if rd == 15:
                lines.append(write_pc_expr("_res", is_thumb, interwork=False))
            else:
                lines.append(f"cpu->r[{rd}] = _res;")
            return lines

        op_src = ops[1] if len(ops) == 3 else ops[0]
        op_amt = ops[2] if len(ops) == 3 else ops[1]
        src_e = read_gpr(ins, op_src, rva, is_thumb)
        if op_amt.type == ARM_OP_IMM:
            n = op_amt.imm & 0x3F
            lines.append(f"uint32_t _sv = {src_e};")
            if stem == "lsl":
                if n == 0:
                    res_e, c_e = "_sv", "cpu->c"
                else:
                    res_e, c_e = f"(_sv << {n})", f"((_sv >> {32 - n}) & 1u)"
            elif stem == "lsr":
                if n == 0 or n == 32:
                    res_e, c_e = "0u", "((_sv >> 31) & 1u)"
                else:
                    res_e, c_e = f"(_sv >> {n})", f"((_sv >> {n - 1}) & 1u)"
            elif stem == "asr":
                if n == 0 or n == 32:
                    res_e, c_e = "((_sv & 0x80000000u) ? 0xFFFFFFFFu : 0u)", "((_sv >> 31) & 1u)"
                else:
                    res_e, c_e = f"((uint32_t)((int32_t)_sv >> {n}))", f"((_sv >> {n - 1}) & 1u)"
            else:  # ror
                n &= 31
                res_e = "_sv" if n == 0 else f"((_sv >> {n}) | (_sv << {32 - n}))"
                c_e = "cpu->c" if n == 0 else f"((({res_e}) >> 31) & 1u)"
            lines.append(f"uint32_t _res = {res_e};")
            if set_f:
                lines.append(f"bcr_nzc_flags(cpu, _res, (uint8_t)({c_e}));")
            lines.append(f"cpu->r[{rd}] = _res;")
            return lines
        else:
            sh_e = read_gpr(ins, op_amt, rva, is_thumb)
            fn = f"bcr_{stem}_reg"
            lines.append("uint8_t _sc = cpu->c;")
            lines.append(f"uint32_t _res = {fn}({src_e}, {sh_e}, &_sc);")
            if set_f:
                lines.append("bcr_nzc_flags(cpu, _res, _sc);")
            lines.append(f"cpu->r[{rd}] = _res;")
            return lines

    # 6. Core Data-Processing (MOV/MVN, CMP/CMN/TST/TEQ, ADD/ADC/SUB/SBC/RSB/RSC, AND/ORR/ORN/EOR/BIC)
    if nm in ("mov", "movs", "mvn", "mvns"):
        set_f = nm.endswith("s")
        inv = nm.startswith("mvn")
        rd = gpr_idx(ins, ops[0])
        if len(ops) == 3 and ops[1].type == ARM_OP_IMM and ops[2].type == ARM_OP_IMM:
            val_e, c_e, pre = eval_rot_imm_pair(ins, ops[1], ops[2], is_thumb, want_carry=set_f)
        else:
            val_e, c_e, pre = eval_shifted_op(ins, ops[1], rva, is_thumb, want_carry=set_f)
        lines.extend(pre)
        expr = f"(~({val_e}))" if inv else val_e
        lines.append(f"uint32_t _res = {expr};")
        if set_f:
            if c_e is not None:
                lines.append(f"bcr_nzc_flags(cpu, _res, (uint8_t)({c_e}));")
            else:
                lines.append("bcr_nz_flags(cpu, _res);")
        if rd == 15:
            lines.append(write_pc_expr("_res", is_thumb, interwork=False))
        else:
            lines.append(f"cpu->r[{rd}] = _res;")
        return lines

    if nm in ("cmp", "cmn", "tst", "teq"):
        a_e = read_gpr(ins, ops[0], rva, is_thumb)
        want_c = nm in ("tst", "teq")
        if len(ops) == 3 and ops[1].type == ARM_OP_IMM and ops[2].type == ARM_OP_IMM:
            b_e, c_e, pre = eval_rot_imm_pair(ins, ops[1], ops[2], is_thumb, want_carry=want_c)
        else:
            b_e, c_e, pre = eval_shifted_op(ins, ops[1], rva, is_thumb, want_carry=want_c)
        lines.extend(pre)
        if nm == "cmp":
            lines.append(f"(void)bcr_sub_flags(cpu, {a_e}, {b_e});")
        elif nm == "cmn":
            lines.append(f"(void)bcr_add_flags(cpu, {a_e}, {b_e});")
        elif nm == "tst":
            lines.append(f"uint32_t _res = ({a_e}) & ({b_e});")
            if c_e is not None:
                lines.append(f"bcr_nzc_flags(cpu, _res, (uint8_t)({c_e}));")
            else:
                lines.append("bcr_nz_flags(cpu, _res);")
        else:  # teq
            lines.append(f"uint32_t _res = ({a_e}) ^ ({b_e});")
            if c_e is not None:
                lines.append(f"bcr_nzc_flags(cpu, _res, (uint8_t)({c_e}));")
            else:
                lines.append("bcr_nz_flags(cpu, _res);")
        return lines

    if nm in ("add", "adds", "addw", "adc", "adcs", "sub", "subs", "subw", "sbc", "sbcs", "rsb", "rsbs", "rsc", "rscs"):
        set_f = nm in ("adds", "adcs", "subs", "sbcs", "rsbs", "rscs")
        stem = nm[:-1] if (set_f or nm.endswith("w")) else nm
        rd = gpr_idx(ins, ops[0])
        if len(ops) == 4 and ops[2].type == ARM_OP_IMM and ops[3].type == ARM_OP_IMM:
            a_e = read_gpr(ins, ops[1], rva, is_thumb)
            b_e, _, pre = eval_rot_imm_pair(ins, ops[2], ops[3], is_thumb, want_carry=False)
        else:
            op_a = ops[1] if len(ops) == 3 else ops[0]
            op_b = ops[2] if len(ops) == 3 else ops[1]
            a_e = read_gpr(ins, op_a, rva, is_thumb)
            b_e, _, pre = eval_shifted_op(ins, op_b, rva, is_thumb, want_carry=False)
            # port64: Thumb ADD/SUB(W) with Rn=PC and an immediate is ADR: the base is Align(PC,4).
            # (Register forms such as `add r0, pc` keep the unaligned PC.)
            if (is_thumb and stem in ("add", "sub") and op_a.type == ARM_OP_REG and gpr_idx(ins, op_a) == 15
                    and op_b.type == ARM_OP_IMM):
                a_e = f"0x{(LOAD_BASE + rva + 4) & ~3:08x}u"
        lines.extend(pre)
        if stem == "add":
            res_e = f"bcr_add_flags(cpu, {a_e}, {b_e})" if set_f else f"(({a_e}) + ({b_e}))"
        elif stem == "adc":
            res_e = f"bcr_adc_flags(cpu, {a_e}, {b_e}, cpu->c)" if set_f else f"(({a_e}) + ({b_e}) + cpu->c)"
        elif stem == "sub":
            res_e = f"bcr_sub_flags(cpu, {a_e}, {b_e})" if set_f else f"(({a_e}) - ({b_e}))"
        elif stem == "sbc":
            res_e = f"bcr_sbc_flags(cpu, {a_e}, {b_e}, cpu->c)" if set_f else f"(({a_e}) - ({b_e}) - (1u - cpu->c))"
        elif stem == "rsb":
            res_e = f"bcr_sub_flags(cpu, {b_e}, {a_e})" if set_f else f"(({b_e}) - ({a_e}))"
        else:  # rsc
            res_e = f"bcr_sbc_flags(cpu, {b_e}, {a_e}, cpu->c)" if set_f else f"(({b_e}) - ({a_e}) - (1u - cpu->c))"
        lines.append(f"uint32_t _res = {res_e};")
        if rd == 15:
            lines.append(write_pc_expr("_res", is_thumb, interwork=False))
        else:
            lines.append(f"cpu->r[{rd}] = _res;")
        return lines

    if nm in ("and", "ands", "orr", "orrs", "orn", "eor", "eors", "bic", "bics"):
        set_f = nm in ("ands", "orrs", "eors", "bics")
        stem = nm[:-1] if set_f else nm
        rd = gpr_idx(ins, ops[0])
        if len(ops) == 4 and ops[2].type == ARM_OP_IMM and ops[3].type == ARM_OP_IMM:
            a_e = read_gpr(ins, ops[1], rva, is_thumb)
            b_e, c_e, pre = eval_rot_imm_pair(ins, ops[2], ops[3], is_thumb, want_carry=set_f)
        else:
            op_a = ops[1] if len(ops) == 3 else ops[0]
            op_b = ops[2] if len(ops) == 3 else ops[1]
            a_e = read_gpr(ins, op_a, rva, is_thumb)
            b_e, c_e, pre = eval_shifted_op(ins, op_b, rva, is_thumb, want_carry=set_f)
        lines.extend(pre)
        op_sym = {"and": "&", "orr": "|", "eor": "^"}
        if stem in op_sym:
            expr = f"(({a_e}) {op_sym[stem]} ({b_e}))"
        elif stem == "bic":
            expr = f"(({a_e}) & ~({b_e}))"
        else:  # orn
            expr = f"(({a_e}) | ~({b_e}))"
        lines.append(f"uint32_t _res = {expr};")
        if set_f:
            if c_e is not None:
                lines.append(f"bcr_nzc_flags(cpu, _res, (uint8_t)({c_e}));")
            else:
                lines.append("bcr_nz_flags(cpu, _res);")
        lines.append(f"cpu->r[{rd}] = _res;")
        return lines

    # 7. Bit manipulation, extends, multiplies
    if nm == "clz":
        return [f"cpu->r[{gpr_idx(ins, ops[0])}] = bcr_clz32({read_gpr(ins, ops[1], rva, is_thumb)});"]
    if nm == "rev":
        return [f"cpu->r[{gpr_idx(ins, ops[0])}] = bcr_rev32({read_gpr(ins, ops[1], rva, is_thumb)});"]
    if nm == "bfc":
        rd = gpr_idx(ins, ops[0])
        lsb, width = ops[1].imm, ops[2].imm
        mask = (((1 << width) - 1) << lsb) & 0xFFFFFFFF
        return [f"cpu->r[{rd}] &= 0x{(~mask) & 0xFFFFFFFF:08x}u;"]
    if nm == "bfi":
        rd, rn = gpr_idx(ins, ops[0]), read_gpr(ins, ops[1], rva, is_thumb)
        lsb, width = ops[2].imm, ops[3].imm
        wmask = (1 << width) - 1
        dmask = (~(wmask << lsb)) & 0xFFFFFFFF
        return [f"cpu->r[{rd}] = (cpu->r[{rd}] & 0x{dmask:08x}u) | ((({rn}) & 0x{wmask:08x}u) << {lsb});"]
    if nm == "ubfx":
        rd, rn = gpr_idx(ins, ops[0]), read_gpr(ins, ops[1], rva, is_thumb)
        lsb, width = ops[2].imm, ops[3].imm
        wmask = (1 << width) - 1
        return [f"cpu->r[{rd}] = (({rn}) >> {lsb}) & 0x{wmask:08x}u;"]
    if nm == "sbfx":
        rd, rn = gpr_idx(ins, ops[0]), read_gpr(ins, ops[1], rva, is_thumb)
        lsb, width = ops[2].imm, ops[3].imm
        sh_left = 32 - (lsb + width)
        sh_right = 32 - width
        return [f"cpu->r[{rd}] = (uint32_t)(((int32_t)(({rn}) << {sh_left})) >> {sh_right});"]

    if nm in ("uxtb", "uxth", "sxtb", "sxth", "uxtb16", "uxtab", "uxtah"):
        rd = gpr_idx(ins, ops[0])
        src_op = ops[-1]
        v_e, _, pre = eval_shifted_op(ins, src_op, rva, is_thumb, want_carry=False)
        lines.extend(pre)
        if nm == "uxtb":
            lines.append(f"cpu->r[{rd}] = ({v_e}) & 0xFFu;")
        elif nm == "uxth":
            lines.append(f"cpu->r[{rd}] = ({v_e}) & 0xFFFFu;")
        elif nm == "sxtb":
            lines.append(f"cpu->r[{rd}] = (uint32_t)(int32_t)(int8_t)(({v_e}) & 0xFFu);")
        elif nm == "sxth":
            lines.append(f"cpu->r[{rd}] = (uint32_t)(int32_t)(int16_t)(({v_e}) & 0xFFFFu);")
        elif nm == "uxtb16":
            lines.append(f"cpu->r[{rd}] = ({v_e}) & 0x00FF00FFu;")
        elif nm == "uxtab":
            rn_e = read_gpr(ins, ops[1], rva, is_thumb)
            lines.append(f"cpu->r[{rd}] = ({rn_e}) + (({v_e}) & 0xFFu);")
        elif nm == "uxtah":
            rn_e = read_gpr(ins, ops[1], rva, is_thumb)
            lines.append(f"cpu->r[{rd}] = ({rn_e}) + (({v_e}) & 0xFFFFu);")
        return lines

    if nm in ("mul", "muls"):
        rd = gpr_idx(ins, ops[0])
        a_e = read_gpr(ins, ops[1], rva, is_thumb)
        b_e = read_gpr(ins, ops[2] if len(ops) == 3 else ops[0], rva, is_thumb)
        lines.append(f"uint32_t _res = ({a_e}) * ({b_e});")
        if nm == "muls":
            lines.append("bcr_nz_flags(cpu, _res);")
        lines.append(f"cpu->r[{rd}] = _res;")
        return lines

    if nm == "mla":
        rd = gpr_idx(ins, ops[0])
        return [f"cpu->r[{rd}] = ({read_gpr(ins, ops[1], rva, is_thumb)}) * ({read_gpr(ins, ops[2], rva, is_thumb)}) + ({read_gpr(ins, ops[3], rva, is_thumb)});"]

    if nm == "mls":
        rd = gpr_idx(ins, ops[0])
        return [f"cpu->r[{rd}] = ({read_gpr(ins, ops[3], rva, is_thumb)}) - ({read_gpr(ins, ops[1], rva, is_thumb)}) * ({read_gpr(ins, ops[2], rva, is_thumb)});"]

    if nm == "umull":
        rlo, rhi = gpr_idx(ins, ops[0]), gpr_idx(ins, ops[1])
        lines.append(f"uint64_t _p = (uint64_t)({read_gpr(ins, ops[2], rva, is_thumb)}) * (uint64_t)({read_gpr(ins, ops[3], rva, is_thumb)});")
        lines.append(f"cpu->r[{rlo}] = (uint32_t)_p; cpu->r[{rhi}] = (uint32_t)(_p >> 32);")
        return lines

    if nm == "umlal":
        rlo, rhi = gpr_idx(ins, ops[0]), gpr_idx(ins, ops[1])
        lines.append(f"uint64_t _acc = ((uint64_t)cpu->r[{rhi}] << 32) | cpu->r[{rlo}];")
        lines.append(f"uint64_t _p = _acc + (uint64_t)({read_gpr(ins, ops[2], rva, is_thumb)}) * (uint64_t)({read_gpr(ins, ops[3], rva, is_thumb)});")
        lines.append(f"cpu->r[{rlo}] = (uint32_t)_p; cpu->r[{rhi}] = (uint32_t)(_p >> 32);")
        return lines

    if nm == "smull":
        rlo, rhi = gpr_idx(ins, ops[0]), gpr_idx(ins, ops[1])
        lines.append(f"int64_t _p = (int64_t)(int32_t)({read_gpr(ins, ops[2], rva, is_thumb)}) * (int64_t)(int32_t)({read_gpr(ins, ops[3], rva, is_thumb)});")
        lines.append(f"cpu->r[{rlo}] = (uint32_t)(uint64_t)_p; cpu->r[{rhi}] = (uint32_t)(((uint64_t)_p) >> 32);")
        return lines

    if nm == "smlal":
        rlo, rhi = gpr_idx(ins, ops[0]), gpr_idx(ins, ops[1])
        lines.append(f"int64_t _acc = (int64_t)(((uint64_t)cpu->r[{rhi}] << 32) | cpu->r[{rlo}]);")
        lines.append(f"int64_t _p = _acc + (int64_t)(int32_t)({read_gpr(ins, ops[2], rva, is_thumb)}) * (int64_t)(int32_t)({read_gpr(ins, ops[3], rva, is_thumb)});")
        lines.append(f"cpu->r[{rlo}] = (uint32_t)(uint64_t)_p; cpu->r[{rhi}] = (uint32_t)(((uint64_t)_p) >> 32);")
        return lines

    if nm == "smmul":
        rd = gpr_idx(ins, ops[0])
        lines.append(f"int64_t _p = (int64_t)(int32_t)({read_gpr(ins, ops[1], rva, is_thumb)}) * (int64_t)(int32_t)({read_gpr(ins, ops[2], rva, is_thumb)});")
        lines.append(f"cpu->r[{rd}] = (uint32_t)(((uint64_t)_p) >> 32);")
        return lines

    if nm == "smulbb":
        rd = gpr_idx(ins, ops[0])
        lines.append(f"int32_t _a = (int16_t)(({read_gpr(ins, ops[1], rva, is_thumb)}) & 0xFFFFu);")
        lines.append(f"int32_t _b = (int16_t)(({read_gpr(ins, ops[2], rva, is_thumb)}) & 0xFFFFu);")
        lines.append(f"cpu->r[{rd}] = (uint32_t)(_a * _b);")
        return lines

    # 8. Single & Dual Loads / Stores + Atomics
    if nm == "ldrex":
        rt = gpr_idx(ins, ops[0])
        m = ops[1].mem
        b_idx = GPR_MAP[ins.reg_name(m.base)]
        return [f"cpu->r[{rt}] = bcr_ldrex32(cpu, arena, cpu->r[{b_idx}] + (uint32_t){m.disp});"]

    if nm == "strex":
        rd, rt = gpr_idx(ins, ops[0]), gpr_idx(ins, ops[1])
        m = ops[2].mem
        b_idx = GPR_MAP[ins.reg_name(m.base)]
        return [f"cpu->r[{rd}] = bcr_strex32(cpu, arena, cpu->r[{b_idx}] + (uint32_t){m.disp}, cpu->r[{rt}]);"]

    if nm in ("ldr", "ldrb", "ldrh", "ldrsb", "ldrsh", "str", "strb", "strh", "ldrd", "strd"):
        is_dual = nm in ("ldrd", "strd")
        is_load = nm.startswith("ldr")
        rt = gpr_idx(ins, ops[0])
        rt2 = gpr_idx(ins, ops[1]) if is_dual else -1
        mem_op_idx = 2 if is_dual else 1
        mem_op = ops[mem_op_idx]
        m = mem_op.mem
        base_idx = GPR_MAP[ins.reg_name(m.base)]
        if base_idx == 15:
            pc_base = ((LOAD_BASE + rva + 4) & ~3) if is_thumb else (LOAD_BASE + rva + 8)
            base_e = f"0x{pc_base:08x}u"
        else:
            base_e = f"cpu->r[{base_idx}]"

        post_idx = len(ops) > mem_op_idx + 1
        if post_idx:
            # [Rn], #imm or [Rn], +/-Rm(, shift)
            post_op = ops[mem_op_idx + 1]
            lines.append(f"uint32_t _addr = {base_e};")
            if post_op.type == ARM_OP_IMM:
                wb_e = f"_addr + (uint32_t)({post_op.imm})"
            else:
                off_e, _, pre = eval_shifted_op(ins, post_op, rva, is_thumb, want_carry=False)
                lines.extend(pre)
                op_sign = "-" if post_op.subtracted else "+"
                wb_e = f"_addr {op_sign} ({off_e})"
        else:
            if m.index != 0:
                idx_reg = GPR_MAP[ins.reg_name(m.index)]
                idx_e = f"cpu->r[{idx_reg}]"
                if mem_op.shift.type == ARM_SFT_LSL and mem_op.shift.value:
                    idx_e = f"({idx_e} << {mem_op.shift.value})"
                elif mem_op.shift.type == ARM_SFT_LSR and mem_op.shift.value:
                    idx_e = f"({idx_e} >> {mem_op.shift.value})"
                elif mem_op.shift.type == ARM_SFT_ASR and mem_op.shift.value:
                    idx_e = f"((uint32_t)((int32_t){idx_e} >> {mem_op.shift.value}))"
                elif mem_op.shift.type == ARM_SFT_ROR and mem_op.shift.value:
                    sh = mem_op.shift.value & 31
                    idx_e = f"(({idx_e} >> {sh}) | ({idx_e} << {32 - sh}))"
                sign = "-" if (mem_op.subtracted or m.scale < 0) else "+"
                lines.append(f"uint32_t _addr = {base_e} {sign} {idx_e};")
            elif m.disp != 0:
                lines.append(f"uint32_t _addr = {base_e} + (uint32_t)({m.disp});")
            else:
                lines.append(f"uint32_t _addr = {base_e};")
            wb_e = "_addr" if ins.writeback else None

        if is_dual:
            if is_load:
                lines.append("uint32_t _v0 = bcr_ld32(arena, _addr); uint32_t _v1 = bcr_ld32(arena, _addr + 4u);")
                if wb_e and base_idx not in (rt, rt2, 15):
                    lines.append(f"cpu->r[{base_idx}] = {wb_e};")
                lines.append(f"cpu->r[{rt}] = _v0; cpu->r[{rt2}] = _v1;")
            else:
                lines.append(f"bcr_st32(arena, _addr, cpu->r[{rt}]); bcr_st32(arena, _addr + 4u, cpu->r[{rt2}]);")
                if wb_e and base_idx != 15:
                    lines.append(f"cpu->r[{base_idx}] = {wb_e};")
            return lines

        if is_load:
            ld_fn = {
                "ldr": "bcr_ld32", "ldrb": "bcr_ld8", "ldrh": "bcr_ld16",
                "ldrsb": "bcr_lds8", "ldrsh": "bcr_lds16",
            }[nm]
            lines.append(f"uint32_t _val = {ld_fn}(arena, _addr);")
            if wb_e and base_idx != rt and base_idx != 15:
                lines.append(f"cpu->r[{base_idx}] = {wb_e};")
            if rt == 15:
                lines.append(write_pc_expr("_val", is_thumb, interwork=True))
            else:
                lines.append(f"cpu->r[{rt}] = _val;")
        else:
            val_src = read_gpr(ins, ops[0], rva, is_thumb)
            st_fn, cast = {
                "str": ("bcr_st32", "uint32_t"),
                "strb": ("bcr_st8", "uint8_t"),
                "strh": ("bcr_st16", "uint16_t"),
            }[nm]
            lines.append(f"{st_fn}(arena, _addr, ({cast})({val_src}));")
            if wb_e and base_idx != 15:
                lines.append(f"cpu->r[{base_idx}] = {wb_e};")
        return lines

    # 9. Block Loads / Stores: PUSH, POP, LDM*, STM*
    if nm == "push":
        n = len(ops)
        lines.append(f"uint32_t _sp = cpu->r[13] - {n * 4}u;")
        for i, o in enumerate(ops):
            lines.append(f"bcr_st32(arena, _sp + {i * 4}u, {read_gpr(ins, o, rva, is_thumb)});")
        lines.append("cpu->r[13] = _sp;")
        return lines

    if nm == "pop":
        n = len(ops)
        lines.append("uint32_t _sp = cpu->r[13];")
        has_pc = False
        loaded_sp = False
        for i, o in enumerate(ops):
            r = gpr_idx(ins, o)
            if r == 15:
                lines.append(f"uint32_t _npc = bcr_ld32(arena, _sp + {i * 4}u);")
                has_pc = True
            else:
                if r == 13:
                    loaded_sp = True
                lines.append(f"cpu->r[{r}] = bcr_ld32(arena, _sp + {i * 4}u);")
        if not loaded_sp:
            lines.append(f"cpu->r[13] = _sp + {n * 4}u;")
        if has_pc:
            lines.append(write_pc_expr("_npc", is_thumb, interwork=True))
        return lines

    if nm in ("ldm", "ldmia", "ldmdb", "ldmib", "stm", "stmia", "stmdb", "stmda"):
        is_load = nm.startswith("ldm")
        rn = gpr_idx(ins, ops[0])
        reg_ops = ops[1:]
        n = len(reg_ops)
        lines.append(f"uint32_t _base = cpu->r[{rn}];")
        if nm in ("ldm", "ldmia", "stm", "stmia"):
            start_e, wb_e = "_base", f"(_base + {n * 4}u)"
        elif nm in ("ldmdb", "stmdb"):
            start_e, wb_e = f"(_base - {n * 4}u)", f"(_base - {n * 4}u)"
        elif nm == "ldmib":
            start_e, wb_e = "(_base + 4u)", f"(_base + {n * 4}u)"
        else:  # stmda
            start_e, wb_e = f"(_base - {(n - 1) * 4}u)", f"(_base - {n * 4}u)"

        lines.append(f"uint32_t _p = {start_e};")
        if is_load:
            has_pc = False
            rn_loaded = False
            for i, o in enumerate(reg_ops):
                r = gpr_idx(ins, o)
                lines.append(f"uint32_t _t{i} = bcr_ld32(arena, _p + {i * 4}u);")
                if r == rn:
                    rn_loaded = True
                if r == 15:
                    has_pc = True
            for i, o in enumerate(reg_ops):
                r = gpr_idx(ins, o)
                if r != 15:
                    lines.append(f"cpu->r[{r}] = _t{i};")
            if ins.writeback and not rn_loaded:
                lines.append(f"cpu->r[{rn}] = {wb_e};")
            if has_pc:
                pc_var = f"_t{len(reg_ops) - 1}"
                lines.append(write_pc_expr(pc_var, is_thumb, interwork=True))
        else:
            for i, o in enumerate(reg_ops):
                lines.append(f"bcr_st32(arena, _p + {i * 4}u, {read_gpr(ins, o, rva, is_thumb)});")
            if ins.writeback:
                lines.append(f"cpu->r[{rn}] = {wb_e};")
        return lines

    # 10. VFP / NEON Loads & Stores (vldr, vstr, vpush, vpop, vldmia, vstmia, vld1.*, vst1.*)
    if nm in ("vldr", "vstr"):
        rk, ri = parse_vfp_reg(ins.reg_name(ops[0].reg))
        m = ops[1].mem
        b_idx = GPR_MAP[ins.reg_name(m.base)]
        if b_idx == 15:
            pc_base = ((LOAD_BASE + rva + 4) & ~3) if is_thumb else (LOAD_BASE + rva + 8)
            addr_e = f"0x{(pc_base + m.disp) & 0xFFFFFFFF:08x}u"
        else:
            addr_e = f"(cpu->r[{b_idx}] + (uint32_t)({m.disp}))"
        if nm == "vldr":
            if rk == "s":
                return [f"cpu->vfp.s[{ri}] = bcr_ld32(arena, {addr_e});"]
            return [f"cpu->vfp.d[{ri}] = bcr_ld64(arena, {addr_e});"]
        else:
            if rk == "s":
                return [f"bcr_st32(arena, {addr_e}, cpu->vfp.s[{ri}]);"]
            return [f"bcr_st64(arena, {addr_e}, cpu->vfp.d[{ri}]);"]

    if nm in ("vpush", "vpop"):
        rk0, _ = parse_vfp_reg(ins.reg_name(ops[0].reg))
        step = 4 if rk0 == "s" else 8
        total = len(ops) * step
        if nm == "vpush":
            lines.append(f"uint32_t _sp = cpu->r[13] - {total}u;")
            for i, o in enumerate(ops):
                rk, ri = parse_vfp_reg(ins.reg_name(o.reg))
                if rk == "s":
                    lines.append(f"bcr_st32(arena, _sp + {i * 4}u, cpu->vfp.s[{ri}]);")
                else:
                    lines.append(f"bcr_st64(arena, _sp + {i * 8}u, cpu->vfp.d[{ri}]);")
            lines.append("cpu->r[13] = _sp;")
        else:
            lines.append("uint32_t _sp = cpu->r[13];")
            for i, o in enumerate(ops):
                rk, ri = parse_vfp_reg(ins.reg_name(o.reg))
                if rk == "s":
                    lines.append(f"cpu->vfp.s[{ri}] = bcr_ld32(arena, _sp + {i * 4}u);")
                else:
                    lines.append(f"cpu->vfp.d[{ri}] = bcr_ld64(arena, _sp + {i * 8}u);")
            lines.append(f"cpu->r[13] = _sp + {total}u;")
        return lines

    if nm in ("vldmia", "vstmia"):
        rn = gpr_idx(ins, ops[0])
        vops = ops[1:]
        rk0, _ = parse_vfp_reg(ins.reg_name(vops[0].reg))
        step = 4 if rk0 == "s" else 8
        lines.append(f"uint32_t _p = cpu->r[{rn}];")
        for i, o in enumerate(vops):
            rk, ri = parse_vfp_reg(ins.reg_name(o.reg))
            if nm == "vldmia":
                if rk == "s":
                    lines.append(f"cpu->vfp.s[{ri}] = bcr_ld32(arena, _p + {i * 4}u);")
                else:
                    lines.append(f"cpu->vfp.d[{ri}] = bcr_ld64(arena, _p + {i * 8}u);")
            else:
                if rk == "s":
                    lines.append(f"bcr_st32(arena, _p + {i * 4}u, cpu->vfp.s[{ri}]);")
                else:
                    lines.append(f"bcr_st64(arena, _p + {i * 8}u, cpu->vfp.d[{ri}]);")
        if ins.writeback:
            lines.append(f"cpu->r[{rn}] = _p + {len(vops) * step}u;")
        return lines

    if nm in ("vld1.8", "vld1.16", "vld1.32", "vld1.64", "vst1.8", "vst1.16", "vst1.32", "vst1.64"):
        is_load = nm.startswith("vld1")
        esize = int(nm.split(".")[1]) // 8
        mem_idx = next(i for i, o in enumerate(ops) if o.type == ARM_OP_MEM)
        d_ops = ops[:mem_idx]
        rn = GPR_MAP[ins.reg_name(ops[mem_idx].mem.base)]
        # IMPORTANT: Ignore ops[mem_idx].mem.disp (Capstone stores alignment hint :64/:128 there!)
        lines.append(f"uint32_t _p = cpu->r[{rn}];")
        brace_part = ins.op_str.split("}")[0]
        single_lane = "[" in brace_part
        if single_lane:
            assert len(d_ops) == 1
            _, di = parse_vfp_reg(ins.reg_name(d_ops[0].reg))
            lane = d_ops[0].neon_lane if d_ops[0].neon_lane >= 0 else parse_lane_from_opstr(ins.op_str, 0)
            byte_off = di * 8 + lane * esize
            if is_load:
                lines.append(f"memcpy(((uint8_t *)cpu->vfp.d) + {byte_off}, arena + _p, {esize});")
            else:
                lines.append(f"memcpy(arena + _p, ((const uint8_t *)cpu->vfp.d) + {byte_off}, {esize});")
            xfer_bytes = esize
        else:
            for i, o in enumerate(d_ops):
                _, di = parse_vfp_reg(ins.reg_name(o.reg))
                if is_load:
                    lines.append(f"cpu->vfp.d[{di}] = bcr_ld64(arena, _p + {i * 8}u);")
                else:
                    lines.append(f"bcr_st64(arena, _p + {i * 8}u, cpu->vfp.d[{di}]);")
            xfer_bytes = len(d_ops) * 8

        if mem_idx + 1 < len(ops) and ops[mem_idx + 1].type == ARM_OP_REG:
            rm = gpr_idx(ins, ops[mem_idx + 1])
            lines.append(f"cpu->r[{rn}] = _p + cpu->r[{rm}];")
        elif ins.writeback or "]!" in ins.op_str:
            lines.append(f"cpu->r[{rn}] = _p + {xfer_bytes}u;")
        return lines

    # 11. VFP / NEON Moves, Conversions, Compares, Arithmetic & Permutes
    if nm == "vmrs":
        dst_nm = ins.reg_name(ops[0].reg)
        if dst_nm == "apsr_nzcv":
            return ["bcr_vmrs_nzcv(cpu);"]
        return [f"cpu->r[{GPR_MAP[dst_nm]}] = cpu->fpscr;"]

    if nm == "vmov":
        n0 = ins.reg_name(ops[0].reg)
        n1 = ins.reg_name(ops[1].reg)
        if len(ops) == 2:
            if n0 in GPR_MAP and n1.startswith("s"):
                return [f"cpu->r[{GPR_MAP[n0]}] = cpu->vfp.s[{int(n1[1:])}];"]
            if n0.startswith("s") and n1 in GPR_MAP:
                return [f"cpu->vfp.s[{int(n0[1:])}] = cpu->r[{GPR_MAP[n1]}];"]
            if n0.startswith("d") and n1.startswith("d"):
                return [f"cpu->vfp.d[{int(n0[1:])}] = cpu->vfp.d[{int(n1[1:])}];"]
            if n0.startswith("q") and n1.startswith("q"):
                qd, qm = int(n0[1:]) * 2, int(n1[1:]) * 2
                return [f"cpu->vfp.d[{qd}] = cpu->vfp.d[{qm}]; cpu->vfp.d[{qd + 1}] = cpu->vfp.d[{qm + 1}];"]
        elif len(ops) == 3:
            n2 = ins.reg_name(ops[2].reg)
            if n0.startswith("d"):
                # vmov Dm, Rt, Rt2
                di = int(n0[1:])
                rlo, rhi = GPR_MAP[n1], GPR_MAP[n2]
                return [f"cpu->vfp.d[{di}] = ((uint64_t)cpu->r[{rhi}] << 32) | cpu->r[{rlo}];"]
            if n2.startswith("d"):
                # vmov Rt, Rt2, Dm
                di = int(n2[1:])
                rlo, rhi = GPR_MAP[n0], GPR_MAP[n1]
                return [f"uint64_t _dv = cpu->vfp.d[{di}]; cpu->r[{rlo}] = (uint32_t)_dv; cpu->r[{rhi}] = (uint32_t)(_dv >> 32);"]

    if nm == "vmov.32":
        n0 = ins.reg_name(ops[0].reg)
        n1 = ins.reg_name(ops[1].reg)
        if n0.startswith("d"):
            di = int(n0[1:])
            lane = ops[0].neon_lane if ops[0].neon_lane >= 0 else parse_lane_from_opstr(ins.op_str, 0)
            return [f"cpu->vfp.s[{di * 2 + lane}] = cpu->r[{GPR_MAP[n1]}];"]
        else:
            di = int(n1[1:])
            lane = ops[1].neon_lane if ops[1].neon_lane >= 0 else parse_lane_from_opstr(ins.op_str, 1)
            return [f"cpu->r[{GPR_MAP[n0]}] = cpu->vfp.s[{di * 2 + lane}];"]

    if nm == "vmov.i32":
        rk, ri = parse_vfp_reg(ins.reg_name(ops[0].reg))
        imm = ops[1].imm & 0xFFFFFFFF
        base_s = ri * 2 if rk == "d" else ri * 4
        lanes = 2 if rk == "d" else 4
        return [f"cpu->vfp.s[{base_s + k}] = 0x{imm:08x}u;" for k in range(lanes)]

    if nm == "vmov.f32":
        rk, ri = parse_vfp_reg(ins.reg_name(ops[0].reg))
        base_s = ri if rk == "s" else (ri * 2 if rk == "d" else ri * 4)
        lanes = 1 if rk == "s" else (2 if rk == "d" else 4)
        if ops[1].type == ARM_OP_FP:
            bits = struct.unpack("<I", struct.pack("<f", ops[1].fp))[0]
            return [f"cpu->vfp.s[{base_s + k}] = 0x{bits:08x}u;" for k in range(lanes)]
        else:
            _, si = parse_vfp_reg(ins.reg_name(ops[1].reg))
            src_s = si if rk == "s" else (si * 2 if rk == "d" else si * 4)
            return [f"cpu->vfp.s[{base_s + k}] = cpu->vfp.s[{src_s + k}];" for k in range(lanes)]

    if nm == "vmov.f64":
        _, di = parse_vfp_reg(ins.reg_name(ops[0].reg))
        if ops[1].type == ARM_OP_FP:
            bits = struct.unpack("<Q", struct.pack("<d", ops[1].fp))[0]
            return [f"cpu->vfp.d[{di}] = 0x{bits:016x}ULL;"]
        _, si = parse_vfp_reg(ins.reg_name(ops[1].reg))
        return [f"cpu->vfp.d[{di}] = cpu->vfp.d[{si}];"]

    if nm == "vdup.32":
        rk, ri = parse_vfp_reg(ins.reg_name(ops[0].reg))
        base_s = ri * 2 if rk == "d" else ri * 4
        lanes = 2 if rk == "d" else 4
        n1 = ins.reg_name(ops[1].reg)
        if n1 in GPR_MAP:
            lines.append(f"uint32_t _dv = cpu->r[{GPR_MAP[n1]}];")
        else:
            di = int(n1[1:])
            lane = ops[1].neon_lane if ops[1].neon_lane >= 0 else parse_lane_from_opstr(ins.op_str, 1)
            lines.append(f"uint32_t _dv = cpu->vfp.s[{di * 2 + lane}];")
        for k in range(lanes):
            lines.append(f"cpu->vfp.s[{base_s + k}] = _dv;")
        return lines

    if nm in ("vcmp.f32", "vcmpe.f32"):
        _, si = parse_vfp_reg(ins.reg_name(ops[0].reg))
        b_e = "0.0f" if ops[1].type in (ARM_OP_FP, ARM_OP_IMM) else f"cpu->vfp.sf[{parse_vfp_reg(ins.reg_name(ops[1].reg))[1]}]"
        return [f"bcr_vcmp_f32(cpu, cpu->vfp.sf[{si}], {b_e});"]

    if nm in ("vcmp.f64", "vcmpe.f64"):
        _, di = parse_vfp_reg(ins.reg_name(ops[0].reg))
        b_e = "0.0" if ops[1].type in (ARM_OP_FP, ARM_OP_IMM) else f"cpu->vfp.df[{parse_vfp_reg(ins.reg_name(ops[1].reg))[1]}]"
        return [f"bcr_vcmp_f64(cpu, cpu->vfp.df[{di}], {b_e});"]

    if nm == "vcvt.f32.s32":
        rk, ri = parse_vfp_reg(ins.reg_name(ops[0].reg))
        _, mi = parse_vfp_reg(ins.reg_name(ops[1].reg))
        if rk == "s":
            return [f"cpu->vfp.sf[{ri}] = (float)(int32_t)cpu->vfp.s[{mi}];"]
        lanes = 2 if rk == "d" else 4
        bs, bm = (ri * 2 if rk == "d" else ri * 4), (mi * 2 if rk == "d" else mi * 4)
        return [f"cpu->vfp.sf[{bs + k}] = (float)(int32_t)cpu->vfp.s[{bm + k}];" for k in range(lanes)]

    if nm == "vcvt.f32.u32":
        rk, ri = parse_vfp_reg(ins.reg_name(ops[0].reg))
        _, mi = parse_vfp_reg(ins.reg_name(ops[1].reg))
        if rk == "s":
            return [f"cpu->vfp.sf[{ri}] = (float)cpu->vfp.s[{mi}];"]
        lanes = 2 if rk == "d" else 4
        bs, bm = (ri * 2 if rk == "d" else ri * 4), (mi * 2 if rk == "d" else mi * 4)
        return [f"cpu->vfp.sf[{bs + k}] = (float)cpu->vfp.s[{bm + k}];" for k in range(lanes)]

    if nm == "vcvt.s32.f32":
        rk, ri = parse_vfp_reg(ins.reg_name(ops[0].reg))
        _, mi = parse_vfp_reg(ins.reg_name(ops[1].reg))
        if rk == "s":
            return [f"cpu->vfp.s[{ri}] = (uint32_t)bcr_vcvt_s32_f32(cpu->vfp.sf[{mi}]);"]
        lanes = 2 if rk == "d" else 4
        bs, bm = (ri * 2 if rk == "d" else ri * 4), (mi * 2 if rk == "d" else mi * 4)
        return [f"cpu->vfp.s[{bs + k}] = (uint32_t)bcr_vcvt_s32_f32(cpu->vfp.sf[{bm + k}]);" for k in range(lanes)]

    if nm == "vcvt.u32.f32":
        rk, ri = parse_vfp_reg(ins.reg_name(ops[0].reg))
        _, mi = parse_vfp_reg(ins.reg_name(ops[1].reg))
        if rk == "s":
            return [f"cpu->vfp.s[{ri}] = bcr_vcvt_u32_f32(cpu->vfp.sf[{mi}]);"]
        lanes = 2 if rk == "d" else 4
        bs, bm = (ri * 2 if rk == "d" else ri * 4), (mi * 2 if rk == "d" else mi * 4)
        return [f"cpu->vfp.s[{bs + k}] = bcr_vcvt_u32_f32(cpu->vfp.sf[{bm + k}]);" for k in range(lanes)]

    if nm == "vcvt.f64.s32":
        _, di = parse_vfp_reg(ins.reg_name(ops[0].reg))
        _, si = parse_vfp_reg(ins.reg_name(ops[1].reg))
        return [f"cpu->vfp.df[{di}] = (double)(int32_t)cpu->vfp.s[{si}];"]
    if nm == "vcvt.f64.u32":
        _, di = parse_vfp_reg(ins.reg_name(ops[0].reg))
        _, si = parse_vfp_reg(ins.reg_name(ops[1].reg))
        return [f"cpu->vfp.df[{di}] = (double)cpu->vfp.s[{si}];"]
    if nm == "vcvt.s32.f64":
        _, si = parse_vfp_reg(ins.reg_name(ops[0].reg))
        _, di = parse_vfp_reg(ins.reg_name(ops[1].reg))
        return [f"cpu->vfp.s[{si}] = (uint32_t)bcr_vcvt_s32_f64(cpu->vfp.df[{di}]);"]
    if nm == "vcvt.u32.f64":
        _, si = parse_vfp_reg(ins.reg_name(ops[0].reg))
        _, di = parse_vfp_reg(ins.reg_name(ops[1].reg))
        return [f"cpu->vfp.s[{si}] = bcr_vcvt_u32_f64(cpu->vfp.df[{di}]);"]
    if nm == "vcvt.f64.f32":
        _, di = parse_vfp_reg(ins.reg_name(ops[0].reg))
        _, si = parse_vfp_reg(ins.reg_name(ops[1].reg))
        return [f"cpu->vfp.df[{di}] = (double)cpu->vfp.sf[{si}];"]
    if nm == "vcvt.f32.f64":
        _, si = parse_vfp_reg(ins.reg_name(ops[0].reg))
        _, di = parse_vfp_reg(ins.reg_name(ops[1].reg))
        return [f"cpu->vfp.sf[{si}] = (float)cpu->vfp.df[{di}];"]

    # Scalar f64 arithmetic
    if nm in ("vadd.f64", "vsub.f64", "vmul.f64", "vdiv.f64"):
        _, dd = parse_vfp_reg(ins.reg_name(ops[0].reg))
        _, dn = parse_vfp_reg(ins.reg_name(ops[1].reg))
        _, dm = parse_vfp_reg(ins.reg_name(ops[2].reg))
        sym = {"vadd.f64": "+", "vsub.f64": "-", "vmul.f64": "*", "vdiv.f64": "/"}[nm]
        return [f"cpu->vfp.df[{dd}] = cpu->vfp.df[{dn}] {sym} cpu->vfp.df[{dm}];"]
    if nm == "vneg.f64":
        _, dd = parse_vfp_reg(ins.reg_name(ops[0].reg))
        _, dm = parse_vfp_reg(ins.reg_name(ops[1].reg))
        return [f"cpu->vfp.d[{dd}] = cpu->vfp.d[{dm}] ^ 0x8000000000000000ULL;"]
    if nm == "vabs.f64":
        _, dd = parse_vfp_reg(ins.reg_name(ops[0].reg))
        _, dm = parse_vfp_reg(ins.reg_name(ops[1].reg))
        return [f"cpu->vfp.d[{dd}] = cpu->vfp.d[{dm}] & 0x7FFFFFFFFFFFFFFFULL;"]
    if nm == "vsqrt.f64":
        _, dd = parse_vfp_reg(ins.reg_name(ops[0].reg))
        _, dm = parse_vfp_reg(ins.reg_name(ops[1].reg))
        return [f"cpu->vfp.df[{dd}] = sqrt(cpu->vfp.df[{dm}]);"]

    # Unary f32 (S / D / Q): vneg.f32, vabs.f32, vsqrt.f32, vrsqrte.f32
    if nm in ("vneg.f32", "vabs.f32", "vsqrt.f32", "vrsqrte.f32"):
        rk, ri = parse_vfp_reg(ins.reg_name(ops[0].reg))
        _, mi = parse_vfp_reg(ins.reg_name(ops[1].reg))
        lanes = 1 if rk == "s" else (2 if rk == "d" else 4)
        bs = ri if rk == "s" else (ri * 2 if rk == "d" else ri * 4)
        bm = mi if rk == "s" else (mi * 2 if rk == "d" else mi * 4)
        for k in range(lanes):
            if nm == "vneg.f32":
                lines.append(f"uint32_t _t{k} = cpu->vfp.s[{bm + k}] ^ 0x80000000u;")
            elif nm == "vabs.f32":
                lines.append(f"uint32_t _t{k} = cpu->vfp.s[{bm + k}] & 0x7FFFFFFFu;")
            elif nm == "vsqrt.f32":
                lines.append(f"float _t{k} = sqrtf(cpu->vfp.sf[{bm + k}]);")
            else:
                lines.append(f"uint32_t _t{k} = bcr_vrsqrte_u32(cpu->vfp.s[{bm + k}]);")
        arr = "sf" if nm == "vsqrt.f32" else "s"
        for k in range(lanes):
            lines.append(f"cpu->vfp.{arr}[{bs + k}] = _t{k};")
        return lines

    # Binary f32 (S / D / Q, incl scalar lane D[idx]): vadd.f32, vsub.f32, vmul.f32, vnmul.f32, vdiv.f32, vrsqrts.f32
    if nm in ("vadd.f32", "vsub.f32", "vmul.f32", "vnmul.f32", "vdiv.f32", "vrsqrts.f32"):
        rk, ri = parse_vfp_reg(ins.reg_name(ops[0].reg))
        _, ni = parse_vfp_reg(ins.reg_name(ops[1].reg))
        mk, mi = parse_vfp_reg(ins.reg_name(ops[2].reg))
        lanes = 1 if rk == "s" else (2 if rk == "d" else 4)
        bs = ri if rk == "s" else (ri * 2 if rk == "d" else ri * 4)
        bn = ni if rk == "s" else (ni * 2 if rk == "d" else ni * 4)
        has_scalar_lane = ("[" in ins.op_str.split(",")[-1])
        if has_scalar_lane:
            lane = ops[2].neon_lane if ops[2].neon_lane >= 0 else parse_lane_from_opstr(ins.op_str, 2)
            bm_list = [mi * 2 + lane] * lanes
        else:
            bm = mi if mk == "s" else (mi * 2 if mk == "d" else mi * 4)
            bm_list = [bm + k for k in range(lanes)]

        for k in range(lanes):
            a_e = f"cpu->vfp.sf[{bn + k}]"
            b_e = f"cpu->vfp.sf[{bm_list[k]}]"
            if nm == "vadd.f32":
                lines.append(f"float _t{k} = {a_e} + {b_e};")
            elif nm == "vsub.f32":
                lines.append(f"float _t{k} = {a_e} - {b_e};")
            elif nm == "vmul.f32":
                lines.append(f"float _t{k} = {a_e} * {b_e};")
            elif nm == "vnmul.f32":
                lines.append(f"float _t{k} = -({a_e} * {b_e});")
            elif nm == "vdiv.f32":
                lines.append(f"float _t{k} = {a_e} / {b_e};")
            else:  # vrsqrts.f32
                lines.append(f"float _t{k} = bcr_vrsqrts_f32({a_e}, {b_e});")
        for k in range(lanes):
            lines.append(f"cpu->vfp.sf[{bs + k}] = _t{k};")
        return lines

    # NEON integer / bitwise / compare / permute
    if nm == "vadd.i32":
        rk, ri = parse_vfp_reg(ins.reg_name(ops[0].reg))
        _, ni = parse_vfp_reg(ins.reg_name(ops[1].reg))
        _, mi = parse_vfp_reg(ins.reg_name(ops[2].reg))
        lanes = 2 if rk == "d" else 4
        bs, bn, bm = (ri * 2 if rk == "d" else ri * 4), (ni * 2 if rk == "d" else ni * 4), (mi * 2 if rk == "d" else mi * 4)
        for k in range(lanes):
            lines.append(f"uint32_t _t{k} = cpu->vfp.s[{bn + k}] + cpu->vfp.s[{bm + k}];")
        for k in range(lanes):
            lines.append(f"cpu->vfp.s[{bs + k}] = _t{k};")
        return lines

    if nm in ("vand", "vorr", "vbic"):
        rk, ri = parse_vfp_reg(ins.reg_name(ops[0].reg))
        _, ni = parse_vfp_reg(ins.reg_name(ops[1].reg))
        _, mi = parse_vfp_reg(ins.reg_name(ops[2].reg))
        d_cnt = 1 if rk == "d" else 2
        bd, bn, bm = (ri if rk == "d" else ri * 2), (ni if rk == "d" else ni * 2), (mi if rk == "d" else mi * 2)
        for k in range(d_cnt):
            if nm == "vand":
                lines.append(f"uint64_t _t{k} = cpu->vfp.d[{bn + k}] & cpu->vfp.d[{bm + k}];")
            elif nm == "vorr":
                lines.append(f"uint64_t _t{k} = cpu->vfp.d[{bn + k}] | cpu->vfp.d[{bm + k}];")
            else:
                lines.append(f"uint64_t _t{k} = cpu->vfp.d[{bn + k}] & ~cpu->vfp.d[{bm + k}];")
        for k in range(d_cnt):
            lines.append(f"cpu->vfp.d[{bd + k}] = _t{k};")
        return lines

    if nm == "vcgt.f32":
        rk, ri = parse_vfp_reg(ins.reg_name(ops[0].reg))
        _, ni = parse_vfp_reg(ins.reg_name(ops[1].reg))
        lanes = 2 if rk == "d" else 4
        bs, bn = (ri * 2 if rk == "d" else ri * 4), (ni * 2 if rk == "d" else ni * 4)
        if ops[2].type in (ARM_OP_IMM, ARM_OP_FP):
            for k in range(lanes):
                lines.append(f"uint32_t _t{k} = (cpu->vfp.sf[{bn + k}] > 0.0f) ? 0xFFFFFFFFu : 0u;")
        else:
            _, mi = parse_vfp_reg(ins.reg_name(ops[2].reg))
            bm = mi * 2 if rk == "d" else mi * 4
            for k in range(lanes):
                lines.append(f"uint32_t _t{k} = (cpu->vfp.sf[{bn + k}] > cpu->vfp.sf[{bm + k}]) ? 0xFFFFFFFFu : 0u;")
        for k in range(lanes):
            lines.append(f"cpu->vfp.s[{bs + k}] = _t{k};")
        return lines

    if nm == "vshl.u32":
        # VSHL.U32 Qd, Qm, Qn (or #imm): ops[1] is value Qm, ops[2] is signed shift Qn (or imm)!
        rk, ri = parse_vfp_reg(ins.reg_name(ops[0].reg))
        _, mi = parse_vfp_reg(ins.reg_name(ops[1].reg))
        lanes = 2 if rk == "d" else 4
        bs, bm = (ri * 2 if rk == "d" else ri * 4), (mi * 2 if rk == "d" else mi * 4)
        if ops[2].type == ARM_OP_IMM:
            sh = ops[2].imm
            for k in range(lanes):
                lines.append(f"uint32_t _t{k} = cpu->vfp.s[{bm + k}] << {sh};")
        else:
            _, ni = parse_vfp_reg(ins.reg_name(ops[2].reg))
            bn = ni * 2 if rk == "d" else ni * 4
            for k in range(lanes):
                lines.append(f"int8_t _sh{k} = (int8_t)(cpu->vfp.s[{bn + k}] & 0xFFu);")
                lines.append(f"uint32_t _v{k} = cpu->vfp.s[{bm + k}];")
                lines.append(f"uint32_t _t{k} = (_sh{k} >= 0) ? ((_sh{k} >= 32) ? 0u : (_v{k} << _sh{k})) : ((-_sh{k} >= 32) ? 0u : (_v{k} >> (-_sh{k})));")
        for k in range(lanes):
            lines.append(f"cpu->vfp.s[{bs + k}] = _t{k};")
        return lines

    if nm == "vext.32":
        rk, ri = parse_vfp_reg(ins.reg_name(ops[0].reg))
        _, ni = parse_vfp_reg(ins.reg_name(ops[1].reg))
        _, mi = parse_vfp_reg(ins.reg_name(ops[2].reg))
        imm = ops[3].imm
        lanes = 2 if rk == "d" else 4
        bs, bn, bm = (ri * 2 if rk == "d" else ri * 4), (ni * 2 if rk == "d" else ni * 4), (mi * 2 if rk == "d" else mi * 4)
        elems = [f"cpu->vfp.s[{bn + k}]" for k in range(lanes)] + [f"cpu->vfp.s[{bm + k}]" for k in range(lanes)]
        lines.append(f"uint32_t _cat[{lanes * 2}] = {{ {', '.join(elems)} }};")
        for k in range(lanes):
            lines.append(f"cpu->vfp.s[{bs + k}] = _cat[{imm + k}];")
        return lines

    if nm == "vext.64":
        _, ri = parse_vfp_reg(ins.reg_name(ops[0].reg))
        _, ni = parse_vfp_reg(ins.reg_name(ops[1].reg))
        _, mi = parse_vfp_reg(ins.reg_name(ops[2].reg))
        imm = ops[3].imm
        bd, bn, bm = ri * 2, ni * 2, mi * 2
        lines.append(f"uint64_t _cat[4] = {{ cpu->vfp.d[{bn}], cpu->vfp.d[{bn + 1}], cpu->vfp.d[{bm}], cpu->vfp.d[{bm + 1}] }};")
        lines.append(f"cpu->vfp.d[{bd}] = _cat[{imm}]; cpu->vfp.d[{bd + 1}] = _cat[{imm + 1}];")
        return lines

    if nm == "vzip.32":
        rk, ri = parse_vfp_reg(ins.reg_name(ops[0].reg))
        _, mi = parse_vfp_reg(ins.reg_name(ops[1].reg))
        if rk == "q":
            a, b = ri * 4, mi * 4
            lines.append(f"uint32_t _a0 = cpu->vfp.s[{a}], _a1 = cpu->vfp.s[{a + 1}], _a2 = cpu->vfp.s[{a + 2}], _a3 = cpu->vfp.s[{a + 3}];")
            lines.append(f"uint32_t _b0 = cpu->vfp.s[{b}], _b1 = cpu->vfp.s[{b + 1}], _b2 = cpu->vfp.s[{b + 2}], _b3 = cpu->vfp.s[{b + 3}];")
            lines.append(f"cpu->vfp.s[{a}] = _a0; cpu->vfp.s[{a + 1}] = _b0; cpu->vfp.s[{a + 2}] = _a1; cpu->vfp.s[{a + 3}] = _b1;")
            lines.append(f"cpu->vfp.s[{b}] = _a2; cpu->vfp.s[{b + 1}] = _b2; cpu->vfp.s[{b + 2}] = _a3; cpu->vfp.s[{b + 3}] = _b3;")
        else:
            a, b = ri * 2, mi * 2
            lines.append(f"uint32_t _a0 = cpu->vfp.s[{a}], _a1 = cpu->vfp.s[{a + 1}], _b0 = cpu->vfp.s[{b}], _b1 = cpu->vfp.s[{b + 1}];")
            lines.append(f"cpu->vfp.s[{a}] = _a0; cpu->vfp.s[{a + 1}] = _b0; cpu->vfp.s[{b}] = _a1; cpu->vfp.s[{b + 1}] = _b1;")
        return lines

    # Any unexpected instruction (e.g. literal pool accidentally fallen into) emits diagnostic trap
    desc = f"{ins.mnemonic} {ins.op_str}".replace('"', "'")
    return [f'return bcr_trap(cpu, 0x{rva:06x}u, "UNHANDLED: {desc}");']


# ============================================================================
# Native 64-bit Exports Shim Generator (from pinvoke_sigs.json)
# ============================================================================

BYREF_SIZES = {
    "int&": 4, "uint&": 4, "float&": 4,
    "Vector&": 16, "Quaternion&": 16, "Color&": 16,
    "GamePlayLog&": 28, "CpuAIInfo&": 20,
    "AnimationCameraInfo_internal&": 12,
    "PlayerInfo_internal&": 256,
}

ARRAY_ELEM_SIZES = {
    "byte[]": 1, "int[]": 4,
    "CommandData[]": 16, "ActionData[]": 36,
    "CpuAICharacterData[]": 20, "CpuAIManagementData[]": 164,
}


def generate_exports_shim(sigs_path, out_path):
    with open(sigs_path, "r") as f:
        sigs = json.load(f)

    # Deduplicate by entry name
    seen = set()
    unique_sigs = []
    for s in sigs:
        if s["entry"] not in seen:
            seen.add(s["entry"])
            unique_sigs.append(s)

    out = [
        "/* Auto-generated 64-bit native export shim for libBattleCore.so */",
        '#include "bcrecomp_rt.h"',
        "#include <stdint.h>",
        "#include <string.h>",
        "",
        "#if defined(__GNUC__) || defined(__clang__)",
        '#define BCR_EXPORT __attribute__((visibility("default")))',
        "#else",
        "#define BCR_EXPORT",
        "#endif",
        "",
        "/* Per-thread 64 KiB bounce buffer in guest memory for host stack/heap structs */",
        "static __thread uint32_t tls_bounce = 0;",
        "/* port64: buffers that do not fit the bounce area get a guest allocation, freed at the next call */",
        "#define BCR_BOUNCE_SIZE 65536u",
        "static __thread uint32_t tls_big[8];",
        "static __thread int tls_nbig;",
        "static uint32_t get_bounce_base(void) {",
        "    if (!tls_bounce) tls_bounce = bcr_guest_malloc(BCR_BOUNCE_SIZE);",
        "    while (tls_nbig > 0) bcr_guest_free(tls_big[--tls_nbig]);",
        "    return tls_bounce;",
        "}",
        "static uint32_t bounce_take(uint32_t *bcur, uint32_t nb) {",
        "    uint32_t need = (nb + 15u) & ~15u;",
        "    if (*bcur + need <= tls_bounce + BCR_BOUNCE_SIZE) { uint32_t g = *bcur; *bcur += need; return g; }",
        "    uint32_t g = bcr_guest_malloc(need ? need : 16u);",
        "    if (g && tls_nbig < 8) tls_big[tls_nbig++] = g;",
        "    return g;",
        "}",
        "static int is_in_arena(const void *p, uint32_t *g_out) {",
        "    if (!p) { *g_out = 0; return 1; }",
        "    uintptr_t u = (uintptr_t)p, base = (uintptr_t)bcr_arena;",
        "    if (u >= base && u - base < 0x100000000ULL) { *g_out = (uint32_t)(u - base); return 1; }",
        "    return 0;",
        "}",
        "",
        '#include "port64_callbacks.inc"',
        '#include "port64_events.inc"',
        "",
        "/* JNI_OnLoad export for Android System.loadLibrary */",
        "BCR_EXPORT int32_t JNI_OnLoad(void *vm, void *reserved) {",
        "    (void)reserved;",
        "    bcr_init(NULL);",
        "    bcr_run_constructors();",
        "    { extern void bcr_port64_jni_onload(void *); bcr_port64_jni_onload(vm); }",
        "    return 0x00010006; /* JNI_VERSION_1_6 */",
        "}",
        "",
    ]

    cb_slot_counter = 0

    for sig in unique_sigs:
        entry = sig["entry"]
        ret = sig["ret"]
        params = sig["params"]

        # Map C return type
        if ret == "void":
            c_ret = "void"
        elif ret == "float":
            c_ret = "float"
        elif ret == "ulong":
            c_ret = "uint64_t"
        elif ret == "uint":
            c_ret = "uint32_t"
        elif ret == "IntPtr":
            c_ret = "void *"
        else:
            c_ret = "int32_t"

        # Special-case HitObjectInfo by-value struct (15 x 32-bit words = 60 bytes)
        if params == ["int", "HitObjectInfo"]:
            out.append("typedef struct { uint32_t w[15]; } BCRHitObjectInfo;")
            out.append(f"BCR_EXPORT void {entry}(int32_t a0, BCRHitObjectInfo a1) {{")
            out.append("    uint32_t args[16]; args[0] = (uint32_t)a0;")
            out.append("    memcpy(&args[1], &a1, 60);")
            out.append(f'    bcr_call_export_u32("{entry}", args, 16);')
            out.append("}\n")
            continue

        c_params = []
        for i, p in enumerate(params):
            if p == "float":
                c_params.append(f"float a{i}")
            elif p == "uint":
                c_params.append(f"uint32_t a{i}")
            elif p in ("int", "bool", "GameMode", "Type"):
                c_params.append(f"int32_t a{i}")
            elif p == "IntPtr&":
                c_params.append(f"void **a{i}")
            elif p.endswith("&") or p.endswith("[]") or p == "IntPtr" or p.endswith("Delegate"):
                c_params.append(f"void *a{i}")
            else:
                c_params.append(f"int32_t a{i}")

        param_decl = ", ".join(c_params) if c_params else "void"
        out.append(f"BCR_EXPORT {c_ret} {entry}({param_decl}) {{")
        out.append("    if (!bcr_arena) bcr_init(NULL);")

        # Delegate registration functions
        if len(params) == 1 and params[0].endswith("Delegate"):
            slot = cb_slot_counter
            cb_slot_counter += 1
            ADAPT = {"OutputTTY": "cb_str", "DisplayDebugStringOneTime": "cb_dbg1", "DisplayDebugString": "cb_dbg2",
                     "LoadResource": "cb_load_res", "FreeMemory": "cb_free_mem", "ReleaseResource": "cb_void_1i",
                     "GetPlayerInput": "cb_u32_1i", "GetDebugInput": "cb_u32_1i",
                     "DrawDebugLine": "cb_p2i", "DrawDebugSphere": "cb_p2i", "DrawDebugCylinder": "cb_p2i",
                     "DrawDebugBox": "cb_pi", "DrawDebugCapsule": "cb_pfi", "RequestEvent": "cb_req_event",
                     "ExecBeforeFrameProc": "cb_void_0", "ExecAfterFrameProc": "cb_void_0",
                     # GameInfoInterface delegates (signatures from BattleCoreCL.dll)
                     "OnErrorDialogShown": "cb_void_1i", "OnInvitationReceived": "cb_pi",
                     "OnRematchDialogShownDelegate": "cb_void_0", "OnMenuFightClickedDelegate": "cb_void_0",
                     # TODO(bluetooth): takes BluetoothPrefighterInfo by value; Bluetooth play only
                     "OnPrefighterInfoReceivedDelegate": "cb_void_0"}
            key = entry.replace("Set_BattleCoreExtInterface_", "").replace("BattleCoreGameInfoInterface_SetDelegate_", "")
            if key not in ADAPT:
                raise SystemExit("no callback adapter for " + entry)
            adap = ADAPT[key]
            out.append(f"    uint32_t gcb = bcr_register_callback({slot}, a0, {adap});")
            out.append(f'    bcr_call_export_u32("{entry}", &gcb, 1);')
            out.append("}\n")
            continue

        if entry == "BattleCoreEngineSendEvent":
            # port64: payload layout translation, see rt/port64_events.inc
            out.append(PORT64_SENDEVENT)
            continue

        n = len(params)
        if n > 0:
            out.append(f"    uint32_t gargs[{n}];")
        need_bounce = any(p.endswith("&") or p.endswith("[]") or p == "IntPtr" for p in params)
        if need_bounce:
            out.append("    uint32_t bcur = get_bounce_base();")

        post_copy = []
        for i, p in enumerate(params):
            if p == "float":
                out.append(f"    memcpy(&gargs[{i}], &a{i}, 4);")
            elif p == "bool":
                out.append(f"    gargs[{i}] = a{i} ? 1u : 0u;")
            elif p in ("int", "uint", "GameMode", "Type"):
                out.append(f"    gargs[{i}] = (uint32_t)a{i};")
            elif p == "IntPtr&":
                out.append(f"    uint32_t slot_{i} = bcur; bcur += 16u; bcr_st32(bcr_arena, slot_{i}, 0);")
                out.append(f"    gargs[{i}] = a{i} ? slot_{i} : 0u;")
                post_copy.append(
                    f"    if (a{i}) {{ uint32_t gv = bcr_ld32(bcr_arena, slot_{i}); *a{i} = gv ? (void *)(bcr_arena + gv) : NULL; }}"
                )
            elif p in BYREF_SIZES:
                sz = BYREF_SIZES[p]
                out.append(f"    uint32_t gp_{i} = 0; int in_ar_{i} = is_in_arena(a{i}, &gp_{i});")
                out.append(f"    if (!in_ar_{i}) {{ gp_{i} = bcur; bcur += {(sz + 15) & ~15}u; memcpy(bcr_arena + gp_{i}, a{i}, {sz}); }}")
                out.append(f"    gargs[{i}] = gp_{i};")
                if p == "AnimationCameraInfo_internal&":
                    # 64-bit C#: { void *animation_name (8B); float frame (4B); float frame_max (4B); }
                    post_copy.append(
                        f"    if (!in_ar_{i} && a{i}) {{ uint32_t gs = bcr_ld32(bcr_arena, gp_{i}); "
                        f"void *hs = gs ? (void *)(bcr_arena + gs) : NULL; memcpy(a{i}, &hs, 8); "
                        f"memcpy((uint8_t *)a{i} + 8, bcr_arena + gp_{i} + 4, 8); }}"
                    )
                else:
                    post_copy.append(f"    if (!in_ar_{i} && a{i}) memcpy(a{i}, bcr_arena + gp_{i}, {sz});")
            elif p in ARRAY_ELEM_SIZES or p == "IntPtr":
                elem_sz = ARRAY_ELEM_SIZES.get(p, 1)
                # Determine byte length from adjacent count/size param if present
                if i + 1 < n and params[i + 1] in ("int", "uint"):
                    len_expr = f"((uint32_t)a{i + 1} * {elem_sz}u)"
                elif entry == "BattleCoreGameInfoInterface_SendPrefighterInfo" and i == 6:
                    len_expr = "((uint32_t)a5 * 4u)"
                elif "SetVersion" in entry:
                    len_expr = "(a0 ? (uint32_t)strlen((const char *)a0) + 1u : 0u)"
                else:
                    len_expr = "256u"
                if entry in OUT_ARRAY_EXPORTS:
                    # port64: the engine fills this array (GetMatrixHierarchy -> bone parent indices); copy it back
                    out.append(f"    uint32_t gp_{i} = 0, nb_{i} = 0; int in_ar_{i} = is_in_arena(a{i}, &gp_{i});")
                    out.append(f"    if (!in_ar_{i}) {{ nb_{i} = {len_expr}; gp_{i} = bounce_take(&bcur, nb_{i}); if (nb_{i}) memcpy(bcr_arena + gp_{i}, a{i}, nb_{i}); }}")
                    post_copy.append(f"    if (!in_ar_{i} && a{i} && nb_{i}) memcpy(a{i}, bcr_arena + gp_{i}, nb_{i});")
                else:
                    out.append(f"    uint32_t gp_{i} = 0;")
                    out.append(f"    if (!is_in_arena(a{i}, &gp_{i})) {{ uint32_t nb = {len_expr}; gp_{i} = bounce_take(&bcur, nb); if (nb) memcpy(bcr_arena + gp_{i}, a{i}, nb); }}")
                out.append(f"    gargs[{i}] = gp_{i};")
            else:
                out.append(f"    gargs[{i}] = (uint32_t)a{i};")

        args_ptr = "gargs" if n > 0 else "NULL"
        if ret == "ulong":
            out.append(f'    uint64_t r64 = bcr_call_export_u64("{entry}", {args_ptr}, {n});')
            out.extend(post_copy)
            out.append("    return r64;")
        elif ret == "void":
            out.append(f'    bcr_call_export_u32("{entry}", {args_ptr}, {n});')
            out.extend(post_copy)
        elif ret == "float":
            out.append(f'    uint32_t r32 = bcr_call_export_u32("{entry}", {args_ptr}, {n});')
            out.extend(post_copy)
            out.append("    float rf; memcpy(&rf, &r32, 4); return rf;")
        elif ret == "IntPtr" and entry == "BattleCoreGameInfoInterface_GLES_RegisterEventFunc":
            # port64: a guest function pointer for GL.IssuePluginEvent -> host trampoline
            out.append(f'    uint32_t r32 = bcr_call_export_u32("{entry}", {args_ptr}, {n});')
            out.append("    g_gles_evt = r32;")
            out.append("    return r32 ? (void *)bcr_gles_event_tramp : NULL;")
        elif ret == "IntPtr":
            out.append(f'    uint32_t r32 = bcr_call_export_u32("{entry}", {args_ptr}, {n});')
            out.extend(post_copy)
            out.append("    return r32 ? (void *)(bcr_arena + r32) : NULL;")
        elif ret == "uint":
            out.append(f'    uint32_t r32 = bcr_call_export_u32("{entry}", {args_ptr}, {n});')
            out.extend(post_copy)
            out.append("    return r32;")
        else:
            out.append(f'    uint32_t r32 = bcr_call_export_u32("{entry}", {args_ptr}, {n});')
            out.extend(post_copy)
            out.append("    return (int32_t)r32;")
        out.append("}\n")

    with open(out_path, "w", newline="\n") as f:
        f.write("\n".join(out))


# ============================================================================
# Main Pipeline
# ============================================================================

# exports whose array argument is an OUTPUT buffer filled by the engine (copied back after the call)
OUT_ARRAY_EXPORTS = {"BattleCorePlayerInterface_GetMatrixHierarchy"}

PORT64_SENDEVENT = r"""    uint32_t gargs[3];
    uint32_t bcur = get_bounce_base();
    gargs[0] = (uint32_t)a0;
    uint32_t gp_1 = 0, gsz = a2;
    /* port64: payloads with pointer fields are rebuilt in the guest's 32-bit layout (port64_events.inc) */
    if (a1 && (gp_1 = ev_translate(a0, (const uint8_t *)a1, a2, &bcur, &gsz)) != 0) {
        /* translated */
    } else if (!is_in_arena(a1, &gp_1)) {
        gp_1 = bounce_take(&bcur, a2); if (a2) memcpy(bcr_arena + gp_1, a1, a2); gsz = a2;
    }
    gargs[1] = gp_1;
    gargs[2] = gsz;
    bcr_call_export_u32("BattleCoreEngineSendEvent", gargs, 3);
    if (a1) ev_post(a0, (const uint8_t *)a1, gp_1);
}"""


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out-dir", default=os.path.join(SCRIPT_DIR, "gen"))
    args = ap.parse_args()
    os.makedirs(args.out_dir, exist_ok=True)

    print("[1/5] Loading ELF32 and Ghidra code map...")
    elf = Elf32Image(SO_PATH)
    with open(os.path.join(SCRIPT_DIR, "code_map.json"), "r") as f:
        cmap = json.load(f)

    print("[2/5] Building complete instruction map (Ghidra + recursive descent)...")
    ins_map = build_insn_map(elf, cmap)
    sorted_rvas = sorted(ins_map.keys())
    print(f"      Total lifted instructions: {len(sorted_rvas):,}")

    # Partition into chunks of CHUNK_SIZE instructions
    chunks = []
    for i in range(0, len(sorted_rvas), CHUNK_SIZE):
        chunks.append(sorted_rvas[i:i + CHUNK_SIZE])
    print(f"[3/5] Emitting {len(chunks)} chunks across {NUM_SHARDS} C shards...")

    unhandled_sites = []
    shards = [[] for _ in range(NUM_SHARDS)]
    for cid, crvas in enumerate(chunks):
        shard_idx = cid % NUM_SHARDS
        cset = set(crvas)
        fn_lines = [
            f"uint32_t bcr_chunk_{cid:04d}(BCRCpu * __restrict cpu, uint8_t * __restrict arena, uint32_t pc) {{",
            "    (void)arena;",
            "    switch (pc & ~1u) {",
        ]
        for rva in crvas:
            fn_lines.append(f"        case 0x{LOAD_BASE + rva:08x}u: goto L_{rva:06x};")
        fn_lines.append("        default: return pc;")
        fn_lines.append("    }")

        for idx, rva in enumerate(crvas):
            ins, is_thumb = ins_map[rva]
            stmts = emit_insn_body(ins, rva, is_thumb, cset)
            if any("UNHANDLED:" in s for s in stmts):
                unhandled_sites.append((rva, ins.mnemonic, ins.op_str))
            cc_cond = CC_EXPR.get(ins.cc)
            body = " ".join(stmts)
            if cc_cond:
                fn_lines.append(f"L_{rva:06x}: if ({cc_cond}) {{ {body} }}")
            else:
                fn_lines.append(f"L_{rva:06x}: {{ {body} }}")

            # Check fallthrough to next sequential RVA if it isn't the next item in this chunk!
            next_seq = rva + ins.size
            is_uncond_term = (ins.cc in (ARM_CC_INVALID, ARM_CC_AL)) and (
                body.startswith("return ") or body.startswith("goto ")
                or "; return " in body
            )
            if not is_uncond_term:
                if idx + 1 < len(crvas) and crvas[idx + 1] == next_seq:
                    pass  # natural C fallthrough into next label!
                else:
                    nm_next = mode_for_rva(next_seq)
                    if nm_next is None:
                        nm_next = is_thumb
                    npc = (LOAD_BASE + next_seq) | (1 if nm_next else 0)
                    fn_lines.append(f"    return 0x{npc:08x}u;")

        fn_lines.append("}\n")
        shards[shard_idx].append("\n".join(fn_lines))

    for sidx in range(NUM_SHARDS):
        spath = os.path.join(args.out_dir, f"lifted_{sidx:02d}.c")
        with open(spath, "w", newline="\n") as f:
            f.write('#include "bcrecomp_rt.h"\n\n')
            f.write("\n".join(shards[sidx]))

    print(f"      Unhandled sites: {len(unhandled_sites)}")
    for rva, m, o in unhandled_sites[:10]:
        print(f"        0x{rva:06x}: {m} {o}")

    # 4. Emit dispatch_table.c
    print("[4/5] Writing dispatch_table.c and elf_image.c...")
    disp_path = os.path.join(args.out_dir, "dispatch_table.c")
    with open(disp_path, "w", newline="\n") as f:
        f.write('#include "bcrecomp_rt.h"\n\n')
        for cid in range(len(chunks)):
            f.write(f"uint32_t bcr_chunk_{cid:04d}(BCRCpu * __restrict, uint8_t * __restrict, uint32_t);\n")
        f.write(f"\nconst BCRChunkFn bcr_dispatch[{CODE_LIMIT >> 1}] = {{\n")
        for cid, crvas in enumerate(chunks):
            for rva in crvas:
                f.write(f"    [0x{rva >> 1:05x}] = bcr_chunk_{cid:04d},\n")
        f.write("};\n")

    elf_c_path = os.path.join(args.out_dir, "elf_image.c")
    raw = elf.raw
    with open(elf_c_path, "w", newline="\n") as f:
        f.write("#include <stdint.h>\n#include <stddef.h>\n\n")
        f.write(f"const size_t bcr_embedded_elf_size = {len(raw)}u;\n")
        f.write("const uint8_t bcr_embedded_elf[] = {\n")
        for off in range(0, len(raw), 32):
            chunk_b = raw[off:off + 32]
            f.write("    " + ",".join(str(b) for b in chunk_b) + ",\n")
        f.write("};\n")

    # 5. Emit exports_shim.c
    print("[5/5] Writing exports_shim.c...")
    generate_exports_shim(
        os.path.join(SCRIPT_DIR, "pinvoke_sigs.json"),
        os.path.join(args.out_dir, "exports_shim.c"),
    )
    print(f"Done! Generated files in {args.out_dir}")


if __name__ == "__main__":
    main()
