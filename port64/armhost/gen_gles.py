#!/usr/bin/env python3
"""Generate port64/armhost/host/src/gles_gen.c - the GLES dispatch layer.

The work list is handoff/gles/entrypoints.json (the 264 gl* names libunity's
resolver table contains; the 20 egl* entries stay hand-written in egl.c).  For
each name the signatures come from the Khronos registry:

    https://raw.githubusercontent.com/KhronosGroup/OpenGL-Registry/main/xml/gl.xml

If the registry cannot be fetched the cached copy under handoff/gles/cache/ is
used, and if that is absent the NDK GLES headers are parsed instead.  Seven
names in the work list have no NDK symbol; two of them do not exist in gl.xml
at all (glGetQueryObjectui64vNV, glUnmapBufferEXT) and are declared MANUAL below.

Output: one `static uint32_t h_glX(emu *e)` per entry point (the A32 thunk
handler), one PFN typedef + a resolve slot per name, a load routine that dlsyms
libGLESv2 (falling back to the EGL driver's eglGetProcAddress for extensions),
and gles_gen_lookup(), the table gl_lookup() in egl.c consults.

ABI (handoff/gles/AUDIT.md section 4): argument k (1-based) is
GCPU->arg[k-1] for k <= 4 and *(uint32_t *)(GCPU->sp + 4*(k-5)) for k >= 5;
floats are softfp bit patterns; GLsizeiptr/GLintptr are 32-bit in the ILP32
guest and are zero-extended for the 64-bit host prototype; only
glClientWaitSync takes a 64-bit value (r2:r3), and no command in this work list
returns 64 bits (the two *ui64v queries write through a 32-bit guest pointer).
GLsync is a host pointer that is minted into the guest handle table, and
glMapBuffer* results are staged through the arena because a driver mapping
above 4 GiB cannot be represented in the guest.
"""

import argparse
import hashlib
import json
import os
import re
import sys
import urllib.request
import xml.etree.ElementTree as ET

GL_XML_URL = ("https://raw.githubusercontent.com/KhronosGroup/OpenGL-Registry/"
              "main/xml/gl.xml")

# Commands gl.xml does not define.  Signatures cross-checked against the GLES
# headers and the audit: the NV query is the EXT query under another name, and
# glUnmapBufferEXT is glUnmapBuffer.
MANUAL = {
    "glGetQueryObjectui64vNV": (
        "void", [("GLuint", "id"), ("GLenum", "pname"),
                 ("GLuint64 *", "params")]),
    "glUnmapBufferEXT": ("GLboolean", [("GLenum", "target")]),
}

# Names that are not generated from the mechanical template.
POINTER_ARRAY = {"glShaderSource", "glTransformFeedbackVaryings",
                 "glGetUniformIndices"}
DEBUG_CALLBACK = {"glDebugMessageCallback", "glDebugMessageCallbackKHR"}
STRING_QUERY = {"glGetString", "glGetStringi"}
SYNC = {"glFenceSync", "glClientWaitSync", "glDeleteSync"}
MAP_RANGE = {"glMapBufferRange", "glMapBufferRangeEXT"}
MAP_OES = {"glMapBufferOES"}
UNMAP = {"glUnmapBuffer", "glUnmapBufferOES", "glUnmapBufferEXT"}

SPECIAL = (POINTER_ARRAY | DEBUG_CALLBACK | STRING_QUERY | SYNC |
           MAP_RANGE | MAP_OES | UNMAP)

# Every parameter type the work list may contain.  An unknown one stops the
# generator instead of emitting a call with a guessed ABI.
KNOWN_PARAM_TYPES = {
    "GLenum", "GLsizei", "GLint", "GLuint", "GLboolean", "GLbitfield",
    "GLfloat", "GLintptr", "GLsizeiptr", "GLuint64", "GLsync", "GLDEBUGPROC",
    "GLDEBUGPROCKHR",
    "const void *", "void *", "const GLuint *", "const GLfloat *",
    "const GLchar *", "GLchar *", "const GLint *", "GLenum *", "GLsizei *",
    "GLint *", "GLuint *", "GLfloat *", "const GLenum *",
    "const GLchar *const*", "GLuint64 *", "const GLchar *const*",
}
KNOWN_RETURN_TYPES = {"void", "GLboolean", "GLenum", "GLuint", "GLint",
                      "GLsync", "const GLubyte *", "void *"}

HEADER_TYPES = ["GLES2/gl2.h", "GLES3/gl3.h", "GLES3/gl31.h",
                "GLES3/gl32.h", "GLES2/gl2ext.h"]


def repo_root():
    return os.path.dirname(os.path.dirname(os.path.dirname(
        os.path.abspath(__file__))))


