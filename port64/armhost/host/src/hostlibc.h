// Host implementations of the symbols a 32-bit ARM library imports.
//
// Most of the C library can be forwarded straight to the host: the guest heap
// and stacks live in the arena, which is mapped into the emulator and into the
// host process at the same addresses, so a guest pointer is a host pointer.
// What cannot be forwarded (softfp float arguments, 32-bit struct layouts,
// anything that hands a host pointer back to the guest, threads) is written out
// by hand below.

#ifndef ARMHOST_HOSTLIBC_H
#define ARMHOST_HOSTLIBC_H

#include "emu.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef uint32_t (*host_fn)(emu *e);

void host_init(emu *e);
host_fn host_lookup(const char *name);
void host_call(emu *e, thunk_entry *t);

// Guest address of an imported data object (__errno, _ctype_, __sF, ...).
uint32_t host_data_symbol(emu *e, const char *name);

// Round 128: the guest address of one CPU's errno cell. errno is per-thread, and
// h_errno() hands the guest this address; emu_cpu_new() stores it in
// emu_cpu.errno_addr and a temporary delivery CPU inherits its target's.
uint32_t host_errno_cell(uint32_t slot);

// Imports that must run guest code (pthread_once) are served by a hand-written
// ARM routine placed in the thunk slot instead of a host callback.
const void *host_code_thunk(const char *name, uint32_t *len);

// EGL/GLES forwarders (egl.c). Returns NULL when the name is not a GL entry.
host_fn gl_lookup(const char *name);
host_fn ndk_lookup(const char *name);

// Round 132: the generated GLES table (gles_gen.c, built by gen_gles.py).  The
// lookup is a linear strcmp over 264 names, called once per thunk (host_call
// caches the result in the thunk entry) and by eglGetProcAddress's capability
// check.
host_fn gles_gen_lookup(const char *name);
int gles_gen_supported(const char *name);
void gles_gen_stats(uint64_t *v);

// Round 132: eglGetProcAddress request/unsupported counters. v = requests,
// supported, unsupported calls, distinct unsupported names.
void egl_proc_stats(uint64_t *v);

// Round 95/96: bsearch counters for the heap dump. v[] = entered, early
// returns, comparator calls, comparator <0 / ==0 / >0 results.
void hostlibc_bsearch_stats(uint64_t *v);

// Round 114: zlib counters for the heap dump. v[] = inflateInit2_ calls,
// inflate calls, inflateEnd calls, inflate returns Z_OK / Z_STREAM_END /
// Z_BUF_ERROR / Z_DATA_ERROR / Z_STREAM_ERROR / other, then (round 134) the
// nanoseconds spent inside inflate and the worst single call in nanoseconds.
void hostlibc_zlib_stats(uint64_t *v);

// Round 134: the nanosleep census. v[] = calls, nanoseconds requested,
// nanoseconds slept, requests cut by the 1 s clamp, invalid req pointers,
// waits ended by a pending guest signal (EINTR), interrupted waits that wrote the
// `rem` out-parameter back.
void hostlibc_nanosleep_stats(uint64_t *v);

// Round 134: per-descriptor and per-path file I/O accounting (open/read/fread/
// lseek calls, bytes, microseconds inside our handlers) plus the 8 paths and 8
// descriptors with the most handler time, and the delta since the previous dump.
// One line of totals, four lines of detail.
void hostlibc_io_dump(void);

// Round 115: EGL handle-translation counters for the heap dump. v[] = EGL entry
// calls, calls rejected for a null/unknown handle, guest handles minted, guest
// handles translated back, unknown guest handles seen, table-full events,
// eglSwapBuffers entries, eglSwapBuffers entries that found no host function.
// Round 145 adds the driver's answer: v[8] EGL_TRUE returns, v[9] EGL_FALSE
// returns, v[10]/v[11] window surfaces created/destroyed, v[12]/v[13] the last
// return value and the last swap error (only read after a failure).
// Round 146 adds what the presented frames contained: v[14] presents, v[15]
// presents whose buffer was sampled, v[16] samples with a non-black pixel,
// v[17] the first present with content (0 = none), v[18] gl draw calls, v[19]
// glClear calls, v[20] gl* calls in total, v[21] errors the game's own
// glGetError() returned.
void egl_stats(uint64_t *v);

