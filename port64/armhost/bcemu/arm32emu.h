/*
 * arm32emu - run 32-bit ARM Android shared libraries (armeabi-v7a .so) inside a
 * 64-bit process, using the Unicorn CPU emulator.
 *
 * Purpose: Tekken Mobile's fight engine libBattleCore.so exists only as ARM32 code and
 * we have no source. An arm64-v8a build of the game ships a small arm64
 * libBattleCore.so shim (generated from the inspection report) that exports the
 * same functions and forwards every call into this emulator.
 *
 * What it does:
 *   - maps each library's PT_LOAD segments into guest memory and applies REL
 *     relocations (RELATIVE, ABS32, GLOB_DAT, JUMP_SLOT)
 *   - resolves imports: first to libraries loaded earlier (e.g. libgnustl_shared.so
 *     if libBattleCore needs it), then to host "thunks" (libc subset, math, liblog,
 *     C++ new/delete, guards, pthread no-ops). Unknown imports are listed by
 *     arm32emu_missing_imports() and stop the call with a clear error if reached.
 *   - runs DT_INIT / DT_INIT_ARRAY (C++ static constructors)
 *   - lets the host call any exported function
 *   - provides a guest heap and copy-in/copy-out helpers for pointer arguments
 *   - provides a guest JavaVM / JNIEnv whose every slot calls back into the host
 *     (the embedder forwards those to the real JNIEnv)
 *
 * Calling convention: Android armeabi-v7a is "softfp": float args are in core
 * registers, so everything is 32-bit words. A double / int64 takes two words,
 * aligned to an even word index.
 *
 * Not thread-safe: one instance must only be used from one thread at a time.
 */
#ifndef ARM32EMU_H
#define ARM32EMU_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct arm32emu arm32emu;
typedef uint32_t gaddr; /* guest (32-bit) address */

/* JNI: every function-table slot of the guest JavaVM / JNIEnv is a stub; when the
 * guest calls slot `index` (JNI spec numbering, e.g. 6 = FindClass), this callback
 * runs. Read arguments with arm32emu_arg() (arg 0 is the JNIEnv* / JavaVM*). */
typedef uint64_t (*arm32emu_jni_fn)(arm32emu *e, int is_vm, int index, void *user);
typedef void (*arm32emu_log_fn)(int prio, const char *tag, const char *msg, void *user);

arm32emu *arm32emu_new(char *err, size_t errlen);
void arm32emu_free(arm32emu *e);

/* Load a library. Load dependencies first (same order as DT_NEEDED), the main
 * library last. Returns 0 on success, -1 on error (see arm32emu_error). */
int arm32emu_add_lib_file(arm32emu *e, const char *path);
int arm32emu_add_lib_mem(arm32emu *e, const char *name, const void *data, size_t size);

void arm32emu_set_jni(arm32emu *e, arm32emu_jni_fn fn, void *user);
void arm32emu_set_log(arm32emu *e, arm32emu_log_fn fn, void *user);

/* Run DT_INIT and DT_INIT_ARRAY of every loaded library, in load order. */
int arm32emu_init(arm32emu *e);

/* Address of an exported symbol, searched from the last loaded library back
 * (bit 0 set = Thumb code). 0 if missing. */
gaddr arm32emu_sym(arm32emu *e, const char *name);

/* Call a guest function with 32-bit argument words (AAPCS layout). Returns
 * r0 | (r1 << 32). On a fault returns 0 and arm32emu_error() is non-empty. */
uint64_t arm32emu_call(arm32emu *e, gaddr fn, const uint32_t *args, int nargs);

const char *arm32emu_error(arm32emu *e);

/* Inside a JNI callback: the i-th 32-bit argument word of the current call. */
uint32_t arm32emu_arg(arm32emu *e, int i);

/* Guest heap and memory access. */
gaddr arm32emu_malloc(arm32emu *e, uint32_t size);
void arm32emu_mfree(arm32emu *e, gaddr p);
int arm32emu_read(arm32emu *e, gaddr src, void *dst, size_t n);
int arm32emu_write(arm32emu *e, gaddr dst, const void *src, size_t n);
int arm32emu_read_str(arm32emu *e, gaddr src, char *buf, size_t buflen);

gaddr arm32emu_guest_vm(arm32emu *e);
gaddr arm32emu_guest_env(arm32emu *e);

uint64_t arm32emu_thunk_calls(arm32emu *e);

/* Imports with no thunk and no definition in a loaded library (NULL-terminated). */
const char *const *arm32emu_missing_imports(arm32emu *e);

#ifdef __cplusplus
}
#endif
#endif