def log(msg):
    print("gen_gles: " + msg, file=sys.stderr)


def sha12(data):
    return hashlib.sha256(data).hexdigest()[:12]


def load_xml(args, cache):
    """Return (root, provenance) or (None, reason) when only headers work."""
    if args.xml:
        data = open(args.xml, "rb").read()
        return ET.fromstring(data), "file " + args.xml, sha12(data)
    blob = None
    if not args.offline:
        try:
            with urllib.request.urlopen(GL_XML_URL, timeout=60) as r:
                blob = r.read()
            os.makedirs(os.path.dirname(cache), exist_ok=True)
            with open(cache, "wb") as f:
                f.write(blob)
            return ET.fromstring(blob), GL_XML_URL, sha12(blob)
        except Exception as exc:              # noqa: BLE001 - report and fall back
            log("cannot fetch gl.xml (%s); trying the cache" % exc)
    if os.path.exists(cache):
        blob = open(cache, "rb").read()
        return ET.fromstring(blob), "cache " + cache, sha12(blob)
    return None, "no gl.xml", None


def xml_commands(root, wanted):
    import warnings
    warnings.filterwarnings("ignore", category=DeprecationWarning)
    cmds = {}
    for cmd in root.findall("commands/command"):
        proto = cmd.find("proto")
        name_el = proto.find("name")
        if name_el is None or not name_el.text:
            continue
        full = "".join(proto.itertext())
        name = name_el.text
        ret = full[:full.rfind(name)].strip()
        params = []
        for p in cmd.findall("param"):
            pname_el = p.find("name")
            if pname_el is None or not pname_el.text:
                continue
            pfull = "".join(p.itertext())
            pname = pname_el.text
            ptype = pfull[:pfull.rfind(pname)].strip()
            ptype = re.sub(r"\s+", " ", ptype)
            params.append((ptype, pname))
        cmds[name] = (ret, params)
    missing = [n for n in wanted if n not in cmds]
    return cmds, missing


def split_param(chunk):
    """Split 'const GLchar *const*name' into ('const GLchar *const*', 'name').

    Header and JSON declarations often attach the pointer stars to the name
    (`*value`), so the last token is split into its star/const prefix and the
    trailing identifier; everything else is type.
    """
    toks = chunk.split()
    if len(toks) < 2:
        return None
    m = re.match(r"^(.*?)([A-Za-z_]\w*)$", toks[-1])
    if not m:
        return None
    prefix, name = m.group(1), m.group(2)
    ty = " ".join(toks[:-1] + ([prefix] if prefix else []))
    return re.sub(r"\s+", " ", ty).strip(), name


def header_commands(paths, wanted):
    text = ""
    for p in paths:
        if not os.path.exists(p):
            log("header fallback: %s absent" % p)
            continue
        text += open(p, "r", errors="replace").read() + "\n"
    cmds = {}
    pat = re.compile(
        r"GL_APICALL\s+(.+?)\s*GL_APIENTRY\s+(\w+)\s*\(([^;]*?)\)\s*;",
        re.S)
    for m in pat.finditer(text):
        ret = re.sub(r"\s+", " ", m.group(1)).strip()
        name = m.group(2)
        raw = m.group(3).strip()
        params = []
        if raw and raw != "void":
            for chunk in raw.split(","):
                sp = split_param(chunk)
                if sp:
                    params.append(sp)
        cmds[name] = (ret, params)
    missing = [n for n in wanted if n not in cmds]
    return cmds, missing


def ctype(t):
    return re.sub(r"\s+", " ", t.strip())


def argkind(t):
    if t in ("GLfloat", "GLclampf"):
        return "float"
    if "*" in t:
        return "ptr"
    if t in ("GLint", "GLsizei", "GLintptr", "GLsizeiptr"):
        return "signed"
    return "scalar"


def word(k):
    # k is the 0-based word index; ABI rule from the audit.
    return "A%d" % k if k < 4 else "SW(%d)" % (k - 4)


def arg_expr(ptype, k):
    t = ctype(ptype)
    kind = argkind(t)
    w = word(k)
    if kind == "float":
        return "bits_to_f32(%s)" % w
    if kind == "ptr":
        return "(%s)(uintptr_t)(%s)" % (t, w)
    if kind == "signed":
        if t in ("GLintptr", "GLsizeiptr"):
            # 32-bit ILP32 guest value, zero-extended for the 64-bit host type.
            return "(%s)(uintptr_t)(%s)" % (t, w)
        return "(%s)(int32_t)(%s)" % (t, w)
    if t == "GLboolean":
        return "(GLboolean)(%s)" % w
    return "(%s)(%s)" % (t, w)


