// Guest-side JNI objects: the JavaVM/JNIEnv structs are built in guest memory
// as tables of thunks, because the guest calls through them.

#ifndef ARMHOST_JNI_H
#define ARMHOST_JNI_H

#include <stdint.h>

#include "emu.h"

#ifdef __cplusplus
extern "C" {
#endif

// Builds the thunk tables and returns the guest address of a JNIEnv.
uint32_t arm_jni_env(emu *e);
uint32_t arm_jni_vm(emu *e);

// Handles "jni:<slot>"/"vm:<slot>" imports. Returns 1 when it did.
int arm_jni_dispatch(emu *e, const char *name);

typedef struct {
    int find_class_calls;
    int register_natives_calls;
    int other_calls;
    int last_slot;
    char last_class[128];
} jni_stats;

jni_stats *arm_jni_stats(void);

// Round 131: census of the JNIEnv slots no handler answered. Fills `buf` with
// "187=1600 7=2 230=1" (top 16 by hit count) and returns the number of distinct
// slots; arm_jni_slot_total() is the number of hits over all slots. Printed by
// emu_dump_threads() so one capture exposes every remaining gap.
int arm_jni_slot_census(char *buf, int cap);
uint64_t arm_jni_slot_total(void);

// Round 136: wall clock per JNIEnv slot. Fills `buf` with
// "773 calls in 21 slots, 79123 ms | 62=78000ms/1(max 78000ms) ..." (top 8 by
// total time) and returns the number of slots that were called at all.
int arm_jni_time_dump(char *buf, int cap);

// Address of a native the guest registered through RegisterNatives.
uint32_t arm_jni_find_native(const char *name);

// Forwarding into the real JNIEnv (implemented in the APK's jnibridge.c).
// Returns 1 when it handled the slot.
int jnibridge_dispatch(emu *e, int slot);

// Called after the guest registered natives: ART can only call a native method
// that it knows about, so the registration is repeated with host trampolines for
// the signatures the bridge knows how to forward into the guest.
void jnibridge_after_register(uint32_t clazz, uint32_t methods, uint32_t count);

// Round 116: generic native-forwarding counters. v[] = methods registered with a
// host trampoline, calls forwarded to the guest, failed calls (guest stopped or
// unsupported signature), classes forwarded.
void jnibridge_native_stats(uint64_t *v);

// Round 153: the reference ledger. Fills `buf` with one line (handles minted /
// live / claims / released / re-acquired / unstranslated-args / frame pushes and
// pops) and returns the number of handles; implemented by the APK's jnibridge.c.
// Printed by emu_dump_threads() every 4 s so a stale or mis-marshalled reference
// is visible in the same capture that shows the frame numbers.
int arm_jni_ref_dump(char *buf, int cap);

// Round 154: the direct-ByteBuffer staging cache (UnityWebRequest's
// uploadCallback/downloadCallback). Fills `buf` with entries used / staged /
// cache hits / evictions; a full cache is the failure that handed the guest a
// Java buffer whose address it cannot use.
void arm_jni_buffer_dump(char *buf, int cap);

#ifdef __cplusplus
}
#endif

#endif  // ARMHOST_JNI_H
