// armhost - Java <-> guest native binding.
//
// ART resolves a native method to a function pointer in the library that
// System.loadLibrary() loaded. The implementations live in the 32-bit guest, so
// this file registers host trampolines on the real JNIEnv: when Java calls the
// method, the trampoline hands the call to the guest.
//
// Java objects cannot simply be passed to 32-bit code (they are 64-bit
// pointers), so they travel as handles from a table, exactly like the EGL ones.

#include <jni.h>
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>

#include <android/log.h>

#include "armjni.h"
#include "emu.h"
#include "alog.h"

// Round 155: monotonic milliseconds for the response-path timing lines (the
// UnityWebRequest natives are the ones the HTTP reply is delivered through, so
// their enter/exit pair brackets the guest's own delivery work).
static int64_t now_ms_bridged(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

#define TAG "armbridge"
// Round 141: logcat and the pullable file get the same record (alog.c).
#define LOGI(...) armhost_log(ANDROID_LOG_INFO, TAG, __VA_ARGS__)
#define LOGE(...) armhost_log(ANDROID_LOG_ERROR, TAG, __VA_ARGS__)

// The reference / id / class tables below are reached from several guest
// threads now that JNI dispatch does not hold the execution lock, so every
// access is serialised by this lock. It is recursive because id_to_guest_sig()
// calls id_to_guest_named() which calls id_to_guest(), and it is *never* held
// across an ART call (holding it there would re-create the serialisation the
// release exists to remove - and the deadlock with it).
static pthread_mutex_t g_tbl_lock;
static pthread_once_t g_tbl_once = PTHREAD_ONCE_INIT;
static void g_tbl_init(void) {
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&g_tbl_lock, &a);
    pthread_mutexattr_destroy(&a);
}
static void tbl_lock(void) { pthread_once(&g_tbl_once, g_tbl_init); pthread_mutex_lock(&g_tbl_lock); }
static void tbl_unlock(void) { pthread_mutex_unlock(&g_tbl_lock); }


// --- the reference ledger (round 153) ---------------------------------------
//
// Every reference the guest can hold is one row here, and the row says which JNI
// call minted it (slot + guest pc), which call last translated it, how many
// guest-owned claims are outstanding, and which call released the last one.
//
// Round 152 ended with ART aborting the process ~2 s after the PlayFab login:
//
//   JNI DETECTED ERROR IN APPLICATION: JNI ERROR (app bug): jobject is an
//   invalid global reference: 0x2035e (deleted reference at index 4122 in a
//   table of size 1378)
//
// and blamed a reference lifetime defect. The ledger says otherwise: 0x2035e is
// handle 862, and the run's own log shows it minted 2 ms before the abort by
// `NewByteArray(len=14)` - a *fresh* handle handed to ART untranslated, in a
// jvalue, because sig_to_jvalues() marshalled an array parameter (`[B`) as a
// jint instead of a reference (fixed there). Nothing in this table can go stale:
// the ART global is never deleted and a handle value is never reused, so the
// "deleted reference" was not one of ours at all.
//
// The ledger's job is therefore to make that traceable in one capture:
//   * creation logs the JNI slot and guest pc that minted the handle,
//   * ref_from_guest() logs a handle it has never seen, and a use *after* the
//     last claim was released (with created-by / released-by / used-by),
//   * ref_to_guest_ex() refuses a value that is handle-shaped (the guest's own
//     handle arriving where ART expects a jobject) instead of letting ART abort.
//
// What the ledger then *measured* decides the delete policy. The table dedupes
// by object, so one handle stands for every owner of that object, and a guest
// DeleteLocalRef/DeleteGlobalRef/PopLocalFrame cannot say which owner it means.
// Making a release invalidate the handle was tried first, and the capture showed
// the guest using handles after its own deletes (29 events in 70 s:
// `0x20007 ... used by CallObjectMethod after DeleteGlobalRef released its last
// claim ... created by host, 37 uses`). Those are the game's cached classes and
// strings, which are globals in its own tables. So a release here removes a
// *claim* and is logged, but the handle and its ART global stay valid - which is
// the invariant this table must hold: a handle the guest still uses is never
// recycled. `use-after-release` in the dump counts exactly those events.
// Handles live at 0x7F000000 + index, not at 0x20000 + index. The low range is
// where ART's own references are: on this device NewGlobalRef returns values
// like 0x5686, then 0x20026, 0x20826 ... (one 32-byte global-table slot per new
// global, so the range 0x20000..0x22000 is reached after ~4000 globals). Guest
// handles and ART references sharing a numeric range made round 153's first
// capture refuse 85 *real* ART references as "guest handles" (`ref_to_guest(0x20046):
// this is a GUEST HANDLE`). 0x7F000000 is above anything ART's global table or
// method-id table reaches in this process and below the guest arena (0x80000000),
// so a value in [0x7F000000, 0x7F000000+REF_MAX) is unambiguously ours.
#define REF_MAX 65536              // handles 0x7f000000..0x7f00ffff
#define REF_HANDLE_BASE 0x7f000000u
#define REF_TRACE_CREATE 3000      // creation lines verbatim, then 1 in 64

typedef struct {
    jobject o;                     // the ART global this handle stands for
    uint32_t created_slot;         // JNI slot of the call that first minted it
    uint32_t created_pc;           // guest pc at that moment
    uint32_t last_slot, last_pc;   // the most recent ref_from_guest() use
    uint32_t released_slot, released_pc;   // the last claim's release
    uint32_t uses;                 // how often the guest translated it
    uint32_t claims;               // guest-owned claims outstanding
    uint32_t seq;                  // creation order (1-based)
    uint8_t released;              // 1 = last claim released, handle kept
    uint8_t uad_logged;            // this release has already been reported
} refrec;
static refrec g_refs[REF_MAX];
static int g_nrefs;

static uint64_t g_ref_seq, g_ref_claims, g_ref_created, g_ref_reused,
                g_ref_released, g_ref_resurrect, g_ref_unknown, g_ref_raw,
                g_ref_double_free, g_ref_frames, g_ref_pops, g_ref_pop_released,
                g_ref_uad, g_ref_untranslated, g_ref_last_release;

static _Thread_local int tl_slot = -1;     // the JNI slot being dispatched

static uint32_t cur_pc(void) {
    extern _Thread_local emu_cpu *armhost_cpu;
    return armhost_cpu ? armhost_cpu->pc : 0;
}

static const char *slot_name(int s) {
    switch (s) {
    case -1: return "host";
    case 6: return "FindClass";
    case 7: return "FromReflectedMethod";
    case 19: return "PushLocalFrame";
    case 20: return "PopLocalFrame";
    case 21: return "NewGlobalRef";
    case 22: return "DeleteGlobalRef";
    case 23: return "DeleteLocalRef";
    case 24: return "IsSameObject";
    case 25: return "NewLocalRef";
    case 27: return "AllocObject";
    case 28: return "NewObject";
    case 29: return "NewObjectV";
    case 30: return "NewObjectA";
    case 31: return "GetObjectClass";
    case 34: case 35: case 36: return "CallObjectMethod";
    case 95: return "GetObjectField";
    case 145: return "GetStaticObjectField";
    case 167: return "NewStringUTF";
    case 172: return "NewObjectArray";
    case 173: return "GetObjectArrayElement";
    case 175: case 176: case 177: case 178:
    case 179: case 180: case 181: case 182: return "NewArray";
    case 183: case 184: case 185: case 186:
    case 187: case 188: case 189: case 190: return "GetArrayElements";
    case 229: return "NewDirectByteBuffer";
    case 230: return "GetDirectBufferAddress";
    default: return "jni";
    }
}

// A value in the handle range is a guest handle, never an ART reference: ART's
// references are 64-bit host pointers, and a guest handle is 0x20000 + index.
static int handle_shaped(jobject o) {
    uintptr_t u = (uintptr_t)o;
    return u >= REF_HANDLE_BASE && u < REF_HANDLE_BASE + REF_MAX;
}

// PushLocalFrame/PopLocalFrame: the guest's own local frames. One *claim* is one
// outstanding guest-owned reference to a handle: ref_to_guest_ex() adds one each
// time it hands a handle out, DeleteGlobalRef/DeleteLocalRef remove one, and
// PopLocalFrame removes the claims this thread minted inside the frame it pops
// (a handle minted before the frame, or held by another thread, keeps its other
// claims and stays valid - what dedupe alone could not do).
#define REF_CLAIM_LOG 512
static _Thread_local struct { uint32_t h; } tl_claim[REF_CLAIM_LOG];
static _Thread_local int tl_claim_n;
static _Thread_local int tl_claim_lost;
#define REF_FRAME_MAX 16
static _Thread_local int tl_frame_mark[REF_FRAME_MAX];
static _Thread_local int tl_frame_cap[REF_FRAME_MAX];
static _Thread_local int tl_frame_depth;

static void ref_claim_note(uint32_t h) {
    if (tl_claim_lost) return;
    if (tl_claim_n >= REF_CLAIM_LOG) {
        // Keep tracking, but forget the oldest half and slide the frame marks so
        // a pop still releases the right window (nothing older can be released).
        const int drop = REF_CLAIM_LOG / 2;
        memmove(&tl_claim[0], &tl_claim[drop],
                (size_t)(REF_CLAIM_LOG - drop) * sizeof tl_claim[0]);
        tl_claim_n -= drop;
        for (int i = 0; i < tl_frame_depth; i++) {
            tl_frame_mark[i] -= drop;
            if (tl_frame_mark[i] < 0) tl_frame_mark[i] = 0;
        }
        if (g_ref_frames < 8)
            LOGI("claim log full: dropped the oldest %d claims (frame marks slid)",
                 drop);
    }
    tl_claim[tl_claim_n++].h = h;
}

// Takes one claim away. `by_pop` says the claim was released by PopLocalFrame,
// in which case the caller already found it in this thread's claim journal; a
// delete names the handle directly, so the journal entry is cleared here to keep
// a later pop from releasing the same claim twice.
static void ref_release(uint32_t h, int slot, uint32_t pc, int by_pop) {
    uint32_t idx = h - REF_HANDLE_BASE;
    if (!h) return;
    if (!by_pop) {
        for (int i = tl_claim_n - 1; i >= 0; i--)
            if (tl_claim[i].h == h) { tl_claim[i].h = 0; break; }
    }
    tbl_lock();
    if (h < REF_HANDLE_BASE || idx >= (uint32_t)g_nrefs || !g_refs[idx].o) {
        g_ref_unknown++;
        tbl_unlock();
        if (g_ref_unknown <= 32)
            LOGE("ref_release(%#x): not a handle minted here (slot %s(%d), pc "
                 "%#x) - ignored", h, slot_name(slot), slot, pc);
        return;
    }
    refrec *r = &g_refs[idx];
    if (!r->claims) {
        g_ref_double_free++;
        tbl_unlock();
        if (g_ref_double_free <= 32)
            LOGE("ref_release(%#x): no claim left to release (created by %s(%d) pc "
                 "%#x, last release by %s(%d) pc %#x); now released by %s(%d) pc "
                 "%#x - the handle stays valid",
                 h, slot_name((int)r->created_slot), (int)r->created_slot,
                 r->created_pc, slot_name((int)r->released_slot),
                 (int)r->released_slot, r->released_pc, slot_name(slot), slot, pc);
        return;
    }
    r->claims--;
    g_ref_released++;
    if (!r->claims) {
        // The last claim. The handle and its ART global stay: with one handle per
        // object, one owner's delete cannot invalidate a handle another owner
        // holds (measured: the guest does exactly that). The release is recorded
        // so a later use is reported as use-after-release.
        r->released = 1;
        r->uad_logged = 0;
        r->released_slot = (uint32_t)slot;
        r->released_pc = pc;
        g_ref_last_release++;
        if (g_ref_last_release <= 256)
            LOGI("ref -%#x: last claim released by %s(%d) pc %#x (created by "
                 "%s(%d) pc %#x, %u uses); handle and ART global kept",
                 h, slot_name(slot), slot, pc,
                 slot_name((int)r->created_slot), (int)r->created_slot,
                 r->created_pc, r->uses);
    }
    tbl_unlock();
}

// Every reference handed to the guest is promoted to a global and owned by this
// table. Local references belong to the JNI transition frame they were created
// in, so storing one and releasing it later aborts ART with "transition frame
// reference as local JNI reference" - which is exactly what happened before.
static uint32_t ref_to_guest_ex(JNIEnv *env, jobject o, int is_global) {
    if (!o) return 0;
    if (handle_shaped(o)) {
        // The guest's own handle arrived where ART expects a jobject. Handing it
        // over is what aborted ART in round 152; refuse it, name the caller, and
        // let the Java side see a null instead of the process dying.
        g_ref_raw++;
        if (g_ref_raw <= 32)
            LOGE("ref_to_guest(%#x): this is a GUEST HANDLE, not a jobject (slot "
                 "%s(%d), pc %#x, %s) - refusing, the guest sees null",
                 (uint32_t)(uintptr_t)o, slot_name(tl_slot), tl_slot, cur_pc(),
                 is_global ? "NewGlobalRef" : "hand-out");
        return 0;
    }
    tbl_lock();
    for (int i = 0; i < g_nrefs; i++)
        if (g_refs[i].o && (*env)->IsSameObject(env, g_refs[i].o, o)) {
            uint32_t h = REF_HANDLE_BASE + (uint32_t)i;
            g_refs[i].claims++;
            g_ref_claims++;
            g_ref_reused++;
            if (g_refs[i].released) {
                // Re-handed to the guest after the last claim was released: the
                // guest still means it. Count it, drop the release marker.
                g_ref_resurrect++;
                g_refs[i].released = 0;
            }
            tbl_unlock();
            ref_claim_note(h);
            return h;
        }
    if (g_nrefs >= REF_MAX) {
        tbl_unlock();
        LOGE("reference table full (%d); the guest gets a null reference", REF_MAX);
        return 0;
    }
    refrec *r = &g_refs[g_nrefs];
    memset(r, 0, sizeof *r);
    r->o = (*env)->NewGlobalRef(env, o);
    r->created_slot = (uint32_t)tl_slot;
    r->created_pc = cur_pc();
    r->claims = 1;
    r->seq = ++g_ref_seq;
    uint32_t h = REF_HANDLE_BASE + (uint32_t)g_nrefs;
    g_nrefs++;
    g_ref_claims++;
    g_ref_created++;
    tbl_unlock();
    ref_claim_note(h);
    // A reference the guest cannot translate is the shape of every reference bug
    // in this bridge, so the mint is in the log with the caller that asked for it.
    if (g_ref_created <= REF_TRACE_CREATE || (g_ref_created % 64) == 0)
        LOGI("ref +%#x (#%u %s) by %s(%d) pc %#x (art %p)%s", h, (unsigned)g_nrefs,
             is_global ? "global" : "hand-out", slot_name(tl_slot), tl_slot,
             r->created_pc, (void *)r->o,
             (g_ref_created == REF_TRACE_CREATE) ?
                 " [further mints sampled 1/64]" : "");
    return h;
}

static uint32_t ref_to_guest(JNIEnv *env, jobject o) {
    return ref_to_guest_ex(env, o, 0);
}

jobject ref_from_guest(JNIEnv *env, uint32_t h) {
    (void)env;
    if (!h) return 0;
    uint32_t idx = h - REF_HANDLE_BASE;
    tbl_lock();
    if (h < REF_HANDLE_BASE || idx >= (uint32_t)g_nrefs) {
        g_ref_unknown++;
        tbl_unlock();
        if (g_ref_unknown <= 32)
            LOGE("ref_from_guest(%#x): never minted here (slot %s(%d), pc %#x, "
                 "%d handles) - returning null", h, slot_name(tl_slot), tl_slot,
                 cur_pc(), g_nrefs);
        return 0;
    }
    refrec *r = &g_refs[idx];
    jobject o = r->o;
    if (!o) {
        g_ref_unknown++;
        tbl_unlock();
        return 0;
    }
    r->uses++;
    r->last_slot = (uint32_t)tl_slot;
    r->last_pc = cur_pc();
    if (r->released) {
        // The guest is using a handle whose last claim an owner released. The ART
        // global is still valid (this table never deletes one and never reuses a
        // handle value), so answer with the object and count the event once per
        // release: it measures how often the guest's deletes and the deduped
        // handles disagree, it is not a failure.
        g_ref_uad++;
        r->released = 0;
        r->claims++;
        if (!r->uad_logged) {
            r->uad_logged = 1;
            if (g_ref_uad <= 64)
                LOGE("use-after-release: handle %#x used by %s(%d) pc %#x after "
                     "%s(%d) pc %#x released its last claim (created by %s(%d) pc "
                     "%#x, %u uses) - kept valid, re-acquired", h,
                     slot_name(tl_slot), tl_slot, cur_pc(),
                     slot_name((int)r->released_slot), (int)r->released_slot,
                     r->released_pc, slot_name((int)r->created_slot),
                     (int)r->created_slot, r->created_pc, r->uses);
        }
    }
    tbl_unlock();
    return o;
}

// An argument word that should be a reference but is not a handle minted here:
// this is how the round-152 abort would have been caught at the call that caused
// it. A word that is a *guest handle* is refused by ref_to_guest_ex() instead.
static void ref_note_untranslated(uint32_t word, const char *sig, int arg,
                                  int word_idx) {
    g_ref_untranslated++;
    if (g_ref_untranslated <= 32)
        LOGE("argument %d (word %d) of %s is not a handle minted here: %#x (slot "
             "%s(%d), pc %#x) - passing null", arg, word_idx, sig ? sig : "?", word,
             slot_name(tl_slot), tl_slot, cur_pc());
}

// The 4 s dump's ledger row.
int jnibridge_ref_dump(char *buf, int cap) {
    if (!buf || cap < 32) return 0;
    int with_claim = 0, released = 0;
    uint32_t maxuses = 0, maxh = 0;
    uint64_t claims = 0;
    tbl_lock();
    for (int i = 0; i < g_nrefs; i++) {
        if (g_refs[i].claims) with_claim++;
        if (g_refs[i].released) released++;
        claims += g_refs[i].claims;
        if (g_refs[i].uses > maxuses) maxuses = g_refs[i].uses;
        maxh = REF_HANDLE_BASE + (uint32_t)i;
    }
    uint64_t created = g_ref_created, reused = g_ref_reused;
    uint64_t rel_claims = g_ref_released, lastrel = g_ref_last_release;
    uint64_t resurrect = g_ref_resurrect;
    uint64_t unknown = g_ref_unknown, raw = g_ref_raw, dbl = g_ref_double_free;
    uint64_t uad = g_ref_uad, untr = g_ref_untranslated;
    uint64_t frames = g_ref_frames, pops = g_ref_pops, poprel = g_ref_pop_released;
    int nrefs = g_nrefs;
    tbl_unlock();
    snprintf(buf, (size_t)cap,
             "%d handles 0x%x..0x%x (%d with a claim, %d released-now, %llu "
             "claims) minted=%llu reused=%llu released-claims=%llu "
             "last-claim-releases=%llu re-hand-outs=%llu | unknown=%llu "
             "raw-handle-refused=%llu release-of-empty=%llu use-after-release=%llu "
             "untranslated-args=%llu | frames push=%llu pop=%llu "
             "claims-released-by-pop=%llu | hottest handle used %u times",
             nrefs, nrefs ? REF_HANDLE_BASE : 0, maxh, with_claim, released,
             (unsigned long long)claims, (unsigned long long)created,
             (unsigned long long)reused, (unsigned long long)rel_claims,
             (unsigned long long)lastrel, (unsigned long long)resurrect,
             (unsigned long long)unknown, (unsigned long long)raw,
             (unsigned long long)dbl, (unsigned long long)uad,
             (unsigned long long)untr, (unsigned long long)frames,
             (unsigned long long)pops, (unsigned long long)poprel, maxuses);
    return nrefs;
}

// Method and field IDs are host pointers too, so they get their own table.
#define ID_MAX 1024// The signature is what makes argument marshalling possible: a guest va_list is
// only a row of words, so without it an int would be handed to ART where it
// expects a reference (and the call silently returns null).
static struct { uint32_t h; void *id; char name[128], sig[128]; } g_ids[ID_MAX];
static int g_nids;

static uint32_t id_to_guest(void *id) {
    if (!id) return 0;
    tbl_lock();
    for (int i = 0; i < g_nids; i++)
        if (g_ids[i].id == id) {
            uint32_t h = g_ids[i].h;
            tbl_unlock();
            return h;
        }
    if (g_nids >= ID_MAX) {
        tbl_unlock();
        LOGE("method id table full (%d)", ID_MAX);
        return 0;
    }
    g_ids[g_nids].id = id;
    g_ids[g_nids].h = 0x00040000u + (uint32_t)g_nids;
    uint32_t h = g_ids[g_nids++].h;
    tbl_unlock();
    return h;
}

// Round 136: these two return a *copy* in thread-local storage. Returning a
// pointer into the table let another thread rewrite the name (id_to_guest_named)
// while the caller was formatting a log line or, worse, while the call itself was
// being made - another consequence of having more than one thread in this bridge.
static const char *id_name(uint32_t h) {
    static _Thread_local char out[128];
    snprintf(out, sizeof out, "?");
    tbl_lock();
    for (int i = 0; i < g_nids; i++)
        if (g_ids[i].h == h) { snprintf(out, sizeof out, "%s", g_ids[i].name); break; }
    tbl_unlock();
    return out;
}

static const char *id_sig(uint32_t h) {
    static _Thread_local char out[128];
    out[0] = 0;
    tbl_lock();
    for (int i = 0; i < g_nids; i++)
        if (g_ids[i].h == h) { snprintf(out, sizeof out, "%s", g_ids[i].sig); break; }
    tbl_unlock();
    return out;
}

static uint32_t id_to_guest_named(void *id, const char *name) {
    uint32_t h = id_to_guest(id);
    if (h) {
        tbl_lock();
        for (int i = 0; i < g_nids; i++)
            if (g_ids[i].h == h && name)
                snprintf(g_ids[i].name, sizeof g_ids[i].name, "%s", name);
        tbl_unlock();
    }
    return h;
}