def ret_body(ret, call):
    t = ctype(ret)
    if t == "void":
        return "    %s;\n    return 0;" % call
    if t in ("GLint", "GLsizei"):
        return "    %s r = %s;\n    return (uint32_t)(int32_t)r;" % (t, call)
    return "    %s r = %s;\n    return (uint32_t)r;" % (t, call)


PREAMBLE = r'''// GENERATED FILE - DO NOT EDIT.
// Generated by port64/armhost/gen_gles.py from handoff/gles/entrypoints.json
// (%(ep_sha)s) and %(source)s (%(xml_sha)s).
//
// One A32 thunk handler per gl* entry point the game's resolver table names.
// gl_lookup() consults gles_gen_lookup(); eglGetProcAddress only hands out a
// thunk for a name in this table (egl.c).  Argument marshalling, GLsync
// handles, glGetString copies and glMapBuffer staging follow
// handoff/gles/AUDIT.md.

#include "hostlibc.h"

#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __ANDROID__
#include <android/log.h>
#define GLOG(...) __android_log_print(ANDROID_LOG_ERROR, "armgl", __VA_ARGS__)
#else
#define GLOG(...) do { fprintf(stderr, "[armgl] " __VA_ARGS__); fputc('\n', stderr); } while (0)
#endif

// Host-side GL types.  The guest's GLsizeiptr/GLintptr are 32-bit (ILP32) but
// the host driver prototype takes a 64-bit ptrdiff_t-sized value, so they are
// declared host-sized here and zero-extended at the call.
typedef unsigned int GLenum;
typedef unsigned char GLboolean;
typedef unsigned int GLbitfield;
typedef void GLvoid;
typedef signed char GLbyte;
typedef unsigned char GLubyte;
typedef short GLshort;
typedef unsigned short GLushort;
typedef int GLint;
typedef unsigned int GLuint;
typedef int GLsizei;
typedef float GLfloat;
typedef float GLclampf;
typedef double GLdouble;
typedef double GLclampd;
typedef char GLchar;
typedef intptr_t GLintptr;
typedef intptr_t GLsizeiptr;
typedef int64_t GLint64;
typedef uint64_t GLuint64;
typedef struct __GLsync *GLsync;
typedef void (*GLDEBUGPROC)(GLenum source, GLenum type, GLuint id,
                            GLenum severity, GLsizei length,
                            const GLchar *message, const void *userParam);
typedef void (*GLDEBUGPROCKHR)(GLenum source, GLenum type, GLuint id,
                               GLenum severity, GLsizei length,
                               const GLchar *message, const void *userParam);

#define GCPU (armhost_cpu)
#define A0 (GCPU->arg[0])
#define A1 (GCPU->arg[1])
#define A2 (GCPU->arg[2])
#define A3 (GCPU->arg[3])
#define SW(i) (*(const uint32_t *)(uintptr_t)(GCPU->sp + 4u * (i)))

extern uint32_t armhost_to_guest(void *p);
extern void *armhost_from_guest(uint32_t g);

static float bits_to_f32(uint32_t w) {
    float f;
    memcpy(&f, &w, 4);
    return f;
}

// Host strings and driver mappings cannot be handed to a 32-bit guest; the
// arena is mapped at the address both sides use, so a copy there is addressable.
static uint32_t guest_bytes(emu *e, const void *s, size_t n) {
    uint32_t p = emu_alloc(e, (uint32_t)(n ? n : 1));
    if (p && s && n) memcpy((void *)(uintptr_t)p, s, n);
    return p;
}

typedef void *(*gl_get_proc_fn)(const char *);
static int g_loaded;
static uint64_t g_resolved, g_missing, g_unresolved_calls;
static uint64_t g_map_ok, g_map_fail;

static void gles_gen_load(void *h, gl_get_proc_fn get_proc);
static void ensure(void);

static uint32_t gl_unresolved(const char *name) {
    static char seen[300][56];
    static int nseen;
    g_unresolved_calls++;
    for (int i = 0; i < nseen; i++)
        if (!strcmp(seen[i], name)) return 0;
    if (nseen < 300) {
        snprintf(seen[nseen], sizeof seen[0], "%%.55s", name);
        nseen++;
        GLOG("gl proc not on driver: %%s (returning 0)", name);
    }
    return 0;
}

'''

LOAD_HEAD = r'''
void gles_gen_load(void *h, gl_get_proc_fn get_proc) {
    if (g_loaded) return;
    g_loaded = 1;
    g_resolved = g_missing = 0;
#define RESOLVE(n)                                                          \
    do {                                                                    \
        *(void **)(&p_##n) = h ? dlsym(h, #n) : 0;                          \
        if (!p_##n && get_proc) *(void **)(&p_##n) = get_proc(#n);          \
        if (p_##n) g_resolved++; else g_missing++;                          \
    } while (0)
'''

