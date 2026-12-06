// armhost - JNI bridge.
//
// The guest libraries call through JNIEnv and JavaVM, which are structs of
// function pointers. Those pointers must be guest addresses, so every slot is a
// thunk whose name carries the slot number ("jni:6", "vm:4"); dispatch decodes
// the name and runs the matching host handler.
//
// On a device the handlers forward to the real JNIEnv that loaded libarmhost.
// For the WSL test harness they record what the guest asks for, which is how we
// find out what a library actually needs.

#include "armjni.h"
#include "emu.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "alog.h"

// Round 141: logcat and the pullable file get the same record (alog.c).
#define LOGE(...) armhost_log(ANDROID_LOG_ERROR, "armjni", __VA_ARGS__)
#define LOGI(...) armhost_log(ANDROID_LOG_INFO, "armjni", __VA_ARGS__)

#define JNI_ENV_SLOTS 240
#define JNI_VM_SLOTS  8

// Placement inside the data page (see hostlibc.c). These are offsets from the
// JNI block base, which already includes D_JNI.
#define D_JNI        0x2000
#define ENV_STRUCT   0x000
#define VM_STRUCT    0x010
#define ENV_TABLE    0x100
#define VM_TABLE     (0x100 + JNI_ENV_SLOTS * 4)

static jni_stats g_stats;

// Round 136: a JNIEnv slot is answered by the real ART environment, so the host
// thread is inside Java for as long as the call takes - and until this round it
// was inside Java **holding the global execution lock**, because the dispatch runs
// in a Unicorn code hook, i.e. inside uc_emu_start(), which took the lock in
// emu_call_cpu(). That is a defect of the same class as rounds 126/128: a Java
// method that needs another guest thread (a class initialiser, a monitor, or a
// native registered by the app, which re-enters the emulator) waits for a lock
// that only the waiting thread could release. Round 135's 78 s freeze in
// `thunk:jni:62` is exactly that shape. The dispatch therefore drops the lock for
// its duration, like sigsuspend/sem_wait/nanosleep already do, and takes it back
// before returning to the hook.
//
// The wall clock per slot is kept (calls, total ms, max ms) so one call that
// takes seconds is visible in the 4 s dump whether or not the >2 s host-call
// watchdog catches it.
static uint64_t jni_slot_calls_[JNI_ENV_SLOTS];
static uint64_t jni_slot_total_us_[JNI_ENV_SLOTS];
static uint64_t jni_slot_max_us_[JNI_ENV_SLOTS];
static uint64_t jni_slots_total_calls_;
static uint64_t jni_slots_total_us_;
static int jni_lock_logged_;

int arm_jni_time_dump(char *buf, int cap) {
    int idx[8], shown = 0, distinct = 0;
    if (!buf || cap < 16) return 0;
    for (int i = 0; i < JNI_ENV_SLOTS; i++) {
        if (!jni_slot_calls_[i]) continue;
        distinct++;
        if (shown == 8 && jni_slot_total_us_[i] <= jni_slot_total_us_[idx[shown - 1]])
            continue;
        int pos = shown < 8 ? shown : 7;
        while (pos > 0 && jni_slot_total_us_[idx[pos - 1]] < jni_slot_total_us_[i]) {
            idx[pos] = idx[pos - 1];
            pos--;
        }
        idx[pos] = i;
        if (shown < 8) shown++;
    }
    int off = snprintf(buf, (size_t)cap, "%llu calls in %d slots, %llu ms |",
                       (unsigned long long)jni_slots_total_calls_, distinct,
                       (unsigned long long)(jni_slots_total_us_ / 1000));
    for (int i = 0; i < shown && off < cap - 56; i++) {
        int k = idx[i];
        off += snprintf(buf + off, (size_t)(cap - off),
                        " %d=%llums/%llu(max %llums)", k,
                        (unsigned long long)(jni_slot_total_us_[k] / 1000),
                        (unsigned long long)jni_slot_calls_[k],
                        (unsigned long long)(jni_slot_max_us_[k] / 1000));
    }
    return distinct;
}

// Natives registered by the guest, so a test (or the Java side) can call them.
#define MAX_NATIVES 128
static struct { char name[64]; uint32_t fn; } g_natives[MAX_NATIVES];
static int g_nnative;

uint32_t arm_jni_find_native(const char *name) {
    for (int i = 0; i < g_nnative; i++)
        if (!strcmp(g_natives[i].name, name)) return g_natives[i].fn;
    return 0;
}

static uint32_t data_base_local(emu *e) { (void)e; return EMU_DATA_BASE; }

static uint32_t fake_object(emu *e) {
    // A non-null, guest-addressable stand-in for a class or string reference.
    return emu_alloc(e, 16);
}