static uint32_t id_to_guest_sig(void *id, const char *name, const char *sig) {
    uint32_t h = id_to_guest_named(id, name);
    if (h && sig) {
        tbl_lock();
        for (int i = 0; i < g_nids; i++)
            if (g_ids[i].h == h)
                snprintf(g_ids[i].sig, sizeof g_ids[i].sig, "%s", sig);
        tbl_unlock();
    }
    return h;
}


static void *id_from_guest(uint32_t h) {
    void *out = 0;
    tbl_lock();
    for (int i = 0; i < g_nids; i++)
        if (g_ids[i].h == h) { out = g_ids[i].id; break; }
    tbl_unlock();
    return out;
}

// ---------------------------------------------------------------------------
// Round 143: the signature of an id that came from a reflected java.lang.reflect
// .Method.
//
// FromReflectedMethod only yields a real jmethodID; JNI has no way to ask an id
// for its signature, so such an id used to be stored with an empty one. Every
// Call<Type>Method through it then marshalled *zero* arguments - sig_to_jvalues
// with an empty signature fills no jvalue at all, so ART received a row of nulls
// where the method's parameters were. Measured 2026-11-08 03:03:01.378:
//
//     call return type: signature has no usable return type (EMPTY); falling back
//       to the call slot's family
//      threw java.lang.NullPointerException
//
// and 11 ms later the guest dereferenced the null it got back
// (`unmapped read at 0 (size 4) pc=0x91a13e80`), which aborted the frame inside
// nativeRender, left Unity's "PlayerLoop called recursively" flag set and turned
// the rest of the run into 94,886 empty frames with no GL at all.
//
// The signature is rebuilt from the Method object itself (getName,
// getParameterTypes, getReturnType), which is what a Method *is*.
static int desc_append(const char *cname, char *out, int off, int n) {
    if (!cname || !*cname) return off;
    if (cname[0] == '[') {
        // Class.getName() of an array is already a descriptor ("[I",
        // "[[Ljava.lang.String;"), with '.' where a descriptor has '/'.
        for (const char *p = cname; *p && off < n - 1; p++)
            out[off++] = (*p == '.') ? '/' : *p;
        return off;
    }
    static const struct { const char *nm; char d; } prim[] = {
        { "void", 'V' }, { "boolean", 'Z' }, { "byte", 'B' }, { "char", 'C' },
        { "short", 'S' }, { "int", 'I' }, { "long", 'J' }, { "float", 'F' },
        { "double", 'D' },
    };
    for (size_t i = 0; i < sizeof prim / sizeof prim[0]; i++)
        if (!strcmp(cname, prim[i].nm)) {
            if (off < n - 1) out[off++] = prim[i].d;
            return off;
        }
    if (off < n - 1) out[off++] = 'L';
    for (const char *p = cname; *p && off < n - 1; p++)
        out[off++] = (*p == '.') ? '/' : *p;
    if (off < n - 1) out[off++] = ';';
    return off;
}

// Name and "()...." signature of a reflected Method or Constructor. Best effort:
// a field that cannot be read is simply left empty, which lands back on the old
// behaviour - but every lookup is *optional* and its failure is cleared, because
// CheckJNI aborts the process on the next JNI call otherwise:
//
//   JNI DETECTED ERROR IN APPLICATION: JNI GetMethodID called with pending
//   exception java.lang.NoSuchMethodError: no non-static method
//   "Ljava/lang/reflect/Constructor;.getReturnType()Ljava/lang/Class;"
//
// That is what the first version of this helper did: Unity also hands *Constructor*
// objects to FromReflectedMethod, and a Constructor has getParameterTypes() but
// neither getName() nor getReturnType().
static jmethodID opt_method(JNIEnv *env, jclass k, const char *nm, const char *sig) {
    jmethodID id = (*env)->GetMethodID(env, k, nm, sig);
    if (!id || (*env)->ExceptionCheck(env)) {
        (*env)->ExceptionClear(env);
        return 0;
    }
    return id;
}

// Calls getParameterTypes/getReturnType-style accessors that return a Class or a
// String, with the exception cleared on failure.
static jstring opt_string_call(JNIEnv *env, jobject o, jmethodID m) {
    if (!m) return 0;
    jstring s = (jstring)(*env)->CallObjectMethod(env, o, m);
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionClear(env);
        if (s) (*env)->DeleteLocalRef(env, s);
        return 0;
    }
    return s;
}

static void method_desc_from_reflected(JNIEnv *env, jobject m, char *name, int nn,
                                        char *sig, int sn) {
    name[0] = 0;
    sig[0] = 0;
    if (!env || !m) return;
    jclass mc = (*env)->GetObjectClass(env, m);
    if (!mc) { (*env)->ExceptionClear(env); return; }
    jclass cc = (*env)->FindClass(env, "java/lang/Class");
    if (!cc) {
        (*env)->ExceptionClear(env);
        (*env)->DeleteLocalRef(env, mc);
        return;
    }
    jmethodID c_name = opt_method(env, cc, "getName", "()Ljava/lang/String;");
    // Which kind of reflective member is this? Method has getName/getReturnType,
    // Constructor has neither (its name is <init> and its return type is void).
    char kind[128] = "";
    if (c_name) {
        jstring s = opt_string_call(env, mc, c_name);
        if (s) {
            const char *u = (*env)->GetStringUTFChars(env, s, 0);
            if (u) {
                snprintf(kind, sizeof kind, "%s", u);
                (*env)->ReleaseStringUTFChars(env, s, u);
            }
            (*env)->DeleteLocalRef(env, s);
        }
    }
    int is_ctor = strstr(kind, "reflect.Constructor") != 0;
    if (is_ctor) snprintf(name, (size_t)nn, "<init>");
    else {
        jstring s = opt_string_call(env, m, opt_method(env, mc, "getName",
                                                       "()Ljava/lang/String;"));
        if (s) {
            const char *u = (*env)->GetStringUTFChars(env, s, 0);
            if (u) {
                snprintf(name, (size_t)nn, "%s", u);
                (*env)->ReleaseStringUTFChars(env, s, u);
            }
            (*env)->DeleteLocalRef(env, s);
        }
    }
    int off = 0;
    if (off < sn - 1) sig[off++] = '(';
    jmethodID m_par = opt_method(env, mc, "getParameterTypes", "()[Ljava/lang/Class;");
    if (m_par && c_name) {
        jobjectArray ps = (jobjectArray)(*env)->CallObjectMethod(env, m, m_par);
        if ((*env)->ExceptionCheck(env)) {
            (*env)->ExceptionClear(env);
            ps = 0;
        }
        if (ps) {
            jsize np = (*env)->GetArrayLength(env, ps);
            for (jsize i = 0; i < np; i++) {
                jobject p = (*env)->GetObjectArrayElement(env, ps, i);
                if (p) {
                    jstring s = opt_string_call(env, p, c_name);
                    if (s) {
                        const char *u = (*env)->GetStringUTFChars(env, s, 0);
                        if (u) {
                            off = desc_append(u, sig, off, sn);
                            (*env)->ReleaseStringUTFChars(env, s, u);
                        }
                        (*env)->DeleteLocalRef(env, s);
                    }
                    (*env)->DeleteLocalRef(env, p);
                }
            }
            (*env)->DeleteLocalRef(env, ps);
        }
    }
    if (off < sn - 1) sig[off++] = ')';
    int ret_done = 0;
    if (!is_ctor && c_name) {
        jmethodID m_ret = opt_method(env, mc, "getReturnType", "()Ljava/lang/Class;");
        jobject r = 0;
        if (m_ret) {
            r = (*env)->CallObjectMethod(env, m, m_ret);      // a java.lang.Class
            if ((*env)->ExceptionCheck(env)) {
                (*env)->ExceptionClear(env);
                r = 0;
            }
        }
        if (r) {
            jstring s = opt_string_call(env, r, c_name);
            if (s) {
                const char *u = (*env)->GetStringUTFChars(env, s, 0);
                if (u) {
                    off = desc_append(u, sig, off, sn);
                    ret_done = 1;
                    (*env)->ReleaseStringUTFChars(env, s, u);
                }
                (*env)->DeleteLocalRef(env, s);
            }
            (*env)->DeleteLocalRef(env, r);
        }
    }
    if (!ret_done && off < sn - 1) sig[off++] = 'V';
    sig[off < sn ? off : sn - 1] = 0;
    (*env)->DeleteLocalRef(env, cc);
    (*env)->DeleteLocalRef(env, mc);
}

// Round 136: two kinds of environment exist here. `g_env_bind` is the one the
// bind/loader path captured, and `g_env` is *this thread's* environment.
// Until this round the execution lock serialised every JNI dispatch, so one
// process-wide `g_env` was accidentally correct. The dispatcher now releases the
// lock around the ART call (so a Java method that needs another guest thread
// cannot deadlock the world), which means two guest threads can be inside this
// bridge at the same time - and a JNIEnv is a per-thread table, so handing
// thread B's env to thread A addresses the wrong local-reference table and ART
// faults (measured: `host crash: signal 11 at 0x750e0d05e1f8 (guest cpu 2)`).
static JNIEnv *g_env_bind;                 // captured by jnibridge_set_loader
static _Thread_local JNIEnv *g_env;        // this thread's env (never another's)
static JavaVM *g_vm;


// JNIEnv belongs to the thread it was obtained on. The guest calls in from
// ART's UI thread and from UnityMain, so every entry uses the calling thread's
// environment (attaching it if needed); a single saved env made every Java call
// on the other thread fail with a pending exception and return null.
static JNIEnv *cur_env(void) {
    static _Thread_local JNIEnv *mine;
    if (mine) { g_env = mine; return mine; }
    JNIEnv *env = 0;
    if (g_vm) {
        jint r = (*g_vm)->GetEnv(g_vm, (void **)&env, JNI_VERSION_1_6);
        if (r == JNI_EDETACHED || !env) {
            if ((*g_vm)->AttachCurrentThread(g_vm, &env, 0) != JNI_OK) env = 0;
        }
        if (r == JNI_EVERSION) env = 0;
    }
    if (!env) env = g_env_bind;
    mine = env;
    g_env = env;
    return env;
}
static jobject g_loader;      // the game's class loader, as a global ref
static emu *g_emu;            // the emulator the guest natives live in

// Round 243: the currentActivity probe. Every static object read on the UnityPlayer class logs the
// guest's jfieldID, our own id for currentActivity, the value each id reads and whether the harness
// has asserted the field yet. This discriminates "the field was cleared" from "the guest uses a
// different field id" with data instead of a hypothesis.
static jfieldID g_current_activity_ours;   // GetStaticFieldID(g_unity_class, "currentActivity", ...)
static jclass g_proxy_class;               // com/kzn/armhost/ProxyActivity
static jfieldID g_proxy_asserted_field;    // ProxyActivity.activityAsserted (static boolean)
static int g_reflected_field_logs;         // first few FromReflectedField calls log at LOGE
static jclass g_unity_class, g_loader_class;   // declared here (not near the nat table)
                                               // because the GetStaticObjectField probe uses them

#define CLASS_MAX 64
static struct { char name[128]; jclass cls; uint32_t h; } g_classes[CLASS_MAX];
static int g_nclasses;

void jnibridge_set_loader(JNIEnv *env, jobject loader) {
    // Attach the real environment here rather than at bind time: the guest's
    // JNI_OnLoad runs before the natives are registered and already calls
    // FindClass/NewStringUTF, which must go to the real JVM to produce handles.
    g_env_bind = env;
    g_env = env;    // the bind path runs on this thread, so this is its env too
    if (!g_vm) (*env)->GetJavaVM(env, &g_vm);
    if (g_loader) (*env)->DeleteGlobalRef(env, g_loader);
    g_loader = loader ? (*env)->NewGlobalRef(env, loader) : 0;
    LOGI("class loader captured: %p (env %p)", (void *)g_loader, (void *)env);
}

// Resolves a class through the *game's* loader: Unity's classes are not visible
// to the loader of the frame that called into this library.
static jclass find_class(const char *slash_name) {
    if (!slash_name || !*slash_name) return 0;
    tbl_lock();
    for (int i = 0; i < g_nclasses; i++)
        if (!strcmp(g_classes[i].name, slash_name)) {
            jclass hit = g_classes[i].cls;
            tbl_unlock();
            return hit;
        }
    tbl_unlock();

    char dotted[160];
    size_t n = strlen(slash_name);
    if (n >= sizeof dotted) return 0;
    for (size_t i = 0; i <= n; i++) dotted[i] = slash_name[i] == '/' ? '.' : slash_name[i];

    jclass c = 0;
    // FindClass resolves through the class loader of the *calling* Java frame,
    // which is what the guest means. Going through loadClass() instead runs
    // ART class loading while the guest is suspended inside a Unicorn hook,
    // and a class that verifies deeply enough overflows that thread's stack.
    if (g_env) {
        c = (*g_env)->FindClass(g_env, slash_name);
        if ((*g_env)->ExceptionCheck(g_env)) (*g_env)->ExceptionClear(g_env);
        if (c) c = (jclass)(*g_env)->NewGlobalRef(g_env, c);
    }
    if (!c && g_loader) {
        JNIEnv *env = g_env;
        jclass loader_class = (*env)->GetObjectClass(env, g_loader);
        jmethodID load = (*env)->GetMethodID(env, loader_class, "loadClass",
                                             "(Ljava/lang/String;)Ljava/lang/Class;");
        jstring js = (*env)->NewStringUTF(env, dotted);
        jobject o = load ? (*env)->CallObjectMethod(env, g_loader, load, js) : 0;
        if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
        if (o) c = (jclass)(*env)->NewGlobalRef(env, o);
        if (js) (*env)->DeleteLocalRef(env, js);
        if (loader_class) (*env)->DeleteLocalRef(env, loader_class);
    }
    LOGI("FindClass(%s) -> %p", dotted, (void *)c);
    if (c) {
        tbl_lock();
        // Another thread may have resolved the same class while this one was
        // inside ART; keep the first global ref rather than leaking a second.
        jclass existing = 0;
        for (int i = 0; i < g_nclasses; i++)
            if (!strcmp(g_classes[i].name, slash_name)) { existing = g_classes[i].cls; break; }
        if (existing) {
            tbl_unlock();
            if (g_env) (*g_env)->DeleteGlobalRef(g_env, c);
            return existing;
        }
        if (g_nclasses < CLASS_MAX) {
            snprintf(g_classes[g_nclasses].name, sizeof g_classes[0].name, "%s", slash_name);
            g_classes[g_nclasses].cls = c;
            g_nclasses++;
        }
        tbl_unlock();
    }
    return c;
}


// printStackTrace() on a thread that is already out of stack only recurses, so
// pending exceptions are reported by class name instead of by ExceptionDescribe.
static void log_pending_exception(const char *where) {
    static _Thread_local int busy;
    if (!g_env || busy) return;
    if (!(*g_env)->ExceptionCheck(g_env)) return;
    busy = 1;
    jthrowable t = (*g_env)->ExceptionOccurred(g_env);
    (*g_env)->ExceptionClear(g_env);
    char name[192] = "?";
    if (t) {
        jclass k = (*g_env)->GetObjectClass(g_env, t);
        if (k) {
            // Round 136: this used to look "getName" up on the *throwable's* class,
            // where it does not exist (getName is a java.lang.Class method), so the
            // lookup failed, the name stayed "?" and every Java exception in the
            // log read `threw ?` - which is why `addPhoneCallListener threw ?`
            // told us nothing. toString() exists on every object and carries the
            // class name and message, so ask the throwable itself first.
            jmethodID ts = (*g_env)->GetMethodID(g_env, k, "toString",
                                                 "()Ljava/lang/String;");
            jstring s = ts ? (jstring)(*g_env)->CallObjectMethod(g_env, t, ts) : 0;
            if ((*g_env)->ExceptionCheck(g_env)) (*g_env)->ExceptionClear(g_env);
            if (s) {
                const char *cs = (*g_env)->GetStringUTFChars(g_env, s, 0);
                if (cs) {
                    snprintf(name, sizeof name, "%s", cs);
                    (*g_env)->ReleaseStringUTFChars(g_env, s, cs);
                }
                (*g_env)->DeleteLocalRef(g_env, s);
            }
            // Fallback: the real class name, through java.lang.Class.getName().
            if (!strcmp(name, "?")) {
                jclass cls = (*g_env)->FindClass(g_env, "java/lang/Class");
                jmethodID nm = cls ? (*g_env)->GetMethodID(g_env, cls, "getName",
                                                           "()Ljava/lang/String;") : 0;
                jstring s2 = nm ? (jstring)(*g_env)->CallObjectMethod(g_env, k, nm) : 0;
                if ((*g_env)->ExceptionCheck(g_env)) (*g_env)->ExceptionClear(g_env);
                if (s2) {
                    const char *cs = (*g_env)->GetStringUTFChars(g_env, s2, 0);
                    if (cs) {
                        snprintf(name, sizeof name, "%s", cs);
                        (*g_env)->ReleaseStringUTFChars(g_env, s2, cs);
                    }
                    (*g_env)->DeleteLocalRef(g_env, s2);
                }
                if (cls) (*g_env)->DeleteLocalRef(g_env, cls);
                if (!strcmp(name, "?"))
                    snprintf(name, sizeof name, "? (throwable %p, class %p)",
                             (void *)t, (void *)k);
            }
            (*g_env)->DeleteLocalRef(g_env, k);
        }
        (*g_env)->DeleteLocalRef(g_env, t);
    }
    if ((*g_env)->ExceptionCheck(g_env)) (*g_env)->ExceptionClear(g_env);
    LOGE("%s threw %s", where, name);
    busy = 0;
}

int g_trace;

// --- primitive arrays (round 131) ------------------------------------------
//
// JNI hands back a 64-bit host pointer for an array's elements; the guest is
// 32-bit and cannot hold one, so every array that crosses this boundary is
// copied into the guest arena. The arena is mmap'd at the guest address it is
// also mapped at (emu_init fails if it is not), so a pointer emu_alloc() returns
// is a pointer the guest can use AND one the real JNIEnv can read or write
// directly - which is what the *ArrayRegion calls below do, with no intermediate
// host buffer.
//
// Get<Type>ArrayElements copies host -> guest and pins the buffer;
// Release<Type>ArrayElements copies guest -> host again (unless the mode is
// JNI_ABORT) and frees it. isCopy is reported as JNI_TRUE because it is always a
// copy: the guest never gets the VM's own array.

enum {
    AT_BOOLEAN, AT_BYTE, AT_CHAR, AT_SHORT, AT_INT, AT_LONG, AT_FLOAT, AT_DOUBLE,
    AT_COUNT
};

static const char *const kArrName[AT_COUNT] = {
    "Boolean", "Byte", "Char", "Short", "Int", "Long", "Float", "Double"
};
// Sizes match the JNI types in jni.h: jboolean/jbyte 1, jchar/jshort 2, jint 4,
// jlong 8, jfloat 4, jdouble 8.
static const uint8_t kArrSize[AT_COUNT] = { 1, 1, 2, 2, 4, 8, 4, 8 };

// A guest pointer is usable for a copy only when it lies in the arena: the host
// would otherwise read or write memory the guest does not own.
static int in_guest_arena(uint32_t p, uint32_t len) {
    if (!p) return 0;
    if (!g_emu) return 1;
    if (p < EMU_ARENA_BASE) return 0;
    return (uint64_t)p + len <= (uint64_t)EMU_ARENA_BASE + g_emu->arena_size;
}

// Get<Type>ArrayRegion: read `n` elements starting at `start` into guest memory.
// The JNI functions return void; a range or allocation problem shows up as a
// pending exception, which the callers check with ExceptionCheck().
static void arr_read(int type, jarray a, jsize start, jsize n, void *dst) {
    switch (type) {
    case AT_BOOLEAN:
        (*g_env)->GetBooleanArrayRegion(g_env, (jbooleanArray)a, start, n,
                                        (jboolean *)dst); break;
    case AT_BYTE:
        (*g_env)->GetByteArrayRegion(g_env, (jbyteArray)a, start, n,
                                     (jbyte *)dst); break;
    case AT_CHAR:
        (*g_env)->GetCharArrayRegion(g_env, (jcharArray)a, start, n,
                                     (jchar *)dst); break;
    case AT_SHORT:
        (*g_env)->GetShortArrayRegion(g_env, (jshortArray)a, start, n,
                                      (jshort *)dst); break;
    case AT_INT:
        (*g_env)->GetIntArrayRegion(g_env, (jintArray)a, start, n,
                                    (jint *)dst); break;
    case AT_LONG:
        (*g_env)->GetLongArrayRegion(g_env, (jlongArray)a, start, n,
                                     (jlong *)dst); break;
    case AT_FLOAT:
        (*g_env)->GetFloatArrayRegion(g_env, (jfloatArray)a, start, n,
                                      (jfloat *)dst); break;
    case AT_DOUBLE:
        (*g_env)->GetDoubleArrayRegion(g_env, (jdoubleArray)a, start, n,
                                       (jdouble *)dst); break;
    }
}

// Set<Type>ArrayRegion: write `n` elements to the array from guest memory.
static void arr_write(int type, jarray a, jsize start, jsize n, const void *src) {
    switch (type) {
    case AT_BOOLEAN:
        (*g_env)->SetBooleanArrayRegion(g_env, (jbooleanArray)a, start, n,
                                        (const jboolean *)src); break;
    case AT_BYTE:
        (*g_env)->SetByteArrayRegion(g_env, (jbyteArray)a, start, n,
                                     (const jbyte *)src); break;
    case AT_CHAR:
        (*g_env)->SetCharArrayRegion(g_env, (jcharArray)a, start, n,
                                     (const jchar *)src); break;
    case AT_SHORT:
        (*g_env)->SetShortArrayRegion(g_env, (jshortArray)a, start, n,
                                      (const jshort *)src); break;
    case AT_INT:
        (*g_env)->SetIntArrayRegion(g_env, (jintArray)a, start, n,
                                    (const jint *)src); break;
    case AT_LONG:
        (*g_env)->SetLongArrayRegion(g_env, (jlongArray)a, start, n,
                                     (const jlong *)src); break;
    case AT_FLOAT:
        (*g_env)->SetFloatArrayRegion(g_env, (jfloatArray)a, start, n,
                                      (const jfloat *)src); break;
    case AT_DOUBLE:
        (*g_env)->SetDoubleArrayRegion(g_env, (jdoubleArray)a, start, n,
                                       (const jdouble *)src); break;
    }
}

