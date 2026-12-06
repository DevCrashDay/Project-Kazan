/*
 * jni_bridge.c - forwards the guest's (32-bit) JNIEnv calls to the real JNIEnv of
 * the 64-bit process.
 *
 * Object handles: the guest only has 32-bit words, so every jobject / jclass /
 * jmethodID / jfieldID the guest sees is a small handle into a table here.
 *   - objects returned during a call are local handles; they are released when the
 *     outermost bridged call returns (bcb_end_call), like a JNI local frame
 *   - NewGlobalRef / NewWeakGlobalRef create handles that live until deleted
 *   - method / field IDs are stable and never freed
 *
 * Arrays and strings are copied: Get*ArrayElements / GetStringUTFChars return a
 * guest heap copy; Release* copies back (mode 0 or JNI_COMMIT) and frees it.
 *
 * Call*Method (... / V / A): the argument types come from the method signature
 * recorded when the guest looked the method up.
 *
 * RegisterNatives: guest native methods are recorded (class, name, signature ->
 * guest address); the generated shim's Java_* entry points look them up with
 * bcb_find_native().
 */
#include "jni_bridge.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_HANDLES 65536
#define MAX_IDS 8192
#define MAX_NATIVES 512

enum { H_FREE = 0, H_LOCAL, H_GLOBAL, H_WEAK };

typedef struct { jobject obj; uint8_t kind; } Handle;
typedef struct { void *id; char sig[128]; int is_field; } Id;

static JNIEnv *g_env;            /* real env of the current call */
static Handle g_h[MAX_HANDLES];  /* handle i is exposed to the guest as (i << 2) | 1 */
static uint32_t g_free_hint = 1;
static Id g_ids[MAX_IDS];        /* id i is exposed as (i << 2) | 2 */
static uint32_t g_nids = 1;
static int g_depth;
static bcb_native g_natives[MAX_NATIVES];
static int g_nnatives;
static char g_last_err[256];

const char *bcb_error(void) { return g_last_err; }

/* ---------------------------------------------------------------- handles */
static uint32_t put_obj(jobject o, int kind) {
    if (!o) return 0;
    for (uint32_t n = 0; n < MAX_HANDLES - 1; n++) {
        uint32_t i = 1 + (g_free_hint - 1 + n) % (MAX_HANDLES - 1);
        if (g_h[i].kind == H_FREE) {
            g_h[i].obj = o; g_h[i].kind = (uint8_t)kind;
            g_free_hint = i + 1;
            return (i << 2) | 1u;
        }
    }
    snprintf(g_last_err, sizeof g_last_err, "JNI bridge: handle table full");
    return 0;
}
static uint32_t put_local(jobject o) { return put_obj(o, H_LOCAL); }
static jobject get_obj(uint32_t h) {
    if (!h || (h & 3u) != 1u) return NULL;
    uint32_t i = h >> 2;
    return i < MAX_HANDLES ? g_h[i].obj : NULL;
}
static void drop(uint32_t h) {
    uint32_t i = h >> 2;
    if (!h || i >= MAX_HANDLES) return;
    g_h[i].obj = NULL; g_h[i].kind = H_FREE;
    if (i < g_free_hint) g_free_hint = i;
}

static uint32_t put_id(void *id, const char *sig, int is_field) {
    if (!id) return 0;
    for (uint32_t i = 1; i < g_nids; i++)
        if (g_ids[i].id == id) return (i << 2) | 2u;
    if (g_nids >= MAX_IDS) return 0;
    g_ids[g_nids].id = id; g_ids[g_nids].is_field = is_field;
    snprintf(g_ids[g_nids].sig, sizeof g_ids[g_nids].sig, "%s", sig ? sig : "");
    return (g_nids++ << 2) | 2u;
}
static Id *get_id(uint32_t h) {
    uint32_t i = h >> 2;
    return (h & 3u) == 2u && i < g_nids ? &g_ids[i] : NULL;
}