LOAD_TAIL = r'''#undef RESOLVE
    GLOG("gles: driver resolved=%llu missing=%llu", (unsigned long long)g_resolved,
         (unsigned long long)g_missing);
}

// Lazily open the driver for a direct guest import (libBattleCore imports
// glGetString statically, so it can arrive before any eglGetProcAddress).
static void ensure(void) {
    if (g_loaded) return;
    void *h = dlopen("libGLESv2.so", RTLD_NOW | RTLD_LOCAL);
    gl_get_proc_fn gp = 0;
    void *eh = dlopen("libEGL.so", RTLD_NOW | RTLD_LOCAL);
    if (eh) *(void **)(&gp) = dlsym(eh, "eglGetProcAddress");
    gles_gen_load(h, gp);
}

void gles_gen_stats(uint64_t *v) {
    if (!v) return;
    v[0] = g_resolved;
    v[1] = g_missing;
    v[2] = g_unresolved_calls;
    v[3] = g_map_ok;
    v[4] = g_map_fail;
}

#define NEED(n) do { ensure(); if (!p_##n) return gl_unresolved(#n); } while (0)
'''

TABLE_HEAD = r'''
// --- handler table consulted by gl_lookup() in egl.c ------------------------

typedef struct {
    const char *name;
    host_fn fn;
} gles_binding;

static const gles_binding gles_bindings[] = {
'''

TABLE_TAIL = r'''};

host_fn gles_gen_lookup(const char *name) {
    for (size_t i = 0; i < sizeof gles_bindings / sizeof gles_bindings[0]; i++)
        if (!strcmp(gles_bindings[i].name, name)) return gles_bindings[i].fn;
    return 0;
}

int gles_gen_supported(const char *name) {
    return gles_gen_lookup(name) != 0;
}
'''


def emit_pfn(name, ret, params):
    p = ", ".join(ctype(t) for t, _ in params) if params else "void"
    return "typedef %s (*PFN_%s)(%s);\nstatic PFN_%s p_%s;\n" % (
        ctype(ret), name, p, name, name)


def emit_mechanical(name, ret, params):
    lines = ["static uint32_t h_%s(emu *e) {" % name,
             "    (void)e;",
             "    NEED(%s);" % name]
    args = ", ".join(arg_expr(t, k) for k, (t, _) in enumerate(params))
    call = "p_%s(%s)" % (name, args)
    if ctype(ret) == "void":
        lines.append("    %s;" % call)
        lines.append("    return 0;")
    else:
        lines.append(ret_body(ret, call))
    lines.append("}")
    return "\n".join(lines) + "\n"