// --- handlers -------------------------------------------------------------

static uint32_t j_env_get_version(emu *e) { (void)e; return 0x00010006u; }

static uint32_t j_env_find_class(emu *e) {
    emu_cpu *c = armhost_cpu;
    const char *name = (const char *)(uintptr_t)c->arg[1];
    g_stats.find_class_calls++;
    g_stats.last_slot = 6;
    if (name) {
        snprintf(g_stats.last_class, sizeof g_stats.last_class, "%s", name);
        LOGI("FindClass(\"%s\")", name);
    }
    return fake_object(e);
}

static uint32_t j_env_register_natives(emu *e) {
    emu_cpu *c = armhost_cpu;
    uint32_t n = c->arg[3];
    g_stats.register_natives_calls++;
    LOGI("RegisterNatives(class=%#x, methods=%#x, count=%u)",
         c->arg[1], c->arg[2], n);
    // Record the names of the natives being registered; this is how we learn
    // which Java entry points a library expects.
    for (uint32_t i = 0; i < n && i < 64; i++) {
        // JNINativeMethod is { const char* name; const char* signature;
        // void* fnPtr; } with 32-bit members, so every field must be read as a
        // 32-bit word: reading a pointer directly would take 8 bytes.
        uint32_t entry = c->arg[2] + i * 12;
        const char *nm = (const char *)(uintptr_t)*(const uint32_t *)(uintptr_t)(entry + 0);
        const char *sig = (const char *)(uintptr_t)*(const uint32_t *)(uintptr_t)(entry + 4);
        uint32_t fn = *(const uint32_t *)(uintptr_t)(entry + 8);
        if (nm) {
            LOGI("  native %u: %s%s -> %#x", i, nm, sig ? sig : "?", fn);
            if (g_nnative < MAX_NATIVES) {
                snprintf(g_natives[g_nnative].name, sizeof g_natives[0].name,
                         "%s", nm);
                g_natives[g_nnative].fn = fn;
                g_nnative++;
            }
        }
    }
    // Repeat the registration with the real ART for the signatures the bridge
    // can forward: without this the JVM has no implementation for the method and
    // throws UnsatisfiedLinkError on the first Java call into the guest (which
    // is fatal, because it happens on the UI thread).
    jnibridge_after_register(c->arg[1], c->arg[2], n);
    return 0;
}

static uint32_t j_env_get_java_vm(emu *e) {
    emu_cpu *c = armhost_cpu;
    if (c->arg[1]) *(uint32_t *)(uintptr_t)c->arg[1] = data_base_local(e) + D_JNI + VM_STRUCT;
    return 0;
}

static uint32_t j_env_new_string_utf(emu *e) {
    // A Java string is opaque to the guest, so the copy in guest memory is the
    // string: GetStringUTFChars can hand it straight back.
    const char *s = (const char *)(uintptr_t)armhost_cpu->arg[1];
    if (!s) return 0;
    size_t n = strlen(s) + 1;
    uint32_t p = emu_alloc(e, (uint32_t)n);
    if (!p) return 0;
    memcpy((void *)(uintptr_t)p, s, n);
    return p;
}

static uint32_t j_env_get_string_utflen(emu *e) {
    emu_cpu *c = armhost_cpu;
    const char *s = (const char *)(uintptr_t)c->arg[1];
    (void)e;
    return s ? (uint32_t)strlen(s) : 0;
}

static uint32_t j_env_get_string_utfchars(emu *e) {
    emu_cpu *c = armhost_cpu;
    (void)e;
    LOGE("GetStringUTFChars fallback: handle %#x (returns it unchanged)", c->arg[1]);
    return c->arg[1];   // the guest string is already a host pointer
}

static uint32_t j_env_ret0(emu *e) { (void)e; return 0; }
// ExceptionCheck returns JNI_FALSE when nothing is pending. Getting this
// backwards makes every JNI call look like it failed.
static uint32_t j_env_no_exception(emu *e) { (void)e; return 0; }
static uint32_t j_env_passthrough(emu *e) { (void)e; return armhost_cpu->arg[1]; }
static uint32_t j_env_same(emu *e) {
    emu_cpu *c = armhost_cpu;
    (void)e;
    return c->arg[1] == c->arg[2] ? 1 : 0;
}

// Round 131: a census instead of a one-shot log. Every hit on a slot the bridge
// could not answer is counted; the thread dump prints the top 16 with counts, so
// one capture shows every remaining gap and how often it was reached - a one-shot
// line per slot cannot tell "hit once during init" from "hit every frame".
static uint64_t g_slot_hits[JNI_ENV_SLOTS];
static uint64_t g_slot_hits_total;
static int g_slot_hits_distinct;
static unsigned char g_slot_hits_seen[JNI_ENV_SLOTS];

