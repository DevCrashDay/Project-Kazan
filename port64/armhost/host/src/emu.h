// armhost - run 32-bit ARM shared libraries inside a 64-bit host process.
//
// This is the shipping form of the runtime validated in port64/re/arm32lab: an
// ELF32 loader, an A32/T32 CPU (Unicorn, QEMU TCG underneath), a guest heap and
// host thunks for the imported libc/libm/EGL/GLES surface.
//
// Memory model: one anonymous arena is reserved at a fixed 32-bit virtual
// address and mapped into every emulator instance with uc_mem_map_ptr, so a
// guest pointer is also a valid host pointer. That is what lets most libc entry
// points be forwarded to the host implementation with a plain cast.
//
// Threads: each guest thread owns one uc_engine and a register file; the arena
// is shared, so data written by one thread is visible to all of them. Unicorn 2
// is thread-safe per engine, which is what makes this mapping possible.

#ifndef ARMHOST_EMU_H
#define ARMHOST_EMU_H

#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <unicorn/unicorn.h>

#include "elf32.h"
#include "thunks.h"

#ifdef __cplusplus
extern "C" {
#endif

// Address-space layout (guest addresses, also host addresses).
//
// The arena base is chosen at run time: a 64-bit Android process may already
// have mappings below 4 GiB (BlueStacks' ARM translator, for one), so a fixed
// base cannot be relied on. Everything else is an offset from it.
extern uint32_t armhost_arena_base;

#define EMU_ARENA_BASE   (armhost_arena_base)
#define EMU_ARENA_SIZE    0x60000000u
// Layout inside the arena. The heap needs to be *large*: Mono's mono_valloc
// asks for a single ~318 MB mapping at startup, and with the old 128 MiB heap
// every mmap failed, Mono got NULL back and died inside its exception throw.
#define EMU_THUNK_BASE   (EMU_ARENA_BASE + 0x00000000u)
#define EMU_THUNK_SIZE   0x00010000u
#define EMU_SENTINEL     (EMU_ARENA_BASE + 0x00010000u)   // return here stops the CPU
#define EMU_DATA_BASE    (EMU_ARENA_BASE + 0x00020000u)   // __errno, ctype, __sF, JNI
#define EMU_DATA_SIZE    0x00010000u
#define EMU_STREAM_BASE  (EMU_ARENA_BASE + 0x00030000u)
#define EMU_STREAM_SIZE  0x00010000u

#define EMU_HEAP_BASE    (EMU_ARENA_BASE + 0x00100000u)
#define EMU_HEAP_SIZE     0x36000000u

#define EMU_TEMP_STACK    (EMU_ARENA_BASE + 0x37000000u)
#define EMU_STACK_TOP     (EMU_ARENA_BASE + 0x38000000u)
#define EMU_THREAD_STACK  (EMU_ARENA_BASE + 0x38000000u)
#define EMU_THREAD_SIZE  0x00200000u   // 2 MiB per guest thread
// Round 152: 48 was not enough and it was not only a cap, it was also an overlap:
// 48 x 2 MiB = 96 MiB runs from +0x38000000 to +0x3E000000, while the module area
// started at +0x3C000000, so slots 32..47 (guest threads 33..48) put their stacks
// on top of module slot 0 (libmain.so). Measured in the round-151 capture: all 48
// slots in use, `pthread_create: could not start a guest thread` three times, and
// the game's own `U3D.Threading.Tasks.Task.Run` (one Thread per task) then threw
// `SystemException: Thread creation failed` out of
// `Bandai.Shared.Storage.KeyValueStorage.Save`. The game legitimately runs ~30
// Unity worker threads + 7 Mono GC helper threads + CRI's web-installer workers,
// which a real Linux process allows; our table did not.
#define EMU_MAX_THREADS  96
#define EMU_THREAD_BYTES (EMU_MAX_THREADS * EMU_THREAD_SIZE)   // 192 MiB
#define EMU_MODULE_BASE  (EMU_ARENA_BASE + 0x44000000u)         // above EMU_THREAD_STACK + EMU_THREAD_BYTES
#define EMU_MODULE_STRIDE 0x02000000u  // 32 MiB per module slot
#define EMU_MAX_MODULES  8
#define EMU_MAX_MODULES  8

typedef struct emu emu;

// Round 129: is the thread inside nativeRender STUCK or merely SLOW? The only
// evidence the dump can give is who calls the host. Each host call knows the
// guest LR of the instruction that entered the thunk, so this is a census of
// host calls keyed by that LR: a retry loop (the old inverted-bsearch loop)
// shows one caller taking almost every call, while progress through the JIT
// shows the caller set churning.
//
// The table is a heavy-hitter summary, not an exact history: linear probing,
// and once a probe sequence is full the least-frequent candidate is replaced
// (Space-Saving), so a caller that only becomes hot late in the run is still
// admitted instead of being lost for ever. A second, small set holds only the
// distinct LRs of the current dump interval and is cleared by the dump, which
// is what makes "churn" measurable independently of the summary.
#define EMU_CALLER_SLOTS 8192
#define EMU_CALLER_PROBE 64
#define EMU_CALLER_IVAL  16384
typedef struct emu_caller_ent {
    uint32_t lr;          // guest return address of the calling instruction
    uint32_t count;       // recorded host calls from this LR
    uint32_t prev;        // count at the previous dump (interval delta)
    uint32_t delta;       // calls this LR made in the last dump interval
    const char *thunk;    // host function this LR called (last one seen)
} emu_caller_ent;

// One guest thread: its own CPU, register file and host thread.
typedef struct emu_cpu {
    emu *e;
    uc_engine *uc;

    // Registers of the host call in flight (and what we write back).
    uint32_t arg[4];
    uint32_t sp, lr, pc, fp;   // fp: frame pointer (r11) of the last host call
    uint32_t ret, ret2;
    int in_host;
    int stop;

    // Thread bookkeeping.
    pthread_t host;
    int used;
    int exited;
    // Round 148: the thread has taken its exit path (pthread_exit thunk, or its
    // entry returned) and will never run guest code again, but its host thread may
    // not be gone yet. It is set *before* the exit cleanups run, so a tkill that
    // arrives in the window between "the emulator stopped" and "the host thread
    // died" is answered ESRCH instead of being delivered to the collector - that
    // window is where the round-147 deadlock was hit.
    volatile int exiting;
    int detached;
    int joinable;
    uint32_t id;          // value the guest sees as pthread_t
    uint32_t stack_base;
    uint32_t entry;       // start address for a thread trampoline
    uint32_t retval;

    uint64_t host_calls;
    // Round 156: the entry state of the guest call this CPU is running, recorded
    // so a fault on a temporary CPU can print what was actually asked for
    // (function, arguments, whether the thread was inside a host call, which
    // stack the lease chose, and how deep the nesting was). The recurring
    // UC_ERR_INSN_INVALID on a nested call had pc inside the thread-stack region
    // and sp outside it, which pc/lr/sp alone cannot explain.
    uint32_t entry_fn;
    uint32_t entry_arg[4];
    int entry_nargs;
    uint32_t entry_lr;         // the lr the call was entered with (the sentinel)
    uint32_t entry_override;   // temp_stack_override_ at lease time (0 = none)
    int entry_nested;          // the CPU was already inside a host call
    int entry_delivery;        // the lease was a signal delivery
    int entry_depth;           // nesting depth of temporary calls on this thread
    int entry_lease;           // pool slot (-1 = create-and-destroy fallback)
    // Round 142: when this CPU was bound to its host thread (and when that
    // thread exited), so the 4 s dump can say how old a parked thread is - a
    // thread created 20 s ago that never ran is a different defect from one that
    // has been waiting for 100 s.
    int64_t started_ms;
    int64_t exit_ms;
    // Round 129: per-caller census of host calls (NULL until the first host call
    // and only when armhost.threaddump is set, so a normal run pays nothing).
    // callers_used counts occupied slots; caller_ival* is the per-interval
    // distinct-LR set, cleared by every dump. caller_prev_* are the samples the
    // per-interval progress line uses, so the dump reports calls/s, blocks/s and
    // the number of *distinct* caller LRs seen since the previous dump (rising =
    // new work, flat + one hot caller = a loop).
    emu_caller_ent *callers;
    uint32_t *caller_ival;         // EMU_CALLER_IVAL LRs, interval-only
    uint32_t caller_ival_used;
    int caller_ival_capped;
    uint32_t callers_used;
    uint32_t callers_evictions;    // Space-Saving replacements (table full)
    uint64_t caller_prev_calls;
    uint32_t caller_prev_blocks;
    int64_t caller_prev_ms;
    int caller_prev_valid;
    int census_failed;             // census off or allocation failed; never retry
    volatile int in_emu;       // inside uc_emu_start right now
    // Round 121: the identity this CPU reports to the guest (pthread_self and
    // gettid). Normally the host tid of the thread that runs the CPU; for a
    // delivery it is overridden with the *suspended* thread's value, so a
    // handler sees the identity of the thread it interrupted.
    uint32_t guest_tid;
    // Round 128: the guest address of this thread's errno cell. errno is
    // per-thread (bionic's __errno() returns a pointer into TLS), and a single
    // shared cell was not just unsound: Mono's `while (fd == -1 && errno ==
    // EINTR)` file-map loop read another thread's EINTR and span 79,586 opens
    // of one path in 1.69 s. A temporary delivery CPU inherits the target's
    // cell (see emu_call_on_temp_cpu), like guest_tid and the pthread keys.
    uint32_t errno_addr;
    // pthread key values live with the CPU, not with the host thread: a delivery
    // runs on a temporary CPU on the delivering host thread, and the handler must
    // see the interrupted thread's values.
    uint32_t tls_values[64];
    // Round 148: bionic's per-thread cleanup stack head (__pthread_cleanup_push /
    // __pthread_cleanup_pop records live on the guest stack; this is the link the
    // thread's pthread_internal_t would hold). It belongs to the CPU for the same
    // reason the key values do, and an exiting thread runs whatever is left on it.
    uint32_t cleanup_stack;
    volatile uint64_t pending_sig;   // signals waiting to be delivered to this thread
    // Round 126: the signal mask this CPU is running under. sigsuspend() replaces
    // it for the duration of the suspension and restores it on return, and only a
    // pending signal the mask does not block may end the suspension. It lives on
    // the CPU (not in a per-CPU-id table) because a temporary delivery CPU shares
    // its id with the CPU that started the delivery.
    uint32_t sig_mask;
    // Round 126: sigsuspend() returned for a pending signal and left it pending for
    // the block-boundary delivery; hook_signal() counts the delivery this let
    // through and clears the mark.
    int sig_woke;
    // Round 126: set while sigsuspend() waits with the execution lock released, so
    // the thread dump can say a delivery is suspended rather than stuck.
    int sig_suspended;
    // Round 123: a delivery runs the handler on a temporary CPU; while it runs, a
    // signal for this thread (the SIGXCPU resume, in particular) must be queued on
    // that CPU, or nothing can ever deliver it into the nested handler.
    struct emu_cpu *delivery_temp;
    int delivery_depth;
    // Round 127: index of the per-delivery signal-stack region this CPU's live
    // delivery is running on (-1 when no delivery is live here). A nested
    // delivery skips its parent's region so it cannot overwrite the outer
    // handler's frame; a temporary delivery CPU inherits the region it was
    // created for, so the chain of parents is exact.
    int delivery_stack;
    // Round 118: a thread blocked in a host call cannot reach a block boundary,
    // so the blocking handlers wake every 20 ms and deliver pending signals
    // themselves (see emu_deliver_blocked). These count that from this thread.
    uint64_t blocked_calls, blocked_wakeups, blocked_deliveries, blocked_timeouts;
    // Round 155: how long this CPU waited for the one execution lock that every
    // guest thread must hold to run translated code. This lock is global (one
    // engine runs at a time), so a thread that drops it to wait for a socket and
    // takes it back pays whatever another guest thread is doing in between - the
    // reason a 1-byte socket read can cost milliseconds. The wait is attributed
    // per CPU and reported by the socket-connection summary and the 4 s dump.
    uint64_t exec_wait_ns, exec_wait_max_ns, exec_wait_n;
    // A resume request belongs to *one* thread: while these were globals, one
    // thread's cacheflush made another thread's run loop jump to that pc with
    // its own registers (pc=libmono+0x10efb4, sp=0xfffffff8).
    volatile int resume_pending;
    uint32_t resume_pc;
    const char *resume_why;    // which svc asked for resume_pc (round-98 probe)
    // Round 99: a resume request belongs to the run that created it. run_gen is
    // bumped for every uc_emu_start on this CPU; a request records the value it
    // was created under, so the resume loop can refuse one from an earlier run.
    uint32_t run_gen;
    uint32_t resume_gen;       // run_gen of the run that set resume_pending
    // Round 150: the guest took a memory fault, the fault was delivered to the
    // guest's own SIGSEGV handler (the one sigaction() recorded), and the handler
    // rewrote the ucontext - Mono's mono_handle_native_sigsegv points pc/sp at its
    // exception-throw stub. The engine's registers have already been set from that
    // ucontext, so the run loop must continue at fault_resume_pc: this is "return
    // from the signal handler", not a failed run. Before this round every guest
    // memory fault ended the run with `cpu error` and killed the thread.
    volatile int fault_resume;
    uint32_t fault_resume_pc;
    // Round 150: livelock guard. Consecutive SIGSEGVs at the same pc *and* the
    // same sp mean the handler keeps sending the thread back to the instruction
    // that faults, which a real kernel would loop on for ever; after
    // EMU_SIGSEGV_STREAK_MAX of them the delivery is refused and the fault stays
    // fatal, so the log names it instead of the process spinning.
    uint32_t sigsegv_last_pc, sigsegv_last_sp;
    int sigsegv_same;
    // Round 143: the flush request belongs to *this* CPU's engine. While it was a
    // single global, a cacheflush on thread A was consumed by whichever thread
    // reached its run loop first, so A's engine kept stale translations and B's
    // engine was flushed for nothing. `tb_flush_all` is the one flag that can
    // still name every engine (emu_flush_tb() without a calling CPU).
    volatile int tb_flush_needed;
    // Round 143: the host thread inside uc_emu_start() on this CPU's engine right
    // now (0 = not running), and how deep. Unicorn is not re-entrant and an engine
    // may never be invalidated, stopped or closed while it is executing, so every
    // one of those operations checks this field first.
    volatile uint32_t exec_tid;
    volatile int exec_n;
    // Round 143: a UC_CTL_TB_REMOVE_CACHE range that could not be applied because
    // the engine was executing elsewhere; applied at this CPU's next safe point.
    uint32_t cache_rm_lo, cache_rm_hi;
    // Round 144: `yield`/`wfe` are hints with no architectural effect, but QEMU
    // ends the translation block with EXCP_YIELD and Unicorn's arm_stop_interrupt
    // turns that into the *same* invalid_error as a genuinely undefined
    // instruction (UC_ERR_INSN_INVALID), with the pc already advanced past the
    // hint (trans_YIELD/WFE do gen_set_pc_im(s, s->base.pc_next)). A worker
    // calling std::this_thread::yield() therefore used to be killed as if it had
    // decoded garbage, and the work it was about to produce was lost.
    // hook_insn_invalid() recognises the hint and resumes after it; these are the
    // per-CPU counters the 4 s dump reports.
    uint64_t hint_skipped;
    uint32_t hint_last_pc;
    uint32_t hint_last_insn;
    volatile uint32_t blocks;  // translated blocks executed (block hook)
    int watching;              // heap write watch installed
    // Round 104: was the memory-write watch hook installed on this CPU, and is
    // this a temporary CPU (emu_call_on_temp_cpu) that executes guest callbacks?
    // Both are reported so a "no store seen" result can be audited per CPU.
    int watch_armed;
    int is_temp;
    // Round 106: per-CPU flag for the round-105 whole-arena store watch, so the
    // window can be opened on every CPU instead of only the allocating one.
    int arenawatch_armed;
    // Round 154: the `armhost.uprobe` exact-address code hooks are installed on
    // this CPU (once, before its first guest instruction).
    int uprobe_armed;
    // The most recent host calls, so a hard crash can be read backwards: the
    // last entry is usually the handler that faulted. Round 146 keeps the return
    // value too: "the call before the null dereference returned 0" is the fact
    // that names the cause, and without it the history says only which calls
    // ran, not that one of them answered null.
    struct { const char *name; uint32_t a[4]; uint32_t ret; } hist[16];
    int hist_i;
    uint32_t ring[96];
    int ring_i;
} emu_cpu;

// The CPU of the guest thread that is currently executing a host call.
extern _Thread_local emu_cpu *armhost_cpu;

// Drops the translated-block cache of the calling thread's engine. The guest
// writes code into memory and then runs it (Mono's JIT): our arena is mapped with
// uc_mem_map_ptr, so those stores bypass Unicorn and the blocks translated from
// the *old* bytes would otherwise stay in the cache for ever.
void emu_flush_tb(void);
void emu_flush_tb_now(emu_cpu *c);
void emu_flush_tb_and_resume(uc_engine *uc, uint32_t pc, const char *why);

// Non-zero when the most recent host -> guest call was stopped rather than
// returning normally (a guest fault, a thunk that asked to stop). Java callers
// must not read that as a meaningful return value.
extern int armhost_last_call_stopped;

// The r1 of the most recent host -> guest call (same thread). `emu_call()`
// returns r0 only; a 64-bit primitive return (`long long`/`double` in r0:r1)
// needs both words.
extern _Thread_local uint32_t armhost_last_call_ret1;

// `armhost.memwatch=1`: report bulk copies that land in a guest stack. Which
// code copy a string onto the stack, and where exactly, is otherwise invisible:
// host-side memcpy does not go through the CPU's store hook.
extern int armhost_memwatch;

typedef struct emu_module {
    char path[192];
    int used;
    uint32_t base;
    uint32_t span;             // mapped bytes from base
    // Round 144: the union of the executable PT_LOAD ranges. A guest store
    // inside one of these is a write to *code* - the only kind of store the
    // executable-page census in emu.c has to record - while a store to the same
    // module's .data/.bss is ordinary data traffic and must not pay for it.
    uint32_t exec_lo, exec_hi;
    elf32_info info;
    uint32_t exidx_addr;
    uint32_t exidx_count;
    uint32_t init_array;
    uint32_t init_array_sz;
    uint32_t init_fn;
} emu_module;

typedef struct emu {
    uint8_t *arena;
    uint32_t arena_size;
    thunk_table thunks;
    emu_module mods[EMU_MAX_MODULES];
    int nmods;
    int trace;

    emu_cpu main_cpu;
    emu_cpu *cpus[EMU_MAX_THREADS];
    // Round 142: CPUs whose host thread exited and whose guest side was joined.
    // Their row is kept so the dump never silently loses a thread: "the worker
    // existed and exited" and "the worker was never created" must not look the
    // same after the fact.
    emu_cpu *retired[EMU_MAX_THREADS];
    int nretired;
    pthread_mutex_t lock;       // guards the heap, the sync tables and the stdio table
    char unk[1024];             // import names already reported
    char libdir[192];           // where guest .so files are extracted on device
    char dlerror[128];
    uint32_t pending_onload;    // real JNI_OnLoad behind the "guest:JNI_OnLoad" thunk
} emu;

// Creates the arena, the mutex and the main CPU. Returns 0 on success.
int emu_init(emu *e, int trace);
void emu_fini(emu *e);

// Creates another guest CPU sharing the arena. Returns NULL on failure.
emu_cpu *emu_cpu_new(emu *e, uint32_t stack_base);
void emu_cpu_delete(emu_cpu *c);

// Loads an ELF32 ARM shared object at the next module slot.
// Returns the load base, or 0 on failure.
uint32_t emu_load(emu *e, const char *path);
uint32_t emu_load_at(emu *e, const char *path, uint32_t base);
void emu_run_ctors(emu *e, emu_module *m);

// Looks a symbol up across the loaded modules. Returns 0 when absent.
uint32_t emu_sym(emu *e, const char *name);

// Looks a symbol up in one module only (e.g. JNI_OnLoad of a specific library).
uint32_t emu_sym_module(emu *e, int module_index, const char *name);

// The guest's dlopen/dlsym. A handle is either a module base or EMU_SYSTEM_HANDLE
// for libraries the host provides (libc, libEGL, ...).
#define EMU_SYSTEM_HANDLE 0x00000F00u
void emu_set_libdir(emu *e, const char *dir);
uint32_t emu_dlopen(emu *e, const char *path, int flags);
uint32_t emu_dlsym(emu *e, uint32_t handle, const char *name);
const char *emu_dlerror(emu *e);

// Calls a guest function on the calling thread's CPU. `args` are raw 32-bit
// words (softfp floats are the bit pattern). Returns r0.
uint32_t emu_call(emu *e, uint32_t fn, const uint32_t *args, int nargs);
// The guest CPU belonging to the calling host thread (created on first use).
emu_cpu *emu_cpu_for_thread(emu *e);
uint32_t emu_call_cpu(emu_cpu *c, uint32_t fn, const uint32_t *args, int nargs);

// Drops (and re-takes) the global execution lock around a blocking host call,
// so another guest thread can keep translating while this one waits.
void emu_exec_suspend(void);
void emu_exec_resume(void);
// port64: mark the calling thread as an API caller that gets the execution lock ahead of guest threads
void emu_exec_set_priority(int on);
// Round 136: this thread's execution-lock depth (> 0 means the caller is inside a
// host call that a code hook entered, i.e. the lock is held).
int emu_exec_depth(void);

// Round 125: a thread blocked inside a host call cannot reach a block boundary,
// but neither may the handler be run inside another thread's wakeup while the
// caller holds the global execution lock (round 124: that lock is exactly what
// deadlocked the collector). The blocking host handlers call this on every short
// wakeup; when a signal is pending they return EINTR, the thread returns to guest
// code, and hook_signal() delivers the signal at its next block boundary on the
// target's own context. Returns 1 when the wait must end.
int emu_sig_pending_on(emu_cpu *c);
// Round 148: deliver this thread's pending guest signals *right now*, from inside a
// blocking host call that has no block boundary to reach. The case that needs it is
// a thread waiting for a guest mutex: the collector that wants to suspend it can be
// the thread holding that mutex, so "queue it and reach a block boundary" would wait
// for the collector to run - which the collector cannot do before this thread
// acknowledges the suspend. The handler runs on a temporary CPU with this thread's
// context, exactly like a boundary delivery (the execution lock is released for the
// whole suspension, round 126). Returns how many signals were delivered.
int emu_deliver_pending_here(emu *e);
// Totals for the dump: v[] = blocking calls, short wakeups, deliveries, timeouts
// for all threads, then the same four for thread 2.
void emu_blocked_stats(emu *e, uint64_t *v);
// Round 125: true while a guest signal handler runs on a temporary CPU (the lock
// watchdog and the delivery diagnostics use it).
int emu_in_delivery(void);

// Round 126: sigsuspend() accounting. hostlibc.c fills it; emu.c prints it and
// counts the deliveries a suspension let through (hook_signal). calls counts
// sigsuspend entries, sleeps the 20 ms slices, wakes the suspensions ended by a
// permitted pending signal, blocked the ones that saw only a masked signal,
// deliveries the wakes actually delivered, max_ms/total_ms the wall time spent
// suspended, mask the last mask applied and live the suspensions in progress.
extern uint64_t susp_calls_, susp_sleeps_, susp_wakes_, susp_blocked_,
                susp_deliveries_;
extern int susp_live_;
extern int64_t susp_max_ms_, susp_total_ms_;
extern uint32_t susp_mask_;

// Prints the next `instructions` guest instructions (needs trace mode).
void emu_start_step_trace(int instructions);

// Calls guest code on a temporary CPU, which is the only safe way to call into
// the guest from inside a host thunk (Unicorn is not re-entrant).
uint32_t emu_call_on_temp_cpu(emu *e, uint32_t fn, const uint32_t *args, int nargs);
// The address range a guest CPU's stack really occupies (lo..hi). Mono asks for
// it through pthread_attr_getstack and checks that a live local sits inside it.
int emu_stack_bounds(emu_cpu *c, uint32_t *lo, uint32_t *hi);

// The lock that guards the guest heap and the sync-object tables. Every use is
// tracked: a stall in one of these critical sections is the difference between
// "the guest is waiting" and "the guest is waiting for thread N", and the owner
// is printed by emu_dump_threads().
void emu_heap_lock(emu *e);
void emu_heap_unlock(emu *e);

// Guest heap, inside the arena so guest pointers stay dereferenceable.
uint32_t emu_alloc(emu *e, uint32_t size);
uint32_t emu_alloc_aligned(emu *e, uint32_t align, uint32_t size);
uint32_t emu_alloc_at(emu *e, uint32_t addr, uint32_t size);
void emu_free(emu *e, uint32_t ptr);
uint32_t emu_realloc(emu *e, uint32_t ptr, uint32_t size);

void emu_read(emu *e, uint32_t addr, void *dst, uint32_t len);
void emu_write(emu *e, uint32_t addr, const void *src, uint32_t len);
void emu_dump_fault(emu_cpu *c, uc_err err);

// Prints the guest return addresses found in [sp, sp+0x300): a poor man's
// backtrace for a host call that arrived with an implausible argument, where a
// full fault dump would be noise.
void emu_stack_chain(emu *e, uint32_t sp, const char *tag);

// "libfoo.so+0x1234 (symbol)" into buf; also used by the host call layer.
const char *describe_addr(emu *e, uint32_t a, char *buf, size_t n);

// Prints the last `n` translated-block addresses the calling thread ran, with
// symbols. The ring is filled by the block hook (armhost.threaddump=1), so this
// is what names the code path that led to a suspicious host call - including
// calls made from Mono's JIT-compiled code, which a stack scan cannot resolve.
void emu_dump_ring(emu *e, int n);

// Round 103: guest memcpy/memset are serviced by the host, so their stores never
// reach the Unicorn write hook. emu_copylog() is called for every host copy; it
// does a cheap range test against [armhost_copylog_lo, armhost_copylog_hi) and
// logs only the copies that overlap. `src` is the source pointer for copies and
// the fill byte for fills.
void emu_copylog(const char *what, uint32_t dst, uint32_t src, uint32_t n);
extern uint32_t armhost_copylog_lo, armhost_copylog_hi;
extern uint64_t armhost_copy_total_, armhost_copy_hits_;

uint32_t emu_sf_addr(void);

// threads.c: guest threads and the pthread/semaphore surface.
int emu_thread_start(emu *e, uint32_t entry, uint32_t arg, uint32_t *out_id,
                     uint32_t *out_host_thread);
int emu_thread_join(emu *e, uint32_t id, uint32_t *retval);
emu_cpu *emu_cpu_by_id(emu *e, uint32_t id);
void emu_cpus_init(emu *e);
void emu_dump_threads(emu *e);

#ifdef __cplusplus
}
#endif

#endif  // ARMHOST_EMU_H