// The 5th argument of a JNI call: ARM's ABI puts it at the callee's sp, which is
// exactly where collect_arg_words() reads the Call*Method arguments from.
static uint32_t arg5(emu_cpu *c) {
    uint32_t v = 0;
    memcpy(&v, (const void *)(uintptr_t)c->sp, 4);
    return v;
}

// Buffers handed to the guest by Get<Type>ArrayElements, so Release can copy the
// guest's writes back and free them. A pin list, not a map: there are only a
// handful live at once (one per array the guest is reading or writing).
#define ARRAY_PINS 256
static struct { uint32_t handle, elems; jsize count; int type; } g_pins[ARRAY_PINS];
static int g_npins;
static uint64_t g_pin_overflow;
static pthread_mutex_t g_pin_lock = PTHREAD_MUTEX_INITIALIZER;

static void pin_add(uint32_t handle, uint32_t elems, jsize n, int type) {
    pthread_mutex_lock(&g_pin_lock);
    if (g_npins < ARRAY_PINS) {
        g_pins[g_npins].handle = handle;
        g_pins[g_npins].elems = elems;
        g_pins[g_npins].count = n;
        g_pins[g_npins].type = type;
        g_npins++;
    } else if (!g_pin_overflow++) {
        LOGE("array pins: table full (%d); buffer %#x for handle %#x is untracked",
             ARRAY_PINS, elems, handle);
    }
    pthread_mutex_unlock(&g_pin_lock);
}

static int pin_take(uint32_t handle, uint32_t elems, jsize *n, int *type) {
    int found = 0;
    pthread_mutex_lock(&g_pin_lock);
    for (int i = 0; i < g_npins; i++) {
        if (g_pins[i].handle == handle && g_pins[i].elems == elems) {
            if (n) *n = g_pins[i].count;
            if (type) *type = g_pins[i].type;
            g_pins[i] = g_pins[--g_npins];
            found = 1;
            break;
        }
    }
    pthread_mutex_unlock(&g_pin_lock);
    return found;
}

// One line per array/buffer slot, then silence: a per-frame caller must not be
// able to flood the log, but the first hits (with their lengths) are the evidence
// that the marshalling ran.
static unsigned g_arr_slot_calls[240];
static int arr_log(int slot) {
    if (slot < 0 || slot >= (int)(sizeof g_arr_slot_calls / sizeof g_arr_slot_calls[0]))
        return 0;
    return g_arr_slot_calls[slot]++ < 8;
}

static int jnibridge_dispatch_inner(emu *e, int slot, emu_cpu *c);

// JNI entries the guest asks for while running. Each one forwards to the real
// environment, translating handles both ways.

static uint32_t f32_to_bits_local(float f) {
    uint32_t w = 0;
    memcpy(&w, &f, 4);
    return w;
}

// --- Call*Method(V|A) with real argument conversion -------------------------
//
// JNI's five call families differ only in how the arguments arrive and what the
// return type is, so one implementation keyed by the slot covers them all:
//   34..63    Call<Type>Method    (A, V and the variadic form)
//   114..143  CallStatic<Type>Method
// The JNIEnv slot number says which, and the *signature* says how to marshal
// each argument word (object handle, 32-bit value, softfp float, or a 64-bit
// pair that is 8-byte aligned inside the guest va_list).

enum { RT_OBJECT, RT_VOID, RT_I32, RT_I64, RT_F32, RT_F64,
       RT_BOOLEAN, RT_BYTE, RT_CHAR, RT_SHORT };

static float bits_to_f32_local(uint32_t w) {
    float f;
    memcpy(&f, &w, 4);
    return f;
}

static int is_call_slot(int slot) {
    return (slot >= 34 && slot <= 63) || (slot >= 114 && slot <= 143);
}

static int slot_is_static(int slot) { return slot >= 114; }

static int slot_ret(int slot) {
    switch (slot) {
    case 34: case 35: case 36: case 114: case 115: case 116: return RT_OBJECT;
    case 52: case 53: case 54: case 132: case 133: case 134: return RT_I64;
    case 55: case 56: case 57: case 135: case 136: case 137: return RT_F32;
    case 58: case 59: case 60: case 138: case 139: case 140: return RT_F64;
    case 61: case 62: case 63: case 141: case 142: case 143: return RT_VOID;
    default: return RT_I32;
    }
}

// 0 = va_list pointer, 1 = the call's own arguments, 2 = a jvalue array (8-byte
// elements, value in the first word).
static int slot_arg_mode(int slot) {
    switch (slot) {
    case 34: case 37: case 46: case 49: case 52: case 55: case 58: case 61:
    case 114: case 117: case 120: case 123: case 126: case 129: case 132:
    case 135: case 138: case 141:
        return 1;
    case 36: case 39: case 48: case 51: case 54: case 57: case 60: case 63:
    case 116: case 119: case 122: case 125: case 128: case 131: case 134:
    case 137: case 140: case 143:
        return 2;
    default:
        return 0;
    }
}

// Round 141: which JNI call function to use is decided by the *method's own
// return type* from its signature, not by the slot the guest chose. They used to
// disagree (Unity's 32-bit code calls CallBooleanMethodV, slot 38, but the old
// default branch always called CallIntMethodA), which is harmless without
// CheckJNI but aborts with `JNI DETECTED ERROR ... the return type of
// CallIntMethodA does not match boolean ... initializeGoogleAr()` once
// android:debuggable="true" turns CheckJNI on. int/boolean/byte/char/short all
// occupy the same return register, so calling the matching one is free.
static int sig_return_kind(const char *sig, int fallback) {
    if (!sig) return fallback;
    const char *p = strrchr(sig, ')');
    if (!p || !p[1]) {
        // Round 142: this is how the third nativeRender died at ~7 s. The id
        // table's signature field was 56 bytes and
        // `(Landroid/content/Intent;Landroid/content/ServiceConnection;I)Z` is
        // 61, so the stored signature was cut before `)Z`. The return type then
        // fell back to the slot's family, the bridge called CallIntMethodA on a
        // method that returns boolean, and CheckJNI aborted the process. The
        // buffers are 128 now; if a signature is still unusable, say so instead
        // of silently guessing from the slot.
        static int logged;
        if (logged < 8) {
            logged++;
            LOGE("call return type: signature has no usable return type (%s); "
                 "falling back to the call slot's family", sig && *sig ? sig : "EMPTY");
        }
        return fallback;
    }
    switch (p[1]) {
    case 'V': return RT_VOID;
    case 'L': case '[': return RT_OBJECT;
    case 'J': return RT_I64;
    case 'F': return RT_F32;
    case 'D': return RT_F64;
    case 'Z': return RT_BOOLEAN;
    case 'B': return RT_BYTE;
    case 'C': return RT_CHAR;
    case 'S': return RT_SHORT;
    case 'I': return RT_I32;
    default: return fallback;
    }
}

static int collect_arg_words(emu_cpu *c, int mode, uint32_t *w, int maxw) {
    if (mode == 0) {   // va_list: consecutive words
        const uint32_t *ap = (const uint32_t *)(uintptr_t)c->arg[3];
        if (!ap) return 0;
        for (int i = 0; i < maxw; i++) w[i] = ap[i];
        return maxw;
    }
    if (mode == 1) {   // the arguments themselves: first on the stack already
        w[0] = c->arg[3];
        for (int i = 1; i < maxw; i++)
            memcpy(&w[i], (const void *)(uintptr_t)(c->sp + (uint32_t)(i - 1) * 4), 4);
        return maxw;
    }
    const uint32_t *ap = (const uint32_t *)(uintptr_t)c->arg[3];   // jvalue[]
    for (int i = 0; i < maxw; i++) w[i] = ap ? ap[i * 2] : 0;
    return maxw;
}

// Walks the argument list of a Java signature and fills a jvalue array from the
// guest's argument words.
//
// Round 153: an ARRAY parameter is a reference, whatever its element type. The
// old walker did `while (*p == '[') p++;` and then looked only for 'L', so `[B`
// (and every other primitive array) fell into the integer branch and copied the
// guest's *handle* into v[i].i. Because a jvalue is a union, v[i].l was then
// exactly that 32-bit handle with the upper half zeroed by the memset, and ART
// was handed a guest handle where it expects a jobject:
//
//   09:12:30.974 NewByteArray(len=14) -> handle 0x2035e
//   09:12:30.976 GetMethodID(<init>, ([BLjava/lang/String;)V) -> 0x6f45af88
//   F JNI DETECTED ERROR IN APPLICATION: JNI ERROR (app bug): jobject is an
//     invalid global reference: 0x2035e (deleted reference at index 4122 in a
//     table of size 1378)
//
// That is the round-152 abort, and it was not a lifetime defect at all: the
// handle was minted 2 ms before it was mis-marshalled. `w[k]` is now translated
// for every '[' form, and a word that should be a reference but was never minted
// as a handle is reported through the ledger instead of reaching ART.
static int sig_to_jvalues(const char *sig, const uint32_t *w, int nw, jvalue *v,
                          int max) {
    int i = 0, k = 0;
    if (!sig) return 0;
    const char *p = strchr(sig, '(');
    if (!p) return 0;
    for (p++; *p && *p != ')' && i < max; ) {
        int is_array = 0, is_ref;
        while (*p == '[') { is_array = 1; p++; }
        is_ref = is_array;
        if (*p == 'L') {
            is_ref = 1;
            while (*p && *p != ';') p++;
            if (*p) p++;
        } else if (is_array) {
            p++;                       // [B [C [D [F [I [J [S [Z: one element code
        }
        if (is_ref) {
            uint32_t word = (k < nw) ? w[k] : 0;
            jobject o = word ? ref_from_guest(g_env, word) : 0;
            if (word && !o) ref_note_untranslated(word, sig, i, k);
            v[i].l = o;
            k++;
        } else if (*p == 'F') {
            v[i].f = (k < nw) ? bits_to_f32_local(w[k]) : 0.0f;
            k++; p++;
        } else if (*p == 'J' || *p == 'D') {
            if (k & 1) k++;   // 64-bit arguments are 8-byte aligned
            uint32_t lo = k < nw ? w[k] : 0;
            uint32_t hi = (k + 1) < nw ? w[k + 1] : 0;
            uint64_t u = ((uint64_t)hi << 32) | lo;
            if (*p == 'J') v[i].j = (jlong)u;
            else memcpy(&v[i].d, &u, 8);
            k += 2; p++;
        } else if (*p == 'Z' || *p == 'B' || *p == 'S' || *p == 'C' || *p == 'I') {
            v[i].i = (jint)(k < nw ? w[k] : 0);
            k++; p++;
        } else {
            return i;   // unknown type: stop rather than mis-read the rest
        }
        i++;
    }
    return i;
}

// Round 136: the class name of a receiver, for the slot-62 trace. Round 135 saw
// the frame thread stop inside `thunk:jni:62` (CallVoidMethodV) for 78 s and the
// log could not say which Java method it was in - the method *name* is known from
// GetMethodID, but not the class it belongs to. The helper itself is defined with
// the native-forwarding code below.
static void class_name_of(JNIEnv *env, jclass k, char *out, size_t cap);

// Round 152: name a jobject for an argument trace: its class plus toString(),
// which for a java.lang.String is the string itself (that is how "POST" in the
// URL slot of UnityWebRequest.<init> is recognised). Never throws out: a failed
// toString clears the exception and falls back to the class name.
static void jdesc(JNIEnv *env, jobject o, char *out, size_t cap) {
    out[0] = 0;
    if (!o) { snprintf(out, cap, "null"); return; }
    jclass c = (*env)->GetObjectClass(env, o);
    char cn[96] = "?";
    if (c) class_name_of(env, c, cn, sizeof cn);
    if (c) {
        jmethodID ts = (*env)->GetMethodID(env, c, "toString",
                                          "()Ljava/lang/String;");
        if (ts) {
            jstring s = (jstring)(*env)->CallObjectMethod(env, o, ts);
            if ((*env)->ExceptionCheck(env)) { (*env)->ExceptionClear(env); s = 0; }
            if (s) {
                const char *cs = (*env)->GetStringUTFChars(env, s, 0);
                if (cs) {
                    snprintf(out, cap, "%s", cs);
                    (*env)->ReleaseStringUTFChars(env, s, cs);
                }
                (*env)->DeleteLocalRef(env, s);
            }
        }
        (*env)->DeleteLocalRef(env, c);
    }
    if (!out[0]) snprintf(out, cap, "(%s %p)", cn, (void *)o);
}
// One shared budget for the NewObject argument trace (see case 28/30).
static int newobj_trace_;

// --- round 145: what was the guest doing when a Java call threw? -------------
//
// The bridge's exception path could name the method a *forwarded* call threw
// from (log_pending_exception(nm)), but not the JNI sequence that led to a
// guest-side throw. The JNIBridge C++ builds java.lang.IllegalArgumentException:
// "Null parameter detected" itself and then calls ThrowNew (slot 14), which the
// runtime did not implement - it logged only "unimplemented JNIEnv slot 14".
// This ring keeps the last calls with the method id table's class/method/
// signature, so a throw names the Java call and its arguments.
#define JNI_RING 12
static struct {
    int slot;
    uint32_t a1, a2, a3;
    char name[56], sig[96];
} g_ring[JNI_RING];
static int g_ring_next, g_ring_count;
static pthread_mutex_t g_ring_lock = PTHREAD_MUTEX_INITIALIZER;

static void jni_ring_add(int slot, emu_cpu *c) {
    int call = is_call_slot(slot);
    char nm[56] = "", sg[96] = "";
    if (call) {
        // id_name/id_sig take the id-table lock; do that before the ring lock.
        snprintf(nm, sizeof nm, "%s", id_name(c->arg[2]));
        snprintf(sg, sizeof sg, "%s", id_sig(c->arg[2]));
    }
    pthread_mutex_lock(&g_ring_lock);
    int i = g_ring_next;
    g_ring[i].slot = slot;
    g_ring[i].a1 = c->arg[1];
    g_ring[i].a2 = c->arg[2];
    g_ring[i].a3 = c->arg[3];
    snprintf(g_ring[i].name, sizeof g_ring[i].name, "%s", nm);
    snprintf(g_ring[i].sig, sizeof g_ring[i].sig, "%s", sg);
    g_ring_next = (g_ring_next + 1) % JNI_RING;
    if (g_ring_count < JNI_RING) g_ring_count++;
    pthread_mutex_unlock(&g_ring_lock);
}

// Oldest first, so the last entry is the call immediately before the throw.
static void jni_ring_str(char *out, size_t cap) {
    size_t off = 0;
    if (!out || !cap) return;
    out[0] = 0;
    pthread_mutex_lock(&g_ring_lock);
    int start = (g_ring_next - g_ring_count + JNI_RING) % JNI_RING;
    for (int n = 0; n < g_ring_count && off < cap - 8; n++) {
        int i = (start + n) % JNI_RING;
        if (g_ring[i].name[0]) {
            // Round 146: this format had three %#x but only two argument words
            // after the receiver, so the third number printed was whatever the
            // stack held - the ring in round 145's report carried one garbage
            // word per call because of it.
            off += (size_t)snprintf(out + off, cap - off,
                                    "%s%s(%s) recv=%#x args=[%#x %#x]",
                                    n ? " <- " : "", g_ring[i].name,
                                    g_ring[i].sig, g_ring[i].a1, g_ring[i].a2,
                                    g_ring[i].a3);
        } else {
            off += (size_t)snprintf(out + off, cap - off,
                                    "%s%s:%d args=[%#x %#x %#x]",
                                    n ? " <- " : "",
                                    g_ring[i].slot < 0 ? "?" : "slot",
                                    g_ring[i].slot, g_ring[i].a1, g_ring[i].a2,
                                    g_ring[i].a3);
        }
    }
    pthread_mutex_unlock(&g_ring_lock);
    out[cap - 1] = 0;
}

// Bounded copy of a guest C string (never dereference a pointer the host does
// not own; a bad message pointer must not become a host crash).
static void guest_cstr(const void *p, char *out, size_t cap) {
    if (!out || !cap) return;
    out[0] = 0;
    uintptr_t a = (uintptr_t)p;
    if (!a || !g_emu) return;
    if (a < EMU_ARENA_BASE || a + 1 > (uint64_t)EMU_ARENA_BASE + g_emu->arena_size)
        return;
    uintptr_t end = (uintptr_t)EMU_ARENA_BASE + g_emu->arena_size;
    size_t n = 0;
    const char *s = (const char *)p;
    while (a + n < end && n + 1 < cap && s[n]) n++;
    memcpy(out, s, n);
    out[n] = 0;
}

static int call_from_slot(emu_cpu *c, int slot) {
    const int is_static = slot_is_static(slot);
    const int mode = slot_arg_mode(slot);
    const char *nm = id_name(c->arg[2]);
    const char *sig = id_sig(c->arg[2]);
    // Round 141: the method's real return type wins over the slot's family
    // (see sig_return_kind).
    const int rt = sig_return_kind(sig, slot_ret(slot));
    if ((*g_env)->ExceptionCheck(g_env)) log_pending_exception("stale");
    jobject o = 0;
    jclass k = 0;
    if (is_static) k = (jclass)ref_from_guest(g_env, c->arg[1]);
    else o = ref_from_guest(g_env, c->arg[1]);
    jmethodID m = id_from_guest(c->arg[2]);
    if (!m || (is_static ? !k : !o)) {
        LOGI("Call%s(%s): null %s (handle %#x)", is_static ? "Static" : "",
             nm, !m ? "method id" : "receiver", c->arg[1]);
        c->ret = 0;
        c->ret2 = 0;
        return 1;
    }
    uint32_t w[12] = {0};
    collect_arg_words(c, mode, w, 12);
    jvalue v[10];
    memset(v, 0, sizeof v);
    int nargs = sig_to_jvalues(sig, w, 12, v, 10);
    // Round 136: name the slot-62 call before making it. If ART never returns
    // (round 135: 78 s), this is the only record of what the guest was calling.
    if (slot == 62) {
        static int logged;
        if (logged < 12) {
            logged++;
            char cls[96] = "";
            jclass rk = o ? (*g_env)->GetObjectClass(g_env, o) : 0;
            if (rk) {
                class_name_of(g_env, rk, cls, sizeof cls);
                (*g_env)->DeleteLocalRef(g_env, rk);
            }
            LOGE("CallVoidMethodV (slot 62): mid_handle=%#x name=%s sig=%s "
                 "receiver=%#x class=%s -> calling ART now", c->arg[2], nm,
                 sig && *sig ? sig : "?", c->arg[1], cls[0] ? cls : "?");
        }
    }
    int threw = 0;
    if (is_static) {
        switch (rt) {
        case RT_OBJECT: c->ret = ref_to_guest(g_env,
                            (*g_env)->CallStaticObjectMethodA(g_env, k, m, v)); break;
        case RT_I64: {
            jlong r = (*g_env)->CallStaticLongMethodA(g_env, k, m, v);
            c->ret = (uint32_t)r; c->ret2 = (uint32_t)((uint64_t)r >> 32); break;
        }
        case RT_F32: c->ret = f32_to_bits_local(
                            (*g_env)->CallStaticFloatMethodA(g_env, k, m, v)); break;
        case RT_F64: {
            double d = (*g_env)->CallStaticDoubleMethodA(g_env, k, m, v);
            uint64_t u; memcpy(&u, &d, 8);
            c->ret = (uint32_t)u; c->ret2 = (uint32_t)(u >> 32); break;
        }
        case RT_VOID: (*g_env)->CallStaticVoidMethodA(g_env, k, m, v); c->ret = 0; break;
        case RT_BOOLEAN: c->ret = (uint32_t)(*g_env)->CallStaticBooleanMethodA(g_env, k, m, v); break;
        case RT_BYTE: c->ret = (uint32_t)(*g_env)->CallStaticByteMethodA(g_env, k, m, v); break;
        case RT_CHAR: c->ret = (uint32_t)(*g_env)->CallStaticCharMethodA(g_env, k, m, v); break;
        case RT_SHORT: c->ret = (uint32_t)(*g_env)->CallStaticShortMethodA(g_env, k, m, v); break;
        default: c->ret = (uint32_t)(*g_env)->CallStaticIntMethodA(g_env, k, m, v); break;
        }
    } else {
        switch (rt) {
        case RT_OBJECT: c->ret = ref_to_guest(g_env,
                            (*g_env)->CallObjectMethodA(g_env, o, m, v)); break;
        case RT_I64: {
            jlong r = (*g_env)->CallLongMethodA(g_env, o, m, v);
            c->ret = (uint32_t)r; c->ret2 = (uint32_t)((uint64_t)r >> 32); break;
        }
        case RT_F32: c->ret = f32_to_bits_local(
                            (*g_env)->CallFloatMethodA(g_env, o, m, v)); break;
        case RT_F64: {
            double d = (*g_env)->CallDoubleMethodA(g_env, o, m, v);
            uint64_t u; memcpy(&u, &d, 8);
            c->ret = (uint32_t)u; c->ret2 = (uint32_t)(u >> 32); break;
        }
        case RT_VOID: (*g_env)->CallVoidMethodA(g_env, o, m, v); c->ret = 0; break;
        case RT_BOOLEAN: c->ret = (uint32_t)(*g_env)->CallBooleanMethodA(g_env, o, m, v); break;
        case RT_BYTE: c->ret = (uint32_t)(*g_env)->CallByteMethodA(g_env, o, m, v); break;
        case RT_CHAR: c->ret = (uint32_t)(*g_env)->CallCharMethodA(g_env, o, m, v); break;
        case RT_SHORT: c->ret = (uint32_t)(*g_env)->CallShortMethodA(g_env, o, m, v); break;
        default: c->ret = (uint32_t)(*g_env)->CallIntMethodA(g_env, o, m, v); break;
        }
    }
    threw = (*g_env)->ExceptionCheck(g_env);
    if (threw) {
        log_pending_exception(nm);
        if (g_trace) LOGI("  %s sig=%s args=%d", nm, sig ? sig : "?", nargs);
    } else if (g_trace) {
        LOGI("Call%s(%s%s) -> %#x (args %d)", is_static ? "Static" : "", nm,
             sig ? sig : "", c->ret, nargs);
    }
    return 1;
}