uint32_t bcb_wrap_local(jobject o) { return put_local(o); }
uint32_t bcb_wrap_global(jobject o) { return o ? put_obj((*g_env)->NewGlobalRef(g_env, o), H_GLOBAL) : 0; }
jobject bcb_unwrap(uint32_t h) { return get_obj(h); }

void bcb_begin_call(JNIEnv *env) { if (g_depth++ == 0) g_env = env; }
void bcb_end_call(void) {
    if (--g_depth > 0) return;
    for (uint32_t i = 1; i < MAX_HANDLES; i++)
        if (g_h[i].kind == H_LOCAL) { g_h[i].obj = NULL; g_h[i].kind = H_FREE; }
    g_free_hint = 1;
}

/* ------------------------------------------------------------- arguments */
typedef struct { arm32emu *e; int idx; gaddr va; gaddr arr; } Cur;

static uint32_t w(Cur *c) {
    if (c->arr) { uint32_t v; arm32emu_read(c->e, c->arr, &v, 4); return v; }
    if (c->va) { uint32_t v; arm32emu_read(c->e, c->va, &v, 4); c->va += 4; return v; }
    return arm32emu_arg(c->e, c->idx++);
}
static uint64_t dw(Cur *c) {
    if (c->arr) { uint64_t v; arm32emu_read(c->e, c->arr, &v, 8); return v; }
    if (c->va) c->va = (c->va + 7u) & ~7u;
    else if (c->idx < 4) c->idx = (c->idx + 1) & ~1;
    else {
        /* stack words: AAPCS aligns 64-bit values to 8 bytes; arg 4 sits at sp */
        if ((c->idx - 4) & 1) c->idx++;
    }
    uint64_t lo = w(c), hi = w(c);
    return lo | (hi << 32);
}

/* Varargs promote float to double; jvalue arrays (A variants) hold 8-byte slots. */
static int read_args(Cur *c, const char *sig, jvalue *out, int max) {
    int n = 0;
    const char *p = strchr(sig, '(');
    if (!p) return 0;
    for (p++; *p && *p != ')' && n < max; n++) {
        char t = *p;
        int arr = 0;
        while (*p == '[') { arr = 1; p++; }
        if (arr || *p == 'L') {
            if (*p == 'L') p = strchr(p, ';');
            out[n].l = get_obj(w(c));
        } else switch (t) {
            case 'Z': out[n].z = (jboolean)w(c); break;
            case 'B': out[n].b = (jbyte)w(c); break;
            case 'C': out[n].c = (jchar)w(c); break;
            case 'S': out[n].s = (jshort)w(c); break;
            case 'I': out[n].i = (jint)w(c); break;
            case 'J': out[n].j = (jlong)dw(c); break;
            case 'F': {
                if (c->arr) { uint32_t u = w(c); memcpy(&out[n].f, &u, 4); }
                else { uint64_t u = dw(c); double d; memcpy(&d, &u, 8); out[n].f = (jfloat)d; }
                break;
            }
            case 'D': { uint64_t u = dw(c); memcpy(&out[n].d, &u, 8); break; }
        }
        if (c->arr) c->arr += 8;
        p++;
    }
    return n;
}

static char ret_type(const char *sig) {
    const char *p = strchr(sig, ')');
    if (!p) return 'V';
    return p[1] == '[' ? 'L' : p[1];
}

static uint64_t box_ret(char t, jvalue v) {
    switch (t) {
    case 'Z': return v.z; case 'B': return (uint32_t)(int32_t)v.b; case 'C': return v.c;
    case 'S': return (uint32_t)(int32_t)v.s; case 'I': return (uint32_t)v.i; case 'J': return (uint64_t)v.j;
    case 'F': { uint32_t u; memcpy(&u, &v.f, 4); return u; }
    case 'D': { uint64_t u; memcpy(&u, &v.d, 8); return u; }
    case 'L': return put_local(v.l);
    }
    return 0;
}