SPECIAL_CODE = {
"glGetString": r'''
static uint32_t h_glGetString(emu *e) {
    NEED(glGetString);
    GLenum name = (GLenum)A0;
    const GLubyte *s = p_glGetString(name);
    if (!s) {
        static int logged_null;
        if (!logged_null) {
            logged_null = 1;
            GLOG("glGetString(%#x) -> NULL from the driver", (unsigned)name);
        }
        return 0;
    }
    uint32_t g = guest_bytes(e, s, strlen((const char *)s) + 1);
    // Round 132: prove the guest sees the driver's strings (this is the shadow
    // that used to return 0 for every query).
    static int logged_version, logged_renderer, logged_extensions;
    int *seen = NULL;
    const char *label = NULL;
    if (name == 0x1F02u) { seen = &logged_version; label = "GL_VERSION"; }
    else if (name == 0x1F01u) { seen = &logged_renderer; label = "GL_RENDERER"; }
    else if (name == 0x1F03u) { seen = &logged_extensions; label = "GL_EXTENSIONS"; }
    if (seen && !*seen) {
        *seen = 1;
        GLOG("glGetString(%s) -> guest %#x \"%.200s\"", label, g,
             (const char *)s);
    }
    return g;
}
''',
"glGetStringi": r'''
#define GL_STRINGI_CACHE 512
static struct { GLenum name; GLuint index; uint32_t guest; } g_stringi[GL_STRINGI_CACHE];
static int g_stringi_n;

static uint32_t h_glGetStringi(emu *e) {
    NEED(glGetStringi);
    GLenum name = (GLenum)A0;
    GLuint index = (GLuint)A1;
    for (int i = 0; i < g_stringi_n; i++)
        if (g_stringi[i].name == name && g_stringi[i].index == index)
            return g_stringi[i].guest;
    const GLubyte *s = p_glGetStringi(name, index);
    if (!s) {
        static int logged_null;
        if (!logged_null) {
            logged_null = 1;
            GLOG("glGetStringi(%#x, %u) -> NULL from the driver",
                 (unsigned)name, (unsigned)index);
        }
        return 0;
    }
    uint32_t g = guest_bytes(e, s, strlen((const char *)s) + 1);
    if (g && g_stringi_n < GL_STRINGI_CACHE) {
        g_stringi[g_stringi_n].name = name;
        g_stringi[g_stringi_n].index = index;
        g_stringi[g_stringi_n].guest = g;
        g_stringi_n++;
    }
    return g;
}
''',
"glShaderSource": r'''
static uint32_t h_glShaderSource(emu *e) {
    (void)e;
    NEED(glShaderSource);
    GLuint shader = (GLuint)A0;
    GLsizei count = (GLsizei)(int32_t)A1;
    uint32_t arr = A2;
    const GLint *length = (const GLint *)(uintptr_t)A3;
    if (count <= 0) {
        p_glShaderSource(shader, count, 0, length);
        return 0;
    }
    const GLchar *tmp[64];
    const GLchar **v = count <= 64 ? tmp
        : (const GLchar **)malloc((size_t)count * sizeof *v);
    if (!v) return 0;
    // The guest array is count 32-bit words (ILP32), not count pointers.
    for (GLsizei i = 0; i < count; i++) {
        uint32_t p;
        memcpy(&p, (const void *)(uintptr_t)(arr + 4u * (uint32_t)i), 4);
        v[i] = (const GLchar *)(uintptr_t)p;
    }
    p_glShaderSource(shader, count, (const GLchar *const *)v, length);
    if (v != tmp) free(v);
    return 0;
}
''',
"glTransformFeedbackVaryings": r'''
static uint32_t h_glTransformFeedbackVaryings(emu *e) {
    (void)e;
    NEED(glTransformFeedbackVaryings);
    GLuint program = (GLuint)A0;
    GLsizei count = (GLsizei)(int32_t)A1;
    uint32_t arr = A2;
    GLenum mode = (GLenum)A3;
    if (count <= 0) {
        p_glTransformFeedbackVaryings(program, count, 0, mode);
        return 0;
    }
    const GLchar *tmp[64];
    const GLchar **v = count <= 64 ? tmp
        : (const GLchar **)malloc((size_t)count * sizeof *v);
    if (!v) return 0;
    for (GLsizei i = 0; i < count; i++) {
        uint32_t p;
        memcpy(&p, (const void *)(uintptr_t)(arr + 4u * (uint32_t)i), 4);
        v[i] = (const GLchar *)(uintptr_t)p;
    }
    p_glTransformFeedbackVaryings(program, count, (const GLchar *const *)v, mode);
    if (v != tmp) free(v);
    return 0;
}
''',
"glGetUniformIndices": r'''
static uint32_t h_glGetUniformIndices(emu *e) {
    (void)e;
    NEED(glGetUniformIndices);
    GLuint program = (GLuint)A0;
    GLsizei count = (GLsizei)(int32_t)A1;
    uint32_t arr = A2;
    GLuint *out = (GLuint *)(uintptr_t)A3;
    if (count <= 0) {
        p_glGetUniformIndices(program, count, 0, out);
        return 0;
    }
    const GLchar *tmp[64];
    const GLchar **v = count <= 64 ? tmp
        : (const GLchar **)malloc((size_t)count * sizeof *v);
    if (!v) return 0;
    for (GLsizei i = 0; i < count; i++) {
        uint32_t p;
        memcpy(&p, (const void *)(uintptr_t)(arr + 4u * (uint32_t)i), 4);
        v[i] = (const GLchar *)(uintptr_t)p;
    }
    p_glGetUniformIndices(program, count, (const GLchar *const *)v, out);
    if (v != tmp) free(v);
    return 0;
}
''',
"glDebugMessageCallback": r'''
static uint32_t h_glDebugMessageCallback(emu *e) {
    (void)e;
    // GLDEBUGPROC is a guest code address; the host driver would call it as an
    // ARM32 function pointer.  Never install it - drop the callback and say so.
    static int logged;
    if (!logged) {
        logged = 1;
        GLOG("glDebugMessageCallback: guest callback %#x + userParam %#x not "
             "installed (guest function pointer; no-op)",
             (unsigned)A0, (unsigned)A1);
    }
    return 0;
}
''',
"glDebugMessageCallbackKHR": r'''
static uint32_t h_glDebugMessageCallbackKHR(emu *e) {
    (void)e;
    static int logged;
    if (!logged) {
        logged = 1;
        GLOG("glDebugMessageCallbackKHR: guest callback %#x + userParam %#x "
             "not installed (guest function pointer; no-op)",
             (unsigned)A0, (unsigned)A1);
    }
    return 0;
}
''',
"glFenceSync": r'''
static uint32_t h_glFenceSync(emu *e) {
    (void)e;
    NEED(glFenceSync);
    GLsync s = p_glFenceSync((GLenum)A0, (GLbitfield)A1);
    return armhost_to_guest((void *)s);
}
''',
"glClientWaitSync": r'''
static uint32_t h_glClientWaitSync(emu *e) {
    (void)e;
    NEED(glClientWaitSync);
    // GLsync is a driver pointer, translated back; the GLuint64 timeout is
    // argument 3, passed in the aligned r2:r3 pair.
    GLsync s = (GLsync)armhost_from_guest(A0);
    uint64_t timeout = (uint64_t)A2 | ((uint64_t)A3 << 32);
    return (uint32_t)p_glClientWaitSync(s, (GLbitfield)A1, timeout);
}
''',
"glDeleteSync": r'''
static uint32_t h_glDeleteSync(emu *e) {
    (void)e;
    NEED(glDeleteSync);
    p_glDeleteSync((GLsync)armhost_from_guest(A0));
    return 0;
}
''',
"glMapBufferRange": r'''
static uint32_t h_glMapBufferRange(emu *e) {
    NEED(glMapBufferRange);
    void *hp = p_glMapBufferRange((GLenum)A0, (GLintptr)(uintptr_t)A1,
                                  (GLsizeiptr)(uintptr_t)A2, (GLbitfield)A3);
    return stage_map(e, (GLenum)A0, hp, (GLsizeiptr)(uintptr_t)A2);
}
''',
"glMapBufferRangeEXT": r'''
static uint32_t h_glMapBufferRangeEXT(emu *e) {
    NEED(glMapBufferRangeEXT);
    void *hp = p_glMapBufferRangeEXT((GLenum)A0, (GLintptr)(uintptr_t)A1,
                                     (GLsizeiptr)(uintptr_t)A2, (GLbitfield)A3);
    return stage_map(e, (GLenum)A0, hp, (GLsizeiptr)(uintptr_t)A2);
}
''',
"glMapBufferOES": r'''
static uint32_t h_glMapBufferOES(emu *e) {
    NEED(glMapBufferOES);
    GLenum target = (GLenum)A0;
    void *hp = p_glMapBufferOES(target, (GLenum)A1);
    if (!hp) return 0;
    // The OES entry maps the whole buffer and does not pass a length; query it
    // so the staging copy has a bound.
    GLint size = 0;
    if (!p_glGetBufferParameteriv) return gl_unresolved("glGetBufferParameteriv");
    p_glGetBufferParameteriv(target, (GLenum)GL_BUFFER_SIZE_ENUM, &size);
    if (size <= 0) {
        if (p_glUnmapBuffer) p_glUnmapBuffer(target);
        g_map_fail++;
        return 0;
    }
    return stage_map(e, target, hp, (GLsizeiptr)size);
}
''',
"glUnmapBuffer": r'''
static uint32_t h_glUnmapBuffer(emu *e) {
    (void)e;
    NEED(glUnmapBuffer);
    return unstage_map(e, (GLenum)A0, p_glUnmapBuffer);
}
''',
"glUnmapBufferOES": r'''
static uint32_t h_glUnmapBufferOES(emu *e) {
    (void)e;
    NEED(glUnmapBufferOES);
    return unstage_map(e, (GLenum)A0, p_glUnmapBufferOES);
}
''',
"glUnmapBufferEXT": r'''
static uint32_t h_glUnmapBufferEXT(emu *e) {
    (void)e;
    NEED(glUnmapBufferEXT);
    return unstage_map(e, (GLenum)A0, p_glUnmapBufferEXT);
}
''',
}