int jnibridge_dispatch(emu *e, int slot) {
    (void)e;
    emu_cpu *c = armhost_cpu;
    g_env = cur_env();
    if (!g_env) { LOGI("bridge: slot %d requested before bind", slot); return 0; }
    // Java -> native -> guest -> Java nests on the *host* stack of whichever
    // thread called in, so a cycle here exhausts the stack and ART dies while
    // trying to throw StackOverflowError. Report the depth so the cycle is
    // visible in the log before that happens.
    static _Thread_local int depth;
    depth++;
    if (depth > 8) LOGE("JNI nesting depth %d (slot %d)", depth, slot);
    // How much of the calling thread's stack is left: ART dies with a stack
    // overflow if a call chain from here uses it up.
    if ((depth & 0x3f) == 1) {
        pthread_attr_t a;
        if (pthread_getattr_np(pthread_self(), &a) == 0) {
            void *base = 0;
            size_t size = 0;
            pthread_attr_getstack(&a, &base, &size);
            pthread_attr_destroy(&a);
            char here;
            size_t left = size - (size_t)((char *)base + size - &here);
            static _Thread_local size_t lowest;
            if (!lowest || left < lowest) {
                lowest = left;
                LOGE("thread %u stack left %zu of %zu (slot %d)", c->id, left, size, slot);
            }
        }
    }
    int saved_slot = tl_slot;
    tl_slot = slot;
    int r = jnibridge_dispatch_inner(e, slot, c);
    tl_slot = saved_slot;
    depth--;
    return r;
}

