/* port64: JNI bridge for the recompiled libBattleCore.
 *
 * The ARM32 engine reaches Java through JNI only for Local VS: NEXT::NetworkBluetoothPathImpl calls
 * the Java class com.ext.networkplugin.NetworkManager (replaced by the VS-over-WebSocket smali).
 * Its JNI_OnLoad (guest 0x106028) stores the JavaVM and a JNIEnv in globals, and every later call
 * goes through env->functions[n].
 *
 * Guest code can only hold 32-bit values, so it gets a fake JavaVM and a fake JNIEnv in guest
 * memory whose function tables point at callback thunks (bcr_register_callback). Each thunk runs
 * the matching real JNI function on the calling host thread:
 *   - jobject/jclass/jstring/jarray handles become small integers in a table of global refs;
 *   - jmethodID/jfieldID become indices into tables that also keep the method signature, which
 *     is needed to read the ARM32 va_list of the Call<Type>MethodV/NewObjectV functions;
 *   - strings and byte arrays handed out by pointer are copied into guest memory.
 * One fake JNIEnv serves all threads: each call looks up the real JNIEnv of the current thread
 * (attaching it to the VM if needed), so it does not matter which thread the guest got it on.
 * Only the functions the engine uses are implemented; any other slot logs its index and returns 0.
 */
#include "bcrecomp_rt.h"

#if defined(__ANDROID__)
#include <jni.h>
#include <pthread.h>
#include <stdlib.h>
#include <stddef.h>
#include <stdio.h>
#include <android/log.h>

#define JLOGI(...) __android_log_print(ANDROID_LOG_INFO, "bcr-jni", __VA_ARGS__)
#define JLOGE(...) __android_log_print(ANDROID_LOG_ERROR, "bcr-jni", __VA_ARGS__)

#define ENV_SLOTS   ((int)(sizeof(struct JNINativeInterface) / sizeof(void *)))
#define VM_SLOTS    ((int)(sizeof(struct JNIInvokeInterface) / sizeof(void *)))
#define CB_ENV_BASE 64
#define CB_VM_BASE  (CB_ENV_BASE + ENV_SLOTS)
#define IDX(field)  ((int)(offsetof(struct JNINativeInterface, field) / sizeof(void *)))
#define VIDX(field) ((int)(offsetof(struct JNIInvokeInterface, field) / sizeof(void *)))

static JavaVM *g_vm;
static jclass g_netmgr;                 /* global ref, resolved on the loadLibrary thread */
static uint32_t g_guest_env, g_guest_vm;
static pthread_key_t g_detach_key;
static pthread_mutex_t g_mtx = PTHREAD_MUTEX_INITIALIZER;
static int g_slot_id[512];              /* host_fn cookies: &g_slot_id[i] identifies slot i */

/* ---- handle tables ---- */
#define MAX_OBJ 4096
static jobject g_obj[MAX_OBJ];          /* index 0 unused: handle 0 == NULL */
static int g_obj_free[MAX_OBJ], g_nfree, g_obj_top = 1;

typedef struct { jmethodID id; char sig[128]; } MethodEnt;
typedef struct { jfieldID id; char sig[64]; } FieldEnt;
#define MAX_MID 512
static MethodEnt g_mid[MAX_MID];
static int g_nmid = 1;
static FieldEnt g_fid[MAX_MID];
static int g_nfid = 1;

static void detach_thread(void *p) { (void)p; if (g_vm) (*g_vm)->DetachCurrentThread(g_vm); }

static JNIEnv *host_env(void) {
    JNIEnv *env = NULL;
    if (!g_vm) return NULL;
    jint r = (*g_vm)->GetEnv(g_vm, (void **)&env, JNI_VERSION_1_6);
    if (r == JNI_EDETACHED) {
        if ((*g_vm)->AttachCurrentThread(g_vm, &env, NULL) != JNI_OK) return NULL;
        pthread_setspecific(g_detach_key, (void *)1);
    }
    return env;
}