static void j_env_unknown(int slot) {
    if (slot < 0 || slot >= JNI_ENV_SLOTS) return;
    g_slot_hits[slot]++;
    g_slot_hits_total++;
    g_stats.other_calls++;
    g_stats.last_slot = slot;
    if (!g_slot_hits_seen[slot]) {
        // Keep the first-hit line: it marks when in the run the gap was reached.
        g_slot_hits_seen[slot] = 1;
        g_slot_hits_distinct++;
        LOGE("unimplemented JNIEnv slot %d", slot);
    }
}

int arm_jni_slot_census(char *buf, int cap) {
    int idx[16], shown = 0;
    if (!buf || cap < 8) return g_slot_hits_distinct;
    for (int i = 0; i < JNI_ENV_SLOTS; i++) {
        if (!g_slot_hits[i]) continue;
        if (shown == 16 && g_slot_hits[i] <= g_slot_hits[idx[shown - 1]]) continue;
        int pos = shown < 16 ? shown : 15;
        while (pos > 0 && g_slot_hits[idx[pos - 1]] < g_slot_hits[i]) {
            idx[pos] = idx[pos - 1];
            pos--;
        }
        idx[pos] = i;
        if (shown < 16) shown++;
    }
    int off = 0;
    if (!shown) off += snprintf(buf + off, (size_t)(cap - off), "(none)");
    for (int i = 0; i < shown && off < cap - 24; i++)
        off += snprintf(buf + off, (size_t)(cap - off), "%s%d=%llu", i ? " " : "",
                        idx[i], (unsigned long long)g_slot_hits[idx[i]]);
    return g_slot_hits_distinct;
}

uint64_t arm_jni_slot_total(void) { return g_slot_hits_total; }

static uint32_t j_dispatch_env(emu *e, int slot) {
    // Slots the bridge can satisfy with the real JNIEnv should go there first;
    // the local fallbacks below return objects the Java side cannot use.
    // Round 153: 19/20 (Push/PopLocalFrame) and 27 (AllocObject) were answered
    // here and never reached the bridge - 19/20 returned success without touching
    // ART or the handle ledger, and 27 returned the *class* handle as if it were
    // a new instance. Both are the bridge's job now; the local cases stay as the
    // fallback for a run without a Java side.
    if ((slot == 6 || slot == 31 || slot == 33 || slot == 34 || slot == 167 ||
         slot == 168 || slot == 169 || slot == 170 || slot == 32 || slot == 35 || slot == 29 || slot == 21 || slot == 22 || slot == 23 || slot == 24 || slot == 25 || slot == 113 ||
         slot == 19 || slot == 20 || slot == 27) &&
        jnibridge_dispatch(e, slot))
        return armhost_cpu->ret;
    switch (slot) {
        case 4:   return j_env_get_version(e);
        case 19:  return 0;                         // PushLocalFrame: success
        case 20:  return armhost_cpu->arg[1];       // PopLocalFrame(result)        case 6:   return j_env_find_class(e);
        case 15:  return j_env_ret0(e);             // ExceptionOccurred
        case 16:  return j_env_ret0(e);             // ExceptionDescribe
        case 17:  return j_env_ret0(e);             // ExceptionClear
        case 21:  return j_env_passthrough(e);      // NewGlobalRef
        case 22:  return j_env_ret0(e);             // DeleteGlobalRef
        case 23:  return j_env_ret0(e);             // DeleteLocalRef
        case 24:  return j_env_same(e);             // IsSameObject
        case 27:  return j_env_passthrough(e);      // AllocObject (see the bridge)
        case 31:  return j_env_ret0(e);             // GetObjectClass
        case 167: return j_env_new_string_utf(e);   // NewStringUTF
        case 168: return j_env_get_string_utflen(e);
        case 169: return j_env_get_string_utfchars(e);
        case 170: return j_env_ret0(e);             // ReleaseStringUTFChars
        case 215: return j_env_register_natives(e);
        case 219: return j_env_get_java_vm(e);
        case 228: return j_env_no_exception(e);        // ExceptionCheck
        default:
            // Fall through to the real JNIEnv when the bridge is active.
            if (jnibridge_dispatch(e, slot)) return armhost_cpu->ret;
            j_env_unknown(slot);
            return 0;
    }
}