static int jnibridge_dispatch_inner(emu *e, int slot, emu_cpu *c) {
    jni_ring_add(slot, c);
    if (is_call_slot(slot)) return call_from_slot(c, slot);
    switch (slot) {
        case 13: {   // Throw(env, jthrowable)
            jthrowable t = (jthrowable)ref_from_guest(g_env, c->arg[1]);
            char what[192] = "";
            if (t) {
                jclass k = (*g_env)->GetObjectClass(g_env, t);
                jmethodID ts = k ? (*g_env)->GetMethodID(g_env, k, "toString",
                                                         "()Ljava/lang/String;") : 0;
                jstring s = ts ? (jstring)(*g_env)->CallObjectMethod(g_env, t, ts) : 0;
                if ((*g_env)->ExceptionCheck(g_env)) (*g_env)->ExceptionClear(g_env);
                if (s) {
                    const char *cs = (*g_env)->GetStringUTFChars(g_env, s, 0);
                    if (cs) {
                        snprintf(what, sizeof what, "%.180s", cs);
                        (*g_env)->ReleaseStringUTFChars(g_env, s, cs);
                    }
                    (*g_env)->DeleteLocalRef(g_env, s);
                }
                if (k) (*g_env)->DeleteLocalRef(g_env, k);
            }
            char ring[720];
            jni_ring_str(ring, sizeof ring);
            // Round 145: only reported, not forwarded. Forwarding would leave a
            // pending exception in ART that the rest of the bridge does not
            // clear, and this path is being fixed at its source (NewArray).
            LOGE("Throw(handle %#x -> %p) \"%s\" NOT forwarded to ART | last "
                 "JNI calls: %s", c->arg[1], (void *)t, what[0] ? what : "?", ring);
            c->ret = 0;
            return 1;
        }
        case 14: {   // ThrowNew(env, jclass, const char* msg)
            jclass k = (jclass)ref_from_guest(g_env, c->arg[1]);
            char cls[128] = "?";
            char msg[192] = "";
            class_name_of(g_env, k, cls, sizeof cls);
            guest_cstr((const void *)(uintptr_t)c->arg[2], msg, sizeof msg);
            char ring[720];
            jni_ring_str(ring, sizeof ring);
            LOGE("ThrowNew(class=%s msg=\"%s\") handle=%#x -> not forwarded to ART "
                 "(the runtime keeps a local exception record) | last JNI calls: %s",
                 cls, msg[0] ? msg : "(null)", c->arg[1], ring);
            c->ret = 0;
            return 1;
        }
        case 34: {   // CallObjectMethod(env, jobject, jmethodID, [arg])
            jobject o = ref_from_guest(g_env, c->arg[1]);
            jmethodID m = id_from_guest(c->arg[2]);
            if (!m || !o) {
                // ART aborts on a null method id or receiver; report "no result"
                // instead so the guest's own error handling can run.
                LOGI("CallObjectMethod: null %s", !m ? "method id" : "receiver");
                c->ret = 0;
                return 1;
            }
            LOGI("CallObjectMethod(obj=%#x->%p, mid=%#x->%p)", c->arg[1],
                 (void *)o, c->arg[2], (void *)m);
            jvalue v;
            memset(&v, 0, sizeof v);
            v.l = c->arg[3] ? ref_from_guest(g_env, c->arg[3]) : 0;
            jobject r = (*g_env)->CallObjectMethodA(g_env, o, m, &v);
            if ((*g_env)->ExceptionCheck(g_env)) {
                // The argument is usually a path or a name, so log it: a missing
                // asset otherwise just becomes a silent null.
                jobject a0 = c->arg[3] ? ref_from_guest(g_env, c->arg[3]) : 0;
                if (a0) {
                    const char *s = (*g_env)->GetStringUTFChars(g_env, (jstring)a0, 0);
                    LOGI("CallObjectMethod threw; arg = \"%s\"", s ? s : "?");
                    if (s) (*g_env)->ReleaseStringUTFChars(g_env, (jstring)a0, s);
                }
                log_pending_exception("JNI call");
            }
            c->ret = ref_to_guest(g_env, r);
            return 1;
        }
        case 167: {  // NewStringUTF(env, const char*)
            const char *s = (const char *)(uintptr_t)c->arg[1];
            jstring js = (*g_env)->NewStringUTF(g_env, s ? s : "");
            c->ret = ref_to_guest(g_env, (jobject)js);
            return 1;
        }
        case 168: {  // GetStringUTFLength(env, jstring)
            jstring s = (jstring)ref_from_guest(g_env, c->arg[1]);
            c->ret = s ? (uint32_t)(*g_env)->GetStringUTFLength(g_env, s) : 0;
            return 1;
        }
        case 169: {  // GetStringUTFChars: the result must live in guest memory
            jstring s = (jstring)ref_from_guest(g_env, c->arg[1]);
            if (!s) {
                // Unity fills "no reference yet" slots with 0x0C0C0C0C, and code
                // that reads such a slot must not get that pattern back as a
                // char*: hand out an empty guest string instead.
                static uint32_t empty_str;
                if (!empty_str) {
                    empty_str = emu_alloc(g_emu, 1);
                    if (empty_str) ((char *)(uintptr_t)empty_str)[0] = 0;
                }
                if (g_trace)
                    LOGI("GetStringUTFChars: %#x is not a handle, empty string",
                         c->arg[1]);
                c->ret = empty_str;
                return 1;
            }
            const char *cs = (*g_env)->GetStringUTFChars(g_env, s, 0);
            uint32_t out = 0;
            if (cs) {
                size_t n = strlen(cs) + 1;
                out = emu_alloc(g_emu, (uint32_t)n);
                if (out) {
                    emu_copylog("jni-GetStringUTFChars", out, 0, (uint32_t)n);
                    memcpy((void *)(uintptr_t)out, cs, n);
                }
                (*g_env)->ReleaseStringUTFChars(g_env, s, cs);
            }
            LOGI("GetStringUTFChars -> \"%s\"", cs ? cs : "(null)");
            c->ret = out;
            return 1;
        }
        case 170:    // ReleaseStringUTFChars: we own the copy
            c->ret = 0;
            return 1;
        case 171: {  // GetArrayLength(env, jarray)
            jarray a = (jarray)ref_from_guest(g_env, c->arg[1]);
            c->ret = a ? (uint32_t)(*g_env)->GetArrayLength(g_env, a) : 0;
            return 1;
        }
        // Object arrays: JNIBridge.newInterfaceProxy passes a Class[] to
        // Proxy.newProxyInstance, so a null array here breaks Unity's
        // AndroidJavaProxy support.
        case 172: {  // NewObjectArray(env, jsize, jclass, jobject initial)
            jclass k = (jclass)ref_from_guest(g_env, c->arg[2]);
            jobject init = c->arg[3] ? ref_from_guest(g_env, c->arg[3]) : 0;
            jobjectArray a = (*g_env)->NewObjectArray(g_env, (jsize)c->arg[1], k, init);
            c->ret = ref_to_guest(g_env, (jobject)a);
            return 1;
        }
        case 173: {  // GetObjectArrayElement(env, jobjectArray, jsize)
            jobjectArray a = (jobjectArray)ref_from_guest(g_env, c->arg[1]);
            jobject e = a ? (*g_env)->GetObjectArrayElement(g_env, a, (jsize)c->arg[2]) : 0;
            c->ret = ref_to_guest(g_env, e);
            return 1;
        }
        case 174: {  // SetObjectArrayElement(env, jobjectArray, jsize, jobject)
            jobjectArray a = (jobjectArray)ref_from_guest(g_env, c->arg[1]);
            jobject v = c->arg[3] ? ref_from_guest(g_env, c->arg[3]) : 0;
            if (a) (*g_env)->SetObjectArrayElement(g_env, a, (jsize)c->arg[2], v);
            c->ret = 0;
            return 1;
        }
        case 21: {   // NewGlobalRef(env, jobject)
            // Dedupe through the handle table instead of minting a fresh global:
            // Unity's per-frame error path calls NewGlobalRef on a handle it
            // already owns, so before round 131 each frame added one permanent
            // ART global and filled ART's 51,200-entry table ("global reference
            // table overflow" after ~50,000 frames). ref_to_guest_ex() returns
            // the existing handle when IsSameObject matches and adds a *claim*,
            // so the guest's matching DeleteGlobalRef (case 22) removes exactly
            // that claim and the object survives for its other owners.
            jobject o = ref_from_guest(g_env, c->arg[1]);
            c->ret = ref_to_guest_ex(g_env, o, 1);
            return 1;
        }
        case 22:     // DeleteGlobalRef
        case 23: {   // DeleteLocalRef
            // Round 153: these were no-ops "on purpose" (leaking a global looked
            // cheaper than invalidating one the guest still uses). That is why a
            // *deleted* reference could not exist in this bridge - and the round
            // 152 abort was not one. They now release the caller's claim instead
            // of doing nothing, and the last claim's release is a ledger event.
            // The ART global itself stays (the object may still be referenced by
            // another claim, another thread, or a field the guest kept), so a
            // stale handle cannot become a stale ART reference; a use after the
            // last claim is logged by ref_from_guest() as use-after-release.
            ref_release(c->arg[1], slot, cur_pc(), 0);
            c->ret = 0;
            return 1;
        }
        case 24: {   // IsSameObject(env, a, b)
            jobject a = ref_from_guest(g_env, c->arg[1]);
            jobject b = ref_from_guest(g_env, c->arg[2]);
            c->ret = (uint32_t)(*g_env)->IsSameObject(g_env, a, b);
            return 1;
        }
        case 25: {   // NewLocalRef(env, jobject)
            jobject o = ref_from_guest(g_env, c->arg[1]);
            jobject l = o ? (*g_env)->NewLocalRef(g_env, o) : 0;
            c->ret = ref_to_guest(g_env, l);
            return 1;
        }
        case 29: {   // NewObjectV(env, jclass, jmethodID, va_list)
            // Round 152: this used to read four words off the va_list and treat
            // every one of them as a jobject. That is wrong for any constructor
            // whose arguments are not four references, and the one that matters is
            // com.unity3d.player.UnityWebRequest.<init>(JLjava/lang/String;
            // Ljava/util/Map;Ljava/lang/String;I)V - Unity's ARM code calls
            // NewObjectV for it. With the old code the first param (a jlong) was
            // read as an object handle, the jlong's two halves were never joined,
            // the two Strings and the Map each landed one slot early, and the
            // trailing int was read from v[4], past the end of a 4-element array.
            // Java's constructor keeps `url` = param 5, and its runSafe() does
            // `new URL(this.b)` - which is exactly the round-151 capture's
            // `java.net.MalformedURLException: no protocol: POST`: the request
            // *method* ("POST") arrived in the URL slot, so every UnityWebRequest
            // failed before it connected (which is why the socket counters never
            // saw a connect: that request is made by ART, not by guest code).
            // Decode it from the cached signature, exactly like NewObjectA above.
            jclass k = (jclass)ref_from_guest(g_env, c->arg[1]);
            jmethodID m = id_from_guest(c->arg[2]);
            const char *sig = id_sig(c->arg[2]);
            if (!k || !m) {
                LOGI("NewObjectV(%s): null %s", id_name(c->arg[2]),
                     !k ? "class" : "method id");
                c->ret = 0;
                return 1;
            }
            uint32_t w[12] = {0};
            // Round 152: armeabi-v7a passes `va_list` by value (a 4-byte
            // `struct { void* __ap; }`), so arg[3] *is* `__ap`, the address of the
            // argument block. NewObjectV(env, clazz, mid, va_list) has three named
            // parameters, so the anonymous arguments start at r3 - an odd register
            // number - and AAPCS aligns a leading 64-bit anonymous argument by
            // skipping that register. The block therefore begins with one unused
            // pad word when the signature's first parameter is J or D. Measured on
            // UnityWebRequest.<init>(J,String,Map,String,I):
            //   words = [0] [ptr.lo] [ptr.hi] ["POST"] [headers] [url] [0] ...
            // where the three handles are exactly the method, the headers map and
            // the URL. Decoding from word 0 (the pad) put every argument one slot
            // early, which CheckJNI then aborted on ("attempt to pass an instance
            // of java.lang.String as argument 3").
            int pad = (sig && sig[0] == '(' && (sig[1] == 'J' || sig[1] == 'D'));
            uint32_t ablock = c->arg[3] + (pad ? 4u : 0u);
            if (c->arg[3] && in_guest_arena(ablock, 48)) {
                const uint32_t *ap = (const uint32_t *)(uintptr_t)ablock;
                for (int i = 0; i < 12; i++) w[i] = ap[i];
            } else {
                LOGE("NewObjectV(%s): va_list %#x is not 48 readable guest bytes; "
                     "passing nulls", id_name(c->arg[2]), c->arg[3]);
            }
            jvalue v[10];
            memset(v, 0, sizeof v);
            sig_to_jvalues(sig, w, 12, v, 10);
            if (sig && strstr(sig, "Ljava/util/Map") && newobj_trace_++ < 8) {
                char cls[96] = "?";
                class_name_of(g_env, k, cls, sizeof cls);
                LOGE("NewObjectV %s sig=%s va_list=%#x pad=%d: words=%#x %#x %#x "
                     "%#x %#x %#x %#x %#x (decoded by signature from word 0)",
                     cls, sig, c->arg[3], pad, c->arg[3] ? ((const uint32_t *)
                     (uintptr_t)c->arg[3])[0] : 0,
                     c->arg[3] ? ((const uint32_t *)(uintptr_t)c->arg[3])[1] : 0,
                     c->arg[3] ? ((const uint32_t *)(uintptr_t)c->arg[3])[2] : 0,
                     c->arg[3] ? ((const uint32_t *)(uintptr_t)c->arg[3])[3] : 0,
                     c->arg[3] ? ((const uint32_t *)(uintptr_t)c->arg[3])[4] : 0,
                     c->arg[3] ? ((const uint32_t *)(uintptr_t)c->arg[3])[5] : 0,
                     c->arg[3] ? ((const uint32_t *)(uintptr_t)c->arg[3])[6] : 0,
                     c->arg[3] ? ((const uint32_t *)(uintptr_t)c->arg[3])[7] : 0);
                const char *p = strchr(sig, '(');
                int pi = 0;
                for (p = p ? p + 1 : 0; p && *p && *p != ')' && pi < 10; pi++) {
                    while (*p == '[') p++;
                    char ty = *p;
                    if (ty == 'L') {
                        while (*p && *p != ';') p++;
                        if (*p) p++;
                        char ob[200] = "";
                        jdesc(g_env, v[pi].l, ob, sizeof ob);
                        LOGE("  decoded arg %d: object -> %s", pi, ob);
                    } else {
                        if (ty == 'J' || ty == 'D')
                            LOGE("  decoded arg %d: %c -> %#llx", pi, ty,
                                 (unsigned long long)v[pi].j);
                        else
                            LOGE("  decoded arg %d: %c -> %#x", pi, ty,
                                 (unsigned)v[pi].i);
                        p++;
                    }
                }
            }
            // Round 153 ENABLES the signature decode. Round 152 kept the old
            // four-object argument list because handing ART the correct arguments
            // made the requests run and then aborted the process ~2 s later:
            //
            //   JNI DETECTED ERROR ... jobject is an invalid global reference:
            //   0x2035e (deleted reference at index 4122 in a table of size 1378)
            //
            // That abort was not a reference lifetime defect. 0x2035e is handle
            // 862, minted 2 ms earlier by `NewByteArray(len=14)`, and it reached
            // ART untranslated because sig_to_jvalues() marshalled an array
            // parameter (`[B`, the POST body of the request that had just started
            // working) as a jint instead of a reference. The fix is there; the
            // arguments below are the ones a real JNIEnv passes.
            jobject r = (*g_env)->NewObjectA(g_env, k, m, v);
            if ((*g_env)->ExceptionCheck(g_env)) {
                log_pending_exception("JNI call");
            }
            c->ret = ref_to_guest(g_env, r);
            return 1;
        }
        case 32: {   // IsInstanceOf(env, jobject, jclass)
            jobject o = ref_from_guest(g_env, c->arg[1]);
            jclass k = (jclass)ref_from_guest(g_env, c->arg[2]);
            c->ret = (o && k) ? (uint32_t)(*g_env)->IsInstanceOf(g_env, o, k) : 0;
            return 1;
        }
        case 35: {   // CallObjectMethodV(env, jobject, jmethodID, va_list)
            // A pending exception makes every following JNI call return null
            // immediately, so it has to be cleared here rather than left behind.
            if ((*g_env)->ExceptionCheck(g_env)) {
                LOGI("pending exception before %s()", id_name(c->arg[2]));
                log_pending_exception("stale");
            }
            jobject o = ref_from_guest(g_env, c->arg[1]);
            jmethodID m = id_from_guest(c->arg[2]);
            if (!m || !o) {
                LOGI("CallObjectMethodV(%s): null %s (receiver handle %#x)",
                     id_name(c->arg[2]), !m ? "method id" : "receiver", c->arg[1]);
                c->ret = 0;
                return 1;
            }
            // The guest's va_list is a pointer to its argument words.
            const uint32_t *ap = (const uint32_t *)(uintptr_t)c->arg[3];
            jvalue v[4];
            memset(v, 0, sizeof v);
            for (int i = 0; i < 4 && ap; i++)
                v[i].l = ap[i] ? ref_from_guest(g_env, ap[i]) : 0;
            jobject r = (*g_env)->CallObjectMethodA(g_env, o, m, v);
            if ((*g_env)->ExceptionCheck(g_env)) {
                log_pending_exception("JNI call");
                if (g_trace) {
                    jclass ck = (*g_env)->FindClass(g_env, "android/content/Context");
                    LOGI("  %s(receiver %p): isContext=%d", id_name(c->arg[2]),
                         (void *)o,
                         ck ? (int)(*g_env)->IsInstanceOf(g_env, o, ck) : -1);
                    if ((*g_env)->ExceptionCheck(g_env))
                        (*g_env)->ExceptionClear(g_env);
                }
            }
            c->ret = ref_to_guest(g_env, r);
            if (g_trace && slot == 35) {
                jstring js = r && (*g_env)->IsInstanceOf(g_env, r,
                        (*g_env)->FindClass(g_env, "java/lang/String"))
                        ? (jstring)r : 0;
                if (js) {
                    const char *cs = (*g_env)->GetStringUTFChars(g_env, js, 0);
                    LOGI("CallObjectMethodV(%s) -> \"%s\"", id_name(c->arg[2]), cs ? cs : "?");
                    if (cs) (*g_env)->ReleaseStringUTFChars(g_env, js, cs);
                } else {
                    LOGI("CallObjectMethodV(%s) -> %p", id_name(c->arg[2]), (void *)r);
                }
            }
            return 1;
        }
        case 6: {    // FindClass(env, const char*)
            const char *name = (const char *)(uintptr_t)c->arg[1];
            jclass k = find_class(name);
            c->ret = ref_to_guest_ex(g_env, (jobject)k, 1);
            return 1;
        }
        case 31: {   // GetObjectClass(env, jobject) -> jclass (a reference, not an ID)
            jobject o = ref_from_guest(g_env, c->arg[1]);
            jclass k = (*g_env)->GetObjectClass(g_env, o);
            c->ret = ref_to_guest(g_env, (jobject)k);
            return 1;
        }
        case 113: {  // GetStaticMethodID(env, jclass, name, signature)
            jclass k = (jclass)ref_from_guest(g_env, c->arg[1]);
            const char *name = (const char *)(uintptr_t)c->arg[2];
            const char *sig = (const char *)(uintptr_t)c->arg[3];
            jmethodID id = k ? (*g_env)->GetStaticMethodID(g_env, k, name, sig) : 0;
            LOGI("GetStaticMethodID(%s, %s) -> %p", name ? name : "?",
                 sig ? sig : "?", (void *)id);
            c->ret = id_to_guest_sig(id, name, sig);
            return 1;
        }
        case 33: {   // GetMethodID(env, jclass, name, signature)
            jclass k = (jclass)ref_from_guest(g_env, c->arg[1]);
            const char *name = (const char *)(uintptr_t)c->arg[2];
            const char *sig = (const char *)(uintptr_t)c->arg[3];
            if (!k) {
                // ART aborts on a null class; return "not found" instead so the
                // guest's own error handling can run.
                LOGI("GetMethodID(%s): null class", name ? name : "?");
                c->ret = 0;
                return 1;
            }
            jmethodID id = (*g_env)->GetMethodID(g_env, k, name, sig);
            LOGI("GetMethodID(%s, %s) -> %p", name ? name : "?", sig ? sig : "?", (void *)id);
            c->ret = id_to_guest_sig(id, name, sig);
            return 1;
        }
        case 19: {   // PushLocalFrame(env, capacity)
            // Round 153: the guest does use this, and answering "success" without
            // telling ART (or the ledger) meant the frame's scope was lost. The
            // frame is real on both sides now: ART gets its PushLocalFrame and
            // the ledger remembers where this thread's claims start, so
            // PopLocalFrame can release exactly the claims the frame created.
            jint cap = (jint)c->arg[1];
            jint rr = (*g_env)->PushLocalFrame(g_env, cap);
            if (rr == 0 && tl_frame_depth < REF_FRAME_MAX) {
                tl_frame_mark[tl_frame_depth] = tl_claim_n;
                tl_frame_cap[tl_frame_depth] = (int)cap;
                tl_frame_depth++;
            }
            g_ref_frames++;
            if (g_ref_frames <= 8)
                LOGI("PushLocalFrame(%d) -> %d (frame depth %d, %d claims tracked, "
                     "slot %d pc %#x)", (int)cap, (int)rr, tl_frame_depth,
                     tl_claim_n, slot, cur_pc());
            c->ret = (uint32_t)rr;
            return 1;
        }
        case 20: {   // PopLocalFrame(env, jobject result)
            jobject r = ref_from_guest(g_env, c->arg[1]);
            jobject out = (*g_env)->PopLocalFrame(g_env, r);
            int released = 0, mark = -1;
            if (tl_frame_depth > 0) {
                tl_frame_depth--;
                mark = tl_frame_mark[tl_frame_depth];
                if (mark >= 0 && mark <= tl_claim_n) {
                    // Release the claims this thread minted inside the frame,
                    // newest first so the journal can simply be truncated.
                    for (int i = tl_claim_n - 1; i >= mark; i--)
                        if (tl_claim[i].h) {
                            ref_release(tl_claim[i].h, slot, cur_pc(), 1);
                            released++;
                        }
                    tl_claim_n = mark;
                }
            }
            g_ref_pops++;
            g_ref_pop_released += (uint64_t)released;
            c->ret = ref_to_guest(g_env, out);
            if (g_ref_pops <= 8)
                LOGI("PopLocalFrame(handle %#x -> %p) -> %#x: released %d claim(s) "
                     "from frame depth %d (slot %d pc %#x)", c->arg[1], (void *)r,
                     c->ret, released, tl_frame_depth, slot, cur_pc());
            return 1;
        }
        // Fields. Unity's AndroidJNI layer reads Java fields (the activity,
        // the asset manager, version strings) and a null here turns into a null
        // object that a later String copy walks off of.
        case 94: {   // GetFieldID(env, jclass, name, signature)
            jclass k = (jclass)ref_from_guest(g_env, c->arg[1]);
            jfieldID id = k ? (*g_env)->GetFieldID(g_env, k,
                    (const char *)(uintptr_t)c->arg[2],
                    (const char *)(uintptr_t)c->arg[3]) : 0;
            if ((*g_env)->ExceptionCheck(g_env)) {
                log_pending_exception("GetFieldID");
                c->ret = 0;
                return 1;
            }
            c->ret = id_to_guest(id);
            return 1;
        }
        case 144: {  // GetStaticFieldID(env, jclass, name, signature)
            jclass k = (jclass)ref_from_guest(g_env, c->arg[1]);
            jfieldID id = k ? (*g_env)->GetStaticFieldID(g_env, k,
                    (const char *)(uintptr_t)c->arg[2],
                    (const char *)(uintptr_t)c->arg[3]) : 0;
            if ((*g_env)->ExceptionCheck(g_env)) {
                log_pending_exception("GetStaticFieldID");
                c->ret = 0;
                return 1;
            }
            c->ret = id_to_guest(id);
            return 1;
        }
        case 95: {   // GetObjectField
            jobject o = ref_from_guest(g_env, c->arg[1]);
            jfieldID f = id_from_guest(c->arg[2]);
            c->ret = (o && f) ? ref_to_guest(g_env,
                    (*g_env)->GetObjectField(g_env, o, f)) : 0;
            return 1;
        }
        case 145: {  // GetStaticObjectField
            jclass k = (jclass)ref_from_guest(g_env, c->arg[1]);
            jfieldID f = id_from_guest(c->arg[2]);
            // Round 243/244: probe every static object read on the UnityPlayer class.
            // Round 244: the id is logged even when it is 0 ((nil)), so a missing
            // FromReflectedField id can never hide again.
            if (k && g_unity_class && (*g_env)->IsSameObject(g_env, k, g_unity_class)) {
                if (!g_current_activity_ours) {
                    g_current_activity_ours = (*g_env)->GetStaticFieldID(g_env, g_unity_class,
                            "currentActivity", "Landroid/app/Activity;");
                    if ((*g_env)->ExceptionCheck(g_env)) {
                        log_pending_exception("GetStaticFieldID(currentActivity, probe)");
                        g_current_activity_ours = 0;
                    }
                }
                if (!g_proxy_class) g_proxy_class = find_class("com/kzn/armhost/ProxyActivity");
                if (!g_proxy_asserted_field && g_proxy_class) {
                    g_proxy_asserted_field = (*g_env)->GetStaticFieldID(g_env, g_proxy_class,
                            "activityAsserted", "Z");
                    if ((*g_env)->ExceptionCheck(g_env)) {
                        log_pending_exception("GetStaticFieldID(activityAsserted, probe)");
                        g_proxy_asserted_field = 0;
                    }
                }
                jobject guest_val = f ? (*g_env)->GetStaticObjectField(g_env, k, f) : 0;
                jobject our_val = g_current_activity_ours
                        ? (*g_env)->GetStaticObjectField(g_env, g_unity_class, g_current_activity_ours)
                        : 0;
                int asserted = (g_proxy_class && g_proxy_asserted_field)
                        ? (int)(*g_env)->GetStaticBooleanField(g_env, g_proxy_class,
                                                               g_proxy_asserted_field) : -1;
                LOGE("harness: GetStaticObjectField(UnityPlayer): guest-id=%p our-id=%p "
                     "guest-val=%p our-val=%p asserted=%d%s",
                     (void *)f, (void *)g_current_activity_ours,
                     (void *)guest_val, (void *)our_val, asserted,
                     f ? "" : " (GUEST ID IS ZERO)");
                c->ret = ref_to_guest(g_env, guest_val);
                return 1;
            }
            c->ret = (k && f) ? ref_to_guest(g_env,
                    (*g_env)->GetStaticObjectField(g_env, k, f)) : 0;
            return 1;
        }
        case 96: case 97: case 98: case 99: case 100: case 102: {  // scalar fields
            jobject o = ref_from_guest(g_env, c->arg[1]);
            jfieldID f = id_from_guest(c->arg[2]);
            c->ret = 0;
            if (o && f) {
                switch (slot) {
                    case 96: c->ret = (uint32_t)(*g_env)->GetBooleanField(g_env, o, f); break;
                    case 97: c->ret = (uint32_t)(int32_t)(*g_env)->GetByteField(g_env, o, f); break;
                    case 98: c->ret = (uint32_t)(*g_env)->GetCharField(g_env, o, f); break;
                    case 99: c->ret = (uint32_t)(int32_t)(*g_env)->GetShortField(g_env, o, f); break;
                    case 100: c->ret = (uint32_t)(*g_env)->GetIntField(g_env, o, f); break;
                    default: c->ret = f32_to_bits_local((*g_env)->GetFloatField(g_env, o, f)); break;
                }
            }
            return 1;
        }
        case 101: {  // GetLongField: 64-bit result in r0:r1
            jobject o = ref_from_guest(g_env, c->arg[1]);
            jfieldID f = id_from_guest(c->arg[2]);
            jlong v = (o && f) ? (*g_env)->GetLongField(g_env, o, f) : 0;
            c->ret = (uint32_t)v;
            c->ret2 = (uint32_t)((uint64_t)v >> 32);
            return 1;
        }
        case 146: case 147: case 148: case 149: case 150: case 152: {
            jclass k = (jclass)ref_from_guest(g_env, c->arg[1]);
            jfieldID f = id_from_guest(c->arg[2]);
            c->ret = 0;
            if (k && f) {
                switch (slot) {
                    case 146: c->ret = (uint32_t)(*g_env)->GetStaticBooleanField(g_env, k, f); break;
                    case 147: c->ret = (uint32_t)(int32_t)(*g_env)->GetStaticByteField(g_env, k, f); break;
                    case 148: c->ret = (uint32_t)(*g_env)->GetStaticCharField(g_env, k, f); break;
                    case 149: c->ret = (uint32_t)(int32_t)(*g_env)->GetStaticShortField(g_env, k, f); break;
                    case 150: c->ret = (uint32_t)(*g_env)->GetStaticIntField(g_env, k, f); break;
                    default: c->ret = f32_to_bits_local((*g_env)->GetStaticFloatField(g_env, k, f)); break;
                }
            }
            return 1;
        }
        case 151: {  // GetStaticLongField
            jclass k = (jclass)ref_from_guest(g_env, c->arg[1]);
            jfieldID f = id_from_guest(c->arg[2]);
            jlong v = (k && f) ? (*g_env)->GetStaticLongField(g_env, k, f) : 0;
            c->ret = (uint32_t)v;
            c->ret2 = (uint32_t)((uint64_t)v >> 32);
            return 1;
        }
        // --- primitive arrays: slots 175..214 (round 131) -------------------
        // Slots counted from the NDK's `struct JNINativeInterface` (jni.h):
        // 175..182 New<Type>Array, 183..190 Get<Type>ArrayElements,
        // 191..198 Release<Type>ArrayElements, 199..206 Get<Type>ArrayRegion,
        // 207..214 Set<Type>ArrayRegion, in the order
        // Boolean Byte Char Short Int Long Float Double.
        case 175: case 176: case 177: case 178:
        case 179: case 180: case 181: case 182: {   // New<Type>Array(env, len)
            // Round 145: New<Type>Array takes (JNIEnv*, jsize) - there is no
            // jclass argument (only NewObjectArray has one). This read arg[1] as
            // a class handle and arg[2] as the length, so the class was looked
            // up from the *length* (never a handle -> 0) and the length was
            // whatever happened to be in r2:
            //
            //     11-08 03:55:29.733 NewByteArray(len=-2147452096) -> null
            //     (no class or length) 0
            //
            // That is the null array Unity's JNIBridge then threw
            // java.lang.IllegalArgumentException: Null parameter detected over,
            // and its own copy into the missing array is the one-byte store to
            // address 0 that aborted the frame and left PlayerLoop's recursion
            // flag set (77,246 empty nativeRender calls). The length is arg[1].
            int type = slot - 175;
            jsize n = (jsize)c->arg[1];
            jarray a = 0;
            if (n >= 0) {
                switch (type) {
                case AT_BOOLEAN: a = (*g_env)->NewBooleanArray(g_env, n); break;
                case AT_BYTE:    a = (*g_env)->NewByteArray(g_env, n); break;
                case AT_CHAR:    a = (*g_env)->NewCharArray(g_env, n); break;
                case AT_SHORT:   a = (*g_env)->NewShortArray(g_env, n); break;
                case AT_INT:     a = (*g_env)->NewIntArray(g_env, n); break;
                case AT_LONG:    a = (*g_env)->NewLongArray(g_env, n); break;
                case AT_FLOAT:   a = (*g_env)->NewFloatArray(g_env, n); break;
                case AT_DOUBLE:  a = (*g_env)->NewDoubleArray(g_env, n); break;
                }
            } else {
                // A negative length is a guest bug or a marshalling error, and
                // it must not be silent: ART throws NegativeArraySizeException
                // for this, and a caller that gets null back dies later.
                LOGE("New%sArray: length %d is negative - the guest passed a "
                     "pointer or an uninitialised word where a jsize belongs",
                     kArrName[type], (int)n);
            }
            if ((*g_env)->ExceptionCheck(g_env)) log_pending_exception("NewArray");
            uint32_t h = ref_to_guest(g_env, a);
            if (arr_log(slot))
                LOGI("New%sArray(len=%d) -> %s %#x", kArrName[type], (int)n,
                     a ? "handle" : "null", h);
            c->ret = h;
            return 1;
        }
        case 183: case 184: case 185: case 186:
        case 187: case 188: case 189: case 190: {   // Get<Type>ArrayElements
            int type = slot - 183;
            jarray a = (jarray)ref_from_guest(g_env, c->arg[1]);
            uint32_t iscopy = c->arg[2];
            if (!a) {
                LOGE("Get%sArrayElements: handle %#x is not a live array",
                     kArrName[type], c->arg[1]);
                c->ret = 0;
                return 1;
            }
            jsize n = (*g_env)->GetArrayLength(g_env, a);
            uint32_t esz = kArrSize[type];
            uint32_t bytes = (uint32_t)n * esz;
            uint32_t buf = emu_alloc(g_emu, bytes ? bytes : esz);
            if (!buf) {
                LOGE("Get%sArrayElements: emu_alloc(%u) failed for %d elements",
                     kArrName[type], bytes, (int)n);
                c->ret = 0;
                return 1;
            }
            if (n > 0) {
                arr_read(type, a, 0, n, (void *)(uintptr_t)buf);
                if ((*g_env)->ExceptionCheck(g_env)) {
                    LOGE("Get%sArrayElements: reading %d elements failed",
                         kArrName[type], (int)n);
                    log_pending_exception("GetArrayElements");
                    emu_free(g_emu, buf);
                    c->ret = 0;
                    return 1;
                }
            }
            // isCopy is a guest pointer, and guest memory is host memory, so it
            // is written in place. JNI_TRUE: the guest got a copy, not the VM's
            // array (so it must call Release, which copies back).
            if (iscopy && in_guest_arena(iscopy, 1))
                *(uint8_t *)(uintptr_t)iscopy = JNI_TRUE;
            pin_add(c->arg[1], buf, n, type);
            if (arr_log(slot))
                LOGI("Get%sArrayElements(handle %#x -> %d elements) -> guest %#x "
                     "(copied, isCopy=%d)", kArrName[type], c->arg[1], (int)n, buf,
                     iscopy ? 1 : 0);
            c->ret = buf;
            return 1;
        }
        case 191: case 192: case 193: case 194:
        case 195: case 196: case 197: case 198: {   // Release<Type>ArrayElements
            int type = slot - 191;
            jarray a = (jarray)ref_from_guest(g_env, c->arg[1]);
            uint32_t elems = c->arg[2];
            jint mode = (jint)c->arg[3];
            jsize n = 0;
            int ptype = type;
            if (!elems) {          // JNI allows releasing a null elements pointer
                c->ret = 0;
                return 1;
            }
            if (!pin_take(c->arg[1], elems, &n, &ptype)) {
                // Either the pin table overflowed (logged once when it happened)
                // or this pointer did not come from Get<Type>ArrayElements.
                // Guessing its provenance and calling emu_free() on it could
                // corrupt the guest heap, so leave it alone and say so.
                if (arr_log(slot))
                    LOGE("Release%sArrayElements: %#x is not a pinned buffer "
                         "(handle %#x, mode %d)", kArrName[type], elems, c->arg[1],
                         (int)mode);
                c->ret = 0;
                return 1;
            }
            if (mode != JNI_ABORT && a && n > 0) {
                arr_write(ptype, a, 0, n, (const void *)(uintptr_t)elems);
                if ((*g_env)->ExceptionCheck(g_env)) {
                    LOGE("Release%sArrayElements: writing back %d elements failed",
                         kArrName[type], (int)n);
                    log_pending_exception("ReleaseArrayElements");
                }
            }
            emu_free(g_emu, elems);   // the buffer is ours, always give it back
            if (arr_log(slot))
                LOGI("Release%sArrayElements(handle %#x -> %d elements, mode %d): "
                     "copied back=%d, freed %#x", kArrName[type], c->arg[1], (int)n,
                     (int)mode, mode != JNI_ABORT ? 1 : 0, elems);
            c->ret = 0;
            return 1;
        }
        case 199: case 200: case 201: case 202:
        case 203: case 204: case 205: case 206: {   // Get<Type>ArrayRegion
            int type = slot - 199;
            jarray a = (jarray)ref_from_guest(g_env, c->arg[1]);
            jsize start = (jsize)c->arg[2], n = (jsize)c->arg[3];
            uint32_t dst = arg5(c);
            if (!a) {
                LOGE("Get%sArrayRegion: handle %#x is not a live array",
                     kArrName[type], c->arg[1]);
                c->ret = 0;
                return 1;
            }
            if (n <= 0 || start < 0) {   // nothing to copy; JNI checks the rest
                c->ret = 0;
                return 1;
            }
            if (!in_guest_arena(dst, (uint32_t)n * kArrSize[type])) {
                LOGE("Get%sArrayRegion(handle %#x, start %d, len %d): buffer %#x "
                     "is not %u bytes of guest memory", kArrName[type], c->arg[1],
                     (int)start, (int)n, dst, (unsigned)((uint32_t)n * kArrSize[type]));
                c->ret = 0;
                return 1;
            }
            arr_read(type, a, start, n, (void *)(uintptr_t)dst);
            int failed = (*g_env)->ExceptionCheck(g_env);
            if (failed) log_pending_exception("GetArrayRegion");
            if (arr_log(slot))
                LOGI("Get%sArrayRegion(handle %#x, start %d, len %d) -> %s",
                     kArrName[type], c->arg[1], (int)start, (int)n,
                     failed ? "FAILED" : "copied");
            c->ret = 0;
            return 1;
        }
        case 207: case 208: case 209: case 210:
        case 211: case 212: case 213: case 214: {   // Set<Type>ArrayRegion
            int type = slot - 207;
            jarray a = (jarray)ref_from_guest(g_env, c->arg[1]);
            jsize start = (jsize)c->arg[2], n = (jsize)c->arg[3];
            uint32_t src = arg5(c);
            if (!a) {
                LOGE("Set%sArrayRegion: handle %#x is not a live array",
                     kArrName[type], c->arg[1]);
                c->ret = 0;
                return 1;
            }
            if (n <= 0 || start < 0) {
                c->ret = 0;
                return 1;
            }
            if (!in_guest_arena(src, (uint32_t)n * kArrSize[type])) {
                LOGE("Set%sArrayRegion(handle %#x, start %d, len %d): buffer %#x "
                     "is not %u bytes of guest memory", kArrName[type], c->arg[1],
                     (int)start, (int)n, src, (unsigned)((uint32_t)n * kArrSize[type]));
                c->ret = 0;
                return 1;
            }
            arr_write(type, a, start, n, (const void *)(uintptr_t)src);
            int failed = (*g_env)->ExceptionCheck(g_env);
            if (failed) log_pending_exception("SetArrayRegion");
            if (arr_log(slot))
                LOGI("Set%sArrayRegion(handle %#x, start %d, len %d) -> %s",
                     kArrName[type], c->arg[1], (int)start, (int)n,
                     failed ? "FAILED" : "copied");
            c->ret = 0;
            return 1;
        }
        case 8: {    // FromReflectedField(env, jobject java.lang.reflect.Field)
            // Round 244: the field direction of slot 7, which was missing. Unity
            // resolves a field id for GetStatic/GetField through
            // AndroidReflection.GetFieldMember + AndroidJNISafe.FromReflectedField
            // and only falls back to GetStaticFieldID when that throws; with this
            // case absent the bridge answered 0, _AndroidJNIHelper.GetFieldID
            // returned 0 *without throwing* (its zero check is in the catch path),
            // and _GetStatic called GetStaticObjectField(m_jclass, 0) - which this
            // bridge answered with 0 without ever reading the field. That is the
            // null receiver CriWareInitializer.Initialize died on in rounds
            // 239-243, and it breaks every reflected field access, not just
            // currentActivity. Fields need no signature in this table: the Get/Set
            // slot decides the type, so plain id_to_guest is enough.
            jobject fo = ref_from_guest(g_env, c->arg[1]);
            jfieldID id = fo ? (*g_env)->FromReflectedField(g_env, fo) : 0;
            if ((*g_env)->ExceptionCheck(g_env)) log_pending_exception("FromReflectedField");
            uint32_t h = id_to_guest(id);
            if (g_reflected_field_logs < 8) {
                g_reflected_field_logs++;
                LOGE("FromReflectedField(%#x -> %p) -> id handle %#x%s",
                     c->arg[1], (void *)id, h, id ? "" : " (NO ID)");
            } else if (arr_log(slot)) {
                LOGI("FromReflectedField(%#x -> %p) -> id handle %#x",
                     c->arg[1], (void *)id, h);
            }
            c->ret = h;
            return 1;
        }
        case 7: {    // FromReflectedMethod(env, jobject java.lang.reflect.Method)
            // The guest asks for a jmethodID from a reflected Method. The id is
            // real, so a later Call<Type>Method through it reaches the method -
            // but only if the table also knows the *signature*, because a guest
            // argument list is just words and sig_to_jvalues needs the types.
            // Round 143: the signature (and the name) are recovered from the
            // Method object itself; without them every call through this id
            // marshalled zero arguments and threw NullPointerException in ART.
            jobject m = ref_from_guest(g_env, c->arg[1]);
            jmethodID id = m ? (*g_env)->FromReflectedMethod(g_env, m) : 0;
            if ((*g_env)->ExceptionCheck(g_env)) log_pending_exception("FromReflectedMethod");
            char nm[128] = "", sg[128] = "";
            if (m) method_desc_from_reflected(g_env, m, nm, sizeof nm, sg, sizeof sg);
            uint32_t h = id_to_guest_sig(id, nm, sg);
            if (arr_log(slot))
                LOGI("FromReflectedMethod(%#x -> %p) -> id handle %#x name=%s sig=%s%s",
                     c->arg[1], (void *)id, h, nm[0] ? nm : "?",
                     sg[0] ? sg : "?", (sg[0] && sg[1]) ? "" : " (no signature)");
            c->ret = h;
            return 1;
        }
        case 9: {    // ToReflectedMethod(env, jclass, jmethodID, jboolean isStatic)
            // Round 143: the other direction of slot 7 and the same id table. The
            // guest reaches it right after a proxy callback: Unity asks ART for a
            // java.lang.reflect.Method so it can describe (or invoke) a method it
            // only holds an id for. Returning 0 made ART throw
            // NoSuchMethodError, which the proxy path reported as a dispatch
            // failure for ServiceConnection.onServiceConnected.
            jclass k = (jclass)ref_from_guest(g_env, c->arg[1]);
            jmethodID mid = (jmethodID)id_from_guest(c->arg[2]);
            jboolean is_static = (jboolean)(c->arg[3] & 0xff);
            jobject r = 0;
            if (k && mid)
                r = (*g_env)->ToReflectedMethod(g_env, k, mid, is_static);
            if ((*g_env)->ExceptionCheck(g_env)) log_pending_exception("ToReflectedMethod");
            uint32_t h = ref_to_guest(g_env, r);
            if (arr_log(slot))
                LOGI("ToReflectedMethod(cls=%#x mid=%#x [%s%s] static=%d) -> %s %#x",
                     c->arg[1], c->arg[2], id_name(c->arg[2]), id_sig(c->arg[2]),
                     (int)is_static, h ? "handle" : "null", h);
            c->ret = h;
            return 1;
        }
        case 230: {  // GetDirectBufferAddress(env, jobject direct ByteBuffer)
            // Only a buffer whose bytes live in the guest arena can be handed to
            // 32-bit code. Anything else (a Java-allocated direct buffer) would
            // have to be truncated to a 32-bit pointer, so it returns 0 instead
            // and the reason is logged.
            jobject b = ref_from_guest(g_env, c->arg[1]);
            void *p = b ? (*g_env)->GetDirectBufferAddress(g_env, b) : 0;
            jlong cap = b ? (*g_env)->GetDirectBufferCapacity(g_env, b) : -1;
            if (p && (uintptr_t)p >= EMU_ARENA_BASE &&
                (uintptr_t)p + 1 <= (uint64_t)EMU_ARENA_BASE + g_emu->arena_size) {
                c->ret = (uint32_t)(uintptr_t)p;
                if (arr_log(slot))
                    LOGI("GetDirectBufferAddress(%#x) -> %p (guest arena, capacity "
                         "%lld), returned as the guest pointer", c->arg[1], p,
                         (long long)cap);
            } else {
                c->ret = 0;
                if (arr_log(slot))
                    LOGE("GetDirectBufferAddress(%#x) -> %p (capacity %lld) is not "
                         "guest memory: returning 0", c->arg[1], p, (long long)cap);
            }
            return 1;
        }
        case 231: {  // GetDirectBufferCapacity(env, jobject)
            jobject b = ref_from_guest(g_env, c->arg[1]);
            jlong cap = b ? (*g_env)->GetDirectBufferCapacity(g_env, b) : -1;
            c->ret = (uint32_t)cap;
            c->ret2 = (uint32_t)((uint64_t)cap >> 32);
            return 1;
        }
        case 229: {  // NewDirectByteBuffer(env, void* address, jlong capacity)
            // The guest's address *is* a host address in the arena, so the buffer
            // can wrap the guest memory directly; nothing is copied.
            uint32_t addr = c->arg[1];
            uint64_t cap = ((uint64_t)c->arg[3] << 32) | c->arg[2];
            jobject b = 0;
            if (addr && in_guest_arena(addr, (uint32_t)(cap > 0xFFFFFFFFull ? 0 : cap)))
                b = (*g_env)->NewDirectByteBuffer(g_env, (void *)(uintptr_t)addr,
                                                  (jlong)cap);
            if ((*g_env)->ExceptionCheck(g_env)) log_pending_exception("NewDirectByteBuffer");
            uint32_t h = ref_to_guest(g_env, b);
            if (arr_log(slot))
                LOGI("NewDirectByteBuffer(%#x, %lld) -> %s %#x", addr,
                     (long long)cap, b ? "handle" : "null", h);
            c->ret = h;
            return 1;
        }
        case 18: {   // FatalError(env, const char *msg): ART prints and aborts
            const char *m = (const char *)(uintptr_t)c->arg[1];
            LOGE("JNI FatalError: %s", m ? m : "?");
            c->ret = 0;
            return 1;
        }
        case 27: {   // AllocObject(env, jclass)
            jclass k = (jclass)ref_from_guest(g_env, c->arg[1]);
            c->ret = ref_to_guest(g_env, k ? (*g_env)->AllocObject(g_env, k) : 0);
            return 1;
        }
        case 28:     // NewObject(env, jclass, jmethodID, ...): arguments follow arg3
        case 30: {   // NewObjectA(env, jclass, jmethodID, jvalue[])
            jclass k = (jclass)ref_from_guest(g_env, c->arg[1]);
            jmethodID m = id_from_guest(c->arg[2]);
            const char *sig = id_sig(c->arg[2]);
            if (!k || !m) {
                LOGI("NewObject(%s): null %s", id_name(c->arg[2]),
                     !k ? "class" : "method id");
                c->ret = 0;
                return 1;
            }
            uint32_t w[12] = {0};
            collect_arg_words(c, slot == 28 ? 1 : 2, w, 12);
            jvalue v[10];
            memset(v, 0, sizeof v);
            sig_to_jvalues(sig, w, 12, v, 10);
            // Round 152: a Java constructor whose argument list is not all refs
            // cannot be checked by eye from the log - and the one that matters is
            // com.unity3d.player.UnityWebRequest.<init>(J,String,Map,String,I),
            // whose Java body keeps String url = param 4, Map headers = param 3,
            // String method = param 2. Round 151's capture had Unity report
            // `java.net.MalformedURLException: no protocol: POST` from that Java
            // runSafe() (`new URL(this.b)`), i.e. the *method* "POST" arrived in
            // the URL slot, so log every argument of every NewObject with a Map in
            // its signature: the signature, the words collected from r3/stack (or
            // the jvalue array), and each parameter decoded by its own type.
            if (sig && strstr(sig, "Ljava/util/Map") && newobj_trace_++ < 8) {
                char cls[96] = "?";
                class_name_of(g_env, k, cls, sizeof cls);
                LOGE("NewObject %s sig=%s (slot %d, arg-mode %s): words=%#x %#x "
                     "%#x %#x %#x %#x %#x %#x",
                     cls, sig, slot, slot == 28 ? "r3+stack" : "jvalue[]",
                     w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7]);
                const char *p = strchr(sig, '(');
                int pi = 0;
                for (p = p ? p + 1 : 0; p && *p && *p != ')' && pi < 10; pi++) {
                    while (*p == '[') p++;
                    char ty = *p;
                    char ob[200] = "";
                    if (ty == 'L') {
                        while (*p && *p != ';') p++;
                        if (*p) p++;
                        jdesc(g_env, v[pi].l, ob, sizeof ob);
                        LOGE("  arg %d: %-28s -> %s", pi, "object", ob);
                    } else {
                        if (ty == 'J' || ty == 'D')
                            LOGE("  arg %d: %c -> %#llx", pi, ty,
                                 (unsigned long long)v[pi].j);
                        else
                            LOGE("  arg %d: %c -> %#x", pi, ty,
                                 (unsigned)v[pi].i);
                        p++;
                    }
                }
            }
            jobject r = (*g_env)->NewObjectA(g_env, k, m, v);
            if ((*g_env)->ExceptionCheck(g_env)) log_pending_exception(id_name(c->arg[2]));
            c->ret = ref_to_guest(g_env, r);
            return 1;
        }
        case 26:     // EnsureLocalCapacity
            c->ret = 0;
            return 1;
        default:
            return 0;
    }
}