MAP_HELPERS = r"""
// --- glMapBuffer* staging ---------------------------------------------------
// A driver mapping is host memory and may sit above 4 GiB, which a 32-bit
// guest pointer cannot express.  Copy it into the arena, hand the guest that
// address, and copy back in glUnmapBuffer*.
//
// Round 147: a slot belongs to a *buffer object*, not to a target.  The old key
// was the target alone, so when the engine mapped buffer A and then buffer B on
// the same target (legal: A stays mapped after it is unbound), the second map
// reused A's slot and A's host mapping was never unmapped again.  From then on
// every glMapBufferRange of A failed with GL_INVALID_OPERATION (0x502) and the
// engine's dynamic buffer uploads were dead for the rest of the run.
#define GL_MAP_MAX 32
#define GL_BUFFER_SIZE_ENUM 0x8764u
static struct {
    GLenum target;
    GLuint buffer;     // the buffer object bound to the target when it was mapped
    void *host;
    uint32_t guest;
    GLsizeiptr len;
    int used;
} g_maps[GL_MAP_MAX];

// The pname that answers "which buffer is bound to this target".
static GLenum buffer_binding_pname(GLenum target) {
    switch (target) {
    case 0x8892u: return 0x8894u;   // ARRAY_BUFFER -> ARRAY_BUFFER_BINDING
    case 0x8893u: return 0x8895u;   // ELEMENT_ARRAY_BUFFER
    case 0x88EBu: return 0x88EDu;   // PIXEL_PACK_BUFFER
    case 0x88ECu: return 0x88EFu;   // PIXEL_UNPACK_BUFFER
    case 0x8A11u: return 0x8A28u;   // UNIFORM_BUFFER
    case 0x8C8Eu: return 0x8C8Fu;   // TRANSFORM_FEEDBACK_BUFFER
    case 0x8F36u: return 0x8F36u;   // COPY_READ_BUFFER
    case 0x8F37u: return 0x8F37u;   // COPY_WRITE_BUFFER
    case 0x90D2u: return 0x90D3u;   // SHADER_STORAGE_BUFFER
    default: return 0;
    }
}

static GLuint bound_buffer(GLenum target) {
    GLenum pname = buffer_binding_pname(target);
    GLint v = 0;
    if (!pname || !p_glGetIntegerv) return 0;
    p_glGetIntegerv(pname, &v);
    return (GLuint)v;
}

static int map_slot(GLenum target, GLuint buffer, int alloc) {
    int free_i = -1;
    for (int i = 0; i < GL_MAP_MAX; i++) {
        if (g_maps[i].used && g_maps[i].target == target &&
            g_maps[i].buffer == buffer) return i;
        if (!g_maps[i].used && free_i < 0) free_i = i;
    }
    return alloc ? free_i : -1;
}

static uint32_t stage_map(emu *e, GLenum target, void *host, GLsizeiptr len) {
    PFN_glUnmapBuffer unmap = p_glUnmapBuffer;
    GLuint buffer = bound_buffer(target);
    if (!host || len <= 0 || (uint64_t)len > 0x7fffffffu) {
        if (host && unmap) unmap(target);
        g_map_fail++;
        static int logged_bad;
        if (!logged_bad) {
            logged_bad = 1;
            GLOG("glMapBuffer*: cannot stage %p len=%lld into the guest "
                 "(target=%#x buffer=%u)", host, (long long)len,
                 (unsigned)target, (unsigned)buffer);
        }
        return 0;
    }
    int slot = map_slot(target, buffer, 1);
    if (slot < 0) {
        if (unmap) unmap(target);
        g_map_fail++;
        return 0;
    }
    uint32_t g = emu_alloc(e, (uint32_t)len);
    if (!g) {
        if (unmap) unmap(target);
        g_map_fail++;
        return 0;
    }
    memcpy((void *)(uintptr_t)g, host, (size_t)len);
    g_maps[slot].target = target;
    g_maps[slot].buffer = buffer;
    g_maps[slot].host = host;
    g_maps[slot].guest = g;
    g_maps[slot].len = len;
    g_maps[slot].used = 1;
    g_map_ok++;
    return g;
}

static uint32_t unstage_map(emu *e, GLenum target, PFN_glUnmapBuffer fn) {
    GLuint buffer = bound_buffer(target);
    int slot = map_slot(target, buffer, 0);
    if (slot < 0 || !fn) {
        g_map_fail++;
        static int logged_miss;
        if (!logged_miss) {
            logged_miss = 1;
            GLOG("glUnmapBuffer(%#x): no staged mapping for buffer %u",
                 (unsigned)target, (unsigned)buffer);
        }
        return 0;
    }
    memcpy(g_maps[slot].host, (const void *)(uintptr_t)g_maps[slot].guest,
           (size_t)g_maps[slot].len);
    GLboolean r = fn(target);
    emu_free(e, g_maps[slot].guest);
    g_maps[slot].used = 0;
    return (uint32_t)r;
}

"""