// Round 146: per-call GL accounting, called by the thunk dispatch in emu.c after
// the driver function returned. `ret` is the driver's return value; for
// glGetError it is the error code the *game* will act on, which is how the
// game's own GL error state is measured without consuming it.
void gltrace_call(const char *name, const uint32_t *args, uint32_t ret);

// Round 139: how many times the guest entered `eglSwapBuffers` through a host
// thunk (the imported-symbol path, as opposed to the egl.c shim counted by
// egl_stats). This is the headline metric: a presented frame.
uint32_t hostlibc_swap_thunk_calls(void);

// Round 128: one line per thread dump - how many errno writes, how many were
// ENOENT/EINTR, and the current value in each CPU's own cell.
void hostlibc_errno_report(emu *e);

// Round 128: opens per managed assembly path (round 127 wrote it, nothing called
// it). This is the per-path counter that shows the file-map spin or its absence.
void host_asm_report(void);

// Round 136: the *.config file surface. Every open/fopen/stat/access on a path
// ending in ".config" is logged with its result, errno and the size the guest
// sees; a successful open also logs the first 64 bytes and the first reads on
// that descriptor. This line is the totals (opens, of which zero-byte, reads).
void hostlibc_config_report(void);

// Round 138: the socket/name-resolution/qsort census for the thread dump. One
// line per class: per-entry-point calls/ok plus an errno histogram, byte totals,
// getaddrinfo/freeaddrinfo/gethostbyname entry counts, and qsort comparator
// calls. This is the per-call tally a socket round is judged on.
void hostlibc_socket_report(void);

// Round 152: guest pthread_create calls answered with EAGAIN because the thread
// table was full (and the slot reclaim could not free one). This is the number
// behind `SystemException: Thread creation failed` in managed code.
uint64_t hostlibc_pthread_create_failures(void);

// Round 117: growable synchronisation tables for the heap dump. v[] = mutex
// used/allocated, cond used/allocated, sem used/allocated, then the total
// lifetime new / destroy / slot-reuse / allocation-failure counts.
void hostlibc_sync_stats(uint64_t *v);

// Round 119: one line per live guest semaphore, sorted by sem_wait count, with
// init/wait/post call sites - names the semaphore whose poster is missing.
void hostlibc_sem_census(emu *e);

// Round 144: the guest mutexes that are held or waited for, sorted by wait count,
// naming the *holder* (cpu/tid/depth) as well as the waiter. The frame thread is
// blocked in std::mutex::lock at libunity+0x10680c in the round-144 stall.
void hostlibc_mutex_census(emu *e);

// Round 142: the same evidence for condition variables. Per cond: waits, real
// wakes, timeouts, signals/broadcasts and how many arrived with nobody waiting
// (lost wake-ups), the current waiter and the guest call sites. Then the last 64
// wait/return/signal/broadcast/timedwait/destroy events with address, cpu, tid
// and lr, and the words around each cond that has a live waiter (round 139/141's
// frame thread parks in pthread_cond_wait at libunity+0x545390).
void hostlibc_cond_census(emu *e);
void hostlibc_cond_events(emu *e);
void hostlibc_cond_context(emu *e);

// Round 133: the last 64 semaphore wait/post/trywait events (newest last), each
// with the semaphore address, cpu, guest tid, guest lr and the semaphore value;
// plus the object words around each semaphore that has a live blocked waiter.
void hostlibc_sem_events(emu *e);
void hostlibc_sem_context(emu *e);