// --- one trampoline per shape ---------------------------------------------

// initJni(Landroid/content/Context;)V
static void tramp_initJni(JNIEnv *env, jobject self, jobject context) {
    uint32_t fn = arm_jni_find_native("initJni");
    if (!fn) { LOGE("initJni not registered by the guest"); return; }
    uint32_t args[3] = { arm_jni_env(g_emu), ref_to_guest(env, self),
                         ref_to_guest(env, context) };
    LOGI("java->guest initJni(fn=%#x self=%#x ctx=%#x)", fn, args[1], args[2]);
    // The instruction trace is armed by the *gfx* entry points now: initJni's
    // own trace used up the global budget before nativeRecreateGfxState ran.
    uint32_t r = emu_call(g_emu, fn, args, 3);
    LOGI("initJni returned %#x%s", r, g_emu->main_cpu.stop ? " (stopped)" : "");
}

// Calls a guest native by the name the guest registered. `args` are the *whole*
// guest argument list including the JNIEnv and the `this` object: a JNI native is
// declared (JNIEnv*, jobject thiz, <real args>), and leaving `thiz` out shifts
// every real argument by one word. That is exactly what happened to
// nativeRecreateGfxState: it received mode in thiz, the Surface in mode, and 0 in
// surface, so it took the "surface removed" branch and never created a window.
static uint32_t guest_invoke(const char *name, const uint32_t *args, int n) {
    uint32_t fn = arm_jni_find_native(name);
    if (!fn) { LOGE("%s not registered by the guest", name); return 0; }
    LOGI("java->guest %s", name);
    uint32_t r = emu_call(g_emu, fn, args, n);
    // A Java exception left pending by anything the guest did through the
    // bridge is thrown out of *this* native when it returns to Java, which shows
    // up as an InvocationTargetException and silently skips the rest of the
    // lifecycle call (windowFocusChanged, resume). Report and clear it here.
    JNIEnv *env = cur_env();
    if (env && (*env)->ExceptionCheck(env)) {
        LOGE("%s left a pending Java exception", name);
        log_pending_exception(name);
    }
    return r;
}

#define G_ENV arm_jni_env(g_emu)
// The `this` object every UnityPlayer native receives as its second argument.
#define G_SELF ref_to_guest(env, self)

// --- UnityPlayer ----------------------------------------------------------

static void t_done(JNIEnv *env, jobject self) {
    uint32_t a[2] = { G_ENV, G_SELF };
    guest_invoke("nativeDone", a, 2);
}
static jboolean t_pause(JNIEnv *env, jobject self) {
    uint32_t a[2] = { G_ENV, G_SELF };
    return (jboolean)guest_invoke("nativePause", a, 2);
}
static jboolean t_resume(JNIEnv *env, jobject self) {
    uint32_t a[2] = { G_ENV, G_SELF };
    return (jboolean)guest_invoke("nativeResume", a, 2);
}
static void t_lowmemory(JNIEnv *env, jobject self) {
    uint32_t a[2] = { G_ENV, G_SELF };
    guest_invoke("nativeLowMemory", a, 2);
}
static void t_focus(JNIEnv *env, jobject self, jboolean focused) {
    uint32_t a[3] = { G_ENV, G_SELF, (uint32_t)focused };
    LOGI("nativeFocusChanged(%d)", (int)focused);
    guest_invoke("nativeFocusChanged", a, 3);
}
// Round 260: render-pump re-entry guard (see t_render). One named edit: remove these three
// variables and the `render_halted` branch to restore the old behaviour.
static int render_halted;          // set once a frame was stopped mid-frame
static long render_suppressed;     // nativeRender calls answered without entering the guest
static long render_completed;      // frames that ran to completion before the halt
static jboolean t_render(JNIEnv *env, jobject self) {
    uint32_t a[2] = { G_ENV, G_SELF };
    // Round 260: the halt must be checked BEFORE entering the guest - the first version of
    // this guard checked it after guest_invoke(), so the guest was entered 54,792 times
    // anyway (round 260's first capture showed exactly that). Every later call is answered
    // "handled" here, without entering the guest.
    if (render_halted) {
        render_suppressed++;
        if (render_suppressed == 1 || (render_suppressed % 1000) == 0)
            LOGE("nativeRender suppressed after the stopped frame (call %ld; %ld frames completed "
                 "before the halt)", render_suppressed, (long)render_completed);
        return (jboolean)1;
    }
    uint32_t r = guest_invoke("nativeRender", a, 2);
    // UnityPlayer$e.queueIdle does `if (!nativeRender()) UnityPlayer.d(player)`,
    // i.e. a false return makes Unity finish the Activity. A frame that was
    // stopped by a guest fault (or by Mono aborting) must not be read as "quit":
    // that is why the process used to vanish with no trace at all. Keep the
    // engine alive and report the frame as handled.
    //
    // Round 260: but do NOT keep calling nativeRender afterwards. A stopped frame
    // is not unwound, so the next call re-enters Unity's PlayerLoop (round 258:
    // 54,713 x "PlayerLoop internal function has been called recursively", once per
    // frame, because the idle handler immediately asked for another frame). The
    // audio callback has a depth guard for the same hazard; this is the render
    // path's equivalent. Unwinding/resuming the stopped frame is a separate
    // problem and is not attempted here.
    if (armhost_last_call_stopped) {
        render_halted = 1;
        LOGE("nativeRender was stopped mid-frame; halting the render pump (activity kept alive; "
             "%ld frames completed before the halt)", (long)render_completed);
        return (jboolean)1;
    }
    render_completed++;
    return (jboolean)r;
}
static void t_recreate(JNIEnv *env, jobject self, jint mode, jobject surface) {
    uint32_t sh = ref_to_guest(env, surface);
    LOGI("nativeRecreateGfxState(mode=%d, surface=%p -> %#x)", (int)mode,
         (void *)surface, sh);
    uint32_t a[4] = { G_ENV, G_SELF, (uint32_t)mode, sh };
    guest_invoke("nativeRecreateGfxState", a, 4);
}
static jboolean t_inject(JNIEnv *env, jobject self, jobject event) {
    uint32_t a[3] = { G_ENV, G_SELF, ref_to_guest(env, event) };
    return (jboolean)guest_invoke("nativeInjectEvent", a, 3);
}
static void t_send(JNIEnv *env, jobject self, jstring obj, jstring method,
                   jstring msg) {
    uint32_t a[5] = { G_ENV, G_SELF, ref_to_guest(env, obj),
                      ref_to_guest(env, method), ref_to_guest(env, msg) };
    guest_invoke("nativeUnitySendMessage", a, 5);
}
static jboolean t_autorotation(JNIEnv *env, jobject self) {
    uint32_t a[2] = { G_ENV, G_SELF };
    return (jboolean)guest_invoke("nativeIsAutorotationOn", a, 2);
}
static void t_mute(JNIEnv *env, jobject self, jboolean mute) {
    uint32_t a[3] = { G_ENV, G_SELF, (uint32_t)mute };
    guest_invoke("nativeMuteMasterAudio", a, 3);
}
static void t_inputstring(JNIEnv *env, jobject self, jstring s) {
    uint32_t a[3] = { G_ENV, G_SELF, ref_to_guest(env, s) };
    guest_invoke("nativeSetInputString", a, 3);
}
static void t_softclosed(JNIEnv *env, jobject self) {
    uint32_t a[2] = { G_ENV, G_SELF };
    guest_invoke("nativeSoftInputClosed", a, 2);
}
static void t_softcanceled(JNIEnv *env, jobject self) {
    uint32_t a[2] = { G_ENV, G_SELF };
    guest_invoke("nativeSoftInputCanceled", a, 2);
}
static void t_softlostfocus(JNIEnv *env, jobject self) {
    uint32_t a[2] = { G_ENV, G_SELF };
    guest_invoke("nativeSoftInputLostFocus", a, 2);
}
static void t_webrequest(JNIEnv *env, jobject self, jclass c) {
    uint32_t a[3] = { G_ENV, G_SELF, ref_to_guest(env, c) };
    guest_invoke("nativeInitWebRequest", a, 3);
}

// --- NativeLoader ---------------------------------------------------------

static jboolean t_load(JNIEnv *env, jclass cls, jstring path) {
    uint32_t a[3] = { G_ENV, ref_to_guest(env, (jobject)cls),
                      ref_to_guest(env, path) };
    return (jboolean)guest_invoke("load", a, 3);
}

// --- natives the guest registers at run time --------------------------------
//
// The guest calls RegisterNatives for its own classes (UnityPlayer, its VR/AR
// plugins, and bitter.jnibridge.JNIBridge - the native half of AndroidJavaProxy).
// Recording the name is not enough: ART has to be told as well, with a host
// trampoline that turns the Java call back into a guest call. Only the shapes we
// can marshal are forwarded; everything else is left to the guest's own path.

// --- round 137: primitive return values of proxied callbacks ----------------
//
// AndroidJavaProxy is java.lang.reflect.Proxy: ART's generated $ProxyN calls
// InvocationHandler.invoke(), takes the returned Object and *unboxes* it to the
// interface method's declared return type. This native returns the guest's
// handle unchanged, so a guest that answers 0 ("no value") makes ART unbox null:
//
//   java.lang.NullPointerException: Expected to unbox a 'boolean' primitive
//   type but was returned null at $Proxy9.handleMessage
//
// which is a fatal exception on the callback thread: round 136 measured the
// process being killed with SIG 9 at 138 s, before any frame. When the proxied
// method returns a primitive and the guest returned null, answer the
// language-mandated zero, boxed with the wrapper class's static valueOf(). A
// method that returns a reference keeps returning the guest's object (or null).
typedef struct {
    jclass cls;          // global ref to the wrapper class
    jmethodID value_of;  // static valueOf(<primitive>) of that class
    const char *prim;    // Class.getName() of the primitive
} proxy_box;

static proxy_box g_box[8];
static int g_box_ready;
static pthread_mutex_t g_box_lock = PTHREAD_MUTEX_INITIALIZER;

static const struct { const char *cls, *sig, *prim; } kBoxSpec[8] = {
    {"java/lang/Boolean",   "(Z)Ljava/lang/Boolean;",   "boolean"},
    {"java/lang/Integer",   "(I)Ljava/lang/Integer;",   "int"},
    {"java/lang/Long",      "(J)Ljava/lang/Long;",      "long"},
    {"java/lang/Float",     "(F)Ljava/lang/Float;",     "float"},
    {"java/lang/Double",    "(D)Ljava/lang/Double;",    "double"},
    {"java/lang/Short",     "(S)Ljava/lang/Short;",     "short"},
    {"java/lang/Byte",      "(B)Ljava/lang/Byte;",      "byte"},
    {"java/lang/Character", "(C)Ljava/lang/Character;", "char"},
};

// Resolve the eight wrapper classes and their valueOf() once. The ART calls are
// made *outside* g_box_lock (round 136: never hold a host lock across an ART
// call); a racing thread may build a second set, which is then deleted.
static void proxy_box_init(JNIEnv *env) {
    if (g_box_ready) return;
    jclass cls[8];
    jmethodID mid[8];
    memset(cls, 0, sizeof cls);
    memset(mid, 0, sizeof mid);
    int ok = 1;
    for (int i = 0; i < 8; i++) {
        jclass c = (*env)->FindClass(env, kBoxSpec[i].cls);
        if ((*env)->ExceptionCheck(env)) { (*env)->ExceptionClear(env); c = 0; }
        jmethodID m = c ? (*env)->GetStaticMethodID(env, c, "valueOf", kBoxSpec[i].sig) : 0;
        if ((*env)->ExceptionCheck(env)) { (*env)->ExceptionClear(env); m = 0; }
        if (c && m) {
            cls[i] = (jclass)(*env)->NewGlobalRef(env, c);
            if ((*env)->ExceptionCheck(env)) { (*env)->ExceptionClear(env); cls[i] = 0; }
            mid[i] = m;
        }
        if (!cls[i] || !mid[i]) ok = 0;
    }
    pthread_mutex_lock(&g_box_lock);
    if (!g_box_ready) {
        for (int i = 0; i < 8; i++) {
            if (ok) {
                g_box[i].cls = cls[i];
                g_box[i].value_of = mid[i];
                g_box[i].prim = kBoxSpec[i].prim;
            } else if (cls[i]) {
                (*env)->DeleteGlobalRef(env, cls[i]);
            }
        }
        g_box_ready = ok;
    } else {
        for (int i = 0; i < 8; i++)
            if (cls[i]) (*env)->DeleteGlobalRef(env, cls[i]);
    }
    pthread_mutex_unlock(&g_box_lock);
    if (ok) LOGI("proxy boxing: Boolean/Integer/Long/Float/Double/Short/Byte/Character.valueOf cached");
    else LOGE("proxy boxing: the wrapper classes could not be resolved");
}

static int proxy_box_index(const char *prim) {
    for (int i = 0; i < 8; i++)
        if (!strcmp(kBoxSpec[i].prim, prim)) return i;
    return -1;
}

// One log line per (interface, method, return type) *and* the first N calls of
// each, carrying the value the guest produced: a marshalling bug is only
// visible in the number, so the number has to be in the log.
#define BOX_LOG_CALLS 8
static char g_boxlog_keys[96][192];
static unsigned short g_boxlog_seen[96];
static int g_boxlog_n;
static pthread_mutex_t g_boxlog_lock = PTHREAD_MUTEX_INITIALIZER;