/* kind: 0 virtual, 1 nonvirtual, 2 static. form: 0 "...", 1 V, 2 A. */
static uint64_t do_call(arm32emu *e, int kind, int form) {
    JNIEnv *env = g_env;
    int i = 1;
    jobject obj = NULL; jclass cls = NULL;
    if (kind == 0) obj = get_obj(arm32emu_arg(e, i++));
    else if (kind == 1) { obj = get_obj(arm32emu_arg(e, i++)); cls = get_obj(arm32emu_arg(e, i++)); }
    else cls = get_obj(arm32emu_arg(e, i++));
    Id *id = get_id(arm32emu_arg(e, i++));
    if (!id) { snprintf(g_last_err, sizeof g_last_err, "JNI bridge: bad method id"); return 0; }
    Cur c = { e, i, 0, 0 };
    if (form == 1) c.va = arm32emu_arg(e, i);
    if (form == 2) c.arr = arm32emu_arg(e, i);
    jvalue a[32];
    read_args(&c, id->sig, a, 32);
    jmethodID m = id->id;
    jvalue r; memset(&r, 0, sizeof r);
    char t = ret_type(id->sig);
#define DISPATCH(T, field, Name) \
    case T: r.field = kind == 0 ? (*env)->Call##Name##MethodA(env, obj, m, a) \
                    : kind == 1 ? (*env)->CallNonvirtual##Name##MethodA(env, obj, cls, m, a) \
                    : (*env)->CallStatic##Name##MethodA(env, cls, m, a); break;
    switch (t) {
    DISPATCH('L', l, Object) DISPATCH('Z', z, Boolean) DISPATCH('B', b, Byte) DISPATCH('C', c, Char)
    DISPATCH('S', s, Short) DISPATCH('I', i, Int) DISPATCH('J', j, Long) DISPATCH('F', f, Float) DISPATCH('D', d, Double)
    default:
        if (kind == 0) (*env)->CallVoidMethodA(env, obj, m, a);
        else if (kind == 1) (*env)->CallNonvirtualVoidMethodA(env, obj, cls, m, a);
        else (*env)->CallStaticVoidMethodA(env, cls, m, a);
    }
#undef DISPATCH
    return box_ret(t, r);
}

static const char FIELD_TYPES[] = "LZBCSIJFD"; /* JNI order of Get/Set*Field */

static uint64_t get_field(arm32emu *e, int is_static, int ti) {
    JNIEnv *env = g_env;
    jobject o = get_obj(arm32emu_arg(e, 1));
    Id *id = get_id(arm32emu_arg(e, 2));
    if (!id) return 0;
    jfieldID f = id->id;
    jvalue r;
    switch (FIELD_TYPES[ti]) {
#define GF(T, field, Name) case T: r.field = is_static ? (*env)->GetStatic##Name##Field(env, o, f) : (*env)->Get##Name##Field(env, o, f); break;
    GF('L', l, Object) GF('Z', z, Boolean) GF('B', b, Byte) GF('C', c, Char) GF('S', s, Short)
    GF('I', i, Int) GF('J', j, Long) GF('F', f, Float) GF('D', d, Double)
#undef GF
    }
    return box_ret(FIELD_TYPES[ti], r);
}

static void set_field(arm32emu *e, int is_static, int ti) {
    JNIEnv *env = g_env;
    jobject o = get_obj(arm32emu_arg(e, 1));
    Id *id = get_id(arm32emu_arg(e, 2));
    if (!id) return;
    jfieldID f = id->id;
    Cur c = { e, 3, 0, 0 };
    jvalue v;
    char t = FIELD_TYPES[ti];
    if (t == 'J' || t == 'D') { uint64_t u = dw(&c); memcpy(&v, &u, 8); }
    else if (t == 'L') v.l = get_obj(w(&c));
    else { uint32_t u = w(&c); memcpy(&v, &u, 4); if (t == 'Z') v.z = (jboolean)u; if (t == 'B') v.b = (jbyte)u; if (t == 'C') v.c = (jchar)u; if (t == 'S') v.s = (jshort)u; }
    switch (t) {
#define SF(T, field, Name) case T: if (is_static) (*env)->SetStatic##Name##Field(env, o, f, v.field); else (*env)->Set##Name##Field(env, o, f, v.field); break;
    SF('L', l, Object) SF('Z', z, Boolean) SF('B', b, Byte) SF('C', c, Char) SF('S', s, Short)
    SF('I', i, Int) SF('J', j, Long) SF('F', f, Float) SF('D', d, Double)
#undef SF
    }
}