// Round 133: the words the frame thread's player loop reads (queue begin/end and
// the per-iteration counter), so an idle loop can be told from a blocked loader.
void hostlibc_loop_probe(emu *e);

// Round 124: how a tkill target was resolved, and what the shim did with it.
// GC_suspend_all increments its ack count before the send and decrements it only
// for EPERM/ESRCH/EINVAL, so a send that reports success without a deliverable
// signal leaves the collector waiting for ever. This record makes the resolution
// (guest tid -> CPU) and the disposition (queued / sync / nested / rejected)
// visible for every send.
typedef struct host_sig_trace {
    int cpu_id;              // target CPU slot, -1 when none
    int via_cpu_id;          // CPU the pending bit was set on, -1 when none
    uint32_t cpu_guest_tid;  // guest tid of the target CPU
    const char *match;       // how the tid was resolved
    const char *disp;        // what happened to the signal
} host_sig_trace;

int host_sig_pending_traced(uint32_t thread_id, int sig, host_sig_trace *t);

// Round 124: walk Mono's GC_threads[128] table the way GC_suspend_all does,
// applying its four filters, and compare the passing count with the collector's
// send count (n at [fp-20] of GC_stop_world_core). Triggered on entry to the ack
// wait and from the 4 s thread dump.
void hostlibc_gc_walk(emu *e, const char *why);

// Round 124: every tkill issued so far, with tid, resolved CPU, disposition and
// the uint32 the shim returned.
void hostlibc_tkill_dump(void);

// Round 151: every sigaction call, what it installed and - for libmono's
// chaining wrapper - the handler the *caller* passed and the caller's address.
// This is what turned round 150's "Mono's SIGSEGV slot is 0" into "our shim
// zeroed 4 bytes of the caller's struct": sa_handler lives at fp-32 of
// add_signal_handler and our old 20-byte oldact zeroing started at fp-48.
void hostlibc_sigaction_dump(void);

// Round 127: after a SIGXCPU delivery returns, read the GC_thread node the
// suspend loop polls and log its signal field - the value the loop tests next.
// With a per-delivery stack there is no second sigsuspend entry to probe, so
// this is the direct measurement that the resume handler wrote signal==24 into
// an intact node. Read-only.
void hostlibc_resume_probe(emu *e, uint32_t guest_tid, const char *why);

// Round 135: would the guest's GC_lookup_thread(pthread_self()) find a node?
// GC_lookup_thread (libmono+0x2c1ea4) hashes pthread_t & 127 into GC_threads[]
// and then calls pthread_equal(node->id, pthread): node->id is the pthread_t at
// +0x04 and the tid at +0x08. This walks the same bucket and reports both
// matches, so a delivery that found a NULL GC_thread is attributed to the
// identity value it carried instead of being inferred. Read-only.
void hostlibc_delivery_identity(emu *e, uint32_t pthread, const char *why);

// Round 124/125: signal-path counters for the walk line. v[] = queued, boundary,
// wakeup, sync, nested, depth-overflow, sig24, tid-resolved-to-the-caller,
// host-call wakeups that ended their wait for the block-boundary delivery,
// round 148: sends refused because the target has exited / been queued instead of
// delivered while the sender is inside a guest call.
void emu_sig_stats(uint64_t *v);

// Round 148: bionic's thread-exit path for one guest thread - run whatever is
// left on its cleanup stack (__pthread_cleanup_pop's `execute` handlers) and then
// its pthread key destructors, each as guest code with the dying thread's own
// context. `why` names the exit path ("pthread_exit", "entry returned") in the
// log. Called by h_pthread_exit() and by the thread trampoline, i.e. where bionic
// runs them, and it is what makes Mono's Boehm GC helper unregister itself from
// GC_threads before its host thread disappears.
void hostlibc_thread_exit(emu *e, emu_cpu *c, const char *why);

#ifdef __cplusplus
}
#endif

#endif  // ARMHOST_HOSTLIBC_H