def decl_from_json(decl):
    """Parse one entrypoints.json `signature` ("void glFoo(GLint a, ...)")."""
    m = re.match(r"\s*(.*?)\s*(\w+)\s*\((.*)\)\s*$", decl, re.S)
    if not m:
        return None
    ret = re.sub(r"\s+", " ", m.group(1)).strip()
    raw = m.group(3).strip()
    params = []
    if raw and raw != "void":
        for chunk in raw.split(","):
            sp = split_param(chunk)
            if not sp:
                return None
            params.append(sp)
    return ret, params


def generate(args):
    root = repo_root()
    ep_path = args.entrypoints or os.path.join(root, "handoff", "gles",
                                               "entrypoints.json")
    ep_bytes = open(ep_path, "rb").read()
    entries = json.loads(ep_bytes)
    wanted = [x["name"] for x in entries if x["name"].startswith("gl")]
    if len(wanted) != len(set(wanted)):
        sys.exit("duplicate GL names in " + ep_path)
    if len(wanted) != 264:
        log("WARNING: expected 264 gl* names, entrypoints.json has %d" % len(wanted))

    cache = os.path.join(root, "handoff", "gles", "cache", "gl.xml")
    xml_root, provenance, xml_sha = load_xml(args, cache)
    cmds = {}
    missing = list(wanted)
    if xml_root is not None:
        cmds, missing = xml_commands(xml_root, wanted)
        source = provenance
    else:
        ndk = args.ndk or os.path.expanduser("~/ndk/android-ndk-r27c")
        inc = os.path.join(ndk, "toolchains", "llvm", "prebuilt",
                           "linux-x86_64", "sysroot", "usr", "include")
        paths = [os.path.join(inc, h) for h in HEADER_TYPES]
        cmds, missing = header_commands(paths, wanted)
        source = "NDK headers under " + inc
        xml_sha = "-"

    by_name = {x["name"]: x for x in entries}
    for name in list(missing):
        if name in MANUAL:
            cmds[name] = MANUAL[name]
            missing.remove(name)
        elif name in by_name:
            parsed = decl_from_json(by_name[name]["signature"])
            if parsed:
                cmds[name] = parsed
                missing.remove(name)
    if missing:
        sys.exit("no signature for: " + ", ".join(missing) + "\n"
                 "pass --xml or --ndk")

    # Validate every type before emitting anything.
    problems = []
    for name in wanted:
        ret, params = cmds[name]
        r = ctype(ret)
        if r not in KNOWN_RETURN_TYPES:
            problems.append("%s: return type %r" % (name, r))
        if "GLsync" in r or "*" in r:
            if name not in SPECIAL:
                problems.append("%s: pointer/GLsync return but no special handler"
                                % name)
        for t, pn in params:
            t = ctype(t)
            if t not in KNOWN_PARAM_TYPES:
                problems.append("%s: parameter %r has type %r" % (name, pn, t))
            if t == "GLuint64" and name != "glClientWaitSync":
                problems.append("%s: by-value GLuint64 outside glClientWaitSync"
                                % name)
    if problems:
        sys.exit("unsupported signature(s):\n  " + "\n  ".join(problems))

    out = []
    out.append(PREAMBLE % {
        "ep_sha": sha12(ep_bytes), "xml_sha": xml_sha, "source": source})
    out.append("\n// --- function pointers (resolved once, on the first GL call) ---\n\n")
    for name in wanted:
        ret, params = cmds[name]
        out.append(emit_pfn(name, ret, params))
    # Internal dependency for glMapBufferOES' buffer-size query.
    out.append("\n// Internal dependency (not a guest entry point):\n")
    out.append("typedef void (*PFN_glGetBufferParameteriv)(GLenum, GLenum, GLint *);\n")
    out.append("static PFN_glGetBufferParameteriv p_glGetBufferParameteriv;\n")

    out.append(LOAD_HEAD)
    for name in wanted:
        out.append("    RESOLVE(%s);\n" % name)
    out.append("    RESOLVE(glGetBufferParameteriv);\n")
    out.append(LOAD_TAIL)

    out.append("\n// --- handlers ---\n")
    out.append(MAP_HELPERS)
    for name in wanted:
        ret, params = cmds[name]
        if name in SPECIAL:
            out.append(SPECIAL_CODE[name])
        else:
            out.append(emit_mechanical(name, ret, params))

    out.append(TABLE_HEAD)
    for name in wanted:
        out.append('    {"%s", h_%s},\n' % (name, name))
    out.append(TABLE_TAIL)

    text = "".join(out)
    out_path = args.out or os.path.join(root, "port64", "armhost", "host", "src",
                                        "gles_gen.c")
    old = None
    if os.path.exists(out_path):
        old = open(out_path, "rb").read()
    data = text.encode()
    if old != data:
        open(out_path, "wb").write(data)
        log("wrote %s (%d bytes, %d handlers, %d special, %d from %s)"
            % (out_path, len(data), len(wanted), len(SPECIAL), len(cmds),
               source))
    else:
        log("%s is up to date" % out_path)
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--xml", help="use this gl.xml instead of fetching")
    ap.add_argument("--offline", action="store_true",
                    help="do not fetch; use the cached gl.xml")
    ap.add_argument("--ndk", help="NDK root for the header fallback "
                                  "(default ~/ndk/android-ndk-r27c)")
    ap.add_argument("--entrypoints", help="path to entrypoints.json")
    ap.add_argument("--out", help="output C file")
    args = ap.parse_args()
    return generate(args)


if __name__ == "__main__":
    sys.exit(main())