static uint32_t j_dispatch_vm(emu *e, int slot) {
    emu_cpu *c = armhost_cpu;
    switch (slot) {
        case 3:   // DestroyJavaVM
        case 5:   // DetachCurrentThread
            return 0;
        case 4:   // AttachCurrentThread(vm, void **penv, void *args)
        case 6:   // GetEnv(vm, void **penv, jint version)
        case 7:   // AttachCurrentThreadAsDaemon
            if (c->arg[1]) *(uint32_t *)(uintptr_t)c->arg[1] = arm_jni_env(e);
            return 0;
        default:
            g_stats.other_calls++;
            LOGE("JavaVM slot %d (not implemented)", slot);
            return 0;
    }
}

// --- construction ---------------------------------------------------------

// Creates the guest-side JNIEnv / JavaVM objects and returns their addresses.
uint32_t arm_jni_env(emu *e) {
    uint32_t base = data_base_local(e) + D_JNI;
    uint32_t *env_table = (uint32_t *)(uintptr_t)(base + ENV_TABLE);
    uint32_t *vm_table = (uint32_t *)(uintptr_t)(base + VM_TABLE);

    char name[32];
    for (int i = 0; i < JNI_ENV_SLOTS; i++) {
        snprintf(name, sizeof name, "jni:%d", i);
        env_table[i] = thunk_get(&e->thunks, name);
    }
    for (int i = 0; i < JNI_VM_SLOTS; i++) {
        snprintf(name, sizeof name, "vm:%d", i);
        vm_table[i] = thunk_get(&e->thunks, name);
    }
    // JNIEnv { const JNINativeInterface* functions; }
    *(uint32_t *)(uintptr_t)(base + ENV_STRUCT) = base + ENV_TABLE;
    *(uint32_t *)(uintptr_t)(base + VM_STRUCT) = base + VM_TABLE;
    return base + ENV_STRUCT;
}

uint32_t arm_jni_vm(emu *e) {
    // VM_STRUCT already includes D_JNI.
    return data_base_local(e) + D_JNI + VM_STRUCT;
}

jni_stats *arm_jni_stats(void) { return &g_stats; }

// Overridden by the APK's jnibridge.c, which knows the real JNIEnv. Weak so the
// emulator also links on hosts that have no Java side at all.
__attribute__((weak)) int jnibridge_dispatch(emu *e, int slot) {
    (void)e;
    (void)slot;
    return 0;
}

// Round 153: the reference ledger lives with the real JNIEnv (jnibridge.c). Weak
// here for the same reason as jnibridge_dispatch, and called through this wrapper
// so emu.c never needs the APK's symbol.
__attribute__((weak)) int jnibridge_ref_dump(char *buf, int cap) {
    (void)buf;
    (void)cap;
    return 0;
}

int arm_jni_ref_dump(char *buf, int cap) { return jnibridge_ref_dump(buf, cap); }

// Round 154: the ByteBuffer staging cache, same weak-wrapper pattern.
__attribute__((weak)) void jnibridge_buffer_dump(char *buf, int cap) {
    (void)buf;
    (void)cap;
}

void arm_jni_buffer_dump(char *buf, int cap) { jnibridge_buffer_dump(buf, cap); }

// Called from host_call for every import; returns 1 when it handled the name.
int arm_jni_dispatch(emu *e, const char *name) {
    if (!strncmp(name, "jni:", 4)) {
        int slot = atoi(name + 4);
        struct timespec t0, t1;
        clock_gettime(CLOCK_MONOTONIC, &t0);
        if (slot == 62 && jni_lock_logged_ < 4) {
            // The measurement the lock question needs: this dispatch is reached
            // with the execution lock already held at this depth, and it is
            // released again around the ART call below.
            jni_lock_logged_++;
            LOGE("jni dispatch slot 62 (CallVoidMethodV): called with the execution "
                 "lock held at depth %d -> releasing it around the ART call",
                 emu_exec_depth());
        }
        emu_exec_suspend();
        armhost_cpu->ret = j_dispatch_env(e, slot);
        emu_exec_resume();
        clock_gettime(CLOCK_MONOTONIC, &t1);
        long us = (long)((t1.tv_sec - t0.tv_sec) * 1000000L +
                         (t1.tv_nsec - t0.tv_nsec) / 1000L);
        if (us < 0) us = 0;
        if (slot >= 0 && slot < JNI_ENV_SLOTS) {
            jni_slot_calls_[slot]++;
            jni_slot_total_us_[slot] += (uint64_t)us;
            if ((uint64_t)us > jni_slot_max_us_[slot])
                jni_slot_max_us_[slot] = (uint64_t)us;
        }
        jni_slots_total_calls_++;
        jni_slots_total_us_ += (uint64_t)us;
        return 1;
    }
    if (!strncmp(name, "vm:", 3)) {
        armhost_cpu->ret = j_dispatch_vm(e, atoi(name + 3));
        return 1;
    }
    return 0;
}