/* stores a global ref of `o` (any ref kind) and returns its guest handle; drops `local` if set */
static uint32_t obj_put(JNIEnv *env, jobject o, int delete_local) {
    if (!o) return 0;
    jobject g = (*env)->NewGlobalRef(env, o);
    if (delete_local) (*env)->DeleteLocalRef(env, o);
    pthread_mutex_lock(&g_mtx);
    int i = g_nfree ? g_obj_free[--g_nfree] : (g_obj_top < MAX_OBJ ? g_obj_top++ : 0);
    if (i) g_obj[i] = g;
    pthread_mutex_unlock(&g_mtx);
    if (!i) { JLOGE("object table full"); (*env)->DeleteGlobalRef(env, g); }
    return (uint32_t)i;
}
static jobject obj_get(uint32_t h) {
    if (!h || h >= MAX_OBJ) return NULL;
    return g_obj[h];
}
static void obj_del(JNIEnv *env, uint32_t h) {
    if (!h || h >= MAX_OBJ) return;
    pthread_mutex_lock(&g_mtx);
    jobject g = g_obj[h];
    g_obj[h] = NULL;
    if (g) g_obj_free[g_nfree++] = (int)h;
    pthread_mutex_unlock(&g_mtx);
    if (g) (*env)->DeleteGlobalRef(env, g);
}

static void gstr(uint32_t gp, char *out, size_t n) {
    size_t i = 0;
    if (gp) for (; i + 1 < n; i++) { out[i] = (char)bcr_arena[gp + i]; if (!out[i]) break; }
    out[i < n ? i : n - 1] = 0;
}

static void clear_exc(JNIEnv *env, const char *where) {
    if ((*env)->ExceptionCheck(env)) {
        JLOGE("Java exception in %s", where);
        (*env)->ExceptionDescribe(env);
        (*env)->ExceptionClear(env);
    }
}

/* reads the ARM32 va_list at guest address ap into jvalues, following the method signature */
static int read_va(const char *sig, uint32_t ap, jvalue *v, int maxv) {
    int n = 0;
    const char *p = sig;
    if (*p == '(') p++;
    while (*p && *p != ')' && n < maxv) {
        char t = *p++;
        int arr = 0;
        while (t == '[') { arr = 1; t = *p++; }
        if (t == 'L') { while (*p && *p != ';') p++; if (*p) p++; }
        if (arr || t == 'L') { v[n++].l = obj_get(bcr_ld32(bcr_arena, ap)); ap += 4; continue; }
        switch (t) {
            case 'J': ap = (ap + 7u) & ~7u; v[n++].j = (jlong)bcr_ld64(bcr_arena, ap); ap += 8; break;
            case 'D': ap = (ap + 7u) & ~7u; { uint64_t b = bcr_ld64(bcr_arena, ap); memcpy(&v[n++].d, &b, 8); } ap += 8; break;
            case 'F': ap = (ap + 7u) & ~7u; { uint64_t b = bcr_ld64(bcr_arena, ap); double d; memcpy(&d, &b, 8); v[n++].f = (float)d; } ap += 8; break;
            case 'Z': v[n++].z = (jboolean)bcr_ld32(bcr_arena, ap); ap += 4; break;
            case 'B': v[n++].b = (jbyte)bcr_ld32(bcr_arena, ap); ap += 4; break;
            case 'C': v[n++].c = (jchar)bcr_ld32(bcr_arena, ap); ap += 4; break;
            case 'S': v[n++].s = (jshort)bcr_ld32(bcr_arena, ap); ap += 4; break;
            default:  v[n++].i = (jint)bcr_ld32(bcr_arena, ap); ap += 4; break;
        }
    }
    return n;
}

static uint32_t arg(BCRCpu *cpu, int i) {
    return i < 4 ? cpu->r[i] : bcr_ld32(bcr_arena, cpu->r[13] + (uint32_t)(i - 4) * 4u);
}