/* primitive arrays: index 0..7 = Boolean Byte Char Short Int Long Float Double */
static const int ELEM_SIZE[8] = { 1, 1, 2, 2, 4, 8, 4, 8 };

static gaddr array_elements(arm32emu *e, int ti) {
    JNIEnv *env = g_env;
    jarray a = get_obj(arm32emu_arg(e, 1));
    if (!a) return 0;
    jsize n = (*env)->GetArrayLength(env, a);
    uint32_t bytes = (uint32_t)n * (uint32_t)ELEM_SIZE[ti];
    gaddr g = arm32emu_malloc(e, bytes ? bytes : 1);
    void *tmp = malloc(bytes ? bytes : 1);
    switch (ti) {
    case 0: (*env)->GetBooleanArrayRegion(env, a, 0, n, tmp); break;
    case 1: (*env)->GetByteArrayRegion(env, a, 0, n, tmp); break;
    case 2: (*env)->GetCharArrayRegion(env, a, 0, n, tmp); break;
    case 3: (*env)->GetShortArrayRegion(env, a, 0, n, tmp); break;
    case 4: (*env)->GetIntArrayRegion(env, a, 0, n, tmp); break;
    case 5: (*env)->GetLongArrayRegion(env, a, 0, n, tmp); break;
    case 6: (*env)->GetFloatArrayRegion(env, a, 0, n, tmp); break;
    case 7: (*env)->GetDoubleArrayRegion(env, a, 0, n, tmp); break;
    }
    arm32emu_write(e, g, tmp, bytes);
    free(tmp);
    if (arm32emu_arg(e, 2)) { uint8_t z = 0; arm32emu_write(e, arm32emu_arg(e, 2), &z, 1); } /* isCopy = false */
    return g;
}

static void array_region(arm32emu *e, int ti, int set, jarray a, jsize start, jsize n, gaddr buf) {
    JNIEnv *env = g_env;
    uint32_t bytes = (uint32_t)n * (uint32_t)ELEM_SIZE[ti];
    void *tmp = malloc(bytes ? bytes : 1);
    if (set) arm32emu_read(e, buf, tmp, bytes);
#define RG(i, Name, T) case i: if (set) (*env)->Set##Name##ArrayRegion(env, a, start, n, (const T *)tmp); else (*env)->Get##Name##ArrayRegion(env, a, start, n, (T *)tmp); break;
    switch (ti) {
    RG(0, Boolean, jboolean) RG(1, Byte, jbyte) RG(2, Char, jchar) RG(3, Short, jshort)
    RG(4, Int, jint) RG(5, Long, jlong) RG(6, Float, jfloat) RG(7, Double, jdouble)
    }
#undef RG
    if (!set) arm32emu_write(e, buf, tmp, bytes);
    free(tmp);
}

static void release_elements(arm32emu *e, int ti) {
    jarray a = get_obj(arm32emu_arg(e, 1));
    gaddr g = arm32emu_arg(e, 2);
    jint mode = (jint)arm32emu_arg(e, 3);
    if (a && mode != JNI_ABORT) array_region(e, ti, 1, a, 0, (*g_env)->GetArrayLength(g_env, a), g);
    if (mode != JNI_COMMIT) arm32emu_mfree(e, g);
}

