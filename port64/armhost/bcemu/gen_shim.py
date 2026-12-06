#!/usr/bin/env python3
"""
gen_shim.py - generate shim_exports.inc (the per-function forwarders of the 64-bit
libBattleCore.so shim) from a JSON spec.

Usage: python gen_shim.py spec.json > shim_exports.inc

Spec:
{
  "functions": [
    {"name": "BC_Scale", "ret": "f32", "params": ["f32", "f32"]},
    {"name": "BC_Snapshot", "ret": "i32",
     "params": [{"type": "out", "size": "p1 * 20"}, "i32"]},
    {"name": "Java_com_x_Y_sumBytes", "jni": true, "ret": "jint", "params": ["jobject"]},
    {"name": "Java_com_x_Y_tick", "jni": true, "ret": "jint", "params": ["jint"],
     "registered": {"class": "com.x.Y", "method": "tick", "sig": "(I)I"}}
  ]
}

Plain (C# DllImport) types: void bool i8 u8 i16 u16 i32 u32 i64 u64 f32 f64,
  {"type": "in"|"out"|"inout", "size": "<C expression of p0..pN, in bytes>"}  (pointer to a buffer, copied),
  "cstr" (const char*, copied in).
JNI natives ("jni": true): JNIEnv* and jclass/jobject are implicit; params use JNI
  types jboolean jbyte jchar jshort jint jlong jfloat jdouble jobject (any reference).
  "registered" = the guest registers it with RegisterNatives instead of exporting it.
  "guest": override the guest symbol name.
"""
import json
import sys

C = {"void": "void", "bool": "bool", "i8": "int8_t", "u8": "uint8_t", "i16": "int16_t", "u16": "uint16_t",
     "i32": "int32_t", "u32": "uint32_t", "i64": "int64_t", "u64": "uint64_t", "f32": "float", "f64": "double",
     "cstr": "const char *",
     "jboolean": "jboolean", "jbyte": "jbyte", "jchar": "jchar", "jshort": "jshort", "jint": "jint",
     "jlong": "jlong", "jfloat": "jfloat", "jdouble": "jdouble", "jobject": "jobject"}
WIDE = {"i64", "u64", "f64", "jlong", "jdouble"}
FLOAT = {"f32", "jfloat"}
DOUBLE = {"f64", "jdouble"}


def ctype(p):
    if isinstance(p, dict):
        return "const void *" if p["type"] == "in" else "void *"
    return C[p]


def ret_expr(t):
    if t == "void":
        return None
    if t in FLOAT:
        return "w2f((uint32_t)r)"
    if t in DOUBLE:
        return "q2d(r)"
    if t == "jobject":
        return "bcb_unwrap((uint32_t)r)"
    if t in WIDE:
        return "(%s)r" % C[t]
    return "(%s)(uint32_t)r" % C[t]


def gen(fn):
    name, ret, params, jni = fn["name"], fn.get("ret", "void"), fn.get("params", []), fn.get("jni", False)
    guest = fn.get("guest", name)
    out = []
    plist = (["JNIEnv *env", "jobject self"] if jni else []) + ["%s p%d" % (ctype(p), i) for i, p in enumerate(params)]
    ret_c = C[ret] if ret != "void" else "void"
    out.append("__attribute__((visibility(\"default\"))) %s %s(%s) {" % (ret_c, name, ", ".join(plist) or "void"))
    fail = "" if ret == "void" else " 0"
    out.append("    arm32emu *e = shim_enter(%s);" % ("env" if jni else "NULL"))
    out.append("    if (!e) return%s;" % fail)
    if "registered" in fn:
        r = fn["registered"]
        out.append("    const bcb_native *nat = bcb_find_native(%s, %s, %s);" % (
            json.dumps(r.get("class")) if r.get("class") else "NULL", json.dumps(r["method"]), json.dumps(r.get("sig")) if r.get("sig") else "NULL"))
        out.append("    gaddr fn = nat ? nat->fn : 0;")
        out.append("    if (!fn) LOGE(\"%s: guest did not register %s\");" % (name, r["method"]))
    else:
        out.append("    static gaddr fn;")
        out.append("    if (!fn) fn = shim_sym(%s);" % json.dumps(guest))
    out.append("    if (!fn) { shim_leave(%s); return%s; }" % (json.dumps(name), fail))
    out.append("    uint32_t a[%d];" % (2 * len(params) + 4))
    out.append("    int n = 0;")
    bufs = []
    if jni:
        out.append("    a[n++] = arm32emu_guest_env(e);")
        out.append("    a[n++] = bcb_wrap_local(self);")
    for i, p in enumerate(params):
        v = "p%d" % i
        if isinstance(p, dict):
            out.append("    uint32_t sz%d = (uint32_t)(%s);" % (i, p["size"].replace("p", "p") ))
            out.append("    gaddr g%d = %s ? arm32emu_malloc(e, sz%d ? sz%d : 1) : 0;" % (i, v, i, i))
            if p["type"] in ("in", "inout"):
                out.append("    if (g%d) arm32emu_write(e, g%d, %s, sz%d);" % (i, i, v, i))
            out.append("    a[n++] = g%d;" % i)
            bufs.append((i, p["type"]))
        elif p == "cstr":
            out.append("    uint32_t sz%d = %s ? (uint32_t)strlen(%s) + 1 : 0;" % (i, v, v))
            out.append("    gaddr g%d = %s ? arm32emu_malloc(e, sz%d) : 0;" % (i, v, i))
            out.append("    if (g%d) arm32emu_write(e, g%d, %s, sz%d);" % (i, i, v, i))
            out.append("    a[n++] = g%d;" % i)
            bufs.append((i, "in"))
        elif p in WIDE:
            conv = "d2q(%s)" % v if p in DOUBLE else "(uint64_t)%s" % v
            out.append("    if (n & 1) a[n++] = 0; /* AAPCS: 64-bit values start at an even word */")
            out.append("    { uint64_t q = %s; a[n++] = (uint32_t)q; a[n++] = (uint32_t)(q >> 32); }" % conv)
        elif p in FLOAT:
            out.append("    a[n++] = f2w(%s);" % v)
        elif p == "jobject":
            out.append("    a[n++] = bcb_wrap_local(%s);" % v)
        else:
            out.append("    a[n++] = (uint32_t)%s;" % v)
    out.append("    uint64_t r = arm32emu_call(e, fn, a, n);")
    for i, t in bufs:
        if t in ("out", "inout"):
            out.append("    if (g%d) arm32emu_read(e, g%d, p%d, sz%d);" % (i, i, i, i))
        out.append("    arm32emu_mfree(e, g%d);" % i)
    # read the jobject result before shim_leave releases local handles
    re_ = ret_expr(ret)
    if ret == "jobject":
        out.append("    jobject res = bcb_unwrap((uint32_t)r);")
        out.append("    if (res) res = (*env)->NewLocalRef(env, res);")
        out.append("    shim_leave(%s);" % json.dumps(name))
        out.append("    return res;")
    else:
        out.append("    shim_leave(%s);" % json.dumps(name))
        out.append("    (void)r;" if re_ is None else "    return %s;" % re_)
    out.append("}")
    return "\n".join(out)


def main():
    spec = json.load(open(sys.argv[1], encoding="utf-8"))
    print("/* Generated by gen_shim.py from %s. Do not edit by hand. */" % sys.argv[1])
    print("#include <stdbool.h>\n")
    for fn in spec["functions"]:
        print(gen(fn))
        print()


if __name__ == "__main__":
    main()