static uint32_t env_adapter(BCRCpu *cpu, void *cookie) {
    int slot = (int)((int *)cookie - g_slot_id);
    int k = slot - CB_ENV_BASE;
    JNIEnv *env = host_env();
    if (!env) { JLOGE("no JNIEnv for slot %d", k); return 0; }
    uint32_t a1 = arg(cpu, 1), a2 = arg(cpu, 2), a3 = arg(cpu, 3);
    char s1[256], s2[256];
    jvalue v[16];

    if (k == IDX(GetVersion)) return JNI_VERSION_1_6;
    if (k == IDX(FindClass)) {
        gstr(a1, s1, sizeof s1);
        if (g_netmgr && !strcmp(s1, "com/ext/networkplugin/NetworkManager")) return obj_put(env, g_netmgr, 0);
        jclass c = (*env)->FindClass(env, s1);
        clear_exc(env, s1);
        if (!c) JLOGE("FindClass(%s) failed", s1);
        return obj_put(env, c, 1);
    }
    if (k == IDX(ExceptionOccurred)) return 0;
    if (k == IDX(ExceptionDescribe) || k == IDX(ExceptionClear)) { clear_exc(env, "guest"); return 0; }
    if (k == IDX(ExceptionCheck)) return 0;
    if (k == IDX(PushLocalFrame) || k == IDX(EnsureLocalCapacity)) return 0;
    if (k == IDX(PopLocalFrame)) return a1;
    if (k == IDX(NewGlobalRef) || k == IDX(NewLocalRef)) return obj_put(env, obj_get(a1), 0);
    if (k == IDX(DeleteGlobalRef) || k == IDX(DeleteLocalRef)) { obj_del(env, a1); return 0; }
    if (k == IDX(IsSameObject)) return (*env)->IsSameObject(env, obj_get(a1), obj_get(a2));
    if (k == IDX(GetObjectClass)) return obj_put(env, (*env)->GetObjectClass(env, obj_get(a1)), 1);
    if (k == IDX(GetMethodID) || k == IDX(GetStaticMethodID)) {
        gstr(a2, s1, sizeof s1); gstr(a3, s2, sizeof s2);
        jmethodID m = k == IDX(GetMethodID) ? (*env)->GetMethodID(env, (jclass)obj_get(a1), s1, s2)
                                            : (*env)->GetStaticMethodID(env, (jclass)obj_get(a1), s1, s2);
        clear_exc(env, s1);
        if (!m) { JLOGE("GetMethodID(%s %s) failed", s1, s2); return 0; }
        pthread_mutex_lock(&g_mtx);
        int i = 1;
        for (; i < g_nmid; i++) if (g_mid[i].id == m) break;
        if (i == g_nmid && g_nmid < MAX_MID) { g_mid[i].id = m; snprintf(g_mid[i].sig, sizeof g_mid[i].sig, "%s", s2); g_nmid++; }
        pthread_mutex_unlock(&g_mtx);
        return i < MAX_MID ? (uint32_t)i : 0;
    }
    if (k == IDX(GetFieldID) || k == IDX(GetStaticFieldID)) {
        gstr(a2, s1, sizeof s1); gstr(a3, s2, sizeof s2);
        jfieldID f = k == IDX(GetFieldID) ? (*env)->GetFieldID(env, (jclass)obj_get(a1), s1, s2)
                                          : (*env)->GetStaticFieldID(env, (jclass)obj_get(a1), s1, s2);
        clear_exc(env, s1);
        if (!f) { JLOGE("GetFieldID(%s %s) failed", s1, s2); return 0; }
        pthread_mutex_lock(&g_mtx);
        int i = 1;
        for (; i < g_nfid; i++) if (g_fid[i].id == f) break;
        if (i == g_nfid && g_nfid < MAX_MID) { g_fid[i].id = f; snprintf(g_fid[i].sig, sizeof g_fid[i].sig, "%s", s2); g_nfid++; }
        pthread_mutex_unlock(&g_mtx);
        return i < MAX_MID ? (uint32_t)i : 0;
    }
    /* <Type>MethodV(env, obj|class, methodID, va_list): va_list is one pointer word (a3) */
    if (k == IDX(NewObjectV) || k == IDX(CallObjectMethodV) || k == IDX(CallBooleanMethodV) ||
        k == IDX(CallIntMethodV) || k == IDX(CallVoidMethodV) || k == IDX(CallStaticObjectMethodV) ||
        k == IDX(CallStaticBooleanMethodV) || k == IDX(CallStaticIntMethodV) || k == IDX(CallStaticVoidMethodV)) {
        if (!a2 || a2 >= (uint32_t)g_nmid) { JLOGE("bad methodID %u (slot %d)", a2, k); return 0; }
        jmethodID m = g_mid[a2].id;
        read_va(g_mid[a2].sig, a3, v, 16);
        jobject o = obj_get(a1);
        uint32_t r = 0;
        if (k == IDX(NewObjectV)) r = obj_put(env, (*env)->NewObjectA(env, (jclass)o, m, v), 1);
        else if (k == IDX(CallObjectMethodV)) r = obj_put(env, (*env)->CallObjectMethodA(env, o, m, v), 1);
        else if (k == IDX(CallBooleanMethodV)) r = (*env)->CallBooleanMethodA(env, o, m, v);
        else if (k == IDX(CallIntMethodV)) r = (uint32_t)(*env)->CallIntMethodA(env, o, m, v);
        else if (k == IDX(CallVoidMethodV)) (*env)->CallVoidMethodA(env, o, m, v);
        else if (k == IDX(CallStaticObjectMethodV)) r = obj_put(env, (*env)->CallStaticObjectMethodA(env, (jclass)o, m, v), 1);
        else if (k == IDX(CallStaticBooleanMethodV)) r = (*env)->CallStaticBooleanMethodA(env, (jclass)o, m, v);
        else if (k == IDX(CallStaticIntMethodV)) r = (uint32_t)(*env)->CallStaticIntMethodA(env, (jclass)o, m, v);
        else (*env)->CallStaticVoidMethodA(env, (jclass)o, m, v);
        clear_exc(env, g_mid[a2].sig);
        return r;
    }
    /* fields */
    if (k == IDX(GetObjectField) || k == IDX(GetBooleanField) || k == IDX(GetIntField) ||
        k == IDX(SetObjectField) || k == IDX(SetBooleanField) || k == IDX(SetIntField)) {
        if (!a2 || a2 >= (uint32_t)g_nfid) { JLOGE("bad fieldID %u", a2); return 0; }
        jfieldID f = g_fid[a2].id;
        jobject o = obj_get(a1);
        if (k == IDX(GetObjectField)) return obj_put(env, (*env)->GetObjectField(env, o, f), 1);
        if (k == IDX(GetBooleanField)) return (*env)->GetBooleanField(env, o, f);
        if (k == IDX(GetIntField)) return (uint32_t)(*env)->GetIntField(env, o, f);
        if (k == IDX(SetObjectField)) (*env)->SetObjectField(env, o, f, obj_get(a3));
        else if (k == IDX(SetBooleanField)) (*env)->SetBooleanField(env, o, f, (jboolean)a3);
        else (*env)->SetIntField(env, o, f, (jint)a3);
        return 0;
    }
    /* strings */
    if (k == IDX(NewStringUTF)) { gstr(a1, s1, sizeof s1); return obj_put(env, (*env)->NewStringUTF(env, s1), 1); }
    if (k == IDX(GetStringUTFLength)) return (uint32_t)(*env)->GetStringUTFLength(env, (jstring)obj_get(a1));
    if (k == IDX(GetStringUTFChars)) {
        jstring s = (jstring)obj_get(a1);
        if (!s) return 0;
        const char *c = (*env)->GetStringUTFChars(env, s, NULL);
        if (!c) return 0;
        uint32_t n = (uint32_t)strlen(c) + 1, g = bcr_guest_malloc(n);
        if (g) memcpy(bcr_arena + g, c, n);
        (*env)->ReleaseStringUTFChars(env, s, c);
        if (a2) bcr_st8(bcr_arena, a2, 1);
        return g;
    }
    if (k == IDX(ReleaseStringUTFChars)) { if (a2) bcr_guest_free(a2); return 0; }
    /* byte arrays */
    if (k == IDX(GetArrayLength)) return (uint32_t)(*env)->GetArrayLength(env, (jarray)obj_get(a1));
    if (k == IDX(NewByteArray)) return obj_put(env, (*env)->NewByteArray(env, (jsize)a1), 1);
    if (k == IDX(GetByteArrayRegion) || k == IDX(SetByteArrayRegion)) {
        jbyteArray a = (jbyteArray)obj_get(a1);
        uint32_t buf = arg(cpu, 4);
        if (k == IDX(GetByteArrayRegion)) (*env)->GetByteArrayRegion(env, a, (jsize)a2, (jsize)a3, (jbyte *)(bcr_arena + buf));
        else (*env)->SetByteArrayRegion(env, a, (jsize)a2, (jsize)a3, (const jbyte *)(bcr_arena + buf));
        clear_exc(env, "ByteArrayRegion");
        return 0;
    }
    if (k == IDX(GetByteArrayElements)) {
        jbyteArray a = (jbyteArray)obj_get(a1);
        if (!a) return 0;
        jsize n = (*env)->GetArrayLength(env, a);
        uint32_t g = bcr_guest_malloc(n ? (uint32_t)n : 1u);
        if (g && n) (*env)->GetByteArrayRegion(env, a, 0, n, (jbyte *)(bcr_arena + g));
        if (a2) bcr_st8(bcr_arena, a2, 1);
        return g;
    }
    if (k == IDX(ReleaseByteArrayElements)) {
        jbyteArray a = (jbyteArray)obj_get(a1);
        if (a && a2 && a3 != JNI_ABORT) {
            jsize n = (*env)->GetArrayLength(env, a);
            (*env)->SetByteArrayRegion(env, a, 0, n, (const jbyte *)(bcr_arena + a2));
        }
        if (a2 && a3 != JNI_COMMIT) bcr_guest_free(a2);
        return 0;
    }
    JLOGE("unimplemented JNIEnv slot %d called (r1=%08x r2=%08x r3=%08x)", k, a1, a2, a3);
    return 0;
}