// Returns the 0-based call number for `key` and advances its counter, or -1
// when the 96-entry key table is full. Prints nothing.
static int proxy_box_log_call(const char *key) {
    int n = -1, found = -1;
    pthread_mutex_lock(&g_boxlog_lock);
    for (int i = 0; i < g_boxlog_n; i++)
        if (!strcmp(g_boxlog_keys[i], key)) { found = i; break; }
    if (found < 0 && g_boxlog_n < 96) {
        found = g_boxlog_n++;
        snprintf(g_boxlog_keys[found], sizeof g_boxlog_keys[0], "%s", key);
    }
    if (found >= 0) n = g_boxlog_seen[found]++;
    pthread_mutex_unlock(&g_boxlog_lock);
    return n;
}

// What a primitive-returning proxy call produced. The proxied method returns an
// Object; the engine's jnibridge hands the managed return value straight back, so
// either it is a live handle from this bridge (a boxed object) or r0:r1 is all
// the value there is. Round 139 measured both: `Runnable.run` (void) and
// `Object.hashCode` (int, r0 = 0xb83fef4c) return something that is not a handle,
// and `Handler$Callback.handleMessage` (boolean) returns r0 = 0. Whatever the
// guest put in r0:r1 is boxed and logged; a *default* is only used for void.
static void proxy_value_str(int bi, uint32_t r0, uint32_t r1, char *out,
                            size_t cap) {
    uint64_t u = ((uint64_t)r1 << 32) | r0;
    switch (bi) {
    case 0: snprintf(out, cap, "%s", r0 ? "true" : "false"); break;
    case 1: snprintf(out, cap, "%d", (int)r0); break;
    case 2: snprintf(out, cap, "%lld", (long long)u); break;
    case 3: snprintf(out, cap, "%g", (double)bits_to_f32_local(r0)); break;
    case 4: {
        double d;
        memcpy(&d, &u, 8);
        snprintf(out, cap, "%g", d);
        break;
    }
    case 5: snprintf(out, cap, "%d", (int)(jshort)r0); break;
    case 6: snprintf(out, cap, "%d", (int)(jbyte)r0); break;
    case 7: snprintf(out, cap, "%u", (unsigned)(r0 & 0xffffu)); break;
    default: out[0] = 0; break;
    }
}

static jobject proxy_box_value(JNIEnv *env, int bi, uint32_t r0, uint32_t r1) {
    if (!g_box_ready || bi < 0 || bi > 7) return 0;
    jvalue v;
    memset(&v, 0, sizeof v);
    switch (bi) {
    case 0: v.z = (jboolean)(r0 != 0); break;
    case 1: v.i = (jint)r0; break;
    case 2: v.j = (jlong)(((uint64_t)r1 << 32) | r0); break;
    case 3: v.f = bits_to_f32_local(r0); break;
    case 4: {
        uint64_t u = ((uint64_t)r1 << 32) | r0;
        memcpy(&v.d, &u, 8);
        break;
    }
    case 5: v.s = (jshort)r0; break;
    case 6: v.b = (jbyte)r0; break;
    case 7: v.c = (jchar)(r0 & 0xffffu); break;
    }
    jobject boxed = (*env)->CallStaticObjectMethodA(env, g_box[bi].cls,
                                                    g_box[bi].value_of, &v);
    if ((*env)->ExceptionCheck(env)) {
        log_pending_exception("proxy valueOf");
        boxed = 0;
    }
    return boxed;
}

// Class.getName() for a Class object (class_name_of is defined with the native
// registration code below; it returns void and leaves buf empty on failure).
static jobject t_proxy_invoke(JNIEnv *env, jclass self, jlong ptr, jclass clazz,
                              jobject method, jobjectArray args) {
    uint32_t fn = arm_jni_find_native("invoke");
    // Round 146: name the interface, the Method and its parameter types exactly
    // as ART reports them, plus the argument classes. The guest throws
    // NoSuchMethodError carrying a description of this method, and round 145's
    // text named a third parameter type (android.app.IBinderSession) that exists
    // in neither the dex nor libunity. Either ART's Method really has three
    // parameters (a ROM difference) or the managed side builds the description
    // from something else; this line is what decides which.
    {
        static int proxy_logs;
        if (proxy_logs < 12) {
            proxy_logs++;
            char iface[128] = "?", mdesc[256] = "?";
            class_name_of(env, (jobject)clazz, iface, sizeof iface);
            if (method) {
                jclass mc = (*env)->GetObjectClass(env, method);
                jmethodID ts = mc ? (*env)->GetMethodID(env, mc, "toString",
                                                         "()Ljava/lang/String;") : 0;
                jstring ms = ts ? (jstring)(*env)->CallObjectMethod(env, method, ts) : 0;
                if ((*env)->ExceptionCheck(env)) { (*env)->ExceptionClear(env); ms = 0; }
                if (ms) {
                    const char *s = (*env)->GetStringUTFChars(env, ms, 0);
                    if (s) {
                        snprintf(mdesc, sizeof mdesc, "%.240s", s);
                        (*env)->ReleaseStringUTFChars(env, ms, s);
                    }
                    (*env)->DeleteLocalRef(env, ms);
                }
                // Parameter types, as an array of Class objects.
                jmethodID gp = mc ? (*env)->GetMethodID(env, mc, "getParameterTypes",
                                                        "()[Ljava/lang/Class;") : 0;
                jobjectArray pa = gp ? (jobjectArray)(*env)->CallObjectMethod(env, method, gp) : 0;
                if ((*env)->ExceptionCheck(env)) { (*env)->ExceptionClear(env); pa = 0; }
                char pt[160] = "";
                int off = 0;
                jsize np = pa ? (*env)->GetArrayLength(env, pa) : 0;
                for (jsize k = 0; k < np && k < 6 && off < (int)sizeof pt - 48; k++) {
                    jobject ce = (*env)->GetObjectArrayElement(env, pa, k);
                    char cn[96] = "?";
                    if (ce) class_name_of(env, (jclass)ce, cn, sizeof cn);
                    off += snprintf(pt + off, sizeof pt - off, "%s%s", k ? "," : "", cn);
                    if (ce) (*env)->DeleteLocalRef(env, ce);
                }
                if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
                char at[160] = "";
                off = 0;
                jsize na = args ? (*env)->GetArrayLength(env, args) : 0;
                for (jsize k = 0; k < na && k < 6 && off < (int)sizeof at - 48; k++) {
                    jobject ae = (*env)->GetObjectArrayElement(env, args, k);
                    char an[96] = "null";
                    if (ae) {
                        jclass ac = (*env)->GetObjectClass(env, ae);
                        an[0] = 0;
                        if (ac) { class_name_of(env, ac, an, sizeof an); (*env)->DeleteLocalRef(env, ac); }
                        (*env)->DeleteLocalRef(env, ae);
                    }
                    off += snprintf(at + off, sizeof at - off, "%s%s", k ? "," : "", an);
                }
                if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
                LOGE("proxy invoke: iface=%s nparams=%d params=[%s] nargs=%d "
                     "argclasses=[%s] method=\"%s\"", iface, (int)np, pt, (int)na,
                     at, mdesc);
                if (pa) (*env)->DeleteLocalRef(env, pa);
                if (mc) (*env)->DeleteLocalRef(env, mc);
            }
        }
    }
    if (!fn) { LOGE("JNIBridge.invoke not registered by the guest"); return 0; }
    uint32_t a[7] = { arm_jni_env(g_emu), ref_to_guest(env, self),
                      (uint32_t)ptr, (uint32_t)((uint64_t)ptr >> 32),
                      ref_to_guest(env, clazz), ref_to_guest(env, method),
                      ref_to_guest(env, args) };
    uint32_t r = emu_call(g_emu, fn, a, 7);
    uint32_t r1 = armhost_last_call_ret1;
    jobject ret = ref_from_guest(env, r);
    if (ret || !method) return ret;
    // A stopped call has no return value at all; do not invent one from r0.
    if (armhost_last_call_stopped) {
        char iface[96] = "?";
        class_name_of(env, (jobject)clazz, iface, sizeof iface);
        LOGE("proxy invoke: %s was stopped in the guest; no value to box",
             iface);
        return 0;
    }

    // The guest answered null (or a value that is not a live handle). If the
    // proxied method returns a primitive, box the primitive the guest produced
    // - `false` for a boolean is the *measurement*, not a default.
    jclass mc = (*env)->GetObjectClass(env, method);
    jmethodID gret = mc ? (*env)->GetMethodID(env, mc, "getReturnType",
                                              "()Ljava/lang/Class;") : 0;
    jclass rt = gret ? (jclass)(*env)->CallObjectMethod(env, method, gret) : 0;
    if ((*env)->ExceptionCheck(env)) { (*env)->ExceptionClear(env); rt = 0; }
    char prim[32] = "";
    if (rt) class_name_of(env, rt, prim, sizeof prim);

    int bi = prim[0] ? proxy_box_index(prim) : -1;
    int is_void = prim[0] && !strcmp(prim, "void");
    if (!prim[0] || (bi < 0 && !is_void)) {
        if (rt) (*env)->DeleteLocalRef(env, rt);
        if (mc) (*env)->DeleteLocalRef(env, mc);
        return ret;             // reference return: null is correct
    }

    char iface[96] = "?", mname[96] = "?";
    class_name_of(env, (jobject)clazz, iface, sizeof iface);
    if (mc) {
        jmethodID mn = (*env)->GetMethodID(env, mc, "getName",
                                           "()Ljava/lang/String;");
        jstring ms = mn ? (jstring)(*env)->CallObjectMethod(env, method, mn) : 0;
        if ((*env)->ExceptionCheck(env)) { (*env)->ExceptionClear(env); ms = 0; }
        if (ms) {
            const char *s = (*env)->GetStringUTFChars(env, ms, 0);
            if (s) {
                snprintf(mname, sizeof mname, "%s", s);
                (*env)->ReleaseStringUTFChars(env, ms, s);
            }
            (*env)->DeleteLocalRef(env, ms);
        }
    }

    jobject boxed = 0;
    char key[192];
    if (is_void) {
        snprintf(key, sizeof key, "%s.%s() -> void", iface, mname);
        int n = proxy_box_log_call(key);
        if (n >= 0 && n < BOX_LOG_CALLS)
            LOGI("proxy ret #%d: %s; no value (void)", n + 1, key);
    } else {
        char val[64];
        proxy_value_str(bi, r, r1, val, sizeof val);
        snprintf(key, sizeof key, "%s.%s() -> %s", iface, mname, prim);
        int n = proxy_box_log_call(key);
        proxy_box_init(env);
        boxed = proxy_box_value(env, bi, r, r1);
        if (n >= 0 && n < BOX_LOG_CALLS)
            LOGI("proxy ret #%d: %s = %s (guest r0=%#x r1=%#x) -> %p",
                 n + 1, key, val, (unsigned)r, (unsigned)r1, (void *)boxed);
    }
    if (rt) (*env)->DeleteLocalRef(env, rt);
    if (mc) (*env)->DeleteLocalRef(env, mc);
    return boxed;
}

static void t_proxy_delete(JNIEnv *env, jclass self, jlong ptr) {
    uint32_t fn = arm_jni_find_native("delete");
    if (!fn) return;
    uint32_t a[4] = { arm_jni_env(g_emu), ref_to_guest(env, self),
                      (uint32_t)ptr, (uint32_t)((uint64_t)ptr >> 32) };
    emu_call(g_emu, fn, a, 4);
}

static const struct {
    const char *name, *sig;
    void *fn;
} kKnownNatives[] = {
    {"invoke", "(JLjava/lang/Class;Ljava/lang/reflect/Method;[Ljava/lang/Object;)Ljava/lang/Object;", (void *)t_proxy_invoke},
    {"delete", "(J)V", (void *)t_proxy_delete},
};

// --- round 116: generic native registration --------------------------------
//
// The guest registers its own natives (FMOD, the downloader callbacks, the
// AR/VR plugins, ...). Recording them in arm_jni.c is not enough: ART must also
// know an implementation, or a Java call throws UnsatisfiedLinkError and takes
// the whole process down (org.fmod.FMODAudioDevice did exactly that).
//
// Every method from a guest RegisterNatives that is not one of the two special
// JNIBridge natives gets a host trampoline: a per-method stub that records its
// slot and jumps to one argument packer, which saves the eight integer argument
// registers and calls nat_dispatch_packed(). The dispatcher marshals the
// arguments by the method's signature and calls the guest fnPtr.
//
// A JNI native is (JNIEnv*, jobject thiz, <args>); `thiz` is passed explicitly
// (round 61: omitting it shifts every argument by one word). Integer/pointer
// arguments are supported; a signature with float/double (or a jlong return) is
// registered with a stub that logs once and returns 0, so ART does not throw.
#define NAT_MAX 128
#define NAT_STUB_BYTES 24

typedef struct {
    char cls[48], name[48], sig[72];
    uint32_t fn;
    uint8_t nargs, supported, ret;
    int logged_call, logged_fail;
    uint64_t calls, fails;
} nat_method;

static nat_method g_nat[NAT_MAX];
static int g_nnat;
static void *g_nat_stub[NAT_MAX];
static uint64_t g_nat_registered_, g_nat_forwarded_, g_nat_failed_, g_nat_classes_;
static uint8_t *g_stub_page_;
static int g_stub_used_;
/* g_unity_class / g_loader_class are declared near the reference tables (round 243):
   the GetStaticObjectField probe in the dispatch switch needs them. */

uint64_t nat_dispatch_packed(uint32_t idx, uint64_t *regs);

#if defined(__x86_64__)
__asm__(
    ".text\n"
    ".globl nat_pack_entry\n"
    ".type nat_pack_entry,@function\n"
    "nat_pack_entry:\n"
    "  push %rbp\n"
    "  mov %rsp, %rbp\n"
    "  sub $96, %rsp\n"
    "  mov %rdi, 0(%rsp)\n"
    "  mov %rsi, 8(%rsp)\n"
    "  mov %rdx, 16(%rsp)\n"
    "  mov %rcx, 24(%rsp)\n"
    "  mov %r8, 32(%rsp)\n"
    "  mov %r9, 40(%rsp)\n"
    "  mov 16(%rbp), %rax\n"
    "  mov %rax, 48(%rsp)\n"
    "  mov 24(%rbp), %rax\n"
    "  mov %rax, 56(%rsp)\n"
    "  mov 32(%rbp), %rax\n"
    "  mov %rax, 64(%rsp)\n"
    "  mov 40(%rbp), %rax\n"
    "  mov %rax, 72(%rsp)\n"
    "  mov %r10d, %edi\n"
    "  mov %rsp, %rsi\n"
    "  call nat_dispatch_packed\n"
    "  add $96, %rsp\n"
    "  pop %rbp\n"
    "  ret\n"
    ".size nat_pack_entry, .-nat_pack_entry\n");
#elif defined(__aarch64__)
__asm__(
    ".text\n"
    ".globl nat_pack_entry\n"
    ".type nat_pack_entry, %function\n"
    "nat_pack_entry:\n"
    "  stp x29, x30, [sp, #-16]!\n"
    "  mov x29, sp\n"
    "  sub sp, sp, #80\n"
    "  stp x0, x1, [sp, #0]\n"
    "  stp x2, x3, [sp, #16]\n"
    "  stp x4, x5, [sp, #32]\n"
    "  stp x6, x7, [sp, #48]\n"
    "  mov w0, w10\n"
    "  mov x1, sp\n"
    "  bl nat_dispatch_packed\n"
    "  add sp, sp, #80\n"
    "  ldp x29, x30, [sp], #16\n"
    "  ret\n"
    ".size nat_pack_entry, .-nat_pack_entry\n");
#endif

// Builds the per-method stub. x86_64: mov r10d, slot; mov rax, pack; jmp rax.
// aarch64: mov w10, slot; movz/movk x16, pack; br x16. Executable anon memory
// is what the Unicorn TCG already uses in this process.
extern void nat_pack_entry(void);

static void *nat_make_stub(int idx) {
    if (!g_stub_page_) {
        g_stub_page_ = (uint8_t *)mmap(0, 4096, PROT_READ | PROT_WRITE | PROT_EXEC,
                                       MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (g_stub_page_ == MAP_FAILED) {
            g_stub_page_ = 0;
            LOGE("native stub page: mmap failed: %s", strerror(errno));
            return 0;
        }
    }
    if (g_stub_used_ >= 4096 / NAT_STUB_BYTES) {
        LOGE("native stub page full (%d stubs)", g_stub_used_);
        return 0;
    }
    uint8_t *p = g_stub_page_ + (size_t)g_stub_used_ * NAT_STUB_BYTES;
    g_stub_used_++;
#if defined(__x86_64__)
    uint32_t i32 = (uint32_t)idx;
    uint64_t tgt = (uint64_t)(uintptr_t)nat_pack_entry;
    p[0] = 0x41; p[1] = 0xBA;                 // mov r10d, imm32
    memcpy(p + 2, &i32, 4);
    p[6] = 0x48; p[7] = 0xB8;                 // mov rax, imm64
    memcpy(p + 8, &tgt, 8);
    p[16] = 0xFF; p[17] = 0xE0;               // jmp rax
#elif defined(__aarch64__)
    uint32_t code[6];
    uint64_t t = (uint64_t)(uintptr_t)nat_pack_entry;
    code[0] = 0x52800000u | ((uint32_t)(idx & 0xFFFF) << 5) | 10u;   // mov w10, #idx
    code[1] = 0xD2800000u | ((uint32_t)(t & 0xFFFF) << 5) | 16u;     // movz x16
    code[2] = 0xF2A00000u | ((uint32_t)((t >> 16) & 0xFFFF) << 5) | 16u;
    code[3] = 0xF2C00000u | ((uint32_t)((t >> 32) & 0xFFFF) << 5) | 16u;
    code[4] = 0xF2E00000u | ((uint32_t)((t >> 48) & 0xFFFF) << 5) | 16u;
    code[5] = 0xD61F0200u;                                            // br x16
    memcpy(p, code, sizeof code);
#else
    (void)idx;
    return 0;
#endif
    __builtin___clear_cache((char *)p, (char *)p + NAT_STUB_BYTES);
    return p;
}

// 0 = supported; fills the argument count and return kind ('V', 'I', 'L', 'J').
static int nat_sig_parse(const char *sig, int *nargs, char *ret) {
    if (!sig || sig[0] != '(') return -1;
    const char *p = sig + 1;
    int n = 0, ok = 1;
    while (*p && *p != ')') {
        n++;
        switch (*p) {
        case 'L':
            while (*p && *p != ';') p++;
            break;
        case '[':
            while (*p == '[') p++;
            if (*p == 'L')
                while (*p && *p != ';') p++;
            break;
        case 'J': case 'Z': case 'B': case 'C': case 'S': case 'I':
            break;
        case 'F': case 'D':
            ok = 0;
            break;
        default:
            ok = 0;
            break;
        }
        if (!*p) return -1;
        p++;
    }
    if (*p != ')') return -1;
    char r = p[1];
    if (r == 'V') *ret = 'V';
    else if (r == 'L' || r == '[') *ret = 'L';
    else if (r == 'J') *ret = 'J';
    else if (r && strchr("ZBCSI", r)) *ret = 'I';
    else return -1;
    if (n > 8 || !ok) return -1;
    *nargs = n;
    return 0;
}

static int nat_register(const char *cls, const char *nm, const char *sig,
                        uint32_t fn) {
    if (g_nnat >= NAT_MAX) {
        LOGE("native table full (%d): %s%s not forwarded", NAT_MAX, nm, sig);
        return -1;
    }
    int nargs = 0;
    char ret = 0;
    int ok = (nat_sig_parse(sig, &nargs, &ret) == 0);
    int supported = ok && ret != 'J';
    int idx = g_nnat;
    void *stub = nat_make_stub(idx);
    if (!stub) return -1;
    nat_method *m = &g_nat[idx];
    snprintf(m->cls, sizeof m->cls, "%s", cls ? cls : "?");
    snprintf(m->name, sizeof m->name, "%s", nm);
    snprintf(m->sig, sizeof m->sig, "%s", sig);
    m->fn = fn;
    m->nargs = (uint8_t)(nargs > 255 ? 255 : nargs);
    m->supported = (uint8_t)supported;
    m->ret = (uint8_t)ret;
    m->calls = m->fails = 0;
    m->logged_call = m->logged_fail = 0;
    g_nat_stub[idx] = stub;
    g_nnat++;
    g_nat_registered_++;
    LOGI("native registered %s.%s%s -> %#x (slot %d, %d args, ret %c%s)",
         m->cls, m->name, m->sig, fn, idx, nargs, ret,
         supported ? "" : ", NOT forwarded (unsupported signature)");
    return idx;
}

void jnibridge_native_stats(uint64_t *v) {
    if (!v) return;
    v[0] = g_nat_registered_;
    v[1] = g_nat_forwarded_;
    v[2] = g_nat_failed_;
    v[3] = g_nat_classes_;
}

// --- round 153: direct ByteBuffer arguments ---------------------------------
//
// com.unity3d.player.UnityWebRequest's own natives take a java.nio.ByteBuffer:
//
//   uploadCallback(JLjava/nio/ByteBuffer;)I
//   downloadCallback(JLjava/nio/ByteBuffer;I)Z
//
// Java hands them a *Java-allocated* direct buffer, whose address is a 64-bit
// native pointer outside the guest arena. GetDirectBufferAddress() therefore
// answers 0 to the guest (a 32-bit pointer cannot hold it), and the guest's
// callback either wrote through that null (the round-153 capture's one `cpu
// error`: `temporary CPU (thread 22) write at 0xffffffec ... r3=0x20000`, in
// uploadCallback) or never returned (downloadCallback, which then held the whole
// boot: no further Unity log line after it).
//
// The fix is to stage the buffer in guest memory: copy it in, hand the guest a
// direct ByteBuffer over the arena copy, and copy it back when the guest call
// returns. Then GetDirectBufferAddress() is real memory for the guest and Java
// still sees the bytes the guest wrote.
// The guest hands the same Java buffer back on every callback (Unity's download
// path re-uses one 4 KiB direct buffer), so the staging is cached per Java
// buffer: one arena block and one guest handle for the life of the call chain.
// Minting a fresh ByteBuffer per call instead filled the handle table (measured:
// `8192 handles ... minted=8192` after 165 s, i.e. the table-full path, after
// which every reference came back null).
#define NAT_BUFS 8
static struct {
    jobject java;        // a GLOBAL ref to the Java buffer whose bytes are staged
    void *host;          // its address (outside the guest arena)
    uint32_t arena;      // the guest arena copy handed to the guest
    uint32_t cap;
    uint32_t handle;     // the guest handle for `arena`
    uint64_t last;       // LRU stamp (round 154)
    int used;
} g_buf[NAT_BUFS];
static pthread_mutex_t g_buf_lock = PTHREAD_MUTEX_INITIALIZER;
static _Thread_local struct { int idx; } tl_staged[NAT_BUFS];
static _Thread_local int tl_nstaged;
static uint64_t g_buf_staged, g_buf_bytes, g_buf_cache_hits, g_buf_full;
static uint64_t g_buf_stamp_, g_buf_evicted_, g_buf_reused_arena_;
// java.nio.Buffer.position/limit, cached because both objects are plain Buffers.
static jfieldID g_buf_pos_fid, g_buf_lim_fid;
static int g_buf_fields_tried;

// Round 154: read/copy the Java buffer's position and limit, so the staged
// object is indistinguishable from the one the guest was handed. The bytes the
// guest can address are the whole [0, capacity) region (JNI's
// GetDirectBufferAddress is the base, not base+position), so the copy covers the
// whole capacity; position/limit are mirrored because a guest callback is
// allowed to read them.
static void nat_buf_fields(JNIEnv *env) {
    if (g_buf_fields_tried) return;
    g_buf_fields_tried = 1;
    jclass bc = (*env)->FindClass(env, "java/nio/Buffer");
    if (!bc) { if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env); return; }
    g_buf_pos_fid = (*env)->GetFieldID(env, bc, "position", "I");
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    g_buf_lim_fid = (*env)->GetFieldID(env, bc, "limit", "I");
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    (*env)->DeleteLocalRef(env, bc);
}

