/* jni_bridge.h - connect arm32emu's guest JNIEnv to the real JNIEnv. See jni_bridge.c. */
#ifndef JNI_BRIDGE_H
#define JNI_BRIDGE_H

#include <jni.h>
#include "arm32emu.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Pass to arm32emu_set_jni(e, bcb_jni, NULL). */
uint64_t bcb_jni(arm32emu *e, int is_vm, int idx, void *user);

/* Wrap every entry from Java into the guest with these, so the guest's JNIEnv calls
 * reach the right env and local handles are released afterwards. */
void bcb_begin_call(JNIEnv *env);
void bcb_end_call(void);

/* Turn host objects into guest handles (for arguments of Java_* calls) and back. */
uint32_t bcb_wrap_local(jobject o);
uint32_t bcb_wrap_global(jobject o);
jobject bcb_unwrap(uint32_t h);

typedef struct { char cls[128]; char name[64]; char sig[128]; gaddr fn; } bcb_native;
/* Natives the guest registered with RegisterNatives (cls uses dots, may be NULL to match any). */
const bcb_native *bcb_find_native(const char *cls, const char *name, const char *sig);

const char *bcb_error(void);

#ifdef __cplusplus
}
#endif
#endif