static uint32_t vm_adapter(BCRCpu *cpu, void *cookie) {
    int k = (int)((int *)cookie - g_slot_id) - CB_VM_BASE;
    uint32_t a1 = arg(cpu, 1);
    if (k == VIDX(AttachCurrentThread) || k == VIDX(AttachCurrentThreadAsDaemon) || k == VIDX(GetEnv)) {
        if (!host_env()) return (uint32_t)JNI_ERR;
        if (a1) bcr_st32(bcr_arena, a1, g_guest_env);
        return JNI_OK;
    }
    if (k == VIDX(DetachCurrentThread)) return JNI_OK; /* the host thread detaches at exit */
    JLOGE("unimplemented JavaVM slot %d", k);
    return (uint32_t)JNI_ERR;
}

/* builds the fake VM/env and runs the engine's own JNI_OnLoad (stores them in its globals) */
void bcr_port64_jni_onload(void *vm) {
    if (!vm || g_vm) return;
    g_vm = (JavaVM *)vm;
    pthread_key_create(&g_detach_key, detach_thread);
    JNIEnv *env = host_env();
    if (env) {
        jclass c = (*env)->FindClass(env, "com/ext/networkplugin/NetworkManager");
        if (c) { g_netmgr = (jclass)(*env)->NewGlobalRef(env, c); (*env)->DeleteLocalRef(env, c); }
        clear_exc(env, "NetworkManager lookup");
    }
    uint32_t envtab = bcr_guest_malloc((uint32_t)ENV_SLOTS * 4u), vmtab = bcr_guest_malloc((uint32_t)VM_SLOTS * 4u);
    g_guest_env = bcr_guest_malloc(16);
    g_guest_vm = bcr_guest_malloc(16);
    for (int i = 0; i < ENV_SLOTS; i++)
        bcr_st32(bcr_arena, envtab + 4u * (uint32_t)i, bcr_register_callback(CB_ENV_BASE + i, &g_slot_id[CB_ENV_BASE + i], env_adapter));
    for (int i = 0; i < VM_SLOTS; i++)
        bcr_st32(bcr_arena, vmtab + 4u * (uint32_t)i, bcr_register_callback(CB_VM_BASE + i, &g_slot_id[CB_VM_BASE + i], vm_adapter));
    bcr_st32(bcr_arena, g_guest_env, envtab);
    bcr_st32(bcr_arena, g_guest_vm, vmtab);
    uint32_t onload = bcr_export_addr("JNI_OnLoad");
    uint32_t args[2] = { g_guest_vm, 0 };
    uint32_t ver = onload ? bcr_call_rva_u32(onload, args, 2) : 0;
    JLOGI("JNI bridge ready: %d env slots, NetworkManager %s, guest JNI_OnLoad -> 0x%x",
          ENV_SLOTS, g_netmgr ? "found" : "MISSING", ver);
}

#else
void bcr_port64_jni_onload(void *vm) { (void)vm; }
#endif