static int nat_buf_get(JNIEnv *env, jobject b, jfieldID f, int def) {
    if (!b || !f) return def;
    return (*env)->GetIntField(env, b, f);
}

static void nat_buf_set(JNIEnv *env, jobject b, jfieldID f, int v) {
    if (!b || !f) return;
    (*env)->SetIntField(env, b, f, v);
}

// Stages `o` in guest memory and returns the guest handle to hand over, or 0 when
// `o` is not a direct buffer the guest cannot address.
static uint32_t nat_buffer_stage(JNIEnv *env, jobject o) {
    if (!env || !o || !g_emu) return 0;
    void *p = (*env)->GetDirectBufferAddress(env, o);
    if (!p) return 0;                                  // not a direct buffer
    if (in_guest_arena((uint32_t)(uintptr_t)p, 1)) return 0;  // already guest memory
    jlong cap = (*env)->GetDirectBufferCapacity(env, o);
    if (cap <= 0 || cap > (jlong)(64u << 20)) return 0;
    nat_buf_fields(env);
    int pos = nat_buf_get(env, o, g_buf_pos_fid, 0);
    int lim = nat_buf_get(env, o, g_buf_lim_fid, (int)cap);
    int slot = -1, evict = -1;
    uint64_t oldest = ~0ull;
    pthread_mutex_lock(&g_buf_lock);
    for (int i = 0; i < NAT_BUFS; i++) {
        if (!g_buf[i].used) continue;
        // Round 154: the key is the *memory* (address and capacity), not the
        // jobject. A local reference is only valid inside one JNI call and ART
        // hands a different reference value for the same object on the next call,
        // so the old key missed every time: measured `the 8-entry staging cache
        // is full` after 8 requests and a fresh arena block + guest handle per
        // request. Identity is now checked with IsSameObject on a global ref.
        if (g_buf[i].host == p && g_buf[i].cap == (uint32_t)cap &&
            (*env)->IsSameObject(env, o, g_buf[i].java)) {
            slot = i;
            g_buf_cache_hits++;
            break;
        }
        if (g_buf[i].last < oldest) { oldest = g_buf[i].last; evict = i; }
    }
    if (slot < 0) {
        for (int i = 0; i < NAT_BUFS; i++)
            if (!g_buf[i].used) { slot = i; break; }
    }
    if (slot < 0 && evict >= 0) {
        // Round 154: evict the least recently used entry instead of refusing to
        // stage. The arena block is kept (a guest that cached the handle may still
        // write to it; handle values are never reused) and only the Java mapping
        // and the global reference are dropped.
        slot = evict;
        g_buf_evicted_++;
        jobject old = g_buf[slot].java;
        g_buf[slot].used = 0;
        g_buf[slot].java = 0;
        g_buf[slot].host = 0;
        pthread_mutex_unlock(&g_buf_lock);
        if (old) (*env)->DeleteGlobalRef(env, old);
        return nat_buffer_stage(env, o);
    }
    uint32_t arena = slot >= 0 ? g_buf[slot].arena : 0;
    uint32_t h = slot >= 0 ? g_buf[slot].handle : 0;
    int fresh = (slot >= 0 && !g_buf[slot].used);
    pthread_mutex_unlock(&g_buf_lock);
    if (slot < 0) {
        if (!g_buf_full++) LOGE("native buffer: the %d-entry staging cache is full; "
                                "the guest gets the raw buffer", NAT_BUFS);
        return 0;
    }
    if (fresh) {
        if (arena) {
            g_buf_reused_arena_++;   // an evicted slot keeps its block and handle
            h = g_buf[slot].handle;
        } else {
            arena = emu_alloc(g_emu, (uint32_t)cap);
            if (!arena) {
                LOGE("native buffer: emu_alloc(%u) failed; the guest gets the raw buffer",
                     (unsigned)cap);
                return 0;
            }
            jobject nb = (*env)->NewDirectByteBuffer(env, (void *)(uintptr_t)arena, cap);
            if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
            if (!nb) { emu_free(g_emu, arena); return 0; }
            h = ref_to_guest_ex(env, nb, 0);
            if (!h) { emu_free(g_emu, arena); return 0; }
        }
        pthread_mutex_lock(&g_buf_lock);
        g_buf[slot].java = (*env)->NewGlobalRef(env, o);
        if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
        g_buf[slot].host = p;
        g_buf[slot].arena = arena;
        g_buf[slot].cap = (uint32_t)cap;
        g_buf[slot].handle = h;
        g_buf[slot].last = ++g_buf_stamp_;
        g_buf[slot].used = 1;
        pthread_mutex_unlock(&g_buf_lock);
        g_buf_staged++;
        g_buf_bytes += (uint64_t)cap;
        if (g_buf_staged <= 8)
            LOGI("native buffer: staged %u bytes of %p in the guest arena at %#x "
                 "as handle %#x (GetDirectBufferAddress would have been 0)",
                 (unsigned)cap, p, arena, h);
    } else {
        pthread_mutex_lock(&g_buf_lock);
        g_buf[slot].last = ++g_buf_stamp_;
        pthread_mutex_unlock(&g_buf_lock);
    }
    memcpy((void *)(uintptr_t)arena, p, (size_t)cap);
    // Mirror position/limit onto the object the guest sees. The guest's Java
    // object and ours are different Buffers over the same bytes; without this the
    // staged one always reads back position=0, limit=capacity.
    {
        jobject staged = ref_from_guest(env, h);
        if (staged) {
            nat_buf_set(env, staged, g_buf_pos_fid, pos);
            nat_buf_set(env, staged, g_buf_lim_fid, lim);
        }
    }
    if (tl_nstaged < NAT_BUFS) tl_staged[tl_nstaged++].idx = slot;
    return h;
}

// Copies every staged buffer back to the Java object it belongs to. Runs whether
// the guest call returned or was stopped; the arena copy and its handle stay
// cached for the next callback on the same buffer.
static int nat_buffer_finish(void) {
    int n = tl_nstaged;
    for (int i = 0; i < n; i++) {
        int k = tl_staged[i].idx;
        void *host = 0;
        uint32_t arena = 0, cap = 0, handle = 0;
        jobject java = 0;
        pthread_mutex_lock(&g_buf_lock);
        if (g_buf[k].used && g_buf[k].host && g_buf[k].arena) {
            host = g_buf[k].host;
            arena = g_buf[k].arena;
            cap = g_buf[k].cap;
            handle = g_buf[k].handle;
            java = g_buf[k].java;
        }
        pthread_mutex_unlock(&g_buf_lock);
        if (!host || !arena) continue;
        memcpy(host, (void *)(uintptr_t)arena, cap);
        // A guest that moved the staged buffer's position is telling its caller
        // how much it consumed; carry that back too.
        JNIEnv *env = cur_env();
        if (!env || !g_buf_pos_fid) continue;
        jobject staged = ref_from_guest(env, handle);
        if (!staged) continue;
        int pos = (*env)->GetIntField(env, staged, g_buf_pos_fid);
        int lim = (*env)->GetIntField(env, staged, g_buf_lim_fid);
        if (pos >= 0 && pos <= (int)cap) nat_buf_set(env, java, g_buf_pos_fid, pos);
        if (lim >= 0 && lim <= (int)cap) nat_buf_set(env, java, g_buf_lim_fid, lim);
    }
    tl_nstaged = 0;
    return n;
}

// Round 154: the staging cache in one line for the 4 s dump.
void jnibridge_buffer_dump(char *buf, int cap) {
    int used = 0;
    pthread_mutex_lock(&g_buf_lock);
    for (int i = 0; i < NAT_BUFS; i++)
        if (g_buf[i].used) used++;
    uint64_t staged = g_buf_staged, bytes = g_buf_bytes, hits = g_buf_cache_hits;
    uint64_t evicted = g_buf_evicted_, reused = g_buf_reused_arena_;
    int full = (int)g_buf_full;
    pthread_mutex_unlock(&g_buf_lock);
    snprintf(buf, (size_t)cap,
             "%d/%d slots used | staged=%llu bytes=%llu cache-hits=%llu "
             "evictions=%llu arena-reused=%llu | cache-full=%d",
             used, NAT_BUFS, (unsigned long long)staged,
             (unsigned long long)bytes, (unsigned long long)hits,
             (unsigned long long)evicted, (unsigned long long)reused, full);
}

// The one dispatcher every stub reaches. regs[0] = JNIEnv*, regs[1] = thiz,
// regs[2+i] = argument i (integer/pointer class), per the packer above.
uint64_t nat_dispatch_packed(uint32_t idx, uint64_t *regs) {
    if (idx >= (uint32_t)g_nnat) return 0;
    nat_method *m = &g_nat[idx];
    JNIEnv *env = (JNIEnv *)(uintptr_t)regs[0];
    jobject thiz = (jobject)(uintptr_t)regs[1];
    m->calls++;
    g_nat_forwarded_++;
    if (!m->supported) {
        m->fails++;
        g_nat_failed_++;
        if (!m->logged_fail) {
            m->logged_fail = 1;
            LOGE("native %s.%s%s: unsupported signature, returning 0", m->cls,
                 m->name, m->sig);
        }
        return 0;
    }
    uint32_t args[20];
    int n = 0;
    args[n++] = arm_jni_env(g_emu);
    args[n++] = ref_to_guest(env, thiz);
    const char *p = m->sig + 1;
    int ai = 0;
    tl_nstaged = 0;
    while (*p && *p != ')' && ai < 8) {
        uint64_t v = regs[2 + ai];
        switch (*p) {
        case 'J':
            if (n & 1) args[n++] = 0;   // AAPCS: a 64-bit value starts on an even word
            args[n++] = (uint32_t)v;
            args[n++] = (uint32_t)(v >> 32);
            break;
        case 'L': {
            jobject o = (jobject)(uintptr_t)v;
            uint32_t staged = nat_buffer_stage(env, o);
            args[n++] = staged ? staged : ref_to_guest(env, o);
            while (*p && *p != ';') p++;
            break;
        }
        case '[':
            args[n++] = ref_to_guest(env, (jobject)(uintptr_t)v);
            while (*p == '[') p++;
            if (*p == 'L')
                while (*p && *p != ';') p++;
            break;
        case 'Z': case 'B': case 'C': case 'S': case 'I':
            args[n++] = (uint32_t)v;
            break;
        default:
            break;
        }
        ai++;
        p++;
    }
    if (m->calls == 1)
        LOGI("java->guest %s.%s%s (generic, %d words)", m->cls, m->name, m->sig,
             n);
    // Round 155: the response path's other half. The client's HTTP reply is
    // delivered by ART calling this native (headerCallback / downloadCallback),
    // so the time between the server's `send()` and this line is the delivery
    // latency, and the time between these two lines is the guest's own work.
    int wreq = strstr(m->cls, "UnityWebRequest") != 0;   // m->cls is dotted and 48 bytes
    int64_t wt0 = 0;
    if (wreq) {
        wt0 = now_ms_bridged();
        LOGE("resp: %s%s enter (staged=%d, words=%d)", m->name, m->sig,
             tl_nstaged, n);
    }
    uint32_t r = emu_call(g_emu, m->fn, args, n);
    if (wreq)
        LOGE("resp: %s%s returned %#x after %lld ms%s", m->name, m->sig, r,
             (long long)(now_ms_bridged() - wt0),
             armhost_last_call_stopped ? " (guest call stopped)" : "");
    int staged = nat_buffer_finish();
    if (m->calls <= 4 && staged)
        LOGI("%s.%s%s: %d staged buffer(s) copied back to Java", m->cls, m->name,
             m->sig, staged);
    if (armhost_last_call_stopped) {
        m->fails++;
        g_nat_failed_++;
        if (!m->logged_fail) {
            m->logged_fail = 1;
            LOGE("native %s.%s%s: guest call stopped, returning 0", m->cls,
                 m->name, m->sig);
        }
        return 0;
    }
    const char *q = strchr(m->sig, ')');
    char ret = q ? q[1] : 'V';
    if (env && (*env)->ExceptionCheck(env)) {
        LOGE("%s.%s%s left a pending Java exception", m->cls, m->name, m->sig);
        log_pending_exception(m->name);
    }
    if (ret == 'V') return 0;
    if (ret == 'L' || ret == '[')
        return (uint64_t)(uintptr_t)ref_from_guest(env, r);
    return (uint64_t)r;
}

static const void *nat_known(const char *nm, const char *sig) {
    for (size_t j = 0; j < sizeof kKnownNatives / sizeof kKnownNatives[0]; j++)
        if (!strcmp(nm, kKnownNatives[j].name) &&
            !strcmp(sig, kKnownNatives[j].sig))
            return kKnownNatives[j].fn;
    return 0;
}

static void class_name_of(JNIEnv *env, jclass k, char *out, size_t cap) {
    out[0] = 0;
    if (!env || !k) return;
    jclass cls = (*env)->FindClass(env, "java/lang/Class");
    if (!cls) {
        (*env)->ExceptionClear(env);
        return;
    }
    jmethodID getName = (*env)->GetMethodID(env, cls, "getName", "()Ljava/lang/String;");
    if (!getName) {
        (*env)->ExceptionClear(env);
        return;
    }
    jstring s = (jstring)(*env)->CallObjectMethod(env, k, getName);
    if (!s) {
        (*env)->ExceptionClear(env);
        return;
    }
    const char *cs = (*env)->GetStringUTFChars(env, s, 0);
    if (cs) {
        snprintf(out, cap, "%s", cs);
        (*env)->ReleaseStringUTFChars(env, s, cs);
    }
    (*env)->DeleteLocalRef(env, s);
}

void jnibridge_after_register(uint32_t clazz, uint32_t methods, uint32_t count) {
    JNIEnv *env = cur_env();
    if (!env || !clazz || !methods || !count) return;
    jclass k = (jclass)ref_from_guest(env, clazz);
    if (!k) return;
    // A class the bridge binds itself keeps its special trampolines: a generic
    // one would replace initJni/nativeRender/... with a plain guest call.
    if ((g_unity_class && (*env)->IsSameObject(env, k, g_unity_class)) ||
        (g_loader_class && (*env)->IsSameObject(env, k, g_loader_class))) {
        LOGI("RegisterNatives(%p): class is bound by the bridge, generic "
             "forwarding skipped", (void *)k);
        return;
    }
    char cls[48];
    class_name_of(env, k, cls, sizeof cls);
    JNINativeMethod out[32];
    int n = 0;
    for (uint32_t i = 0; i < count && i < 32; i++) {
        if (n >= 32) break;
        uint32_t entry = methods + i * 12;
        const char *nm = (const char *)(uintptr_t)*(const uint32_t *)(uintptr_t)(entry + 0);
        const char *sig = (const char *)(uintptr_t)*(const uint32_t *)(uintptr_t)(entry + 4);
        uint32_t fn = *(const uint32_t *)(uintptr_t)(entry + 8);
        if (!nm || !sig || !fn) continue;
        const void *special = nat_known(nm, sig);
        if (special) {
            // Round 139: name the guest implementation behind a special
            // trampoline (JNIBridge.invoke), so the return-value convention can
            // be checked against the guest code without another run.
            LOGI("special native %s.%s%s -> guest fn %#x (host trampoline %p)",
                 cls, nm, sig, fn, special);
            out[n].name = (char *)nm;
            out[n].signature = (char *)sig;
            out[n].fnPtr = (void *)special;
            n++;
            continue;
        }
        int slot = nat_register(cls, nm, sig, fn);
        if (slot < 0) continue;
        // Pass the guest's own strings: ART copies them during the call, and a
        // truncated copy in our record must not become the registered name.
        out[n].name = (char *)nm;
        out[n].signature = (char *)sig;
        out[n].fnPtr = g_nat_stub[slot];
        n++;
    }
    if (!n) return;
    g_nat_classes_++;
    jint r = (*env)->RegisterNatives(env, k, out, n);
    LOGI("RegisterNatives(%p %s, %d generic forwarded): -> %d", (void *)k, cls, n, r);
    if ((*env)->ExceptionCheck(env)) log_pending_exception("RegisterNatives");
}

void jnibridge_bind(emu *e, JNIEnv *env, jclass unityPlayer,
                    const char *libdir) {
    (void)libdir;
    g_emu = e;
    g_env = env;
    if (!g_vm) (*env)->GetJavaVM(env, &g_vm);

    static JNINativeMethod methods[] = {
        {(char *)"initJni", (char *)"(Landroid/content/Context;)V", (void *)tramp_initJni},
        {(char *)"nativeDone", (char *)"()V", (void *)t_done},
        {(char *)"nativePause", (char *)"()Z", (void *)t_pause},
        {(char *)"nativeResume", (char *)"()V", (void *)t_resume},
        {(char *)"nativeLowMemory", (char *)"()V", (void *)t_lowmemory},
        {(char *)"nativeFocusChanged", (char *)"(Z)V", (void *)t_focus},
        {(char *)"nativeRender", (char *)"()Z", (void *)t_render},
        {(char *)"nativeRecreateGfxState", (char *)"(ILandroid/view/Surface;)V", (void *)t_recreate},
        {(char *)"nativeInjectEvent", (char *)"(Landroid/view/InputEvent;)Z", (void *)t_inject},
        {(char *)"nativeUnitySendMessage", (char *)"(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)V", (void *)t_send},
        {(char *)"nativeIsAutorotationOn", (char *)"()Z", (void *)t_autorotation},
        {(char *)"nativeMuteMasterAudio", (char *)"(Z)V", (void *)t_mute},
        {(char *)"nativeSetInputString", (char *)"(Ljava/lang/String;)V", (void *)t_inputstring},
        {(char *)"nativeSoftInputClosed", (char *)"()V", (void *)t_softclosed},
        {(char *)"nativeSoftInputCanceled", (char *)"()V", (void *)t_softcanceled},
        {(char *)"nativeSoftInputLostFocus", (char *)"()V", (void *)t_softlostfocus},
        {(char *)"nativeInitWebRequest", (char *)"(Ljava/lang/Class;)V", (void *)t_webrequest},
    };
    jint r = (*env)->RegisterNatives(env, unityPlayer, methods,
                                     (jint)(sizeof methods / sizeof methods[0]));
    LOGI("RegisterNatives(UnityPlayer, %u methods) -> %d",
         (unsigned)(sizeof methods / sizeof methods[0]), r);
    // Round 116: remember the class so a later generic registration from the
    // guest cannot replace these special trampolines.
    g_unity_class = (jclass)(*env)->NewGlobalRef(env, unityPlayer);

    // Round 242: settle the loader-split question with data. The guest resolves
    // com/unity3d/player/UnityPlayer through find_class(); compare that cached
    // class with the one the harness passed to nativeBind. Only if they are the
    // same ART object does a field set Java-side reach the guest's read of it.
    {
        jclass guest_cls = find_class("com/unity3d/player/UnityPlayer");
        LOGE("harness: UnityPlayer class identity: bind-class=%p guest-cached-class=%p same=%d "
             "(guest handles %#x / %#x)",
             (void *)g_unity_class, (void *)guest_cls,
             (guest_cls && (*env)->IsSameObject(env, guest_cls, g_unity_class)) ? 1 : 0,
             (uint32_t)ref_to_guest(env, g_unity_class),
             (uint32_t)ref_to_guest(env, guest_cls));
    }
}

// Binds a class the lazy way: only the entries whose signature matches.
void jnibridge_bind_loader(JNIEnv *env, jclass nativeLoader) {
    JNINativeMethod m = {(char *)"load", (char *)"(Ljava/lang/String;)Z",
                         (void *)t_load};
    jint r = (*env)->RegisterNatives(env, nativeLoader, &m, 1);
    LOGI("RegisterNatives(NativeLoader.load) -> %d", r);
    g_loader_class = (jclass)(*env)->NewGlobalRef(env, nativeLoader);
}

// Accessors used by the NDK layer (android_ndk.c).
jobject jnibridge_ref_from_guest(uint32_t h) { return ref_from_guest(g_env, h); }
JNIEnv *jnibridge_env(void) { return cur_env(); }
int g_trace;