static jarray new_array(int ti, jsize n) {
    JNIEnv *env = g_env;
    switch (ti) {
    case 0: return (*env)->NewBooleanArray(env, n); case 1: return (*env)->NewByteArray(env, n);
    case 2: return (*env)->NewCharArray(env, n);    case 3: return (*env)->NewShortArray(env, n);
    case 4: return (*env)->NewIntArray(env, n);     case 5: return (*env)->NewLongArray(env, n);
    case 6: return (*env)->NewFloatArray(env, n);   case 7: return (*env)->NewDoubleArray(env, n);
    }
    return NULL;
}

static char *gstr(arm32emu *e, gaddr g) {
    static char buf[4][1024];
    static int k;
    char *b = buf[k++ & 3];
    arm32emu_read_str(e, g, b, sizeof buf[0]);
    return b;
}

/* --------------------------------------------------------------- dispatch */
uint64_t bcb_jni(arm32emu *e, int is_vm, int idx, void *user) {
    (void)user;
    JNIEnv *env = g_env;
    if (is_vm) return 0; /* GetEnv / Attach / Detach are answered inside arm32emu */
    if (!env) { snprintf(g_last_err, sizeof g_last_err, "JNI bridge: guest used JNIEnv outside a bridged call"); return 0; }
#define ARG(i) arm32emu_arg(e, (i))
#define OBJ(i) get_obj(ARG(i))
    /* families first */
    if (idx >= 34 && idx <= 63) return do_call(e, 0, (idx - 34) % 3);
    if (idx >= 64 && idx <= 93) return do_call(e, 1, (idx - 64) % 3);
    if (idx >= 114 && idx <= 143) return do_call(e, 2, (idx - 114) % 3);
    if (idx >= 28 && idx <= 30) {
        /* NewObject: same argument layout as a static call (cls, mid, args) */
        jclass cls = OBJ(1); Id *id = get_id(ARG(2));
        if (!id) return 0;
        Cur c = { e, 3, 0, 0 };
        if (idx == 29) c.va = ARG(3);
        if (idx == 30) c.arr = ARG(3);
        jvalue a[32]; read_args(&c, id->sig, a, 32);
        return put_local((*env)->NewObjectA(env, cls, id->id, a));
    }
    if (idx >= 95 && idx <= 103) return get_field(e, 0, idx - 95);
    if (idx >= 104 && idx <= 112) { set_field(e, 0, idx - 104); return 0; }
    if (idx >= 145 && idx <= 153) return get_field(e, 1, idx - 145);
    if (idx >= 154 && idx <= 162) { set_field(e, 1, idx - 154); return 0; }
    if (idx >= 175 && idx <= 182) return put_local(new_array(idx - 175, (jsize)ARG(1)));
    if (idx >= 183 && idx <= 190) return array_elements(e, idx - 183);
    if (idx >= 191 && idx <= 198) { release_elements(e, idx - 191); return 0; }
    if (idx >= 199 && idx <= 206) { array_region(e, idx - 199, 0, OBJ(1), (jsize)ARG(2), (jsize)ARG(3), ARG(4)); return 0; }
    if (idx >= 207 && idx <= 214) { array_region(e, idx - 207, 1, OBJ(1), (jsize)ARG(2), (jsize)ARG(3), ARG(4)); return 0; }

    switch (idx) {
    case 4: return (*env)->GetVersion(env);
    case 6: return put_local((*env)->FindClass(env, gstr(e, ARG(1))));
    case 10: return put_local((*env)->GetSuperclass(env, OBJ(1)));
    case 11: return (*env)->IsAssignableFrom(env, OBJ(1), OBJ(2));
    case 13: return (uint32_t)(*env)->Throw(env, OBJ(1));
    case 14: return (uint32_t)(*env)->ThrowNew(env, OBJ(1), gstr(e, ARG(2)));
    case 15: return put_local((*env)->ExceptionOccurred(env));
    case 16: (*env)->ExceptionDescribe(env); return 0;
    case 17: (*env)->ExceptionClear(env); return 0;
    case 18: (*env)->FatalError(env, gstr(e, ARG(1))); return 0;
    case 19: return 0;  /* PushLocalFrame: handles are released per bridged call anyway */
    case 20: return ARG(1); /* PopLocalFrame(result) */
    case 21: { jobject o = OBJ(1); return o ? put_obj((*env)->NewGlobalRef(env, o), H_GLOBAL) : 0; }
    case 22: { jobject o = OBJ(1); if (o) (*env)->DeleteGlobalRef(env, o); drop(ARG(1)); return 0; }
    case 23: { jobject o = OBJ(1); if (o) (*env)->DeleteLocalRef(env, o); drop(ARG(1)); return 0; }
    case 24: return (*env)->IsSameObject(env, OBJ(1), OBJ(2));
    case 25: return put_local((*env)->NewLocalRef(env, OBJ(1)));
    case 26: return 0;
    case 27: return put_local((*env)->AllocObject(env, OBJ(1)));
    case 31: return put_local((*env)->GetObjectClass(env, OBJ(1)));
    case 32: return (*env)->IsInstanceOf(env, OBJ(1), OBJ(2));
    case 33: case 113: {
        const char *name = gstr(e, ARG(2)), *sig = gstr(e, ARG(3));
        jmethodID m = idx == 33 ? (*env)->GetMethodID(env, OBJ(1), name, sig) : (*env)->GetStaticMethodID(env, OBJ(1), name, sig);
        return put_id(m, sig, 0);
    }
    case 94: case 144: {
        const char *name = gstr(e, ARG(2)), *sig = gstr(e, ARG(3));
        jfieldID f = idx == 94 ? (*env)->GetFieldID(env, OBJ(1), name, sig) : (*env)->GetStaticFieldID(env, OBJ(1), name, sig);
        return put_id(f, sig, 1);
    }
    case 164: return (uint32_t)(*env)->GetStringLength(env, OBJ(1));
    case 167: return put_local((*env)->NewStringUTF(env, gstr(e, ARG(1))));
    case 168: return (uint32_t)(*env)->GetStringUTFLength(env, OBJ(1));
    case 169: {
        jstring s = OBJ(1);
        if (!s) return 0;
        const char *u = (*env)->GetStringUTFChars(env, s, NULL);
        uint32_t n = (uint32_t)strlen(u) + 1;
        gaddr g = arm32emu_malloc(e, n);
        arm32emu_write(e, g, u, n);
        (*env)->ReleaseStringUTFChars(env, s, u);
        if (ARG(2)) { uint8_t one = 1; arm32emu_write(e, ARG(2), &one, 1); }
        return g;
    }
    case 170: arm32emu_mfree(e, ARG(2)); return 0;
    case 171: return (uint32_t)(*env)->GetArrayLength(env, OBJ(1));
    case 172: return put_local((*env)->NewObjectArray(env, (jsize)ARG(1), OBJ(2), OBJ(3)));
    case 173: return put_local((*env)->GetObjectArrayElement(env, OBJ(1), (jsize)ARG(2)));
    case 174: (*env)->SetObjectArrayElement(env, OBJ(1), (jsize)ARG(2), OBJ(3)); return 0;
    case 215: {
        /* RegisterNatives(env, cls, const JNINativeMethod* (3 words each), n) */
        jclass cls = OBJ(1);
        char cname[256] = "?";
        jclass ccls = (*env)->GetObjectClass(env, cls);
        jmethodID getName = (*env)->GetMethodID(env, ccls, "getName", "()Ljava/lang/String;");
        jstring js = (*env)->CallObjectMethod(env, cls, getName);
        if (js) { const char *u = (*env)->GetStringUTFChars(env, js, NULL); snprintf(cname, sizeof cname, "%s", u); (*env)->ReleaseStringUTFChars(env, js, u); }
        gaddr tab = ARG(2);
        uint32_t n = ARG(3);
        for (uint32_t k = 0; k < n && g_nnatives < MAX_NATIVES; k++) {
            uint32_t ent[3];
            arm32emu_read(e, tab + 12 * k, ent, 12);
            bcb_native *nv = &g_natives[g_nnatives++];
            snprintf(nv->cls, sizeof nv->cls, "%s", cname);
            arm32emu_read_str(e, ent[0], nv->name, sizeof nv->name);
            arm32emu_read_str(e, ent[1], nv->sig, sizeof nv->sig);
            nv->fn = ent[2];
        }
        return 0;
    }
    case 216: return 0;
    case 217: return (uint32_t)(*env)->MonitorEnter(env, OBJ(1));
    case 218: return (uint32_t)(*env)->MonitorExit(env, OBJ(1));
    case 219: { if (ARG(1)) { uint32_t vm = arm32emu_guest_vm(e); arm32emu_write(e, ARG(1), &vm, 4); } return 0; }
    case 221: {
        /* GetStringUTFRegion(env, str, start, len, buf) */
        char tmp[4096];
        jsize len = (jsize)ARG(3);
        (*env)->GetStringUTFRegion(env, OBJ(1), (jsize)ARG(2), len, tmp);
        arm32emu_write(e, ARG(4), tmp, strlen(tmp) + 1);
        return 0;
    }
    case 222: {
        /* GetPrimitiveArrayCritical: element type unknown here, so copy raw bytes
         * using the class name's element type */
        jarray a = OBJ(1);
        jclass ac = (*env)->GetObjectClass(env, a);
        jmethodID gn = (*env)->GetMethodID(env, (*env)->GetObjectClass(env, ac), "getName", "()Ljava/lang/String;");
        jstring js = (*env)->CallObjectMethod(env, ac, gn);
        const char *u = (*env)->GetStringUTFChars(env, js, NULL);
        static const char codes[] = "ZBCSIJFD";
        const char *p = strchr(codes, u[1]);
        (*env)->ReleaseStringUTFChars(env, js, u);
        if (!p) return 0;
        return array_elements(e, (int)(p - codes));
    }
    case 223: {
        jarray a = OBJ(1);
        jclass ac = (*env)->GetObjectClass(env, a);
        jmethodID gn = (*env)->GetMethodID(env, (*env)->GetObjectClass(env, ac), "getName", "()Ljava/lang/String;");
        jstring js = (*env)->CallObjectMethod(env, ac, gn);
        const char *u = (*env)->GetStringUTFChars(env, js, NULL);
        static const char codes[] = "ZBCSIJFD";
        const char *p = strchr(codes, u[1]);
        (*env)->ReleaseStringUTFChars(env, js, u);
        if (p) release_elements(e, (int)(p - codes));
        return 0;
    }
    case 226: { jobject o = OBJ(1); return o ? put_obj((*env)->NewWeakGlobalRef(env, o), H_WEAK) : 0; }
    case 227: { jobject o = OBJ(1); if (o) (*env)->DeleteWeakGlobalRef(env, o); drop(ARG(1)); return 0; }
    case 228: return (*env)->ExceptionCheck(env);
    case 232: return (uint32_t)(*env)->GetObjectRefType(env, OBJ(1));
    }
#undef ARG
#undef OBJ
    snprintf(g_last_err, sizeof g_last_err, "JNI bridge: JNIEnv slot %d is not implemented", idx);
    fprintf(stderr, "%s\n", g_last_err);
    return 0;
}

const bcb_native *bcb_find_native(const char *cls, const char *name, const char *sig) {
    for (int i = 0; i < g_nnatives; i++)
        if (!strcmp(g_natives[i].name, name) && (!sig || !strcmp(g_natives[i].sig, sig)) && (!cls || !strcmp(g_natives[i].cls, cls)))
            return &g_natives[i];
    return NULL;
}
