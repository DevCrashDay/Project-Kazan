// armhost - emulator core. See emu.h.

#include "emu.h"
#include <signal.h>
#include <dlfcn.h>
#include "hostlibc.h"
#include "armjni.h"
#include "alog.h"

#include <errno.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <dirent.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <ucontext.h>

#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000
#endif
#ifndef MAP_NORESERVE
#define MAP_NORESERVE 0x4000
#endif

// Round 141: logcat and the pullable file get the same record (alog.c). The
// LOGI gate is deliberately unchanged: verbose tracing must not double the
// log file in a phone run.
#define LOG_TAG "armhost"
#define LOGE(...) armhost_log(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)
#define LOGI(...) do { if (verbose_) armhost_log(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__); } while (0)

_Thread_local emu_cpu *armhost_cpu;

// Where this CPU's stack actually is. Each guest thread owns one 2 MiB slot
// starting at EMU_THREAD_STACK; the main CPU starts at EMU_STACK_TOP and grows
// down. pthread_attr_getstack used to invent `sp - 2 MiB .. sp`, whose upper
// bound is *at* sp, so Mono's `current < staddr + stsize` check could never
// pass (that is the threads.c:928 assertion).
int emu_stack_bounds(emu_cpu *c, uint32_t *lo, uint32_t *hi) {
    if (!c) return 0;
    uint32_t top = (c->stack_base ? c->stack_base : EMU_STACK_TOP) + 32;
    uint32_t size = EMU_THREAD_SIZE;
    if (lo) *lo = top - size;
    if (hi) *hi = top;
    return 1;
}

// First time a CPU's sp leaves its own range, say so once: by the time the
// thread dump notices, the recursion has already written over the heap.
static int stack_escape_logged_[EMU_MAX_THREADS + 1];

// Round 156: how many times a guest entry inherited a non-user-mode CPSR (see
// emu_call_cpu and the SIGSEGV resume). Evidence counter for the recurring
// UC_ERR_INSN_INVALID on the nested-call path. Declared here because the
// cost-benchmark code below resets it before the later definition site.
static int entry_mode_logged_;

// `args` is r0..r3 of the host call that was entered at the escaping sp. For
// the first escape this is thunk:calloc, so args[0]*args[1] is the size class
// the recursion asks for at the moment it leaves its stack - the question
// review 091 left open (is it the 560-byte class that fails once the heap pins?).
static void check_stack_escape(emu_cpu *c, const uint32_t *args) {
    if (!c || c->id > EMU_MAX_THREADS) return;
    uint32_t lo = 0, hi = 0;
    if (!emu_stack_bounds(c, &lo, &hi)) return;
    if (c->sp >= lo && c->sp < hi) return;
    if (stack_escape_logged_[c->id]++) return;
    char b1[96], b2[96];
    LOGE("thread %u: sp=%#x left its stack [%#x, %#x) at pc=%#x [%s] lr=%#x [%s] "
         "args=%#x,%#x,%#x,%#x",
         c->id, c->sp, lo, hi, c->pc, describe_addr(c->e, c->pc, b1, sizeof b1),
         c->lr, describe_addr(c->e, c->lr, b2, sizeof b2),
         args[0], args[1], args[2], args[3]);
}

uint32_t armhost_arena_base;
int armhost_memwatch;
int armhost_last_call_stopped;
// Round 139: the second word of the value the guest returned from the most
// recent host -> guest call (r1; the high half of a softfp `long long`/`double`).
// `emu_call()` only returns r0, and a proxy callback can legitimately answer a
// primitive in r0:r1, so the bridge needs the whole register pair to box it.
_Thread_local uint32_t armhost_last_call_ret1;
static int verbose_;
static uint64_t instruction_budget_;   // 0 = unlimited
// Round 157: `armhost.blockhook=1` restores the old per-block signal delivery - a
// UC_HOOK_BLOCK on every engine, i.e. a host call per translated block. The
// default is 0: a pending signal is delivered at the boundary of a run that is
// about to start and at the tail of a thunk dispatch, which is where every guest
// thread passes anyway (measurement and argument in handoff/rounds/157.md).
static int blockhook_;
// Round 157: `armhost.hookbench=<seconds>` times uc_hook_add + TB flush and
// uc_hook_del + flush once on a *live* engine (thread 2, that many seconds in), at
// the top of its run loop - the safe point the "install the hook only while a
// signal is pending" option would have to use. Diagnostic only: the flush throws
// every translation away, so a run with it is not comparable to one without.
static int hookbench_;
static int hookbench_done_;
static int64_t hookbench_start_ms_;
// Per thread: the arming thread is the one whose instructions are wanted, and a
// global counter is consumed by every other guest thread as well (the first
// attempt printed 2688 lines of somebody else's code and never reached the
// interesting branch).
static _Thread_local int step_budget_;

static void copy_thread_context(emu_cpu *dst, emu_cpu *src);
const char *describe_addr(emu *e, uint32_t a, char *buf, size_t n);
static void hook_fill_write(uc_engine *uc, uc_mem_type type, uint64_t address,
                            int size, int64_t value, void *user);
static void hook_watch_write(uc_engine *uc, uc_mem_type type, uint64_t address,
                             int size, int64_t value, void *user);
static void maybe_arm_watch(emu_cpu *c);
static int64_t now_ms(void);
// Round 144: executable-page forensics and the `yield` hint path. Declared here
// because hook_intr (a guest svc cacheflush) records its range, and the hooks are
// installed before either definition.
static void flush_note(uint32_t lo, uint32_t hi, uint32_t pc, int cpu);
static void hook_insn_invalid_note_real(void);
static void fault_forensics(emu_cpu *c, uint32_t pc, uint32_t cpsr, const char *tag);
static void arm_insn_hooks(emu_cpu *c);
// Round 157: deliver this CPU's pending guest signals at a block boundary. The
// per-block UC_HOOK_BLOCK that used to do this was 5.6 M host calls per second;
// the boundaries every guest thread must pass anyway are cheaper (see the
// definition for the two call sites and the argument that makes them complete).
static int emu_deliver_pending_at(emu *e, emu_cpu *c, uc_engine *uc,
                                  uint32_t boundary_pc);
// Round 157: the old per-block delivery hook (only with armhost.blockhook=1) and
// the loader's bad-guest-pointer counter, both defined further down.
static void hook_signal(uc_engine *uc, uint64_t address, uint32_t size,
                        void *user);
static void loader_bad_ptr(const char *what, uint32_t p, uint32_t len);
// The resume reason the `yield` hook sets; the run loop compares the pointer to
// keep "resuming guest at ..." out of a spin loop that yields thousands of times.
static const char *const kHintResumeWhy =
    "yield hint (EXCP_YIELD reported as UC_ERR_INSN_INVALID)";
// Round 136: hook_code publishes the execution-lock depth a host call was entered
// with (the definition and its documentation are with exec_enter/exec_leave).
static _Thread_local int exec_depth;
static _Thread_local int exec_suspend_count;

// Survey mode: map a zero page on an unmapped guest access and keep going, so a
// frame reveals all of its broken pointers instead of only the first one.
// `armhost.softfault=1` arms it.
static int softfault_;
static int soft_pages_;

// Call-trace mode for the instruction tracer.
static int pathfilter_;

// --- svc / translation-cache state (used by the hooks above) ---------------
// Round 143: this used to be one global "somebody asked for a TB flush" flag. A
// cacheflush on thread A was therefore consumed by whichever thread reached its
// run loop first: A's engine kept translations of bytes the guest had just
// overwritten, and B's engine was flushed for a request it never made. The
// request is per CPU now (`c->tb_flush_needed`); this flag remains for the one
// caller that has no CPU behind it (emu_flush_tb()).
static int tb_flush_all;
// Round 128: slot D_ERRNO_TAB's last cell (EMU_MAX_THREADS + 1) is the scratch
// cell for a temporary CPU that has no interrupted thread to inherit from.
#define ERRNO_TEMP_SLOT (EMU_MAX_THREADS + 1)
static int tb_flush_resume;
static uint32_t tb_flush_resume_pc;
static const char *tb_flush_resume_why = "?";
static uint32_t tb_flush_resume_gen;      // round 99: run that made the request
static emu_cpu *tb_flush_resume_cpu;      // ...and the CPU it belongs to
static int resume_pending;
static uint32_t resume_pc;
// Round 98: the run dies 16 s in on `resuming guest at 0xc010efb4`, whose frame
// has sp=0xfffffff8, but every cacheflush line has fp != 0 so the leaf-frame
// guard in hook_intr cannot fire. Log the first resume into that address with
// the request source and the register state it inherits; that decides whether
// resuming there is legitimate at all.
#define RESUME_PROBE_PC 0xc010efb4u
static int resume_probe_done_;

// --- round 143: the engine ledger -------------------------------------------
//
// The round-142 crash is a corrupted translation-block page table *inside one
// engine*: `page_collection_lock_arm` reading `tb->page_addr[0]` from a TB pointer
// taken out of a PageDesc, with fault address 0x0 (a non-canonical pointer, i.e.
// garbage - not a guest fault and not a null deref). It happens in
// notdirty_write(), the self-modifying-code path of the engine's own store
// helper, ~2 s after the first real proxy callback starts driving Mono's JIT.
//
// Unicorn's TB structures are per engine, so a host-side defect of ours can only
// reach them in three ways:
//   (a) two host threads executing one engine,
//   (b) a TB invalidation (UC_CTL_TB_FLUSH / TB_REMOVE_CACHE), an emu_stop or a
//       uc_close aimed at an engine that is executing somewhere else, or
//   (c) a pooled engine handed out or released while its uc_emu_start is still on
//       a stack.
// None of those is assumed any more. Every engine is registered here with its
// CPU, `exec_tid`/`exec_n` are set for the whole of every uc_emu_start, and each
// of the operations above is counted, checked and recorded with the cpu id, the
// host tid and the engine pointer. The ring is printed by the crash handler, so a
// failure shows the exact interleaving that produced it.
#define ENG_MAX 512
#define ENG_RING 96
static struct { uc_engine *uc; emu_cpu *cpu; int used; } eng_ledger_[ENG_MAX];
static pthread_mutex_t eng_ledger_lock_ = PTHREAD_MUTEX_INITIALIZER;
static int eng_ledger_n_;
static uint64_t eng_open_, eng_close_, eng_close_running_;
static uint64_t eng_start_, eng_reentrant_, eng_flush_, eng_flush_in_run_;
static uint64_t eng_stop_, eng_stop_foreign_;
static uint64_t eng_lease_, eng_lease_busy_, eng_release_running_;
static uint64_t eng_rmcache_, eng_rmcache_deferred_, eng_rmcache_foreign_;
static int eng_log_budget_ = 24;      // noisy audits are logged a few times
typedef struct {
    int64_t ms;
    const char *kind;
    uc_engine *uc;
    uint32_t cpu, tid, x;
    int depth;      // round 149: the uc_emu_start depth when it happened
} eng_ev;
static eng_ev eng_ring_[ENG_RING];
static volatile int eng_ring_i_;

static void eng_ev_add(const char *kind, uc_engine *uc, emu_cpu *c, uint32_t x) {
    // Round 143: 6.9 M events drowned the ring in the first instrumented run (one
    // lease/start/end/unlease per nested guest call). Only the events that are
    // evidence survive: a top-level uc_emu_start is not (there are millions), a
    // *nested* one, a flush, a stop, a close, a temp-CPU lease and every refused
    // operation are.
    // Round 156: this is called four times per nested guest call, so the string
    // compares it used to make (up to eight per call) were measured as part of the
    // call's cost. Dispatch on the first character instead; the strings are fixed
    // literals, so this keeps the exact same classification.
    switch (kind[0]) {
    case 's':                                  // "start", "stop", "stop-foreign"
        if (kind[1] == 't' && kind[2] == 'a') {
            if (!c || c->exec_n <= 1) return;          // top-level run
        }
        break;
    case 'e':                                  // "end"
        if (!c || c->exec_n < 1) return;           // the outer run returned
        break;
    case 'l':                                  // "lease"
    case 'u':                                  // "unlease"
        // A delivery leases and releases a pooled engine on every nested guest
        // call (1.75 M times in 66 s), so the plain lease is noise; the *refused*
        // lease ("lease-busy", "unlease-busy") and every flush/stop/close are the
        // evidence.
        return;
    default:
        break;
    }
    int i = __sync_fetch_and_add(&eng_ring_i_, 1);
    eng_ev *e = &eng_ring_[i % ENG_RING];
    e->ms = now_ms();
    e->kind = kind;
    e->uc = uc;
    e->cpu = c ? c->id : 0xffffffffu;
    e->tid = (uint32_t)gettid();
    e->x = x;
    e->depth = c ? c->exec_n : -1;
}

// What the ledger knows about `uc`: the CPU that owns it, or NULL.
static emu_cpu *eng_owner(uc_engine *uc) {
    emu_cpu *out = 0;
    if (!uc) return 0;
    pthread_mutex_lock(&eng_ledger_lock_);
    for (int i = 0; i < eng_ledger_n_; i++)
        if (eng_ledger_[i].used && eng_ledger_[i].uc == uc) {
            out = eng_ledger_[i].cpu;
            break;
        }
    pthread_mutex_unlock(&eng_ledger_lock_);
    return out;
}

static void eng_register(emu_cpu *c) {
    if (!c || !c->uc) return;
    pthread_mutex_lock(&eng_ledger_lock_);
    for (int i = 0; i < eng_ledger_n_; i++)
        if (!eng_ledger_[i].used) {
            eng_ledger_[i].uc = c->uc;
            eng_ledger_[i].cpu = c;
            eng_ledger_[i].used = 1;
            pthread_mutex_unlock(&eng_ledger_lock_);
            return;
        }
    if (eng_ledger_n_ < ENG_MAX) {
        int i = eng_ledger_n_++;
        eng_ledger_[i].uc = c->uc;
        eng_ledger_[i].cpu = c;
        eng_ledger_[i].used = 1;
        pthread_mutex_unlock(&eng_ledger_lock_);
        return;
    }
    pthread_mutex_unlock(&eng_ledger_lock_);
    LOGE("engine ledger full (%d slots): new engines are invisible to the "
         "flush/close audits", ENG_MAX);
}

static void eng_unregister(uc_engine *uc) {
    if (!uc) return;
    pthread_mutex_lock(&eng_ledger_lock_);
    for (int i = 0; i < eng_ledger_n_; i++)
        if (eng_ledger_[i].used && eng_ledger_[i].uc == uc) {
            eng_ledger_[i].uc = 0;
            eng_ledger_[i].cpu = 0;
            eng_ledger_[i].used = 0;
            break;
        }
    pthread_mutex_unlock(&eng_ledger_lock_);
}

// The last engine events, oldest first. Safe to call from the crash handler: no
// lock is taken (a torn entry is worth more than a deadlock in a dying process).
static void eng_ring_dump(const char *why) {
    char line[256];
    int n = snprintf(line, sizeof line,
                     "[armhost] engine ring (%s): %d event(s), newest last "
                     "[start/end run, flush, stop, lease, close, rmcache]\n",
                     why ? why : "?", (int)eng_ring_i_);
    if (n > 0) { write(2, line, (size_t)n); __android_log_write(ANDROID_LOG_ERROR, "armhost", line); }
    int total = (int)eng_ring_i_;
    int first = total > ENG_RING ? total - ENG_RING : 0;
    for (int i = first; i < total; i++) {
        eng_ev *e = &eng_ring_[i % ENG_RING];
        n = snprintf(line, sizeof line,
                     "[armhost]   eng #%d t=%lldms %s uc=%p cpu=%u tid=%u depth=%d "
                     "x=%#x\n",
                     i, (long long)e->ms, e->kind ? e->kind : "?",
                     (void *)e->uc, e->cpu, e->tid, e->depth, e->x);
        if (n > 0) { write(2, line, (size_t)n); __android_log_write(ANDROID_LOG_ERROR, "armhost", line); }
    }
}

// A CPU owns an engine; the engine may be invalidated/stopped/closed only by the
// thread that is executing it (or when nothing is executing it at all).
static int eng_running_elsewhere(emu_cpu *c) {
    uint32_t t = c ? c->exec_tid : 0;
    return t && t != (uint32_t)gettid();
}

// --- round 149: every mutation of an engine's translation cache --------------
//
// Round 143 recorded the *refused* foreign mutations but applied a mutation that
// came from the thread executing the engine itself, on the theory that "the owner
// may invalidate its own engine". That is wrong for UC_CTL_TB_REMOVE_CACHE:
// Unicorn implements it as
//
//     uc_invalidate_tb(uc, addr, len)                  (translate-all.c:992)
//       -> tb_invalidate_phys_range(uc, start, end)    (retaddr == 0)
//       -> tb_invalidate_phys_page_range__locked(..., retaddr = 0)
//            current_tb_not_found = retaddr != 0;     (translate-all.c:1746)
//
// so with retaddr == 0 the precise-SMC branch can never identify the TB that is
// executing right now: it is unlinked from its page list and the hash table while
// its generated code keeps running. An engine is therefore invalidated only when
// nothing executes it - not even by the thread that is running it.
#define ENG_MUT_RING 64
typedef struct {
    int64_t ms;
    const char *kind;
    uc_engine *uc;
    uint32_t cpu, tid, lo, hi;
    int depth, in_emu;
} eng_mut_ev;
static eng_mut_ev eng_mut_ring_[ENG_MUT_RING];
static volatile int eng_mut_i_;
static uint64_t eng_mut_, eng_mut_in_run_, eng_mut_late_;

// Every TB operation with the engine pointer, cpu id, host tid and the depth the
// engine is at. These are rare (18 flushes and ~70 range removals in a 180 s run),
// so unlike the run ring they are logged unconditionally.
static void eng_mut_note(const char *kind, emu_cpu *c, uint32_t lo, uint32_t hi) {
    int i = __sync_fetch_and_add(&eng_mut_i_, 1);
    eng_mut_ev *m = &eng_mut_ring_[i % ENG_MUT_RING];
    m->ms = now_ms();
    m->kind = kind;
    m->uc = c ? c->uc : 0;
    m->cpu = c ? c->id : 0xffffffffu;
    m->tid = (uint32_t)gettid();
    m->lo = lo;
    m->hi = hi;
    m->depth = c ? c->exec_n : -1;
    m->in_emu = c ? c->in_emu : -1;
    LOGE("eng-mut #%d %s uc=%p cpu=%u tid=%u depth=%d in_emu=%d [%#x,%#x)",
         i, kind, (void *)(c ? c->uc : 0), c ? c->id : 0xffffffffu,
         (uint32_t)gettid(), c ? c->exec_n : -1, c ? c->in_emu : -1, lo, hi);
}

static void eng_mut_dump(const char *why) {
    char line[256];
    int n = snprintf(line, sizeof line,
                     "[armhost] eng-mut (%s): TB ops=%llu deferred-in-run=%llu "
                     "applied-late=%llu | newest last\n", why ? why : "?",
                     (unsigned long long)eng_mut_,
                     (unsigned long long)eng_mut_in_run_,
                     (unsigned long long)eng_mut_late_);
    if (n > 0) { write(2, line, (size_t)n); __android_log_write(ANDROID_LOG_ERROR, "armhost", line); }
    int total = (int)eng_mut_i_;
    int first = total > ENG_MUT_RING ? total - ENG_MUT_RING : 0;
    for (int i = first; i < total; i++) {
        eng_mut_ev *m = &eng_mut_ring_[i % ENG_MUT_RING];
        n = snprintf(line, sizeof line,
                     "[armhost]   mut #%d t=%lldms %s uc=%p cpu=%u tid=%u depth=%d "
                     "in_emu=%d [%#x,%#x)\n",
                     i, (long long)m->ms, m->kind ? m->kind : "?", (void *)m->uc,
                     m->cpu, m->tid, m->depth, m->in_emu, m->lo, m->hi);
        if (n > 0) { write(2, line, (size_t)n); __android_log_write(ANDROID_LOG_ERROR, "armhost", line); }
    }
}

// --- round 149: the run ring -------------------------------------------------
//
// Every uc_emu_start entry and exit of every engine, with the engine pointer, the
// cpu id, the host tid and the depth of the call. There are millions in a 180 s
// run, so they are never printed line by line by default: the last 512 are kept
// here and dumped by the crash handler, and `armhost.englog=<n>` (or `=1` for
// everything) prints them as they happen for a short reproduction run.
#define ENG_RUN_RING 512
typedef struct {
    int64_t ms;
    uc_engine *uc;
    uint32_t cpu, tid, pc, gen, err;
    int depth, end;
} eng_run_ev;
static eng_run_ev eng_run_ring_[ENG_RUN_RING];
static volatile int eng_run_i_;
static uint64_t eng_run_start_, eng_run_end_;
static int englog_;          // lines of run log still allowed (armhost.englog)

static void eng_run_note(emu_cpu *c, int end, uint32_t x, uint32_t gen) {
    if (!c) return;
    int i = __sync_fetch_and_add(&eng_run_i_, 1);
    eng_run_ev *r = &eng_run_ring_[i % ENG_RUN_RING];
    r->ms = now_ms();
    r->uc = c->uc;
    r->cpu = c->id;
    r->tid = (uint32_t)gettid();
    r->pc = x;
    r->gen = gen;
    r->err = end ? x : 0;
    r->depth = c->exec_n;
    r->end = end;
    if (end) __sync_fetch_and_add(&eng_run_end_, 1);
    else __sync_fetch_and_add(&eng_run_start_, 1);
    if (englog_ != 0) {
        if (englog_ < 0) englog_ = 0;
        else englog_--;
        LOGE("eng-run %s uc=%p cpu=%u tid=%u depth=%d %s=%#x gen=%u in_emu=%d "
             "in_host=%d", end ? "end  " : "start", (void *)c->uc, c->id,
             (uint32_t)gettid(), c->exec_n, end ? "err" : "entry", x, gen,
             c->in_emu, c->in_host);
    }
}

static void eng_run_dump(const char *why) {
    char line[256];
    int n = snprintf(line, sizeof line,
                     "[armhost] eng-run (%s): starts=%llu ends=%llu (last %d, "
                     "newest last)\n", why ? why : "?",
                     (unsigned long long)eng_run_start_,
                     (unsigned long long)eng_run_end_, ENG_RUN_RING);
    if (n > 0) { write(2, line, (size_t)n); __android_log_write(ANDROID_LOG_ERROR, "armhost", line); }
    int total = (int)eng_run_i_;
    int first = total > ENG_RUN_RING ? total - ENG_RUN_RING : 0;
    for (int i = first; i < total; i++) {
        eng_run_ev *r = &eng_run_ring_[i % ENG_RUN_RING];
        n = snprintf(line, sizeof line,
                     "[armhost]   run #%d t=%lldms %s uc=%p cpu=%u tid=%u depth=%d "
                     "%s=%#x gen=%u\n", i, (long long)r->ms,
                     r->end ? "end  " : "start", (void *)r->uc, r->cpu, r->tid,
                     r->depth, r->end ? "err" : "entry",
                     r->end ? r->err : r->pc, r->gen);
        if (n > 0) { write(2, line, (size_t)n); __android_log_write(ANDROID_LOG_ERROR, "armhost", line); }
    }
}

// Round 143: a UC_CTL_TB_REMOVE_CACHE range for one engine. Unicorn's
// invalidation walks the engine's page table and can longjmp out of it, so it may
// only run when that engine is not executing on another host thread; otherwise the
// range waits for the owner's own next safe point.
static void emu_remove_cache_safe(emu_cpu *c, uint32_t lo, uint32_t hi) {
    if (!c || !c->uc || hi <= lo) return;
    if (c->exec_n || eng_running_elsewhere(c)) {
        // Round 149: an engine may not be invalidated while it executes, and that
        // includes the thread that is executing it (see the note above). The range
        // waits for this CPU's own next safe point. The pending ranges are merged
        // rather than overwritten: two module loads inside one guest call used to
        // drop the first range silently.
        if (c->cache_rm_hi > c->cache_rm_lo) {
            if (lo < c->cache_rm_lo) c->cache_rm_lo = lo;
            if (hi > c->cache_rm_hi) c->cache_rm_hi = hi;
        } else {
            c->cache_rm_lo = lo;
            c->cache_rm_hi = hi;
        }
        if (c->exec_n) __sync_fetch_and_add(&eng_mut_in_run_, 1);
        else __sync_fetch_and_add(&eng_rmcache_foreign_, 1);
        eng_mut_note(c->exec_n ? "rmcache-defer-in-run" : "rmcache-defer-foreign",
                     c, lo, hi);
        eng_ev_add("rmcache-defer", c->uc, c, c->exec_tid);
        if (eng_log_budget_ > 0) {
            eng_log_budget_--;
            LOGE("remove_cache(%#x..%#x) deferred: cpu %u's engine %p is executing "
                 "(depth %d on host tid %u, this is tid %u); it will be applied at "
                 "this CPU's next safe point as [%#x,%#x)", lo, hi, c->id,
                 (void *)c->uc, c->exec_n, c->exec_tid, (uint32_t)gettid(),
                 c->cache_rm_lo, c->cache_rm_hi);
        }
        return;
    }
    __sync_fetch_and_add(&eng_rmcache_, 1);
    __sync_fetch_and_add(&eng_mut_, 1);
    eng_mut_note("rmcache", c, lo, hi);
    eng_ev_add("rmcache", c->uc, c, hi - lo);
    uc_ctl_remove_cache(c->uc, lo, hi);
}

// `armhost.stepat <hex>` (+ `armhost.stepn`): start the instruction trace when
// execution reaches that exact guest address. This is how a specific,
// short-lived window (one function, one trampoline) is inspected without
// tracing megabytes of unrelated code.
static uint32_t step_at_;
static int step_n_ = 200;
static int step_armed_;

// --- round 101: where the faulting address comes from ----------------------
// `armhost.heapwhere=<hex>`: an address to locate in the allocator. Every
// allocation whose block contains it logs the block base, its size, the guest
// allocation site and the allocation serial; heapwhere_report() at the fault
// prints the live header, the words around the target and the site's histogram
// entry. 0x8088a220 is ~7.5 MiB into the heap, i.e. an early allocation.
static uint32_t heapwhere_target_;
static int heapwhere_hits_;
static int heapwhere_from_at_;
static int heapwhere_path_;
static uint32_t heapwhere_base_, heapwhere_need_, heapwhere_site_;
static uint64_t heapwhere_alloc_;

// `armhost.managerslot=<hex>`: libunity offset of the .bss pointer to the
// singleton table manager. At the fault, dump the manager object and the table
// it points at, and count whether the other entries' first word is non-null
// (round 108: outlier vs never-populated list).
static uint32_t manager_slot_off_;

// `armhost.watch` (hex) + `armhost.watchlen`: a guest address to watch for
// writes. Round 101 adds `armhost.watchall=1`, which logs every write to the
// watched range including stores of 0 (the old filter deliberately hid those:
// it was looking for strings, not for an initialisation), and
// `armhost.watchafter=<seconds>`, which arms late on each CPU from its own
// calls, for runs where a write hook from the start is too expensive.
static uint32_t watch_addr_;
static uint32_t watch_len_ = 8;
static int fillwatch_;
static int strwatch_;
static int watch_all_;
static int64_t watch_start_ms_;
static int64_t watch_after_ms_;      // 0 = arm from the first CPU creation
static int watch_late_cpu_[64];
static int watch_hits_, watch_nonzero_;

// --- round 103: who else can write the block ------------------------------
// Guest memcpy/memset are serviced by the host (hostlibc.c), so the Unicorn
// store hook never sees them; they are the only remaining agent for bytes that
// appear in the block without a CPU store. emu_copylog() is called for every
// host copy; the range test is first, so ordinary copies cost one call and two
// compares and only overlaps are logged.
uint32_t armhost_copylog_lo, armhost_copylog_hi;
uint64_t armhost_copy_total_, armhost_copy_hits_;

// `armhost.sitesample=<hex>`: sample the first SITE_SAMPLES allocations made
// from that libunity offset (the guest return address of the malloc call), and
// print the block's first four user words both at allocation (the inherited
// contents) and again at the fault (the final contents). This answers "is this
// a uniform object type" with data instead of inference.
#define SITE_SAMPLES 8
static uint32_t site_sample_off_;
static uint32_t site_sample_need_;   // 0 = any size; else exactly this need
static int site_sample_n_;
static struct { uint32_t base, need; } site_samples_[SITE_SAMPLES];

static const char *heap_path_name(int path) {
    switch (path) {
    case 0: return "reuse (free list)";
    case 1: return "fresh carve (bump)";
    case 2: return "pool";
    default: return "fixed reservation";
    }
}

void emu_copylog(const char *what, uint32_t dst, uint32_t src, uint32_t n) {
    if (!armhost_copylog_hi) return;
    armhost_copy_total_++;
    uint64_t end = (uint64_t)dst + n;
    if (dst >= armhost_copylog_hi || end <= armhost_copylog_lo) return;
    armhost_copy_hits_++;
    if (armhost_copy_hits_ > 64) return;      // count, do not flood
    emu *e = armhost_cpu ? armhost_cpu->e : 0;
    uint32_t pc = armhost_cpu ? armhost_cpu->pc : 0;
    uint32_t lr = armhost_cpu ? armhost_cpu->lr : 0;
    char b1[112], b2[112];
    LOGE("copylog #%llu: %s dst=%#x end=%#llx src=%#x n=%u overlaps "
         "[%#x, %#x) | thunk pc=%#x [%s] caller lr=%#x [%s]",
         (unsigned long long)armhost_copy_hits_, what, dst,
         (unsigned long long)end, src, n, armhost_copylog_lo,
         armhost_copylog_hi, pc, e ? describe_addr(e, pc, b1, sizeof b1) : "?",
         lr, e ? describe_addr(e, lr, b2, sizeof b2) : "?");
}

// --- round 105: whole-arena write watch, armed at the target allocation -----
// `armhost.arenawatch=<base>,<size>` (hex): a UC_HOOK_MEM_WRITE over
// [0, 0xffffffff] whose callback does the single range compare first and
// returns immediately otherwise. It is installed only when the target block is
// allocated (roughly 0.7 s in, not at startup) and only on the CPU that
// allocated it (thread 2), because a whole-arena store hook costs throughput
// and the point is to reach the 23 s fault, not to instrument the load. It
// cannot be blind for CPU stores, whatever the start address of the store.
static uint32_t arenawatch_lo_, arenawatch_hi_;
static int arena_all_;          // arm every CPU, not just the allocating one
static int arena_window_;       // the target block has been allocated
static int arenawatch_hits_;
static int arenawatch_cpus_;
static uc_hook arenawatch_hook_;

// Round 105: the whole-arena store hook. The range compare is the first thing
// it does; everything else runs only for a store into the target block.
static void hook_arenawatch(uc_engine *uc, uc_mem_type type, uint64_t address,
                            int size, int64_t value, void *user) {
    emu_cpu *c = (emu_cpu *)user;
    (void)type;
    uint64_t end = address + (uint64_t)(size > 0 ? size : 1);
    if (end <= arenawatch_lo_ || address >= arenawatch_hi_) return;
    arenawatch_hits_++;
    if (arenawatch_hits_ > 64) return;        // count, do not flood
    uint32_t pc = 0, lr = 0;
    uc_reg_read(uc, UC_ARM_REG_PC, &pc);
    uc_reg_read(uc, UC_ARM_REG_LR, &lr);
    char b1[112], b2[112];
    LOGE("arenawatch %d: write %#llx value=%#llx size %d cpu=%u temp=%d pc=%#x "
         "[%s] lr=%#x [%s]",
         arenawatch_hits_, (unsigned long long)address,
         (unsigned long long)value, size, c ? c->id : 0,
         c ? c->is_temp : 0, pc,
         c ? describe_addr(c->e, pc, b1, sizeof b1) : "?",
         lr, c ? describe_addr(c->e, lr, b2, sizeof b2) : "?");
}

static void arm_arenawatch_cpu(emu_cpu *c) {
    if (!arenawatch_hi_ || !c || !c->uc || c->arenawatch_armed) return;
    if (uc_hook_add(c->uc, &arenawatch_hook_, UC_HOOK_MEM_WRITE,
                    (void *)hook_arenawatch, c, 0, 0xffffffffull) != UC_ERR_OK) {
        LOGE("arenawatch: uc_hook_add failed on thread %u", c->id);
        return;
    }
    c->arenawatch_armed = 1;
    arenawatch_cpus_++;
    LOGE("arenawatch: armed on thread %u over the whole address space, "
         "filtering [%#x, %#x)", c->id, arenawatch_lo_, arenawatch_hi_);
}

// Open the armed window at the target allocation. With arenaall=0 only the
// allocating CPU is armed (round 105); with arenaall=1 every CPU is armed, and
// CPUs created later are armed at creation (emu_cpu_new).
static void arm_arenawatch_window(emu *e, emu_cpu *c) {
    if (!arenawatch_hi_ || arena_window_) return;
    arena_window_ = 1;
    arm_arenawatch_cpu(c);
    if (arena_all_ && e) {
        arm_arenawatch_cpu(&e->main_cpu);
        for (int i = 0; i < EMU_MAX_THREADS; i++)
            if (e->cpus[i]) arm_arenawatch_cpu(e->cpus[i]);
    }
}

// --- round 109: trace the vector push_back element store and the grow ------
// `armhost.pushtrace=<offset>,<count>` (hex offset): a UC_HOOK_CODE on the
// element store `str r1,[r0,r6,lsl#2]` at the push_back tail, installed on
// every CPU before its first guest instruction. For each of the first `count`
// pushes it logs the index (r6), the value (r1), the vector, and the vector's
// data/size/capacity as they stand at the store.
// `armhost.growtrace=<offset>,<count>`: the same at the growth routine's entry,
// logging the vector's data/size/capacity before it reallocates.
static uint32_t pushtrace_off_, pushtrace_max_;
static uint32_t growtrace_off_, growtrace_max_;
static int pushtrace_hits_, growtrace_hits_;
static uc_hook pushtrace_hook_, growtrace_hook_;

// Round 110: probe the growth's allocator call and its return, so the copy's
// arguments and its effect on the new array's first two elements are visible in
// one line each. `armhost.growprobe=<callsite>,<after>` (hex offsets).
static uint32_t libunity_base(emu *e);
static uint32_t growprobe_off1_, growprobe_off2_;
static int growprobe_hits_;
static int growprobe_window_;
static int trace2_used_;
static uc_hook growprobe_hook_;
static uc_hook trace2_hook_;

// Round 111b: hook the memory manager's copy call site directly (the `bl` to
// the memmove PLT inside libunity+0x106630) and log the guest's r0/r1/r2. A
// code hook installed at CPU creation is seen by the translator, so unlike the
// dynamic target hook this one fires.
static uint32_t copyprobe_off_, copyprobe_max_;
static int copyprobe_hits_;
static uc_hook copyprobe_hook_;

static void hook_copyprobe(uc_engine *uc, uint64_t address, uint32_t size,
                           void *user) {
    emu_cpu *c = (emu_cpu *)user;
    (void)address;
    (void)size;
    if (copyprobe_hits_ >= (int)copyprobe_max_) return;
    uint32_t r0 = 0, r1 = 0, r2 = 0, r3 = 0, lr = 0;
    uc_reg_read(uc, UC_ARM_REG_R0, &r0);
    uc_reg_read(uc, UC_ARM_REG_R1, &r1);
    uc_reg_read(uc, UC_ARM_REG_R2, &r2);
    uc_reg_read(uc, UC_ARM_REG_R3, &r3);
    uc_reg_read(uc, UC_ARM_REG_LR, &lr);
    copyprobe_hits_++;
    LOGE("copyprobe %d: dst=%#x src=%#x n=%u r3=%#x lr=%#x cpu=%u",
         copyprobe_hits_, r0, r1, r2, r3, lr, c ? c->id : 0);
}

// --- round 112: was the payload word zero on return from realloc? ----------
// `armhost.allocprobe=<after-realloc>,<after-memmove>` (hex libunity offsets).
// Both instructions are inside the memory manager at libunity+0x106630:
//   * 0x106690 `mov r4, r0` runs immediately after `bl realloc` (0x10668c)
//     returns. Before it executes r0 = the new block base, r4 = the old payload
//     pointer, r9 = the old in-block offset, r11 = the old block header, and
//     r10/r6 = the requested payload size and alignment. It reads the five
//     words the brief asks for (base+8,+0xc,+0x10,+0x14,+0x18) and also the two
//     words `heap_realloc` reads at oldbase-8/oldbase-4, so the branch is
//     decided by data and not by reasoning about our allocator.
//   * 0x1066d4 `add r7, r4, r6` runs immediately after the `bl memmove`
//     (0x1066d0) returns. r4 = the same new base, r6 = the new in-block offset,
//     r9 = the old offset; it logs the same five words after the move and
//     prints them next to the before values.
// Both hooks are installed at CPU creation. No TB flush: round 111's log193
// crashed the host with a UC_CTL_TB_FLUSH inside a running hook.
static uint32_t allocprobe_ret_off_, allocprobe_move_off_;
static int allocprobe_ret_n_, allocprobe_move_n_;
static uc_hook allocprobe_ret_hook_, allocprobe_move_hook_;
#define ALLOCPROBE_MAX 6
static struct {
    uint32_t base, oldbase, req, align, w[5];
    int used;
} allocprobe_slot_[ALLOCPROBE_MAX];

static int allocprobe_in_range(uint32_t a, uint32_t len) {
    return a >= EMU_ARENA_BASE &&
           (uint64_t)a + len <= (uint64_t)EMU_ARENA_BASE + EMU_ARENA_SIZE;
}

static void allocprobe_read5(uint32_t base, uint32_t *w) {
    for (int i = 0; i < 5; i++) w[i] = 0;
    if (allocprobe_in_range(base + 8, 0x14))
        for (int i = 0; i < 5; i++)
            w[i] = *(const uint32_t *)(uintptr_t)(base + 8 + 4 * i);
}

static void hook_allocprobe_ret(uc_engine *uc, uint64_t address, uint32_t size,
                                void *user) {
    emu_cpu *c = (emu_cpu *)user;
    (void)address;
    (void)size;
    if (allocprobe_ret_n_ >= ALLOCPROBE_MAX) return;
    // A grow installs the window; only the manager calls the growth itself
    // makes are interesting. With no growprobe armed the first six manager
    // calls are logged instead, so the probe still works standalone.
    if (growprobe_off1_ && !growprobe_window_) return;
    uint32_t base = 0, oldp = 0, req = 0, align = 0, oldoff = 0, oldhdr = 0;
    uc_reg_read(uc, UC_ARM_REG_R0, &base);
    uc_reg_read(uc, UC_ARM_REG_R4, &oldp);
    uc_reg_read(uc, UC_ARM_REG_R10, &req);
    uc_reg_read(uc, UC_ARM_REG_R6, &align);
    uc_reg_read(uc, UC_ARM_REG_R9, &oldoff);
    uc_reg_read(uc, UC_ARM_REG_R11, &oldhdr);
    uint32_t w[5];
    allocprobe_read5(base, w);
    uint32_t oldbase = oldp - 4 - oldoff;
    uint32_t oh8 = 0, oh4 = 0;
    if (allocprobe_in_range(oldbase - 8, 8)) {
        oh8 = *(const uint32_t *)(uintptr_t)(oldbase - 8);
        oh4 = *(const uint32_t *)(uintptr_t)(oldbase - 4);
    }
    int i = allocprobe_ret_n_++;
    allocprobe_slot_[i].base = base;
    allocprobe_slot_[i].oldbase = oldbase;
    allocprobe_slot_[i].req = req;
    allocprobe_slot_[i].align = align;
    for (int k = 0; k < 5; k++) allocprobe_slot_[i].w[k] = w[k];
    allocprobe_slot_[i].used = 1;
    LOGE("allocret %d: base=%#x req=%u align=%#x oldp=%#x oldoff=%u "
         "oldhdr=%#x oldbase=%#x oh8=%#x oh4=%#x w8=%#x wc=%#x w10=%#x "
         "w14=%#x w18=%#x cpu=%u",
         i + 1, base, req, align, oldp, oldoff, oldhdr, oldbase, oh8, oh4, w[0],
         w[1], w[2], w[3], w[4], c ? c->id : 0);
}

static void hook_allocprobe_move(uc_engine *uc, uint64_t address, uint32_t size,
                                 void *user) {
    emu_cpu *c = (emu_cpu *)user;
    (void)address;
    (void)size;
    if (allocprobe_move_n_ >= ALLOCPROBE_MAX) return;
    if (growprobe_off1_ && !growprobe_window_) return;
    uint32_t base = 0, newoff = 0, oldoff = 0;
    uc_reg_read(uc, UC_ARM_REG_R4, &base);
    uc_reg_read(uc, UC_ARM_REG_R6, &newoff);
    uc_reg_read(uc, UC_ARM_REG_R9, &oldoff);
    uint32_t w[5];
    allocprobe_read5(base, w);
    int slot = -1;
    for (int i = 0; i < allocprobe_ret_n_; i++)
        if (allocprobe_slot_[i].used && allocprobe_slot_[i].base == base) {
            slot = i;
            break;
        }
    allocprobe_move_n_++;
    if (slot >= 0) {
        const uint32_t *b = allocprobe_slot_[slot].w;
        LOGE("allocmove %d: base=%#x newoff=%u oldoff=%u moved=%d "
             "before=[%#x %#x %#x %#x %#x] after=[%#x %#x %#x %#x %#x] cpu=%u",
             allocprobe_move_n_, base, newoff, oldoff, newoff != oldoff, b[0],
             b[1], b[2], b[3], b[4], w[0], w[1], w[2], w[3], w[4],
             c ? c->id : 0);
    } else {
        LOGE("allocmove %d: base=%#x newoff=%u oldoff=%u moved=%d (no before "
             "slot) after=[%#x %#x %#x %#x %#x] cpu=%u",
             allocprobe_move_n_, base, newoff, oldoff, newoff != oldoff, w[0],
             w[1], w[2], w[3], w[4], c ? c->id : 0);
    }
}

static void hook_growprobe(uc_engine *uc, uint64_t address, uint32_t size,
                           void *user) {
    emu_cpu *c = (emu_cpu *)user;
    (void)size;
    uint32_t ub = libunity_base(c->e);
    uint32_t off = (uint32_t)address - ub;
    if (off == growprobe_off1_) {
        uint32_t r0 = 0, r1 = 0, r2 = 0, r3 = 0, r4 = 0, r5 = 0;
        uc_reg_read(uc, UC_ARM_REG_R0, &r0);
        uc_reg_read(uc, UC_ARM_REG_R1, &r1);
        uc_reg_read(uc, UC_ARM_REG_R2, &r2);
        uc_reg_read(uc, UC_ARM_REG_R3, &r3);
        uc_reg_read(uc, UC_ARM_REG_R4, &r4);
        uc_reg_read(uc, UC_ARM_REG_R5, &r5);
        uint32_t o0 = 0, o4 = 0, om8 = 0, om4 = 0;
        if (r0 >= EMU_ARENA_BASE + 8 &&
            (uint64_t)r0 + 8 <= (uint64_t)EMU_ARENA_BASE + EMU_ARENA_SIZE) {
            o0 = *(const uint32_t *)(uintptr_t)r0;
            o4 = *(const uint32_t *)(uintptr_t)(r0 + 4);
            om8 = *(const uint32_t *)(uintptr_t)(r0 - 8);
            om4 = *(const uint32_t *)(uintptr_t)(r0 - 4);
        }
        growprobe_hits_++;
        growprobe_window_ = 1;
        trace2_used_ = 0;
        LOGE("growprobe before: old=%#x size=%u align=%u type=%#x vector=%#x "
             "newcap=%u old0=%#x old4=%#x old-8=%#x old-4=%#x", r0, r1, r2, r3,
             r4, r5, o0, o4, om8, om4);
    } else if (off == growprobe_off2_) {
        uint32_t r0 = 0, r4 = 0, n0 = 0, n4 = 0, nm8 = 0, nm4 = 0, nsz = 0,
                 ncap = 0;
        uc_reg_read(uc, UC_ARM_REG_R0, &r0);
        uc_reg_read(uc, UC_ARM_REG_R4, &r4);
        if (r0 >= EMU_ARENA_BASE + 8 &&
            (uint64_t)r0 + 8 <= (uint64_t)EMU_ARENA_BASE + EMU_ARENA_SIZE) {
            n0 = *(const uint32_t *)(uintptr_t)r0;
            n4 = *(const uint32_t *)(uintptr_t)(r0 + 4);
            nm8 = *(const uint32_t *)(uintptr_t)(r0 - 8);
            nm4 = *(const uint32_t *)(uintptr_t)(r0 - 4);
        }
        if (r4 >= EMU_ARENA_BASE &&
            (uint64_t)r4 + 16 <= (uint64_t)EMU_ARENA_BASE + EMU_ARENA_SIZE) {
            const uint32_t *v = (const uint32_t *)(uintptr_t)r4;
            nsz = v[2];
            ncap = v[3] & 0x7fffffffu;
        }
        growprobe_hits_++;
        growprobe_window_ = 0;
        LOGE("growprobe after: new=%#x new0=%#x new4=%#x new-8=%#x new-4=%#x "
             "size=%u cap=%u", r0, n0, n4, nm8, nm4, nsz, ncap);
    }
}

// Round 111: at the allocator's virtual branch log the target and its
// arguments, then trace the target's first instructions so the copy loop is
// read in registers rather than inferred from its effect.
static uint32_t blxprobe_off_;
static int blxprobe_hits_;
static uc_hook blxprobe_hook_;

static void hook_trace2(uc_engine *uc, uint64_t address, uint32_t size,
                        void *user) {
    emu_cpu *c = (emu_cpu *)user;
    (void)size;
    if (trace2_used_ >= 40) return;
    uint32_t r[8] = {0}, lr = 0, sp = 0, insn = 0;
    for (int i = 0; i < 8; i++)
        uc_reg_read(uc, (uc_arm_reg)(UC_ARM_REG_R0 + i), &r[i]);
    uc_reg_read(uc, UC_ARM_REG_LR, &lr);
    uc_reg_read(uc, UC_ARM_REG_SP, &sp);
    memcpy(&insn, (const void *)(uintptr_t)address, 4);
    trace2_used_++;
    LOGE("trace2 %d: pc=%#x insn=%08x r0=%#x r1=%#x r2=%#x r3=%#x r4=%#x "
         "r5=%#x r6=%#x r7=%#x lr=%#x sp=%#x", trace2_used_, (uint32_t)address,
         insn, r[0], r[1], r[2], r[3], r[4], r[5], r[6], r[7], lr, sp);
}

static void hook_blxprobe(uc_engine *uc, uint64_t address, uint32_t size,
                          void *user) {
    emu_cpu *c = (emu_cpu *)user;
    (void)size;
    uint32_t insn = 0, r0 = 0, r1 = 0, r2 = 0, r3 = 0, lr = 0, target = 0;
    memcpy(&insn, (const void *)(uintptr_t)address, 4);
    // Only indirect branches are interesting: `bx rN` (e12fff1N) and
    // `blx rN` (e12fff3N). Everything else in the probed range is ignored.
    uint32_t kind = insn & 0x0ffffff0u;
    if (kind != 0x012fff10u && kind != 0x012fff30u) return;
    int rm = (int)(insn & 0xf);
    if (rm <= 12)
        uc_reg_read(uc, (uc_arm_reg)(UC_ARM_REG_R0 + rm), &target);
    uc_reg_read(uc, UC_ARM_REG_R0, &r0);
    uc_reg_read(uc, UC_ARM_REG_R1, &r1);
    uc_reg_read(uc, UC_ARM_REG_R2, &r2);
    uc_reg_read(uc, UC_ARM_REG_R3, &r3);
    uc_reg_read(uc, UC_ARM_REG_LR, &lr);
    blxprobe_hits_++;
    LOGE("blxprobe %d: site=%#x insn=%08x target=%#x r0=%#x r1=%#x r2=%#x "
         "r3=%#x lr=%#x", blxprobe_hits_, (uint32_t)address, insn, target, r0, r1,
         r2, r3, lr);
    // Trace the target's first instructions. The target's entry block may
    // already be translated, but the copy loop's blocks are usually new; a
    // range over the function catches whatever is translated from here on.
    if (growprobe_window_ && target && trace2_used_ < 40) {
        uc_hook_add(uc, &trace2_hook_, UC_HOOK_CODE, (void *)hook_trace2, c,
                    (uint64_t)target, (uint64_t)target + 0x300);
    }
}


static int trace_vec(emu_cpu *c, uint32_t vec, uint32_t *data, uint32_t *size,
                     uint32_t *cap) {
    if (!c || !c->e || vec < EMU_ARENA_BASE ||
        (uint64_t)vec + 16 > (uint64_t)EMU_ARENA_BASE + EMU_ARENA_SIZE)
        return 0;
    const uint32_t *v = (const uint32_t *)(uintptr_t)vec;
    *data = v[0];
    *size = v[2];
    *cap = v[3] & 0x7fffffffu;
    return 1;
}

static void hook_pushtrace(uc_engine *uc, uint64_t address, uint32_t size,
                           void *user) {
    emu_cpu *c = (emu_cpu *)user;
    (void)address;
    (void)size;
    if (pushtrace_hits_ >= (int)pushtrace_max_) return;
    uint32_t r0 = 0, r1 = 0, r5 = 0, r6 = 0, data = 0, vsz = 0, cap = 0;
    uc_reg_read(uc, UC_ARM_REG_R0, &r0);
    uc_reg_read(uc, UC_ARM_REG_R1, &r1);
    uc_reg_read(uc, UC_ARM_REG_R5, &r5);
    uc_reg_read(uc, UC_ARM_REG_R6, &r6);
    trace_vec(c, r5, &data, &vsz, &cap);
    // The pushed value is a descriptor; its first word is the name pointer.
    uint32_t name = 0;
    if (r1 >= EMU_ARENA_BASE &&
        (uint64_t)r1 + 4 <= (uint64_t)EMU_ARENA_BASE + EMU_ARENA_SIZE)
        name = *(const uint32_t *)(uintptr_t)r1;
    pushtrace_hits_++;
    LOGE("pushtrace %d: index=%u value=%#x name=%#x data=%#x vector=%#x "
         "size=%u cap=%u", pushtrace_hits_, r6, r1, name, r0 ? r0 : data, r5,
         vsz, cap);
}

static void hook_growtrace(uc_engine *uc, uint64_t address, uint32_t size,
                           void *user) {
    emu_cpu *c = (emu_cpu *)user;
    (void)address;
    (void)size;
    if (growtrace_hits_ >= (int)growtrace_max_) return;
    uint32_t r0 = 0, data = 0, vsz = 0, cap = 0, first = 0;
    uc_reg_read(uc, UC_ARM_REG_R0, &r0);
    trace_vec(c, r0, &data, &vsz, &cap);
    if (data >= EMU_ARENA_BASE &&
        (uint64_t)data + 4 <= (uint64_t)EMU_ARENA_BASE + EMU_ARENA_SIZE)
        first = *(const uint32_t *)(uintptr_t)data;
    growtrace_hits_++;
    LOGE("growtrace %d: vector=%#x data=%#x size=%u cap=%u first=%#x",
         growtrace_hits_, r0, data, vsz, cap, first);
}
// --- round 104: codeprobe and temp-CPU coverage ---------------------------
// `armhost.codeprobe=<offset>,<len>` (hex): a UC_HOOK_CODE range inside libunity,
// installed on every CPU before its first guest instruction and logging every
// instruction in the range, but only from the moment the target block is
// allocated (the object's construction) until the initialiser returns. The hook
// is installed early on purpose: Unicorn checks code hooks at translation time,
// so a hook added after the function's translation blocks were built would
// never fire.
static uint32_t codeprobe_off_, codeprobe_len_;
static int codeprobe_done_, codeprobe_active_;
static int codeprobe_by_cpu_[64];
static int codeprobe_armed_logged_, codeprobe_hits_;
static uint32_t codeprobe_cpu_id_;
static uc_hook codeprobe_hook_;

// Round 104: every CPU that runs guest code must have the watch hook, including
// the temporary CPUs created for guest callbacks (bsearch comparators, signal
// handlers, pthread_once). These counters make the coverage auditable, and a
// store from a temp CPU is counted separately.
static uint64_t temp_cpus_created_, temp_cpus_watched_, temp_cpus_late_armed_;
static int temp_cpus_logged_;
static int watch_temp_hits_;
// Round 130: the temporary-CPU pool (see emu_call_on_temp_cpu). `created`
// counts engines actually built (pool entries plus fallbacks), `reused` counts
// leases served by an engine that already existed, `live` is how many temporary
// CPUs are executing a nested guest call right now, `fallback` counts leases the
// pool could not serve (nesting deeper than the pool, a failed context restore,
// or an allocation failure) and `maxdepth` is the deepest nesting seen.
static uint64_t temp_cpu_reused_, temp_cpu_fallbacks_;
// Round 135: leases the scan refused because the candidate engine was the one
// this host thread is executing on right now (an aliasing lease, pre-fix).
static uint64_t temp_cpu_skipped_running_;
static volatile int temp_cpu_live_, temp_cpu_maxdepth_;
static int temp_cpu_pool_logged_, temp_cpu_restore_failed_;

// ---------------------------------------------------------------------------
// guest heap
// ---------------------------------------------------------------------------

#define HEAP_ALIGN 16
#define HEAP_MAGIC 0x48454144u
// Round 162: 512 -> 16384. The census of round 161 caught the allocator
// *dropping frees*: "free 66017 KiB in 265154 (dropped 52692 KiB in 79744,
// slots 512/512)" - 51 MiB thrown away in 79,744 frees because this table was
// full, after which the heap can only ratchet upwards. Whether recovering that
// is enough to fit the 113 MiB burst is the question this round's run answers.
// Cost to watch: heap_alloc() scans this array linearly, so the peak slot count
// is now printed next to the drop count (a scan over 16k entries per allocation
// would be a real regression if the list ever fills); 16384 * 8 B = 128 KiB.
#define FREE_SLOTS 16384

static uint32_t heap_top_;
static struct { uint32_t ptr, size; } free_list_[FREE_SLOTS];
static int free_count_;

// Allocator accounting for the "heap:" dump line: what was actually handed out,
// how much of it came from the bump pointer rather than the free list, how much
// came back, and how much the fixed-address reservations (guest mmap with a
// hint, i.e. Boehm's heap) pushed heap_top_ forward. `used` alone cannot tell a
// leak from a reservation that skips address space.
static uint64_t alloc_bytes_, alloc_count_;
static uint64_t carve_bytes_, carve_count_, reuse_bytes_;
static uint64_t at_bytes_, at_count_;
static uint64_t free_bytes_, free_count_total_;
static uint64_t free_dropped_, free_drop_count_;
static int free_slots_peak_;
static uint32_t max_alloc_bytes_, max_alloc_pc_;
static uint64_t pool_bytes_, pool_count_;
static uint64_t big_bytes_; static int big_count_, big_log_;
// The allocator only sees malloc/free; the guest return address of each call
// names the engine function that asked. Top sites by bytes say which subsystem
// the footprint belongs to, and whether it is one loop or many assets.
#define HEAP_SITES 64
static struct { uint32_t site; uint64_t bytes, count; } sites_[HEAP_SITES];
static int sites_n_;
#define HEAP_UP_SITES 512
static struct { uint32_t site; uint64_t bytes, count; } sites2_[HEAP_UP_SITES];
static int sites2_n_, sites2_seen_, sites2_dropped_;

static uint32_t heap_limit(void) { return EMU_HEAP_BASE + EMU_HEAP_SIZE; }

// A full heap is not the same thing as a heap with no room for what is running.
// During warm-up Mono's metadata loader takes every last byte (63,577 mempool
// pages, 512 MiB, round 86), and the render loop starts before it is finished.
// The pump's failure is a 27-byte `memalign(16, ...)` - an 80-byte block - once
// per frame, and a NULL there costs the whole frame (measured: `memalign(16, 27)
// failed` in h_memalign, not the `malloc(8)` the fault history suggested).
// So the top 8 MiB of the arena, above the eight module slots (which end at
// EMU_MODULE_BASE + 8 * 0x02000000 = arena + 0x54000000 since round 152 moved the
// module area above a 96-thread stack region), is a pool that only
// serves blocks of at most 96 bytes and only after heap_carve() has failed.
// Nothing else can reach it: no region boundary moves, and the pool is outside
// the heap, so the metadata loader cannot consume it in advance. Blocks from
// the pool are tagged exactly like heap blocks, so free()/realloc() keep working.
// 32 MiB, not 8: the pump consumes the pool at ~128 B per frame (~500 KiB per
// 4 s at 1,000 frames/s), so 8 MiB only buys ~65 s of rendering after the heap
// fills. The region is 192 MiB of arena that no region can claim (module slots
// end at +0x54000000), so a 32 MiB pool costs nothing and buys ~4 minutes.
#define HEAP_POOL_SIZE (32u << 20)
#define HEAP_POOL_MAX  96u
static uint32_t pool_top_;
// Unity does not log every allocation it loses, so the allocator counts the ones
// it could not serve, by block size: "which size class runs out" is the question
// the frame count cannot answer.
#define HEAP_FAIL_SIZES 16
static struct { uint32_t need; uint64_t count; } fail_sizes_[HEAP_FAIL_SIZES];
static int fail_sizes_n_;
static uint64_t fail_total_;

static void emu_heap_report(const char *why) {
    uint32_t used = (heap_top_ > EMU_HEAP_BASE) ? (heap_top_ - EMU_HEAP_BASE) : 0;
    LOGE("heap at %s: %u MiB used of %u MiB | top=%#x limit=%#x | free %llu KiB in %llu "
         "(dropped %llu KiB in %llu, slots %d/%d) | >=1MiB %llu KiB in %llu | max alloc %u KiB at pc=%#x",
         why, used >> 20, EMU_HEAP_SIZE >> 20, heap_top_, heap_limit(),
         (unsigned long long)(free_bytes_ >> 10),
         (unsigned long long)free_count_total_,
         (unsigned long long)(free_dropped_ >> 10),
         (unsigned long long)free_drop_count_,
         free_slots_peak_, FREE_SLOTS,
         (unsigned long long)(big_bytes_ >> 10),
         (unsigned long long)big_count_,
         max_alloc_bytes_ >> 10, max_alloc_pc_);
}

// Defined with the other guest-address helpers further down; heap_count_fail()
// (round 164) needs it to name the frame above the allocating wrapper.
static uint32_t guest_caller2(void);
// Round 172: likewise for the mapped-read check used on the wrapper's frame.
static int guest_ok4(emu *e, uint32_t a);
// Round 165: the frame-pointer backtrace that has only ever been printed for
// allocations that succeed is printed for the ones that FAIL, for the >= 1 MiB
// requests only (they are the ones that cannot be satisfied).
static void heap_log_chain(uint32_t need);

static void heap_count_fail(uint32_t need) {
    fail_total_++;
    // Round 163: name the caller of an allocation that FAILS. `heap: big alloc`
    // is printed by heap_account(), i.e. only on success, so the 887,765 KiB
    // request found in round 162 had no site line and could not be attributed.
    // `armhost_cpu->lr` is the guest return address cached at thunk entry (the
    // same value heap_account uses), so this is the instruction after the call.
    // Round 164: one frame up from the wrapper. libunity+0x10653c only sums two
    // sizes (`add r0,r5,r4; add r1,r0,#3; mov r0,#16; bl <alloc>`), so the
    // 0x55555555 value is computed by its caller; guest_caller2() is what
    // heap_account() already uses to get that. Both raw addresses resolve
    // offline, because the module base is (any known libunity+offset) subtracted
    // from its absolute address - the thread-7 fault line always provides one.
    // Round 172: the caller of the *wrapper*, which no unwinder reached
    // (rounds 164/165). libunity+0x10652c's prologue is `push {r4-r8,lr}`
    // (e92d41f0, 24 bytes), so the return address that entered it is at sp+20 of
    // the wrapper's own frame; c->sp is the guest sp captured at thunk entry.
    // One mapped read, no hook and no frame chain to depend on.
    uint32_t wlr = 0;
    if (armhost_cpu && armhost_cpu->sp && guest_ok4(armhost_cpu->e, armhost_cpu->sp + 20))
        memcpy(&wlr, (const void *)(uintptr_t)(armhost_cpu->sp + 20), 4);
    LOGE("heap: alloc FAILED #%llu need %u KiB from lr=%#x up=%#x wlr=%#x sp=%#x",
         (unsigned long long)fail_total_, need >> 10,
         armhost_cpu ? armhost_cpu->lr : 0u, guest_caller2(), wlr,
         armhost_cpu ? armhost_cpu->sp : 0u);
    // Round 173: wlr is the return address *into operator new*, so the function
    // that decided the size is one frame higher, and unwinding cannot reach it
    // (rounds 164/165). The wrapper pushed 24 bytes, so operator-new's own frame
    // starts at sp+24; print those words raw and resolve them offline against
    // the module map. Cheap (8 mapped reads), no hook, no dependency on a frame
    // chain being well formed.
    {
        char stk[96];
        int so = 0;
        stk[0] = 0;
        if (armhost_cpu && armhost_cpu->sp) {
            for (int i = 0; i < 8; i++) {
                uint32_t a = armhost_cpu->sp + 24 + 4u * (uint32_t)i, w = 0;
                if (guest_ok4(armhost_cpu->e, a))
                    memcpy(&w, (const void *)(uintptr_t)a, 4);
                int r = snprintf(stk + so, sizeof stk - (size_t)so, " %08x", w);
                if (r <= 0 || so + r >= (int)sizeof stk) break;
                so += r;
            }
        }
        LOGE("heap: alloc FAILED #%llu frame@sp+24:%s",
             (unsigned long long)fail_total_, stk);
    }
    // Round 165: `up` came back 0 for every large failure (round 164), because a
    // failing allocation does not arrive through the thunk shape that fills the
    // cached return-address pair. Walk the frame pointer instead - the same
    // walker that has only ever run for successful allocations - so the 113 MiB
    // requests finally carry a caller chain. Only for >= 1 MiB: those are the
    // requests that cannot be satisfied, and the walk costs a few memcpys.
    if (need >= (1u << 20)) heap_log_chain(need);
    // Round 161: the OOM is the moment the question is asked, and until now the
    // used/peak census was only reachable from emu_dump_threads (a threaddump),
    // which no capture of this project has ever triggered at the right time - so
    // every statement about "how full was the heap" was an inference. Print the
    // same accounting here, on the first failure and then every 8th, so a run
    // that hits "System out of memory!" carries the number with it.
    if (fail_total_ == 1 || (fail_total_ & 7) == 0) {
        char why[64];
        snprintf(why, sizeof why, "failure #%llu (need %u KiB)",
                 (unsigned long long)fail_total_, need >> 10);
        emu_heap_report(why);
    }
    for (int i = 0; i < fail_sizes_n_; i++)
        if (fail_sizes_[i].need == need) { fail_sizes_[i].count++; return; }
    if (fail_sizes_n_ < HEAP_FAIL_SIZES) {
        fail_sizes_[fail_sizes_n_].need = need;
        fail_sizes_[fail_sizes_n_].count = 1;
        fail_sizes_n_++;
    }
}

static uint32_t heap_pool_base(void) {
    return EMU_ARENA_BASE + EMU_ARENA_SIZE - HEAP_POOL_SIZE;
}

static uint32_t heap_carve(uint32_t size) {
    uint32_t p = heap_top_;
    if (!p) p = EMU_HEAP_BASE + 32;
    uint64_t end = (uint64_t)p + size;
    if (end > (uint64_t)heap_limit()) return 0;
    heap_top_ = (uint32_t)((end + HEAP_ALIGN - 1) & ~(uint64_t)(HEAP_ALIGN - 1));
    return p;
}

static void heap_tag(uint32_t p, uint32_t need) {
    uint32_t *hdr = (uint32_t *)(uintptr_t)p;
    hdr[0] = need;
    hdr[1] = HEAP_MAGIC;
}

// Round 92: the compile recursion, captured with a *stack scan* instead of the
// frame pointer (libmono's frames do not use the dump's layout: the fp walk
// returned the instruction word 0xe51b3060). Armed only by
// `armhost.cfgprobe <offset>` (offset of the `bl mono_mempool_new` that creates
// one compile context, 0x1db6c in this libmono). At calls 5 and 200 the stack is
// scanned for every word that lands in a loaded module and printed in full,
// innermost (nearest sp) first. Round 91 printed a 24-word ring of the *last*
// hits, i.e. the outermost frames (the ones near the fixed stack top), which is
// why calls 5 and 200 looked identical. Each word also gets a call marker from
// the instruction before it: B = the word follows a `bl`, X = follows `blx`,
// ? = not a call, i.e. a stale word or a data pointer. That is the check review
// 091 asked for, done at capture time.
static int in_any_module(emu *e, uint32_t a);
static uint32_t probe_cfg_off_, probe_cfg_addr_;
static uint64_t cfg_calls_;

// Round 100: the frame at libunity+0x121a74 dies reading address 0, but the
// fault dump's pc is a translated-block start whose first words are arithmetic
// (`add r4,sp,#0x4c; add r6,sp,#0xa4; add r0,r4,#4; str r0,[sp,#0x38]`), so
// either the load is later in the block or the pc is not the faulting
// instruction. `armhost.blockprobe <hex>` installs a one-shot instruction hook
// over that block on the failing thread only (thread 2). Every instruction
// executed there is printed, before it runs, with its raw word and its
// registers; the last line before the unmapped-0 report names the load and the
// base register it read through. The hook is removed at that report (it must not
// fire again) and a hard cap stops it flooding a run that never faults there.
// The span ends at the block's first branch (0x121a74..0x121b08 in this libunity).
static uint32_t probe_block_off_;
static int probe_block_armed_;
static int probe_block_done_;     // one shot: never arm again after the fault/cap
static int probe_block_hits_;
static int probe_block_missing_logged_;
static uint32_t probe_block_last_pc_, probe_block_last_word_;
static uc_hook probe_block_hook_;
static uc_engine *probe_block_uc_;
#define PROBE_BLOCK_SPAN 0x98u
#define PROBE_BLOCK_MAX  2048

static void stack_scan_report(emu *e, emu_cpu *c, uint64_t call) {
    uint32_t lo = 0, hi = 0;
    if (!e || !c || !emu_stack_bounds(c, &lo, &hi)) return;
    uint32_t sp = c->sp;
    if (sp < lo || sp >= hi) {
        LOGE("cfg scan #%llu: sp=%#x outside its stack [%#x,%#x)",
             (unsigned long long)call, sp, lo, hi);
        return;
    }
    int n = 0;
    for (uint32_t a = sp; a + 4 <= hi; a += 4) {
        uint32_t v = 0;
        memcpy(&v, (const void *)(uintptr_t)a, 4);
        if (v < EMU_MODULE_BASE || !in_any_module(e, v)) continue;
        n++;
    }
    LOGE("cfg scan #%llu: sp=%#x n=%d module words, innermost (nearest sp) first; "
         "B=word follows bl, X=follows blx, ?=not a call",
         (unsigned long long)call, sp, n);
    // logcat truncates a single message at about 1 KiB on this device (round 92
    // measured it: every longer scan line ended mid-token at 1,061 bytes), so a
    // chunk is 8 entries of at most 106 bytes - under the limit instead of
    // silently losing the tail of the scan.
    char line[1024];
    int off = 0, idx = 0;
    for (uint32_t a = sp; a + 4 <= hi; a += 4) {
        uint32_t v = 0;
        memcpy(&v, (const void *)(uintptr_t)a, 4);
        if (v < EMU_MODULE_BASE || !in_any_module(e, v)) continue;
        char mark = '?';
        if (v >= EMU_MODULE_BASE + 4 && in_any_module(e, v - 4)) {
            uint32_t insn = 0;
            memcpy(&insn, (const void *)(uintptr_t)(v - 4), 4);
            if ((insn & 0x0F000000u) == 0x0B000000u) mark = 'B';        // bl
            else if ((insn & 0x0FFFFFF0u) == 0x012FFF30u) mark = 'X';   // blx r
            else if ((insn & 0xFE000000u) == 0xFA000000u) mark = 'X';   // blx imm
        }
        char sb[96];
        describe_addr(e, v, sb, sizeof sb);
        if (off < (int)sizeof line - 120) {
            int w = snprintf(line + off, sizeof line - off, "%#x=%s%c ",
                             a - sp, sb, mark);
            if (w > 0) off += w;
        }
        idx++;
        if (idx % 8 == 0 || idx == n) {
            line[off < (int)sizeof line ? off : (int)sizeof line - 1] = 0;
            LOGE("cfg scan #%llu [%d/%d]: %s", (unsigned long long)call, idx, n,
                 line);
            off = 0;
        }
    }
}

static void hook_cfg_probe(uc_engine *uc, uint64_t address, uint32_t size,
                           void *user) {
    emu_cpu *c = (emu_cpu *)user;
    (void)uc; (void)address; (void)size;
    cfg_calls_++;
    if (cfg_calls_ == 5 || cfg_calls_ == 200)
        stack_scan_report(c ? c->e : 0, c, cfg_calls_);
}

static void arm_cfgprobe(emu_cpu *c) {
    if (!c || !c->uc || !probe_cfg_addr_) return;
    uc_hook h;
    uc_hook_add(c->uc, &h, UC_HOOK_CODE, (void *)hook_cfg_probe, c,
                probe_cfg_addr_, probe_cfg_addr_);
}

// Round 93: name the type inside the TypeLoadException. The builder at
// libmono+0x205a0 calls mono_exception_from_name_msg at +0x205cc with
// r0=image, r1="System", r2="TypeLoadException", r3=message, where r3 was
// loaded at 0x205b0 from [r11-0x38]+0x1b0. Armed by `armhost.strprobe <offset>`
// (0x205cc in this libmono) and logged for the first 3 hits.
//
// Round 94, after the 092-r2 addendum: r3 is NULL, so the same 3 hits now also
// report the compile context `[r11-0x38]`, the method at `[context+0]` through
// mono_method_full_name, and the raw words at context+0x1a0..context+0x1c0
// (the error code at +0x1a8 and the message pointer at +0x1b0 live there).
// `armhost.lookprobe <offset>` adds the other half: a `bl mono_class_from_name`
// call site is logged with its arguments at <offset> and its return value at
// <offset+4>, so the failing lookup can be seen directly.
static uint32_t probe_str_off_, probe_str_addr_;
static uint64_t str_calls_;
static uint32_t probe_name_addr_;
static uint32_t probe_look_off_, probe_look_addr_;
static uint64_t look_calls_;
static int look_pending_;

static int guest_cstr(emu *e, uint32_t p, char *out, int n) {
    if (n < 1) return 0;
    out[0] = 0;
    if (!e || !p || p < EMU_ARENA_BASE || p >= EMU_ARENA_BASE + e->arena_size)
        return 0;
    int i = 0;
    for (; i < n - 1; i++) {
        char ch = *(const char *)(uintptr_t)(p + (uint32_t)i);
        if (!ch) break;
        out[i] = (ch >= 32 && ch <= 126) ? ch : '?';
    }
    out[i] = 0;
    return i > 0;
}

static void hook_str_probe(uc_engine *uc, uint64_t address, uint32_t size,
                           void *user) {
    emu_cpu *c = (emu_cpu *)user;
    (void)address; (void)size;
    if (!c || !c->e || str_calls_ >= 3) return;
    str_calls_++;
    uint32_t r[4] = {0, 0, 0, 0};
    uc_reg_read(uc, UC_ARM_REG_R0, &r[0]);
    uc_reg_read(uc, UC_ARM_REG_R1, &r[1]);
    uc_reg_read(uc, UC_ARM_REG_R2, &r[2]);
    uc_reg_read(uc, UC_ARM_REG_R3, &r[3]);
    char ns[48], nm[48], msg[200];
    guest_cstr(c->e, r[1], ns, sizeof ns);
    guest_cstr(c->e, r[2], nm, sizeof nm);
    guest_cstr(c->e, r[3], msg, sizeof msg);
    LOGE("strprobe #%llu r0=%#x r1=%#x \"%s\" r2=%#x \"%s\" r3=%#x msg=\"%s\"",
         (unsigned long long)str_calls_, r[0], r[1], ns, r[2], nm, r[3],
         r[3] ? msg : "(null)");

    uint32_t lo = EMU_ARENA_BASE, hi = EMU_ARENA_BASE + c->e->arena_size;
    uint32_t fp = 0, ctx = 0;
    uc_reg_read(uc, UC_ARM_REG_R11, &fp);
    if (fp >= lo + 0x40 && fp < hi)
        memcpy(&ctx, (const void *)(uintptr_t)(fp - 0x38), 4);
    if (ctx < lo || ctx + 0x1c4 > hi) {
        LOGE("strprobe #%llu: ctx=%#x not in the arena (fp=%#x)",
             (unsigned long long)str_calls_, ctx, fp);
        return;
    }
    uint32_t w[9];
    for (int i = 0; i < 9; i++)
        memcpy(&w[i], (const void *)(uintptr_t)(ctx + 0x1a0 + 4 * i), 4);
    uint32_t method = 0;
    memcpy(&method, (const void *)(uintptr_t)ctx, 4);
    LOGE("strprobe #%llu ctx=%#x method=%#x ctx[0x1a0..0x1c0]="
         "%#x,%#x,%#x,%#x,%#x,%#x,%#x,%#x,%#x",
         (unsigned long long)str_calls_, ctx, method, w[0], w[1], w[2], w[3],
         w[4], w[5], w[6], w[7], w[8]);
    if (probe_name_addr_ && method >= lo && method < hi && armhost_cpu == c) {
        uint32_t a[2] = { method, 1 };   // mono_method_full_name(method, signature)
        uint32_t sp = emu_call_on_temp_cpu(c->e, probe_name_addr_, a, 2);
        char mn[160];
        guest_cstr(c->e, sp, mn, sizeof mn);
        LOGE("strprobe #%llu method=%#x full_name=\"%s\"",
             (unsigned long long)str_calls_, method, sp ? mn : "(null)");
    }
}

static void arm_strprobe(emu_cpu *c) {
    if (!c || !c->uc || !probe_str_addr_) return;
    uc_hook h;
    uc_hook_add(c->uc, &h, UC_HOOK_CODE, (void *)hook_str_probe, c,
                probe_str_addr_, probe_str_addr_);
}

static void hook_look_enter(uc_engine *uc, uint64_t address, uint32_t size,
                            void *user) {
    emu_cpu *c = (emu_cpu *)user;
    (void)address; (void)size;
    if (!c || !c->e || look_calls_ >= 3) return;
    look_calls_++;
    look_pending_ = 1;
    uint32_t r[4] = {0, 0, 0, 0};
    uc_reg_read(uc, UC_ARM_REG_R0, &r[0]);
    uc_reg_read(uc, UC_ARM_REG_R1, &r[1]);
    uc_reg_read(uc, UC_ARM_REG_R2, &r[2]);
    uc_reg_read(uc, UC_ARM_REG_R3, &r[3]);
    char a1[48], a2[48];
    guest_cstr(c->e, r[1], a1, sizeof a1);
    guest_cstr(c->e, r[2], a2, sizeof a2);
    LOGE("lookprobe #%llu enter r0=%#x r1=%#x \"%s\" r2=%#x \"%s\" r3=%#x",
         (unsigned long long)look_calls_, r[0], r[1], a1, r[2], a2, r[3]);
}

static void hook_look_ret(uc_engine *uc, uint64_t address, uint32_t size,
                          void *user) {
    emu_cpu *c = (emu_cpu *)user;
    (void)address; (void)size;
    if (!c || !look_pending_) return;
    look_pending_ = 0;
    uint32_t r0 = 0;
    uc_reg_read(uc, UC_ARM_REG_R0, &r0);
    char b[96];
    LOGE("lookprobe #%llu return r0=%#x [%s]",
         (unsigned long long)look_calls_, r0, describe_addr(c->e, r0, b, sizeof b));
}

static void arm_lookprobe(emu_cpu *c) {
    if (!c || !c->uc || !probe_look_addr_) return;
    uc_hook h;
    uc_hook_add(c->uc, &h, UC_HOOK_CODE, (void *)hook_look_enter, c,
                probe_look_addr_, probe_look_addr_);
    uc_hook_add(c->uc, &h, UC_HOOK_CODE, (void *)hook_look_ret, c,
                probe_look_addr_ + 4, probe_look_addr_ + 4);
}

static void probe_module_loaded(emu *e, const char *path, uint32_t base) {
    if (!path || !strstr(path, "libmono")) return;
    if (probe_cfg_off_) {
        probe_cfg_addr_ = base + probe_cfg_off_;
        arm_cfgprobe(&e->main_cpu);
        for (int i = 0; i < EMU_MAX_THREADS; i++)
            if (e->cpus[i]) arm_cfgprobe(e->cpus[i]);
        LOGE("cfg probe armed at %#x", probe_cfg_addr_);
    }
    if (probe_str_off_) {
        probe_str_addr_ = base + probe_str_off_;
        probe_name_addr_ = emu_sym(e, "mono_method_full_name");
        arm_strprobe(&e->main_cpu);
        for (int i = 0; i < EMU_MAX_THREADS; i++)
            if (e->cpus[i]) arm_strprobe(e->cpus[i]);
        LOGE("str probe armed at %#x (full_name at %#x)", probe_str_addr_,
             probe_name_addr_);
    }
    if (probe_look_off_) {
        probe_look_addr_ = base + probe_look_off_;
        arm_lookprobe(&e->main_cpu);
        for (int i = 0; i < EMU_MAX_THREADS; i++)
            if (e->cpus[i]) arm_lookprobe(e->cpus[i]);
        LOGE("look probe armed at %#x (return at %#x)", probe_look_addr_,
             probe_look_addr_ + 4);
    }
}

static int in_any_module(emu *e, uint32_t a) {
    if (!e || a < EMU_MODULE_BASE) return 0;
    for (int m = 0; m < e->nmods; m++)
        if (e->mods[m].used && a >= e->mods[m].base &&
            a < e->mods[m].base + e->mods[m].span) return 1;
    return 0;
}

// The direct caller of malloc in libmono is mono's own allocator wrapper, so
// the interesting address is one frame up: the wrapper is built with a frame
// pointer, and its {saved fp, return address} record sits at r11. The dump
// already walks this chain, so the layout is known good. Only accepted when the
// candidate lands inside a module.
static uint32_t guest_caller2(void) {
    emu_cpu *c = armhost_cpu;
    if (!c || !c->e || !c->fp) return 0;
    uint32_t lo = EMU_ARENA_BASE, hi = EMU_ARENA_BASE + c->e->arena_size;
    uint32_t fp = c->fp;
    // Round 144: 64-bit bounds. `fp + 8 > hi` wraps for fp = 0xffffffff, so a
    // garbage frame pointer (-1) passed the check and the memcpy below faulted at
    // 0xffffffff inside heap_account - the host crash two of the round-144 runs
    // died of (`host crash: signal 11 at 0xffffffff`, `heap_account+366`).
    if ((uint64_t)fp < (uint64_t)lo + 8 || (uint64_t)fp + 8 > (uint64_t)hi) return 0;
    // mono's wrappers are `push {r11, lr}; add r11, sp, #4`, so r11 points at
    // the saved lr and the saved r11 is at [r11 - 4]. Try that layout first,
    // then the dump's [fp]=fp / [fp+4]=lr one.
    uint32_t a = 0, b = 0;
    memcpy(&a, (const void *)(uintptr_t)fp, 4);
    memcpy(&b, (const void *)(uintptr_t)(fp + 4), 4);
    if (in_any_module(c->e, a)) return a;
    if (in_any_module(c->e, b)) return b;
    return 0;
}

// Frame-pointer backtrace of the allocating call, for the first few large
// blocks: names the mono subsystem that keeps creating mempools.
static void heap_log_chain(uint32_t need) {
    emu_cpu *c = armhost_cpu;
    if (!c || !c->e) return;
    uint32_t lo = EMU_ARENA_BASE, hi = EMU_ARENA_BASE + c->e->arena_size;
    uint32_t fp = c->fp;
    char line[420];
    int off = 0;
    // Round 144: 64-bit bounds, same overflow as guest_caller2 above.
    for (int depth = 0; depth < 6 && (uint64_t)fp >= (uint64_t)lo + 8 &&
                            (uint64_t)fp + 8 <= (uint64_t)hi;
         depth++) {
        uint32_t ret = 0, next = 0;
        memcpy(&ret, (const void *)(uintptr_t)fp, 4);
        memcpy(&next, (const void *)(uintptr_t)(fp - 4), 4);
        if (in_any_module(c->e, ret)) {
            char sb[96];
            describe_addr(c->e, ret, sb, sizeof sb);
            if (off < (int)sizeof line - 110) {
                int w = snprintf(line + off, sizeof line - off, "%s <- ", sb);
                if (w > 0) off += w;
            }
        }
        if (next <= fp) break;
        fp = next;
    }
    line[off < (int)sizeof line ? off : (int)sizeof line - 1] = 0;
    LOGE("heap: %u KiB chain: %s", need >> 10, line);
}

// Called with the heap lock held (emu_heap_lock), from heap_alloc only.
// `armhost_cpu->lr` is the guest return address cached by hook_code at thunk
// entry, i.e. the instruction right after the call to malloc/mmap/memalign.
static void heap_account(uint32_t need, int carved) {
    alloc_bytes_ += need;
    alloc_count_++;
    if (carved == 1) { carve_bytes_ += need; carve_count_++; }
    else if (carved == 2) { pool_bytes_ += need; pool_count_++; }
    else reuse_bytes_ += need;
    uint32_t site = armhost_cpu ? armhost_cpu->lr : 0;
    if (need > max_alloc_bytes_) {
        max_alloc_bytes_ = need;
        max_alloc_pc_ = site;
    }
    int i;
    for (i = 0; i < sites_n_; i++) if (sites_[i].site == site) break;
    if (i == sites_n_ && sites_n_ < HEAP_SITES) {
        sites_[sites_n_].site = site;
        sites_[sites_n_].bytes = 0;
        sites_[sites_n_].count = 0;
        sites_n_++;
    }
    if (i < sites_n_) { sites_[i].bytes += need; sites_[i].count++; }
    if (need >= 1024) {                  // only the blocks that move the needle
        uint32_t up = guest_caller2();
        if (up) {
            int k;
            for (k = 0; k < sites2_n_; k++) if (sites2_[k].site == up) break;
            if (k == sites2_n_) {
                sites2_seen_++;
                if (sites2_n_ < HEAP_UP_SITES) {
                    sites2_[sites2_n_].site = up;
                    sites2_[sites2_n_].bytes = 0;
                    sites2_[sites2_n_].count = 0;
                    sites2_n_++;
                } else {
                    sites2_dropped_++;
                }
            }
            if (k < sites2_n_) { sites2_[k].bytes += need; sites2_[k].count++; }
        }
    }
    if (need >= 0x00002000u && big_log_ < 30) {   // first 8 KiB+ blocks: show who asks
        big_log_++;
        heap_log_chain(need);
    }
    if (need >= 0x00400000u) {          // >= 4 MiB: name it while it happens
        big_bytes_ += need;
        big_count_++;
        if (big_log_ < 40) {
            char bb[112];
            emu *ee = armhost_cpu ? armhost_cpu->e : 0;
            big_log_++;
            LOGE("heap: big alloc %u KiB from %s", need >> 10,
                 ee ? describe_addr(ee, site, bb, sizeof bb) : "?");
        }
    }
}

// Round 101/103: the allocator answers "which block contains this address" at
// the moment the block is handed out. It keeps no by-block map, so the match is
// recorded here with the guest allocation site and the path that produced the
// block (fresh bump, free-list reuse, pool), together with the block's first
// four user words read immediately, before any guest code can touch them.
static void heapwhere_note(uint32_t base, uint32_t need, int from_at, int path) {
    if (!heapwhere_target_ || heapwhere_target_ < base ||
        heapwhere_target_ - base >= need)
        return;
    heapwhere_hits_++;
    heapwhere_base_ = base;
    heapwhere_need_ = need;
    heapwhere_from_at_ = from_at;
    heapwhere_path_ = path;
    heapwhere_site_ = from_at ? 0 : (armhost_cpu ? armhost_cpu->lr : 0);
    heapwhere_alloc_ = alloc_count_ + 1;
    char b[112];
    emu *e = armhost_cpu ? armhost_cpu->e : 0;
    const uint32_t *u = (const uint32_t *)(uintptr_t)(base + 8);
    LOGE("heapwhere: block %#x need %u contains %#x at +%#x | site=%#x [%s] "
         "alloc #%llu path=%s | user at return: %08x %08x %08x %08x",
         base, need, heapwhere_target_, heapwhere_target_ - base, heapwhere_site_,
         (e && !from_at) ? describe_addr(e, heapwhere_site_, b, sizeof b) : "-",
         (unsigned long long)heapwhere_alloc_, heap_path_name(path), u[0], u[1],
         u[2], u[3]);
    // Round 104: start the instruction trace at the object's construction. The
    // code hook is already installed (it must be, for Unicorn to instrument the
    // blocks); this flag only decides when it starts logging.
    if (codeprobe_off_ && !codeprobe_done_) {
        codeprobe_active_ = 1;
        codeprobe_cpu_id_ = armhost_cpu ? armhost_cpu->id : 0;
        LOGE("codeprobe: active on thread %u from the target allocation",
             codeprobe_cpu_id_);
    }
    // Round 105: arm the whole-arena store watch now, on the allocating CPU,
    // so the load before this point is not instrumented.
    if (arenawatch_hi_ && !arena_window_)
        arm_arenawatch_window(armhost_cpu ? armhost_cpu->e : 0, armhost_cpu);
}

static uint32_t libunity_base(emu *e) {
    if (!e) return 0;
    for (int m = 0; m < e->nmods; m++)
        if (e->mods[m].used && strstr(e->mods[m].path, "libunity"))
            return e->mods[m].base;
    return 0;
}

// A return from the probed function: `bx rN` or `pop {..., pc}`.
static int is_return_insn(uint32_t w) {
    if ((w & 0x0ffffff0u) == 0x012fff10u) return 1;
    if ((w & 0x0fff0000u) == 0x08bd0000u && (w & 0x8000u)) return 1;
    return 0;
}

// Round 108: dump the singleton table manager and the table it points at. The
// reader loads the manager from the .bss slot, takes the table pointer from
// [manager], indexes the table and dereferences an entry. The question the
// dump answers is whether the *other* entries' first word is non-null: if only
// the entry the reader took is null, the object is an outlier; if none of the
// entries' fields are set, the table was never populated.
static int safe_guest_word(emu *e, uint32_t a, uint32_t *out) {
    if (!e || !a) return 0;
    if (a >= EMU_ARENA_BASE &&
        (uint64_t)a + 4 <= (uint64_t)EMU_ARENA_BASE + e->arena_size) {
        memcpy(out, (const void *)(uintptr_t)a, 4);
        return 1;
    }
    for (int m = 0; m < e->nmods; m++) {
        emu_module *mo = &e->mods[m];
        if (mo->used && a >= mo->base && (uint64_t)a + 4 <= (uint64_t)mo->base + mo->span) {
            memcpy(out, (const void *)(uintptr_t)a, 4);
            return 1;
        }
    }
    return 0;
}

static void manager_report(emu *e) {
    if (!manager_slot_off_) return;
    uint32_t ub = libunity_base(e);
    uint32_t slot = ub + manager_slot_off_, mgr = 0;
    if (!safe_guest_word(e, slot, &mgr)) {
        LOGE("manager: slot libunity+%#x unreadable", manager_slot_off_);
        return;
    }
    LOGE("manager: slot libunity+%#x = %#x", manager_slot_off_, mgr);
    if (!mgr) return;
    uint32_t w[4] = {0, 0, 0, 0};
    for (int i = 0; i < 4; i++)
        if (!safe_guest_word(e, mgr + (uint32_t)i * 4, &w[i])) w[i] = 0;
    LOGE("manager: %#x = [%08x %08x %08x %08x]", mgr, w[0], w[1], w[2], w[3]);
    uint32_t arr = w[0];
    if (!arr) {
        LOGE("manager: no table pointer in [manager]");
        return;
    }
    // The vector-style layout (from the growth routine at libunity+0x125728):
    // [0] = data, [8] = size, [0xc] = capacity (bit 31 is a flag).
    uint32_t size = w[2], cap = w[3] & 0x7fffffffu;
    int scan = (size > 0 && size <= 134) ? (int)size : 16;
    LOGE("manager: table %#x size=%u capacity=%u -> scanning %d entries",
         arr, w[2], w[3] & 0x7fffffffu, scan);
    int n = 0, m = 0, nulls = 0, shown = 0;
    for (int i = 0; i < scan; i++) {
        uint32_t p = 0;
        if (!safe_guest_word(e, arr + (uint32_t)i * 4, &p)) break;
        if (!p) {
            nulls++;
            if (shown < 6) { shown++; LOGE("manager: entry[%d] = null", i); }
            continue;
        }
        n++;
        uint32_t f0 = 0;
        int ok = safe_guest_word(e, p, &f0);
        if (ok && f0) m++;
        if (shown < 6 || i >= scan - 2) {
            shown++;
            LOGE("manager: entry[%d] = %#x -> field0 = %08x%s", i, p, f0,
                 ok ? "" : " (unreadable)");
        }
    }
    LOGE("manager: table %#x first %d entries: non-null=%d, null=%d, "
         "with-non-null-field0=%d", arr, scan, n, nulls, m);
}

static void hook_codeprobe(uc_engine *uc, uint64_t address, uint32_t size,
                           void *user) {
    emu_cpu *c = (emu_cpu *)user;
    (void)size;
    if (!codeprobe_active_ || codeprobe_done_ || !c || c->id != codeprobe_cpu_id_)
        return;
    if (codeprobe_hits_ >= 4096) {
        codeprobe_done_ = 1;
        LOGE("codeprobe: cap reached at pc=%#x; disarmed", (uint32_t)address);
        return;
    }
    uint32_t pc = (uint32_t)address, word = 0;
    memcpy(&word, (const void *)(uintptr_t)(pc & ~3u), 4);
    uint32_t r[13], sp = 0, lr = 0;
    for (int i = 0; i < 13; i++) uc_reg_read(uc, UC_ARM_REG_R0 + i, &r[i]);
    uc_reg_read(uc, UC_ARM_REG_SP, &sp);
    uc_reg_read(uc, UC_ARM_REG_LR, &lr);
    codeprobe_hits_++;
    char b[112];
    LOGE("codeprobe %d: pc=%#x [%s] word=%08x r0=%#x r1=%#x r2=%#x r3=%#x "
         "r4=%#x r5=%#x r6=%#x r7=%#x r8=%#x r9=%#x r10=%#x r11=%#x r12=%#x "
         "sp=%#x lr=%#x",
         codeprobe_hits_, pc, describe_addr(c->e, pc, b, sizeof b), word, r[0],
         r[1], r[2], r[3], r[4], r[5], r[6], r[7], r[8], r[9], r[10], r[11],
         r[12], sp, lr);
    if (is_return_insn(word)) {
        codeprobe_done_ = 1;
        LOGE("codeprobe: disarmed at return pc=%#x after %d instructions", pc,
             codeprobe_hits_);
    }
}

// Install the code hook before the CPU's first guest instruction - Unicorn
// decides at translation time whether to call a code hook, so a hook added
// later never fires for already-translated blocks.
static void maybe_arm_codeprobe(emu_cpu *c) {
    if (!codeprobe_off_ || !codeprobe_len_ || codeprobe_done_ || !c || !c->uc)
        return;
    if (codeprobe_by_cpu_[c->id & 63]) return;
    uint32_t base = libunity_base(c->e);
    if (!base) return;
    uint64_t begin = (uint64_t)base + codeprobe_off_;
    uint64_t end = begin + codeprobe_len_ - 1;
    if (uc_hook_add(c->uc, &codeprobe_hook_, UC_HOOK_CODE,
                    (void *)hook_codeprobe, c, begin, end) == UC_ERR_OK) {
        codeprobe_by_cpu_[c->id & 63] = 1;
        if (codeprobe_armed_logged_ < 3) {
            codeprobe_armed_logged_++;
            LOGE("codeprobe: armed on thread %u over [%#x, %#x)", c->id,
                 (uint32_t)begin, (uint32_t)end);
        }
    }
}

// --- round 154: exact-address uprobes ---------------------------------------
// `armhost.uprobe=<off>[,<off>...]` (up to 4 hex libunity offsets): a single
// address code hook on every CPU, installed before that CPU's first guest
// instruction (Unicorn decides at translation time whether a block calls a code
// hook, so a hook added after the block was translated never fires). Each hit
// logs the registers, the instruction's own address and the words r0 points at.
// The question it answers is "did this store into the object run, with what
// value, and where did that value come from" - a null field cannot be explained
// from the field alone. Hits are capped so a hot address cannot flood the log.
#define UPROBE_MAX 6
#define UPROBE_HITS 24
static uint32_t uprobe_off_[UPROBE_MAX];
static int uprobe_n_;
static int uprobe_hits_[UPROBE_MAX];
static int uprobe_armed_logged_;
static uc_hook uprobe_hook_[UPROBE_MAX];

static int guest_ok4(emu *e, uint32_t a) {
    return e && a >= EMU_ARENA_BASE &&
           (uint64_t)a + 4 <= (uint64_t)EMU_ARENA_BASE + e->arena_size;
}

static void guest_words(char *out, size_t cap, emu *e, uint32_t a, int n) {
    size_t off = 0;
    out[0] = 0;
    if (!guest_ok4(e, a)) {
        snprintf(out, cap, "-");
        return;
    }
    for (int i = 0; i < n; i++) {
        if ((size_t)((uint64_t)a + i * 4 + 4) > (uint64_t)EMU_ARENA_BASE + e->arena_size)
            break;
        uint32_t w = *(const uint32_t *)(uintptr_t)(a + i * 4);
        if (off < cap - 12)
            off += snprintf(out + off, cap - off, "%08x ", w);
    }
}

static void hook_uprobe(uc_engine *uc, uint64_t address, uint32_t size,
                        void *user) {
    emu_cpu *c = (emu_cpu *)user;
    (void)size;
    if (!c || !c->e) return;
    uint32_t base = libunity_base(c->e);
    if (!base) return;
    uint32_t off = (uint32_t)address - base;
    int k = -1;
    for (int i = 0; i < uprobe_n_; i++)
        if (uprobe_off_[i] == off) { k = i; break; }
    if (k < 0 || uprobe_hits_[k] >= UPROBE_HITS) return;
    int n = ++uprobe_hits_[k];
    uint32_t r[5] = {0, 0, 0, 0, 0}, lr = 0, sp = 0;
    for (int i = 0; i < 5; i++) uc_reg_read(uc, UC_ARM_REG_R0 + i, &r[i]);
    uc_reg_read(uc, UC_ARM_REG_LR, &lr);
    uc_reg_read(uc, UC_ARM_REG_SP, &sp);
    char w0[64], w1[64];
    guest_words(w0, sizeof w0, c->e, r[0], 6);
    guest_words(w1, sizeof w1, c->e, r[1], 3);
    LOGE("uprobe %d: libunity+%#x hit=%d cpu=%u r0=%#x r1=%#x r2=%#x r3=%#x "
         "r4=%#x lr=%#x sp=%#x | [r0]: %s| [r1]: %s",
         k + 1, off, n, c->id, r[0], r[1], r[2], r[3], r[4], lr, sp, w0, w1);
}

// --- round 155: the deserializer's record source ----------------------------
//
// `armhost.recprobe=1` arms one code hook at libunity+0x49f014, the `blx r7`
// that hands a 12-word record to the vtable slot at 0x420 of the object in
// [A+0x184] (round 154: libunity+0x4b2c0c stores `[this+0x38e8] = [record+4]`
// iff `[[record+4]+4] == 6`, and otherwise takes the clearing path). The code
// just before the call is, verbatim from the image:
//
//     ldr  r4, [sp, #0x5c]      ; r4 = A, the owning object
//     add  r2, r10, #24
//     add  r3, sp, #96
//     ldr  r0, [r4, #0x184]     ; r0 = S, the stream object
//     ldr  r1, [r0]             ; S's vtable
//     ldr  r7, [r1, #0x420]     ; the method
//     mov  r1, r10              ; r10 = the record
//     blx  r7
//
// and the record itself is *copied verbatim out of the stream's byte buffer*
// (`ldm r12!, {r1,r3,r4,r5,r6,r7}` from `base + offset`, twice) while the
// stream's own bounds live at [S+0xc0] (buffer base), [S+0xc4] (cursor) and
// [S+0xc8] (limit). So the probe prints the record, the stream object, and the
// bytes at its cursor: an all-zero record whose underlying bytes are also zero
// is stream data, while zeros over non-zero bytes (or a cursor at/past the
// limit, or a null base) would be a read that returned nothing.
#define RECPROBE_HITS 10
static uint32_t recprobe_off_ = 0x49f014;
static int recprobe_on_;
static int recprobe_hits_;
static int recprobe_logged_;
static uc_hook recprobe_hook_;
static uc_hook reccopy_hook_;
static unsigned char recprobe_cpu_[128];

static void hook_recprobe(uc_engine *uc, uint64_t address, uint32_t size,
                          void *user) {
    emu_cpu *c = (emu_cpu *)user;
    (void)size;
    if (!c || !c->e || !recprobe_on_) return;
    if (recprobe_hits_ >= RECPROBE_HITS) return;
    uint32_t base = libunity_base(c->e);
    if (!base || (uint32_t)address - base != recprobe_off_) return;
    recprobe_hits_++;
    emu *e = c->e;
    uint32_t r[13] = {0}, sp = 0, lr = 0;
    for (int i = 0; i <= 12; i++) uc_reg_read(uc, UC_ARM_REG_R0 + i, &r[i]);
    uc_reg_read(uc, UC_ARM_REG_SP, &sp);
    uc_reg_read(uc, UC_ARM_REG_LR, &lr);
    uint32_t A = r[4];
    uint32_t S = 0;
    if (guest_ok4(e, A + 0x180)) memcpy(&S, (const void *)(uintptr_t)(A + 0x184), 4);
    uint32_t vt = 0;
    if (guest_ok4(e, S)) memcpy(&vt, (const void *)(uintptr_t)S, 4);
    char rec[160], sw[96], bw[160];
    guest_words(rec, sizeof rec, e, r[10], 12);
    guest_words(sw, sizeof sw, e, S, 8);
    // The stream's bounds: base / cursor / limit, exactly the words the
    // deserializer compares against while it copies the record out.
    uint32_t sbase = 0, scur = 0, slim = 0;
    if (guest_ok4(e, S + 0xc0)) {
        memcpy(&sbase, (const void *)(uintptr_t)(S + 0xc0), 4);
        memcpy(&scur, (const void *)(uintptr_t)(S + 0xc4), 4);
        memcpy(&slim, (const void *)(uintptr_t)(S + 0xc8), 4);
    }
    uint32_t rbase = 0, rcur = 0, rlim = 0;
    if (lr && guest_ok4(e, lr + 0xc0)) {
        memcpy(&rbase, (const void *)(uintptr_t)(lr + 0xc0), 4);
        memcpy(&rcur, (const void *)(uintptr_t)(lr + 0xc4), 4);
        memcpy(&rlim, (const void *)(uintptr_t)(lr + 0xc8), 4);
    }
    guest_words(bw, sizeof bw, e, rbase + rcur, 12);
    // `[sp+0x60]` is the saved record offset r2: the 12 words at `base + r2` are
    // what the two `ldm` instructions copy into the record, so a record that is
    // all zero with non-zero bytes at base+r2 would prove the copy went wrong,
    // and zeros in both places prove the stream really contains zeros there.
    uint32_t roff = 0;
    if (guest_ok4(e, sp + 0x60)) memcpy(&roff, (const void *)(uintptr_t)(sp + 0x60), 4);
    char cw[160];
    guest_words(cw, sizeof cw, e, rbase + roff, 12);
    LOGE("recprobe: libunity+%#x hit=%d cpu=%u lr=%#x sp=%#x | A=%#x [A+0x184]="
         "S=%#x [S]=%#x | rec(r10)=%#x: %s| [S]: %s",
         recprobe_off_, recprobe_hits_, c->id, lr, sp, A, S, vt, r[10], rec, sw);
    LOGE("recprobe: hit=%d stream S: base=%#x cursor=%u limit=%u | reader lr=%#x: "
         "base=%#x cursor=%u limit=%u | bytes at base+cursor: %s",
         recprobe_hits_, sbase, scur, slim, lr, rbase, rcur, rlim, bw);
    LOGE("recprobe: hit=%d record offset [sp+0x60]=%u | bytes at base+off=%#x: %s",
         recprobe_hits_, roff, rbase + roff, cw);
}

// The other end of the same record: libunity+0x49ef10 is the first of the two
// `ldm r12!, {...}` instructions that copy the 12 words into the record
// (`r12 = base + r2`, `r10 = sp + 880` = the record). Dumping r12's words here
// *before* the load is what makes "the record is zeros" falsifiable: it is the
// exact source, so a record that differs from it would be a copy defect, and a
// record that equals it is what the stream contains.
static void hook_reccopy(uc_engine *uc, uint64_t address, uint32_t size,
                         void *user) {
    emu_cpu *c = (emu_cpu *)user;
    (void)size;
    if (!c || !c->e || !recprobe_on_) return;
    if (recprobe_hits_ >= RECPROBE_HITS) return;
    uint32_t base = libunity_base(c->e);
    if (!base || (uint32_t)address - base != 0x49ef10) return;
    emu *e = c->e;
    uint32_t r10 = 0, r11 = 0, r12 = 0, lr = 0, sp = 0;
    uc_reg_read(uc, UC_ARM_REG_R10, &r10);
    uc_reg_read(uc, UC_ARM_REG_R11, &r11);
    uc_reg_read(uc, UC_ARM_REG_R12, &r12);
    uc_reg_read(uc, UC_ARM_REG_LR, &lr);
    uc_reg_read(uc, UC_ARM_REG_SP, &sp);
    char src[160], dst[160];
    guest_words(src, sizeof src, e, r12, 12);
    guest_words(dst, sizeof dst, e, r10, 12);
    LOGE("reccopy: libunity+0x49ef10 cpu=%u src(r12)=%#x dst(r10)=%#x lr=%#x sp=%#x"
         " | [src]: %s| [dst before]: %s",
         c->id, r12, r10, lr, sp, src, dst);
}

// Install the uprobes before the CPU's first guest instruction.
static void maybe_arm_uprobe(emu_cpu *c) {
    if (!uprobe_n_ || !c || !c->uc || c->uprobe_armed) return;
    uint32_t base = libunity_base(c->e);
    if (!base) return;
    int armed = 0;
    for (int i = 0; i < uprobe_n_; i++) {
        uint64_t a = (uint64_t)base + uprobe_off_[i];
        if (uc_hook_add(c->uc, &uprobe_hook_[i], UC_HOOK_CODE,
                        (void *)hook_uprobe, c, a, a) == UC_ERR_OK)
            armed++;
    }
    if (!armed) return;
    c->uprobe_armed = 1;
    if (uprobe_armed_logged_ < 3) {
        uprobe_armed_logged_++;
        LOGE("uprobe: %d address(es) armed on thread %u", armed, c->id);
    }
}

// Round 155: arm the record probe on this CPU (once) and never after its first
// guest instruction, for the same translation-time reason as the uprobes.
static void maybe_arm_recprobe(emu_cpu *c) {
    if (!recprobe_on_ || !c || !c->uc) return;
    if (c->id < sizeof recprobe_cpu_ && recprobe_cpu_[c->id]) return;
    uint32_t base = libunity_base(c->e);
    if (!base) return;
    uint64_t a = (uint64_t)base + recprobe_off_;
    if (uc_hook_add(c->uc, &recprobe_hook_, UC_HOOK_CODE, (void *)hook_recprobe, c,
                    a, a) != UC_ERR_OK)
        return;
    // Round 155: the copy site that fills the record (see hook_reccopy). Both
    // hooks are armed together because one without the other only says "the
    // record is zero", not "the source is zero".
    uint64_t cpy = (uint64_t)base + 0x49ef10;
    if (uc_hook_add(c->uc, &reccopy_hook_, UC_HOOK_CODE, (void *)hook_reccopy, c,
                    cpy, cpy) != UC_ERR_OK)
        LOGE("recprobe: could not arm the copy site at libunity+0x49ef10");
    if (c->id < sizeof recprobe_cpu_) recprobe_cpu_[c->id] = 1;
    if (!recprobe_logged_) {
        recprobe_logged_ = 1;
        LOGE("recprobe: libunity+%#x armed on thread %u (record source dump, "
             "%d hits)", recprobe_off_, c->id, RECPROBE_HITS);
    }
}

static void site_sample_note(uint32_t base, uint32_t need, int path) {
    if (!site_sample_off_ || site_sample_n_ >= SITE_SAMPLES) return;
    if (site_sample_need_ && need != site_sample_need_) return;   // size key (r105)
    emu *e = armhost_cpu ? armhost_cpu->e : 0;
    uint32_t ub = libunity_base(e);
    uint32_t site = armhost_cpu ? armhost_cpu->lr : 0;
    if (!ub || site != ub + site_sample_off_) return;
    int n = site_sample_n_++;
    site_samples_[n].base = base;
    site_samples_[n].need = need;
    const uint32_t *u = (const uint32_t *)(uintptr_t)(base + 8);
    LOGE("sitesample #%d: block %#x need %u path=%s | user at alloc: "
         "%08x %08x %08x %08x %08x %08x %08x %08x",
         n + 1, base, need, heap_path_name(path), u[0], u[1], u[2], u[3], u[4],
         u[5], u[6], u[7]);
}

static void site_sample_report(void) {
    if (!site_sample_off_) return;
    LOGE("sitesample: %d blocks from libunity+%#x (need filter %#x)",
         site_sample_n_, site_sample_off_, site_sample_need_);
    for (int i = 0; i < site_sample_n_; i++) {
        uint32_t base = site_samples_[i].base, need = site_samples_[i].need;
        const uint32_t *u = (const uint32_t *)(uintptr_t)(base + 8);
        LOGE("sitesample #%d final: block %#x need %u | user: "
             "%08x %08x %08x %08x %08x %08x %08x %08x",
             i + 1, base, need, u[0], u[1], u[2], u[3], u[4], u[5], u[6],
             u[7]);
    }
}

// Every result here is read back from live guest memory at the fault: the block
// header, the words of the containing allocation, the words around the target,
// and this site's entry in the allocation histogram.
static void heapwhere_report(emu *e) {
    if (!heapwhere_target_) return;
    uint32_t t = heapwhere_target_;
    const uint32_t *tw = (const uint32_t *)(uintptr_t)t;
    LOGE("heapwhere: at fault target=%#x word=%08x matches=%d", t, *tw,
         heapwhere_hits_);
    if (!heapwhere_hits_) {
        LOGE("heapwhere: no allocation block contained %#x (free-list gap, "
             "reservation gap, or outside the heap)", t);
        return;
    }
    uint32_t base = heapwhere_base_, need = heapwhere_need_;
    const uint32_t *hdr = (const uint32_t *)(uintptr_t)base;
    LOGE("heapwhere: block base=%#x need=%u header=[%08x %08x] (%s) "
         "usable=[%#x..%#x) offset=%#x from base, %#x from the user pointer "
         "path=%s",
         base, need, hdr[0], hdr[1],
         hdr[1] == HEAP_MAGIC ? "magic ok" : "magic BAD", base + 8, base + need,
         t - base, t - (base + 8), heap_path_name(heapwhere_path_));
    if (hdr[1] == HEAP_MAGIC && hdr[0] != need)
        LOGE("heapwhere: live header size %u differs from the recorded need %u",
             hdr[0], need);
    // What the containing allocation looks like: the 8-byte header plus the
    // first 56 bytes of user data.
    for (int i = 0; i < 64; i += 16) {
        const uint32_t *p = (const uint32_t *)(uintptr_t)(base + i);
        LOGE("heapwhere: block+%#02x: %08x %08x %08x %08x", i, p[0], p[1], p[2],
             p[3]);
    }
    const uint32_t *t0 = (const uint32_t *)(uintptr_t)(t - 8);
    LOGE("heapwhere: target-8..+16: %08x %08x %08x %08x %08x %08x %08x", t0[0],
         t0[1], t0[2], t0[3], t0[4], t0[5], t0[6]);
    // Round 105: the whole 32 bytes in one line, header included, with the
    // header verdict spelled out: it decides whether anything wrote before
    // user+0 after the allocator returned.
    LOGE("heapwhere: fault block 32 bytes at %#x: %08x %08x %08x %08x %08x "
         "%08x %08x %08x | header need=%08x magic=%08x -> %s",
         base, hdr[0], hdr[1], hdr[2], hdr[3], hdr[4], hdr[5], hdr[6], hdr[7],
         hdr[0], hdr[1],
         hdr[1] == HEAP_MAGIC && hdr[0] == need ? "INTACT" : "CHANGED");
    if (!heapwhere_from_at_) {
        int found = 0;
        for (int i = 0; i < sites_n_; i++)
            if (sites_[i].site == heapwhere_site_) {
                char b[112];
                LOGE("heapwhere: histogram site=%#x [%s] %llu bytes in %llu "
                     "allocations",
                     sites_[i].site,
                     describe_addr(e, sites_[i].site, b, sizeof b),
                     (unsigned long long)sites_[i].bytes,
                     (unsigned long long)sites_[i].count);
                found = 1;
                break;
            }
        for (int i = 0; i < sites2_n_; i++)
            if (sites2_[i].site == heapwhere_site_) {
                char b[112];
                LOGE("heapwhere: one frame up site=%#x [%s] %llu bytes in %llu "
                     "allocations",
                     sites2_[i].site,
                     describe_addr(e, sites2_[i].site, b, sizeof b),
                     (unsigned long long)sites2_[i].bytes,
                     (unsigned long long)sites2_[i].count);
                break;
            }
        if (!found)
            LOGE("heapwhere: the site is not in the 64-entry histogram (table full)");
    }
    LOGE("heapwhere: need %u %s the round-86 8208-byte Mono mempool class", need,
         need == 8208 ? "matches" : "does not match");
}

static uint32_t heap_alloc(uint32_t size) {
    if (!size) size = 1;
    if (size > EMU_HEAP_SIZE || size > 0x7fffffffu) { heap_count_fail(size); return 0; }
    uint32_t need = (size + 8 + HEAP_ALIGN - 1) & ~(HEAP_ALIGN - 1);
    for (int i = 0; i < free_count_; i++) {
        if (free_list_[i].size >= need) {
            uint32_t p = free_list_[i].ptr;
            uint32_t sz = free_list_[i].size;
            free_list_[i] = free_list_[--free_count_];
            if (sz >= need + 64) {
                free_list_[free_count_].ptr = p + need;
                free_list_[free_count_].size = sz - need;
                free_count_++;
            }
            heap_tag(p, need);
            heapwhere_note(p, need, 0, 0);
            site_sample_note(p, need, 0);
            heap_account(need, 0);
            return p + 8;
        }
    }
    uint32_t p = heap_carve(need);
    if (!p) {
        if (need > HEAP_POOL_MAX) { heap_count_fail(need); return 0; }
        uint32_t pb = heap_pool_base();
        if (!pool_top_) pool_top_ = pb;
        if (pool_top_ + need > pb + HEAP_POOL_SIZE) { heap_count_fail(need); return 0; }
        p = pool_top_;
        pool_top_ = (p + need + HEAP_ALIGN - 1) & ~(HEAP_ALIGN - 1);
        heap_tag(p, need);
        heapwhere_note(p, need, 0, 2);
        site_sample_note(p, need, 2);
        heap_account(need, 2);
        return p + 8;
    }
    heap_tag(p, need);
    heapwhere_note(p, need, 0, 1);
    site_sample_note(p, need, 1);
    heap_account(need, 1);
    return p + 8;
}

static void heap_free(uint32_t ptr) {
    if (!ptr) return;
    uint32_t *hdr = (uint32_t *)(uintptr_t)(ptr - 8);
    if (hdr[1] == (HEAP_MAGIC ^ 0xAAAAu)) {
        uint32_t raw = hdr[0];
        hdr = (uint32_t *)(uintptr_t)(raw - 8);
    }
    if (hdr[1] != HEAP_MAGIC) {
        // Print what is actually there: a wrong size, a wrong tag, or a pointer
        // that never came from this heap at all.
        uint32_t w0 = 0, w1 = 0, w2 = 0, w3 = 0;
        if (ptr >= 16) {
            w0 = ((const uint32_t *)(uintptr_t)ptr)[-2];
            w1 = ((const uint32_t *)(uintptr_t)ptr)[-1];
            w2 = ((const uint32_t *)(uintptr_t)ptr)[0];
            w3 = ((const uint32_t *)(uintptr_t)ptr)[1];
        }
        LOGE("free(%#x): bad block header (hdr %08x %08x, words %08x %08x %08x %08x, heap %#x..%#x)",
             ptr, hdr[0], hdr[1], w0, w1, w2, w3, EMU_HEAP_BASE, heap_top_);
        return;
    }
    free_bytes_ += hdr[0];
    free_count_total_++;
    if (free_count_ >= FREE_SLOTS) {
        // A dropped free is a permanent leak of that block's bytes: heap_top_
        // can never come back down, so this counter is the first thing to read.
        free_dropped_ += hdr[0];
        free_drop_count_++;
        return;
    }
    free_list_[free_count_].ptr = (uint32_t)(uintptr_t)hdr;
    free_list_[free_count_].size = hdr[0];
    free_count_++;
    if (free_count_ > free_slots_peak_) free_slots_peak_ = free_count_;
}

// Round 113: a realloc of a block from emu_alloc_aligned used to lose all its
// contents. That function marks its blocks with {raw pointer, HEAP_MAGIC ^
// 0xAAAA} at aligned-8, but heap_realloc only recognised HEAP_MAGIC, so its old
// length was 0 and the copy was skipped for every memalign/posix_memalign
// block in the process. The aligned path below recovers the real header exactly
// the way heap_free does (the same hdr[0] - 8), so free and realloc agree on
// the layout. Any difference between the two would move the corruption rather
// than fix it, so if one is changed the other must change with it.
// The call counter and the log lines make the change visible: without them a
// behaviour change in the allocator would be silent. All calls are counted; the
// first 40 emit a line so grows 2..8 can be audited against the grow probe.
static uint64_t aligned_realloc_calls_;
static int aligned_realloc_logs_;

static uint32_t heap_realloc(uint32_t ptr, uint32_t size) {
    if (!ptr) return heap_alloc(size);
    if (!size) { heap_free(ptr); return 0; }
    uint32_t *hdr = (uint32_t *)(uintptr_t)(ptr - 8);
    int aligned = 0;
    uint32_t old = 0, inner = 0, offset = 0;
    if (hdr[1] == HEAP_MAGIC) {
        old = hdr[0] - 8;
    } else if (hdr[1] == (HEAP_MAGIC ^ 0xAAAAu)) {
        uint32_t raw = hdr[0];
        uint32_t *rh = (uint32_t *)(uintptr_t)(raw - 8);
        if (rh[1] == HEAP_MAGIC) {
            inner = rh[0];
            offset = ptr - (raw - 8);
            if (inner > offset) old = inner - offset;
            aligned = 1;
        }
    }
    uint32_t np = heap_alloc(size);
    if (!np) return 0;
    if (old) {
        uint32_t n = old < size ? old : size;
        emu_copylog("realloc", np, ptr, n);
        memcpy((void *)(uintptr_t)np, (void *)(uintptr_t)ptr, n);
    }
    if (aligned) {
        aligned_realloc_calls_++;
        if (aligned_realloc_logs_ < 40) {
            aligned_realloc_logs_++;
            LOGE("realloc aligned #%llu: ptr=%#x raw=%#x need=%u offset=%u "
                 "size=%u old=%u copied=%u np=%#x",
                 (unsigned long long)aligned_realloc_calls_, ptr, hdr[0], inner,
                 offset, size, old, old < size ? old : size, np);
        }
    }
    heap_free(ptr);
    return np;
}

// --- the heap/sync lock, with an owner record -------------------------------
// A guest thread parked in malloc/free or in a pthread_* call is invisible in a
// thread dump unless the dump can also say who holds the lock it waits for, so
// the owner (guest thread id and the pc it entered from) is recorded here.
static volatile uint32_t heap_owner_id = 0xffffffffu;   // 0xffffffff = free
static volatile uint32_t heap_owner_pc;
static volatile int64_t heap_owner_since_ms;
static volatile uint32_t heap_waiter_id = 0xffffffffu;
static volatile uint32_t heap_waiter_pc;
static _Thread_local int heap_depth;

static int64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

void emu_heap_lock(emu *e) {
    if (heap_depth == 0 && pthread_mutex_trylock(&e->lock) != 0) {
        // Record the wait before blocking: if the holder never lets go, the
        // thread dump shows both sides of the deadlock.
        heap_waiter_id = armhost_cpu ? armhost_cpu->id : 0xfffffff0u;
        heap_waiter_pc = armhost_cpu ? armhost_cpu->pc : 0;
        pthread_mutex_lock(&e->lock);
        heap_waiter_id = 0xffffffffu;
    } else if (heap_depth == 0) {
        // trylock already took it; nothing more to do
    } else {
        pthread_mutex_lock(&e->lock);
    }
    if (heap_depth == 0) {
        heap_owner_id = armhost_cpu ? armhost_cpu->id : 0xfffffff0u;
        heap_owner_pc = armhost_cpu ? armhost_cpu->pc : 0;
        heap_owner_since_ms = now_ms();
    }
    heap_depth++;
}

void emu_heap_unlock(emu *e) {
    heap_depth--;
    if (heap_depth == 0) heap_owner_id = 0xffffffffu;
    pthread_mutex_unlock(&e->lock);
}

// Reserves a *specific* address range inside the guest heap. Used for mmap hints:
// Boehm's GC demands its heap at the address it chose, and the whole arena is
// mapped anyway, so this only has to keep the bump allocator from re-issuing the
// same range.
uint32_t emu_alloc_at(emu *e, uint32_t addr, uint32_t size) {
    if (addr < EMU_HEAP_BASE + 32 || addr + size > heap_limit()) return 0;
    emu_heap_lock(e);
    if (addr < heap_top_) {          // already handed out
        emu_heap_unlock(e);
        return 0;
    }
    uint32_t *w = (uint32_t *)(uintptr_t)addr;
    memset(w, 0, size);
    uint32_t before = heap_top_;
    heap_top_ = (addr + size + HEAP_ALIGN - 1) & ~(HEAP_ALIGN - 1);
    // Count the skipped address space as well: a fixed reservation above the
    // bump pointer consumes the gap in front of it even though nothing is
    // stored there, and that is invisible in alloc_bytes_.
    at_bytes_ += size;
    at_count_++;
    heapwhere_note(addr, size, 1, 3);
    if (at_count_ <= 60)
        LOGE("heap: reserve_at %#x %u KiB (bump %#x -> %#x, gap %u KiB)", addr,
             size >> 10, before, heap_top_,
             (heap_top_ - before > size) ? (heap_top_ - before - size) >> 10 : 0);
    emu_heap_unlock(e);
    return addr;
}

uint32_t emu_alloc(emu *e, uint32_t size) {
    emu_heap_lock(e);
    uint32_t p = heap_alloc(size);
    emu_heap_unlock(e);
    return p;
}

uint32_t emu_alloc_aligned(emu *e, uint32_t align, uint32_t size) {
    if (align < HEAP_ALIGN) align = HEAP_ALIGN;
    if (align & (align - 1)) return 0;
    emu_heap_lock(e);
    uint32_t raw = heap_alloc(size + align + 16);
    uint32_t out = 0;
    if (raw) {
        uint32_t aligned = (raw + align - 1) & ~(align - 1);
        // Remember the real block just below the aligned pointer for free().
        uint32_t *slot = (uint32_t *)(uintptr_t)(aligned - 8);
        slot[0] = raw;
        slot[1] = HEAP_MAGIC ^ 0xAAAAu;
        out = aligned;
    }
    emu_heap_unlock(e);
    return out;
}

void emu_free(emu *e, uint32_t ptr) {
    emu_heap_lock(e);
    heap_free(ptr);
    emu_heap_unlock(e);
}

uint32_t emu_realloc(emu *e, uint32_t ptr, uint32_t size) {
    emu_heap_lock(e);
    uint32_t p = heap_realloc(ptr, size);
    emu_heap_unlock(e);
    return p;
}

// ---------------------------------------------------------------------------
// raw memory helpers (arena is host memory, so these are plain copies)
// ---------------------------------------------------------------------------

void emu_read(emu *e, uint32_t addr, void *dst, uint32_t len) {
    (void)e;
    memcpy(dst, (const void *)(uintptr_t)addr, len);
}

void emu_write(emu *e, uint32_t addr, const void *src, uint32_t len) {
    (void)e;
    emu_copylog("emu_write", addr, 0, len);
    memcpy((void *)(uintptr_t)addr, src, len);
}

// ---------------------------------------------------------------------------
// Round 129: per-caller census of host calls
// ---------------------------------------------------------------------------
// The guest LR at the moment a thunk is entered is the return address inside
// the caller, i.e. *which* guest call site made this host call. Counting those
// is what tells a retry loop from progress: a loop has one LR taking nearly
// every call, progress churns the LR set. Only armed while armhost.threaddump
// is set; a normal run pays one check on the first host call and nothing after.
static int census_on_, census_on_read_;

static int census_enabled(void) {
    if (!census_on_read_) {
        char prop[32];
        census_on_read_ = 1;
        census_on_ = __system_property_get("armhost.threaddump", prop) > 0 &&
                     atoi(prop) != 0;
    }
    return census_on_;
}

static void census_alloc(emu_cpu *c) {
    c->callers = (emu_caller_ent *)calloc(EMU_CALLER_SLOTS, sizeof *c->callers);
    c->caller_ival = (uint32_t *)calloc(EMU_CALLER_IVAL, sizeof *c->caller_ival);
    if (!c->callers || !c->caller_ival) {
        free(c->callers);
        free(c->caller_ival);
        c->callers = 0;
        c->caller_ival = 0;
        c->census_failed = 1;
        return;
    }
    // The first interval starts at the first host call (counts are zero here;
    // hook_code already incremented host_calls for the call being noted).
    c->caller_prev_valid = 1;
    c->caller_prev_ms = now_ms();
    c->caller_prev_calls = c->host_calls - 1;
    c->caller_prev_blocks = c->blocks;
}

static void census_note(emu_cpu *c, uint32_t lr, const char *thunk) {
    // Temporary CPUs run a single nested guest call each and are never dumped;
    // they must not allocate a 200 KiB table per delivery.
    if (c->is_temp || c->census_failed) return;
    if (!c->callers) {
        if (!census_enabled()) {
            c->census_failed = 1;   // disabled for this process: never retry
            return;
        }
        census_alloc(c);
        if (!c->callers) return;
    }
    uint32_t h = ((lr >> 2) * 2654435761u) >> 19;   // 13 bits = EMU_CALLER_SLOTS
    emu_caller_ent *tab = c->callers;
    int worst = -1;
    uint32_t worst_count = 0xffffffffu;
    for (int probe = 0; probe < EMU_CALLER_PROBE; probe++) {
        emu_caller_ent *en =
            &tab[(h + (uint32_t)probe) & (EMU_CALLER_SLOTS - 1)];
        if (en->lr == lr) {
            en->count++;
            en->thunk = thunk;
            goto interval;
        }
        if (!en->lr) {
            en->lr = lr;
            en->count = 1;
            en->thunk = thunk;
            c->callers_used++;
            goto interval;
        }
        if (en->count < worst_count) {
            worst_count = en->count;
            worst = (int)((h + (uint32_t)probe) & (EMU_CALLER_SLOTS - 1));
        }
    }
    // The probe sequence is full: replace its least-frequent entry so a caller
    // that only becomes hot later in the run is still admitted (Space-Saving;
    // its count is at most the evicted count, which cannot be a heavy hitter).
    {
        emu_caller_ent *en = &tab[worst];
        en->lr = lr;
        en->count = worst_count + 1;
        en->prev = 0;
        en->delta = 0;
        en->thunk = thunk;
        c->callers_evictions++;
    }
interval:
    // Distinct-LR set for *this* dump interval; the dump clears it. It is the
    // one number that is immune to the summary table above filling up.
    if (!c->caller_ival_capped) {
        uint32_t ih = ((lr >> 2) * 2246822519u) >> 18;   // 14 bits = 16384
        for (int probe = 0; probe < EMU_CALLER_PROBE; probe++) {
            uint32_t *slot =
                &c->caller_ival[(ih + (uint32_t)probe) & (EMU_CALLER_IVAL - 1)];
            if (*slot == lr) return;
            if (!*slot) {
                *slot = lr;
                c->caller_ival_used++;
                return;
            }
        }
        c->caller_ival_capped = 1;
    }
}

// ---------------------------------------------------------------------------
// Round 130: where the host calls' wall-clock actually goes, and what the
// libunity.so+0x421484 string map compares
// ---------------------------------------------------------------------------
// The round-129 census said *how many* host calls each caller LR made; it did
// not say how long they took, so a create-and-destroy temporary CPU hidden
// inside one thunk looked like "many small calls". This histogram times the
// dispatch of every outermost host call (thunk entry -> handler return) with
// CLOCK_MONOTONIC and keeps the total microseconds per thunk name. Nested calls
// run on a temporary CPU and are *not* added again: their time is already inside
// the outer call that caused them (a bsearch comparator runs inside h_bsearch).
#define HOST_TIME_TOP 12
static uint64_t host_time_us_[THUNK_CAPACITY];
static uint64_t host_time_n_[THUNK_CAPACITY];
static uint64_t host_time_us_total_, host_time_calls_total_;
// Round 136: the longest single call per thunk. A total says how much wall clock a
// thunk cost; only the maximum says whether one call never came back (round 135:
// `thunk:jni:62` sat for 78 s inside one CallVoidMethodV).
static uint64_t host_time_max_us_[THUNK_CAPACITY];
static int host_time_max_arg_[THUNK_CAPACITY][4];
static int64_t host_time_max_at_[THUNK_CAPACITY];
// Round 136: a host call that has been running for more than 2 s is logged while
// it runs - with its name and arguments - instead of leaving a frozen frame to be
// inferred from a 4 s dump. The record is published by hook_code for every
// outermost host call and consumed by lock_watchdog_main().
#define HOST_CALL_WATCH_SLOTS 64
typedef struct {
    volatile int active;
    volatile int logged;
    volatile int depth;        // execution-lock depth at entry
    volatile uint32_t id;      // guest cpu id
    volatile int64_t start_ms;
    volatile uint32_t arg[4];
    const char *name;          // thunk name, stable for the whole run
    // Non-null while the call is in progress; counts this thread's outstanding
    // emu_exec_suspend() calls, i.e. > 0 means the call released the execution
    // lock and is legitimately blocked (a sem_wait) rather than holding it.
    volatile int *suspends;
} host_call_watch;
static host_call_watch host_call_watch_[HOST_CALL_WATCH_SLOTS];
static unsigned host_call_slow_logged_;
static int64_t host_call_slowest_ms_;
static char host_call_slowest_name_[64];
static uint32_t host_call_slowest_arg_[4];

// Round 129 left one question open: is the libunity.so+0x421484
// std::map<std::string,...> walk looping over a fixed key set or advancing
// through a list? The two strcmp arguments answer it. The probe is rate-limited
// to STRCMP_PAIRS distinct (key1, key2) *string* pairs (the same strings can live
// at different addresses), counts every repeat, and logs the first sighting plus
// each power-of-two occurrence so a long run does not flood logcat.
#define STRCMP_PAIRS 64
#define STRCMP_PROBE_OFF 0x421484u
static struct {
    uint32_t a, b;        // the two guest pointers of the first sighting
    uint32_t count;       // how many times this (string, string) pair was compared
    char sa[49], sb[49];  // up to 48 bytes of each argument
} strcmp_pair_[STRCMP_PAIRS];
static int strcmp_pairs_n_;
static uint64_t strcmp_probe_calls_, strcmp_probe_dropped_;
static uint32_t strcmp_probe_lr_;   // libunity_base + 0x421484, resolved lazily
static int strcmp_probe_resolved_;
// The 64 printed pairs are only the *first* 64 distinct pairs, and with tens of
// thousands of comparisons per second that is a small sample. A bounded
// open-addressed set of pair fingerprints (never printed) counts how many
// distinct (key1, key2) pairs the walk really touches and how many of them are
// new since the last dump: a climbing distinct count is progress through a list,
// a flat one is a loop over a closed key set - the round-129 question.
#define STRCMP_SET 8192
#define STRCMP_SET_PROBE 8
static uint64_t strcmp_set_[STRCMP_SET];   // 0 = empty; a stored hash is never 0
static int strcmp_set_n_;
static int strcmp_set_capped_;
static uint64_t strcmp_new_pairs_, strcmp_new_prev_;

static uint64_t strcmp_pair_hash(const char *a, const char *b) {
    uint64_t h = 1469598103934665603ull;
    for (const char *p = a; *p; p++) { h ^= (unsigned char)*p; h *= 1099511628211ull; }
    h ^= 0x1full; h *= 1099511628211ull;
    for (const char *p = b; *p; p++) { h ^= (unsigned char)*p; h *= 1099511628211ull; }
    return h ? h : 1;
}

static int strcmp_pair_count(const char *a, const char *b) {
    if (strcmp_set_capped_) return 0;
    uint64_t h = strcmp_pair_hash(a, b);
    uint32_t base = (uint32_t)(h >> 40);
    for (int i = 0; i < STRCMP_SET_PROBE; i++) {
        uint64_t *slot = &strcmp_set_[(base + (uint32_t)i) & (STRCMP_SET - 1)];
        if (*slot == h) return 0;
        if (!*slot) {
            *slot = h;
            strcmp_set_n_++;
            return 1;
        }
    }
    strcmp_set_capped_ = 1;
    return 0;
}

static void strcmp_probe_note(emu *e, uint32_t lr, uint32_t a, uint32_t b) {
    if (!census_enabled()) return;
    if (!strcmp_probe_resolved_) {
        uint32_t ub = libunity_base(e);
        if (!ub) return;   // libunity not loaded yet: try again on the next call
        strcmp_probe_lr_ = ub + STRCMP_PROBE_OFF;
        strcmp_probe_resolved_ = 1;
    }
    if (lr != strcmp_probe_lr_) return;
    strcmp_probe_calls_++;
    char sa[49], sb[49];
    guest_cstr(e, a, sa, sizeof sa);   // empty when the pointer is outside the arena
    guest_cstr(e, b, sb, sizeof sb);
    if (strcmp_pair_count(sa, sb)) strcmp_new_pairs_++;
    int i;
    for (i = 0; i < strcmp_pairs_n_; i++)
        if (!strcmp(sa, strcmp_pair_[i].sa) && !strcmp(sb, strcmp_pair_[i].sb)) break;
    if (i == strcmp_pairs_n_) {
        if (strcmp_pairs_n_ >= STRCMP_PAIRS) { strcmp_probe_dropped_++; return; }
        strcmp_pair_[i].a = a;
        strcmp_pair_[i].b = b;
        strncpy(strcmp_pair_[i].sa, sa, sizeof strcmp_pair_[i].sa - 1);
        strncpy(strcmp_pair_[i].sb, sb, sizeof strcmp_pair_[i].sb - 1);
        strcmp_pairs_n_++;
    }
    uint32_t n = ++strcmp_pair_[i].count;
    if (n == 1 || (n & (n - 1)) == 0)
        LOGE("strcmp#%d: \"%s\" vs \"%s\" (%ux, key=%#x elem=%#x)", i + 1, sa, sb,
             n, a, b);
}

// ---------------------------------------------------------------------------
// Round 156: opt-in micro-cost accounting of our own per-call paths
// ---------------------------------------------------------------------------
// Rounds 125-155 answered "which thunk, how often, how long", which cannot say
// what *one* nested host<->guest call costs us: the thunk histogram times the
// whole outermost dispatch (so a nested call is invisible inside its parent) and
// the execution-lock line only counts contention. This measures the parts of a
// nested call and of a thunk entry on the host side, so the dominant part can be
// named instead of assumed.
//
// Off unless armhost.cost=1. Each part costs one clock_gettime before and after
// (about 25 ns each on this device), which is small next to the parts being
// measured (hundreds of ns to microseconds) but would still be a few percent of
// a shipping run - hence the flag. The accumulators are per host thread and
// registered in a list: a nested call runs on whichever thread owns the
// temporary CPU, and the dump runs on whichever thread reaches the 4 s timer.
enum {
    COST_LEASE = 0,   // temp call: stack slot + depth + pool scan
    COST_CTX,         //   ... uc_context_restore + the per-lease struct reset
    COST_IDENT,       //   ... errno/TLS/identity/ledger, up to the call itself
    COST_EXEC,        //   ... the whole emu_call_cpu() of the nested call
    COST_ENTER,       //       inside it: the probes + exec_enter (the lock)
    COST_REGS,        //       inside it: the argument/SP/LR/CPSR register writes
    COST_START,       //       inside it: uc_emu_start (this includes guest code)
    COST_RUNEXIT,     //       inside it: the run loop's exit accounting
    COST_READ,        //       inside it: the pc/r0/r1 read-back
    COST_REL,         //   ... release: pool return + depth
    COST_HPRE,        // thunk entry: 7 register reads + census/history/watch setup
    COST_HCALL,       // thunk: the handler itself
    COST_HPOST,       // thunk exit: the 2 result writes + history
    COST_N
};
static const char *const cost_name_[COST_N] = {
    "lease", "ctx-restore", "ident", "call", "  enter", "  regs", "  emu-start",
    "  run-exit", "  read-back", "release", "thunk-pre", "thunk-call",
    "thunk-post"
};
typedef struct cost_blk {
    struct cost_blk *next;
    uint64_t n[COST_N];
    uint64_t ns[COST_N];
} cost_blk;
static cost_blk *cost_blocks_;
static pthread_mutex_t cost_lock_ = PTHREAD_MUTEX_INITIALIZER;
static _Thread_local cost_blk *cost_me_;
static int cost_on_ = -1;

static int cost_enabled(void) {
    if (cost_on_ < 0) {
        char prop[32];
        cost_on_ = __system_property_get("armhost.cost", prop) > 0 && atoi(prop) != 0;
    }
    return cost_on_;
}

static cost_blk *cost_self(void) {
    if (cost_me_) return cost_me_;
    cost_blk *b = (cost_blk *)calloc(1, sizeof *b);
    if (!b) return 0;
    pthread_mutex_lock(&cost_lock_);
    b->next = cost_blocks_;
    cost_blocks_ = b;
    pthread_mutex_unlock(&cost_lock_);
    cost_me_ = b;
    return b;
}

static inline int64_t cost_now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + (int64_t)ts.tv_nsec;
}

#define COST_MARK(part, t0)                                                   \
    do {                                                                      \
        if (cost_me_) {                                                       \
            cost_me_->ns[part] += (uint64_t)(cost_now() - (t0));              \
            cost_me_->n[part]++;                                              \
        }                                                                     \
    } while (0)

static void cost_dump(void) {
    uint64_t n[COST_N], ns[COST_N];
    memset(n, 0, sizeof n);
    memset(ns, 0, sizeof ns);
    pthread_mutex_lock(&cost_lock_);
    for (cost_blk *b = cost_blocks_; b; b = b->next)
        for (int i = 0; i < COST_N; i++) {
            n[i] += b->n[i];
            ns[i] += b->ns[i];
        }
    pthread_mutex_unlock(&cost_lock_);
    if (!n[COST_EXEC] && !n[COST_HPRE]) return;
    LOGE("cost (armhost.cost=1): nested calls=%llu thunk entries=%llu | per part: "
         "total ms / count / avg us", (unsigned long long)n[COST_EXEC],
         (unsigned long long)n[COST_HPRE]);
    for (int i = 0; i < COST_N; i++) {
        if (!n[i]) continue;
        LOGE("  cost %-12s %llu ms / %llu / %.3f us", cost_name_[i],
             (unsigned long long)(ns[i] / 1000000ULL), (unsigned long long)n[i],
             (double)ns[i] / (double)n[i] / 1000.0);
    }
}

// Round 156: a synthetic measurement of the nested-call path, run once before
// any guest code when `armhost.costbench=1`. It leases a temporary CPU 20,000
// times to call a one-instruction guest function (`bx lr`), so every part
// cost_* measures is pure host overhead: no guest work inside uc_emu_start, no
// lock contention, no other thread. The workload numbers (armhost.cost=1) are
// the same parts *with* the real guest code and the real contention; the
// difference between the two is what the guest itself costs.
static void cost_take(uint64_t *n, uint64_t *ns) {
    memset(n, 0, sizeof(uint64_t) * COST_N);
    memset(ns, 0, sizeof(uint64_t) * COST_N);
    pthread_mutex_lock(&cost_lock_);
    for (cost_blk *b = cost_blocks_; b; b = b->next)
        for (int i = 0; i < COST_N; i++) {
            n[i] += b->n[i];
            ns[i] += b->ns[i];
        }
    pthread_mutex_unlock(&cost_lock_);
}

static void cost_report(const char *what, const uint64_t *n0, const uint64_t *ns0,
                        int calls) {
    uint64_t n[COST_N], ns[COST_N];
    cost_take(n, ns);
    LOGE("costbench %s: %d nested calls | per part: avg us (total ms)", what, calls);
    for (int i = 0; i < COST_N; i++) {
        uint64_t dn = n[i] - n0[i], dns = ns[i] - ns0[i];
        if (!dn) continue;
        LOGE("  costbench %-12s %8.3f us  (%llu ms in %llu)", cost_name_[i],
             (double)dns / (double)dn / 1000.0, (unsigned long long)(dns / 1000000ULL),
             (unsigned long long)dn);
    }
}

static void costbench(emu *e) {
    char prop[32];
    if (__system_property_get("armhost.costbench", prop) <= 0 || atoi(prop) == 0)
        return;
    if (!cost_self()) return;
    uint32_t stub = emu_alloc(e, 16);
    if (!stub) { LOGE("costbench: no guest memory for the stub"); return; }
    *(uint32_t *)(uintptr_t)stub = 0xE12FFF1Eu;    // bx lr
    emu_cpu *prev = armhost_cpu;
    armhost_cpu = &e->main_cpu;                    // a parent, so the lease has one
    uint32_t a1[1] = { 0x1234 };
    uint32_t a6[6] = { 1, 2, 3, 4, 5, 6 };
    const int N = 20000;
    // Warm-up: lets the pool create its engines, so the measurement below is
    // reuse only (a creation is a whole uc_open and is counted separately by the
    // tempcpu line).
    for (int i = 0; i < 2000; i++) emu_call_on_temp_cpu(e, stub, a1, 1);
    uint64_t n0[COST_N], ns0[COST_N];
    cost_take(n0, ns0);
    for (int i = 0; i < N; i++) emu_call_on_temp_cpu(e, stub, a1, 1);
    cost_report("one word, no stack args", n0, ns0, N);
    cost_take(n0, ns0);
    for (int i = 0; i < N; i++) emu_call_on_temp_cpu(e, stub, a6, 6);
    cost_report("six words, two stack args", n0, ns0, N);
    // The stub inherits the main CPU's reset CPSR (mode 0x13), which is exactly
    // what the entry-mode log reports; it must not spend the budget a real
    // occurrence needs.
    entry_mode_logged_ = 0;
    armhost_cpu = prev;
}

// ---------------------------------------------------------------------------
// round 157: what the per-block hook costs
// ---------------------------------------------------------------------------
//
// The hook is a host call per translated block, so the only honest way to price
// it is to run the same guest loop twice on the same engine - once with the hook
// installed and once without - with no other thread and no other guest work.
// `armhost.blockbench=1`, before any guest code runs:
//   loop A: `subs r0,r0,#1; bne A`   - 2 instructions per block, one block per
//           iteration, so this is the *floor* the runtime can reach: pure
//           dispatch plus the hook;
//   loop B: 30 `mov` + the same two - 32 instructions per block, closer to the
//           8-11 instructions of a real libunity block.
// Each run ends with `bx lr` to EMU_SENTINEL, so uc_emu_start returns normally.
// The add/remove option ("hook only while a signal is pending") needs a TB flush
// on every add, because Unicorn consults hooks at translation time; that cost is
// timed here too (and once on a live engine by `armhost.hookbench=1`).
static int64_t bb_now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + (int64_t)ts.tv_nsec;
}

// A second block hook, to price the two-hook (helper) path `armhost.threaddump`
// runs with; it must do exactly nothing, so it measures the dispatch.
static void hook_bb_noop(uc_engine *uc, uint64_t address, uint32_t size,
                         void *user) {
    (void)uc; (void)address; (void)size; (void)user;
}

static uint64_t bb_run(uc_engine *uc, uint32_t pc, uint32_t iters, uint32_t insns,
                       int *err_out) {
    uint32_t r0 = iters, lr = EMU_SENTINEL;
    uc_reg_write(uc, UC_ARM_REG_R0, &r0);
    uc_reg_write(uc, UC_ARM_REG_LR, &lr);
    uc_err err = uc_emu_start(uc, pc, EMU_SENTINEL, 0, 0);
    if (err_out) *err_out = (int)err;
    // Prove the loop ran: `subs r0,r0,#1` per iteration must leave 0 here, and a
    // run that returned early would otherwise look like an impossibly fast block.
    uint32_t left = 0xffffffffu;
    uc_reg_read(uc, UC_ARM_REG_R0, &left);
    if (left != 0) LOGE("blockbench: loop at %#x stopped with r0=%u of %u iterations "
                        "left", pc, left, iters);
    return (uint64_t)iters * insns;      // instructions executed (loop + bx lr)
}

// Best of `reps` runs, in ns, and the matching instruction count.
static uint64_t bb_best(uc_engine *uc, uint32_t pc, uint32_t iters, uint32_t insns,
                        int reps, uint64_t *ns_out, int *err_out) {
    uint64_t best = 0, insns_done = 0;
    for (int i = 0; i < reps; i++) {
        int64_t t0 = bb_now_ns();
        int err = 0;
        insns_done = bb_run(uc, pc, iters, insns, &err);
        int64_t d = bb_now_ns() - t0;
        if (err_out) *err_out = err;
        if (!best || (uint64_t)d < best) best = (uint64_t)d;
    }
    *ns_out = best;
    return insns_done;
}

static void bb_report(const char *tag, uc_engine *uc, uint32_t pc,
                      uint32_t iters, uint32_t insns, uint64_t *ns_prev) {
    uint64_t ns = 0;
    int err = 0;
    bb_best(uc, pc, iters, insns, 2, &ns, &err);
    double blocks = (double)iters;
    // blocks/s = blocks * 1e9 / ns; in millions that is blocks * 1e3 / ns.
    LOGE("blockbench %-17s %8.4f s  %8.2f M blocks/s  %6.2f ns/block  "
         "%6.2f M insn/s  (err=%d)", tag, (double)ns / 1e9,
         blocks * 1e3 / (double)ns, (double)ns / blocks,
         (double)iters * insns * 1e9 / (double)ns / 1e6, err);
    if (ns_prev) *ns_prev = ns;
}

static void blockbench(emu *e) {
    char prop[32];
    if (__system_property_get("armhost.blockbench", prop) <= 0 || atoi(prop) == 0)
        return;
    uint32_t stub = emu_alloc(e, 192);
    if (!stub) { LOGE("blockbench: no guest memory for the stubs"); return; }
    // loop A: 2 instructions per block, branch back to itself.
    uint32_t *a = (uint32_t *)(uintptr_t)stub;
    a[0] = 0xE2500001u;                 // subs r0, r0, #1
    a[1] = 0x1AFFFFFDu;                 // bne  a
    a[2] = 0xE12FFF1Eu;                 // bx   lr
    // loop B: 30 `add r1,r1,#1` + the same two -> one 32-instruction block.
    // (A `mov r1,r1` is deleted by TCG's optimizer, so it would measure nothing.)
    uint32_t *b = (uint32_t *)(uintptr_t)(stub + 64);
    for (int i = 0; i < 30; i++) b[i] = 0xE2811001u;   // add r1, r1, #1
    b[30] = 0xE2500001u;                // subs r0, r0, #1
    b[31] = 0x1AFFFFDFu;                // bne  b
    b[32] = 0xE12FFF1Eu;                // bx   lr
    uc_engine *uc = e->main_cpu.uc;
    uint32_t pcA = stub, pcB = stub + 64;
    const uint32_t NA = 20000000, NB = 4000000;
    emu_cpu *prev = armhost_cpu;
    armhost_cpu = &e->main_cpu;
    // Warm-up: translate both loops.
    uint64_t ns = 0;
    bb_best(uc, pcA, 200000, 2, 1, &ns, 0);
    bb_best(uc, pcB, 20000, 32, 1, &ns, 0);
    LOGE("blockbench: the per-block UC_HOOK_BLOCK that delivered guest signals - "
         "same engine, same loops, hook on and off");
    // No hook yet on this engine (emu_init calls this before it registers any).
    bb_report("A(2 insn) no hook", uc, pcA, NA, 2, &ns);
    int64_t nohook_a = (int64_t)ns;
    bb_report("B(32 insn) no hook", uc, pcB, NB, 32, &ns);
    int64_t nohook_b = (int64_t)ns;
    // Install it. Unicorn decides at *translation* time whether a block carries
    // the hook call, so an installed hook only takes effect after the cache is
    // dropped - which is exactly the price the "add it only while pending" option
    // would pay for every suspension.
    uc_hook hb = 0;
    int64_t t0 = bb_now_ns();
    uc_err herr = uc_hook_add(uc, &hb, UC_HOOK_BLOCK, (void *)hook_signal,
                              &e->main_cpu, 0, 0xffffffffull);
    uc_ctl(uc, UC_CTL_WRITE(UC_CTL_TB_FLUSH, 0));
    int64_t t1 = bb_now_ns();
    if (herr != UC_ERR_OK) {
        LOGE("blockbench: hook add failed (%s)", uc_strerror(herr));
        armhost_cpu = prev;
        return;
    }
    bb_report("A(2 insn) hook", uc, pcA, NA, 2, &ns);
    int64_t hook_a = (int64_t)ns;
    bb_report("B(32 insn) hook", uc, pcB, NB, 32, &ns);
    int64_t hook_b = (int64_t)ns;
    LOGE("blockbench: loop A (2 insn/block): the hook costs %.2f ns/block, %.1f%% "
         "of a block, %.3f -> %.3f M blocks/s",
         (double)(hook_a - nohook_a) / (double)NA,
         100.0 * (double)(hook_a - nohook_a) / (double)hook_a,
         (double)NA / (double)nohook_a * 1000.0,
         (double)NA / (double)hook_a * 1000.0);
    LOGE("blockbench: loop B (32 insn/block): the hook costs %.2f ns/block, %.1f%% "
         "of a block, %.3f -> %.3f M blocks/s",
         (double)(hook_b - nohook_b) / (double)NB,
         100.0 * (double)(hook_b - nohook_b) / (double)hook_b,
         (double)NB / (double)nohook_b * 1000.0,
         (double)NB / (double)hook_b * 1000.0);
    // The shape the 180 s captures run in: armhost.threaddump adds a *second*
    // UC_HOOK_BLOCK (hook_step), and Unicorn then stops inlining the callback and
    // goes through helper_uc_tracecode, which walks the hook list for every block.
    uc_hook hb2 = 0;
    if (uc_hook_add(uc, &hb2, UC_HOOK_BLOCK, (void *)hook_bb_noop, &e->main_cpu, 0,
                    0xffffffffull) == UC_ERR_OK) {
        uc_ctl(uc, UC_CTL_WRITE(UC_CTL_TB_FLUSH, 0));
        bb_report("A(2 insn) 2 hooks", uc, pcA, NA, 2, &ns);
        int64_t two_a = (int64_t)ns;
        bb_report("B(32 insn) 2 hooks", uc, pcB, NB, 32, &ns);
        int64_t two_b = (int64_t)ns;
        LOGE("blockbench: with two block hooks (the threaddump shape) the cost is "
             "%.2f ns/block on A and %.2f ns/block on B - %.1f%% / %.1f%% of a block",
             (double)(two_a - nohook_a) / (double)NA,
             (double)(two_b - nohook_b) / (double)NB,
             100.0 * (double)(two_a - nohook_a) / (double)two_a,
             100.0 * (double)(two_b - nohook_b) / (double)two_b);
        uc_hook_del(uc, hb2);
    }
    // Removal: uc_hook_del invalidates the regions the hook was recorded in, so
    // the next run retranslates without it.
    int64_t d0 = bb_now_ns();
    uc_hook_del(uc, hb);
    uc_ctl(uc, UC_CTL_WRITE(UC_CTL_TB_FLUSH, 0));
    uint64_t del_ns = (uint64_t)(bb_now_ns() - d0);
    bb_report("A(2 insn) removed", uc, pcA, NA, 2, &ns);
    LOGE("blockbench: add+flush %.3f ms, del+flush %.3f ms on this engine (3 "
         "translated blocks); on a live engine the flush also throws away every "
         "translation of the hot code",
         (double)(t1 - t0) / 1e6, (double)del_ns / 1e6);
    armhost_cpu = prev;
}

// ---------------------------------------------------------------------------
// CPU hooks
// ---------------------------------------------------------------------------
static void hook_code(uc_engine *uc, uint64_t address, uint32_t size,
                      void *user) {
    emu_cpu *c = (emu_cpu *)user;
    emu *e = c->e;
    (void)size;
    if (c->in_host) return;

    // Late in the run, start watching for the 0x0C0C0C0C fill: the guest is
    // about to trip over a structure field holding it.
    if (e->trace && !c->watching && c->host_calls >= 4000) {
        uc_hook hw;
        c->watching = 1;
        if (uc_hook_add(uc, &hw, UC_HOOK_MEM_WRITE, (void *)hook_fill_write, c,
                (uint64_t)EMU_HEAP_BASE, (uint64_t)(EMU_HEAP_BASE + EMU_HEAP_SIZE)) == UC_ERR_OK)
            LOGE("watching heap writes for the 0x0C0C0C0C fill");
    }

    thunk_entry *t = thunk_lookup(&e->thunks, (uint32_t)address);
    if (!t) {
        // A hand-written ARM routine spans several slots-worth of instructions,
        // so execution continues at slot+4, +8, ... Those addresses are inside
        // the same slot and must simply run.
        uint32_t off = (uint32_t)address - EMU_THUNK_BASE;
        uint32_t slot = off / THUNK_SLOT;
        if (off < EMU_THUNK_SIZE && slot < e->thunks.count &&
            e->thunks.entries[slot].is_code)
            return;
        LOGE("execution reached %#llx outside any thunk", (unsigned long long)address);
        c->stop = 1;
        uc_emu_stop(uc);
        return;
    }
    if (t->is_code) {
        if (e->trace) {
            uint32_t a0 = 0, a1 = 0, ctl = 0xdeadbeef;
            uc_reg_read(uc, UC_ARM_REG_R0, &a0);
            uc_reg_read(uc, UC_ARM_REG_R1, &a1);
            if (a0) memcpy(&ctl, (const void *)(uintptr_t)a0, 4);
            LOGE("call %s (ARM routine) r0=%#x r1=%#x [r0]=%#x", t->name, a0, a1, ctl);
        }
        return;   // hand-written ARM routine: let it run
    }
    if (t->addr != (uint32_t)address) {
        LOGE("entered thunk %s at +%u of its slot", t->name,
             (unsigned)(address - t->addr));
    }
    c->host_calls++;

    // Round 156: the first half of a host call's overhead is these seven register
    // reads plus the bookkeeping they feed; timed only under armhost.cost=1.
    int cost = cost_enabled();
    int64_t cost_t = 0;
    if (cost) { cost_self(); cost_t = cost_now(); }
    uint32_t r[4] = {0, 0, 0, 0};
    uc_reg_read(uc, UC_ARM_REG_R0, &r[0]);
    uc_reg_read(uc, UC_ARM_REG_R1, &r[1]);
    uc_reg_read(uc, UC_ARM_REG_R2, &r[2]);
    uc_reg_read(uc, UC_ARM_REG_R3, &r[3]);
    uc_reg_read(uc, UC_ARM_REG_SP, &c->sp);
    uc_reg_read(uc, UC_ARM_REG_LR, &c->lr);
    uc_reg_read(uc, UC_ARM_REG_R11, &c->fp);
    census_note(c, c->lr, t->name);   // round 129: which call site / thunk
    if (e->trace) {
        // The call site says which guest function is doing the work, which is
        // the only stack frame we can name without a full unwinder.
        char b[112];
        LOGE("  <-- %s from %s", t->name, describe_addr(e, c->lr, b, sizeof b));
    }
    c->pc = (uint32_t)address;
    check_stack_escape(c, r);
    memcpy(c->arg, r, sizeof r);
    c->hist[c->hist_i & 15].name = t->name;
    memcpy(c->hist[c->hist_i & 15].a, r, sizeof r);
    c->hist_i++;
    c->ret = 0;
    c->ret2 = 0;
    c->in_host = 1;
    armhost_cpu = c;

    // Round 130: the two strcmp arguments of the string-map walk; cheap (one LR
    // compare) and gated on armhost.threaddump like the rest of the census.
    if (census_enabled()) strcmp_probe_note(e, c->lr, r[0], r[1]);

    // Round 130: wall clock around the handler. Only outermost host calls are
    // timed: a nested call on a temporary CPU runs inside this one.
    // Round 136: every outermost call also publishes itself to the >2 s watchdog,
    // so a call that never returns is named while it is stuck (with arguments),
    // not only as "thread N holds the lock" in the next 4 s dump.
    int watch_slot = -1;
    if (!c->is_temp) {
        watch_slot = (int)(c->id % HOST_CALL_WATCH_SLOTS);
        host_call_watch *w = &host_call_watch_[watch_slot];
        w->name = t->name;
        w->id = c->id;
        w->arg[0] = r[0];
        w->arg[1] = r[1];
        w->arg[2] = r[2];
        w->arg[3] = r[3];
        w->depth = exec_depth;
        w->suspends = &exec_suspend_count;
        w->logged = 0;
        w->start_ms = now_ms();
        w->active = 1;
    }
    if (cost) { COST_MARK(COST_HPRE, cost_t); cost_t = cost_now(); }
    if (!c->is_temp && census_enabled()) {
        struct timespec t0, t1;
        clock_gettime(CLOCK_MONOTONIC, &t0);
        host_call(e, t);
        clock_gettime(CLOCK_MONOTONIC, &t1);
        long us = (long)((t1.tv_sec - t0.tv_sec) * 1000000L +
                         (t1.tv_nsec - t0.tv_nsec) / 1000L);
        if (us < 0) us = 0;
        if (t->index < THUNK_CAPACITY) {
            host_time_us_[t->index] += (uint64_t)us;
            host_time_n_[t->index]++;
            if ((uint64_t)us > host_time_max_us_[t->index]) {
                host_time_max_us_[t->index] = (uint64_t)us;
                for (int k = 0; k < 4; k++) host_time_max_arg_[t->index][k] = (int)r[k];
                host_time_max_at_[t->index] = t1.tv_sec;
            }
        }
        host_time_us_total_ += (uint64_t)us;
        host_time_calls_total_++;
    } else {
        host_call(e, t);
    }
    if (cost) { COST_MARK(COST_HCALL, cost_t); cost_t = cost_now(); }
    // Round 146: count what the game does with GL, and observe (never drain) the
    // value its own glGetError() calls get back. Costs two character compares on
    // every non-GL call.
    if (!c->is_temp && t->name[0] == 'g' && t->name[1] == 'l')
        gltrace_call(t->name, r, c->ret);
    // Round 146: what this call answered. A call that returns 0 into a JIT
    // sequence that then dereferences it is the fault shape this round is
    // chasing, so the history keeps the answer as well as the arguments.
    c->hist[(c->hist_i - 1) & 15].ret = c->ret;
    if (watch_slot >= 0) host_call_watch_[watch_slot].active = 0;

    c->in_host = 0;
    if (c->stop) { uc_emu_stop(uc); return; }
    uint32_t r0 = c->ret, r1 = c->ret2;
    if (cost) {
        COST_MARK(COST_HPOST, cost_t);
    }
    uc_reg_write(uc, UC_ARM_REG_R0, &r0);
    uc_reg_write(uc, UC_ARM_REG_R1, &r1);
    // Round 157: this is a block boundary - the thunk's own `bx lr` is the next
    // instruction - and it is where a guest thread that was blocked in a host call
    // comes back to guest code. A signal that arrived during the call is delivered
    // here (Boehm's suspend handler waits in sigsuspend and must be interrupted on
    // the way out, not at the next block, which used to be the per-block hook).
    if (c->pending_sig) emu_deliver_pending_at(c->e, c, uc, 0);
}

// The last host calls, printed next to a fault so the two are always adjacent in
// the log (the fault dump is rate-limited, this is not).
static void dump_hist(emu_cpu *c, int n) {
    int start = c->hist_i > n ? c->hist_i - n : 0;
    for (int i = start; i < c->hist_i; i++) {
        uint32_t *a = c->hist[i & 15].a;
        char s0[64] = "", s1[64] = "";
        for (int k = 0; k < 4; k++) {
            uint32_t p = a[k];
            if (!p || p < EMU_ARENA_BASE || p >= EMU_ARENA_BASE + c->e->arena_size) continue;
            const char *cp = (const char *)(uintptr_t)p;
            int printable = 1, len = 0;
            for (; len < 48; len++) {
                char ch = cp[len];
                if (!ch) break;
                if (ch < 32 || ch > 126) { printable = 0; break; }
            }
            if (!printable || len < 3) continue;
            if (!s0[0]) snprintf(s0, sizeof s0, " arg%d=\"%.48s\"", k, cp);
            else if (!s1[0]) snprintf(s1, sizeof s1, " arg%d=\"%.48s\"", k, cp);
        }
        LOGE("  hist: %s(%#x, %#x, %#x, %#x) -> %#x%s%s",
             c->hist[i & 15].name ? c->hist[i & 15].name : "?",
             a[0], a[1], a[2], a[3], c->hist[i & 15].ret, s0, s1);
    }
}

// Round 100: one instruction of the probed block, before it executes. The
// address is the instruction's own address (Unicorn's argument), not the
// translated-block start that the fault dump prints.
static void hook_block_probe(uc_engine *uc, uint64_t address, uint32_t size,
                             void *user) {
    emu_cpu *c = (emu_cpu *)user;
    (void)size;
    if (!c || c->id != 2) return;
    if (probe_block_done_) return;    // the cap was reached; stay inert
    if (probe_block_hits_ >= PROBE_BLOCK_MAX) {
        LOGE("blockprobe: cap %d reached without the fault; disarmed",
             PROBE_BLOCK_MAX);
        probe_block_done_ = 1;
        probe_block_armed_ = 0;
        return;
    }
    uint32_t pc = (uint32_t)address, word = 0;
    memcpy(&word, (const void *)(uintptr_t)(pc & ~3u), 4);
    uint32_t r[7] = {0}, r10 = 0, r11 = 0, sp = 0, lr = 0;
    for (int i = 0; i < 7; i++) uc_reg_read(uc, UC_ARM_REG_R0 + i, &r[i]);
    uc_reg_read(uc, UC_ARM_REG_R10, &r10);
    uc_reg_read(uc, UC_ARM_REG_R11, &r11);
    uc_reg_read(uc, UC_ARM_REG_SP, &sp);
    uc_reg_read(uc, UC_ARM_REG_LR, &lr);
    probe_block_hits_++;
    probe_block_last_pc_ = pc;
    probe_block_last_word_ = word;
    char b[112];
    LOGE("blockprobe %d: pc=%#x [%s] word=%08x r0=%#x r1=%#x r2=%#x r3=%#x "
         "r4=%#x r5=%#x r6=%#x r10=%#x r11=%#x sp=%#x lr=%#x",
         probe_block_hits_, pc, describe_addr(c->e, pc, b, sizeof b), word,
         r[0], r[1], r[2], r[3], r[4], r[5], r[6], r10, r11, sp, lr);
}

// Arm the probe on thread 2 only (the thread in the report's fault dump). The
// module base comes from the loader's own table, never from a constant: the
// arena is chosen at run time.
static void arm_block_probe(emu_cpu *c) {
    if (!probe_block_off_ || probe_block_armed_ || probe_block_done_ || !c ||
        c->id != 2)
        return;
    emu *e = c->e;
    // Only the registered CPU for thread 2: a temporary CPU inherits its id for
    // JNI callbacks, and arming that one would leave the hook on a CPU that is
    // freed again.
    if (emu_cpu_by_id(e, 2) != c) return;
    emu_module *mo = 0;
    for (int m = 0; m < e->nmods; m++)
        if (e->mods[m].used && strstr(e->mods[m].path, "libunity")) {
            mo = &e->mods[m];
            break;
        }
    if (!mo) {
        if (!probe_block_missing_logged_) {
            LOGE("blockprobe: libunity is not loaded; not armed on thread %u yet",
                 c->id);
            probe_block_missing_logged_ = 1;
        }
        return;
    }
    uint64_t begin = (uint64_t)mo->base + probe_block_off_;
    uint64_t end = begin + PROBE_BLOCK_SPAN - 1;
    if (uc_hook_add(c->uc, &probe_block_hook_, UC_HOOK_CODE,
                    (void *)hook_block_probe, c, begin, end)) {
        LOGE("blockprobe: uc_hook_add failed at %#llx",
             (unsigned long long)begin);
        return;
    }
    probe_block_uc_ = c->uc;
    probe_block_armed_ = 1;
    char b[112];
    LOGE("blockprobe: armed on thread %u over [%#x, %#x] [%s]", c->id,
         (unsigned)begin, (unsigned)end,
         describe_addr(e, (uint32_t)begin, b, sizeof b));
}

// Round 120: a fault on a temporary CPU is a delivery fault (signal handler or
// guest callback). Count it and say so once; the guest call is stopped, not
// silently continued, so the failure is visible in the log.
static uint64_t temp_faults_;
// --- round 150: a guest memory fault is a guest SIGSEGV ----------------------
//
// Rounds 146-149 narrowed the boot blocker to one instruction inside
// CriWareInitializer:Initialize(): `str r0,[r11,#0x3c]; mov r1,r0; ldr r14,[r1]`
// with r0=r1=0, i.e. Mono's ARM virtual dispatch loading the vtable slot of a
// *null* object reference. On the device the kernel turns that access into
// SIGSEGV and Mono's own handler (sigaction(11) = mono_handle_native_sigsegv,
// libmono+0x2c3f14, SA_SIGINFO) raises a managed NullReferenceException, which
// the game catches; our hook_unmapped reported `cpu error` and killed the thread.
//
// A real kernel's SIGSEGV delivery is: build a frame on the interrupted thread's
// stack with a siginfo_t and a ucontext_t carrying the *faulting* registers, run
// the guest handler, and on return restore the ucontext - which the handler is
// allowed to have rewritten. Mono relies on that: it edits arm_pc/arm_sp (and
// r0) so the resume lands in its exception-throw stub. This runtime already had
// every piece for Boehm's suspend signals (rounds 126/127: own-stack frame at
// sp-0x100, per-delivery 64 KiB region, delivery on a temporary CPU, per-delivery
// stack identity); round 150 adds the siginfo, reads the ucontext back, applies
// it to the faulting engine and marks the run for a resume.
typedef struct emu_guest_fault {
    uint32_t addr;      // si_addr: the address the guest access touched
    int size;           // access size in bytes, for the log
    int write;          // 0 = read/fetch, 1 = write
    int prot;           // 1 = mapped but refused (SEGV_ACCERR), 0 = SEGV_MAPERR
} emu_guest_fault;

static int deliver_signal_ctx(emu *e, emu_cpu *c, int sig, const uint32_t *regs,
                              const emu_guest_fault *f, uint32_t *out_regs);
static int guest_sigsegv_deliver(emu *e, emu_cpu *c, uc_engine *uc,
                                 uc_mem_type type, uint64_t address, int size);
static void fault_name_method(emu_cpu *c, uint32_t ip, const char *tag);
// `armhost.sigsegv=0` turns the delivery off, so a run can still be measured the
// old way if a future fault class needs the fatal path.
static int sigsegv_off_;
static uint64_t sigsegv_delivered_, sigsegv_resumed_, sigsegv_unmodified_,
                sigsegv_nohandler_, sigsegv_refused_, sigsegv_guard_,
                sigsegv_handler_faults_;
static int sigsegv_log_budget_ = 24;
static int sigsegv_resume_log_ = 24;
static int sigsegv_guard_logged_, sigsegv_nohandler_logged_;
static _Thread_local int sigsegv_live_;
static int sigsegv_name_done_;
#define EMU_SIGSEGV_STREAK_MAX 8
// ARM32 bionic's ucontext_t is 744 bytes: uc_flags(4), uc_link(4), stack_t(12),
// sigcontext(84), sigset_t(4) + 4 pad, 120 bytes of kernel padding, then
// uc_regspace[128] (512 bytes). Rounded up to 0x300.
#define EMU_SIGFRAME_SIZE 0x300u
// Round 150 diagnostic: `armhost.sigtrace=1` traces the instructions the first
// two delivered fault handlers execute, so "the handler returned without
// redirecting the thread" can be read as the path it actually took.
static int sigtrace_on_ = -1;
static int sigtrace_budget_ = 2;
static int sigtrace_sgv_done_, sigtrace_pw_done_;
static _Thread_local int sigtrace_arm_;
static _Thread_local uint64_t sigtrace_hits_;
static void hook_sigtrace(uc_engine *uc, uint64_t address, uint32_t size,
                          void *user);
static int sigtrace_wanted(void);

// Round 154: a fault at a small non-zero address is a load/store through a null
// pointer (`[0 + 0x38]`), and the registers alone do not say what the null was
// supposed to be. The report locates the base register r4 in the allocator (so
// the object's size and liveness are known), prints the fields the call chain
// reads from it, and asks whether the object - or the address of its null field
// - is stored in libunity's data/bss, which names the singleton if it is one.
// Only run when `armhost.uprobe` is armed, so a normal run pays nothing.
static void null_offset_report(emu *e, uc_engine *uc, uint64_t address) {
    if (!uprobe_n_) return;
    uint32_t r[13], lr = 0, sp = 0;
    for (int i = 0; i < 13; i++) {
        r[i] = 0;
        uc_reg_read(uc, UC_ARM_REG_R0 + i, &r[i]);
    }
    uc_reg_read(uc, UC_ARM_REG_LR, &lr);
    uc_reg_read(uc, UC_ARM_REG_SP, &sp);
    LOGE("null+offset: fault at %#llx | r0=%#x r1=%#x r2=%#x r3=%#x r4=%#x "
         "r5=%#x r6=%#x r7=%#x lr=%#x sp=%#x",
         (unsigned long long)address, r[0], r[1], r[2], r[3], r[4], r[5], r[6],
         r[7], lr, sp);
    uint32_t b = r[4];
    if (b >= EMU_HEAP_BASE && (uint64_t)b + 0x20 < (uint64_t)heap_top_) {
        const uint32_t *h = (const uint32_t *)(uintptr_t)(b - 8);
        LOGE("null+offset: r4=%#x header need=%u magic=%08x%s", b, h[0], h[1],
             h[1] == HEAP_MAGIC ? " (live heap block)" : " (NOT a heap header)");
        char words[160];
        guest_words(words, sizeof words, e, b, 16);
        LOGE("null+offset: [r4]: %s", words);
    }
    static const struct { uint32_t off; const char *nm; } kFields[] = {
        { 0x38e8, "field 0x38e8 (the null)" }, { 0x38ec, "field 0x38ec" },
        { 0x38f0, "field 0x38f0" }, { 0x3f20, "field 0x3f20" },
        { 0x3f24, "field 0x3f24" }, { 0x2dcc, "field 0x2dcc (byte flag)" },
        { 0x2578, "field 0x2578" }, { 0x2154, "field 0x2154 (byte flag)" },
        { 0x2dd0, "vector begin 0x2dd0" }, { 0x2dd4, "vector end 0x2dd4" },
    };
    for (size_t i = 0; i < sizeof kFields / sizeof kFields[0]; i++) {
        uint32_t w = 0;
        if (safe_guest_word(e, b + kFields[i].off, &w))
            LOGE("null+offset: %s = %#x", kFields[i].nm, w);
    }
    // Where does libunity keep this object? Scanning the module's data+bss for
    // the pointer names the global that holds it (a singleton) if there is one.
    for (int m = 0; m < e->nmods; m++) {
        emu_module *mo = &e->mods[m];
        if (!mo->used || !mo->span) continue;
        uint32_t lo = mo->base + (mo->span > 0x200000 ? mo->span - 0x200000 : 0);
        uint32_t hi = mo->base + mo->span;
        int hits = 0;
        for (uint32_t p = lo; p + 4 <= hi && hits < 8; p += 4) {
            uint32_t w = *(const uint32_t *)(uintptr_t)p;
            if (w != b && w != b + 0x38e8) continue;
            LOGE("null+offset: %s data+%#x holds %s %#x", mo->path, p - mo->base,
                 w == b ? "the object" : "the field address", w);
            hits++;
        }
    }
}

static void hook_unmapped(uc_engine *uc, uc_mem_type type, uint64_t address,
                          int size, int64_t value, void *user) {
    emu_cpu *c = (emu_cpu *)user;
    emu *e = c->e;
    (void)value;
    uint32_t pc = 0;
    uc_reg_read(uc, UC_ARM_REG_PC, &pc);
    if (c->is_temp) {
        uint32_t sp = 0, lr = 0, r0 = 0, r1 = 0, r2 = 0, r3 = 0, r4 = 0, r12 = 0;
        uint32_t w1 = 0, w2 = 0;
        uc_reg_read(uc, UC_ARM_REG_SP, &sp);
        uc_reg_read(uc, UC_ARM_REG_LR, &lr);
        uc_reg_read(uc, UC_ARM_REG_R0, &r0);
        uc_reg_read(uc, UC_ARM_REG_R1, &r1);
        uc_reg_read(uc, UC_ARM_REG_R2, &r2);
        uc_reg_read(uc, UC_ARM_REG_R3, &r3);
        uc_reg_read(uc, UC_ARM_REG_R4, &r4);
        uc_reg_read(uc, UC_ARM_REG_R12, &r12);
        if (pc >= 8) {
            uc_mem_read(uc, (uint64_t)(pc - 8), &w2, 4);
            uc_mem_read(uc, (uint64_t)(pc - 4), &w1, 4);
        }
        temp_faults_++;
        if (temp_faults_ == 1)
            LOGE("delivery fault #1: temporary CPU (thread %u) %s at %#llx "
                 "(size %d) pc=%#x sp=%#x lr=%#x | pc-8=%08x pc-4=%08x | "
                 "r0=%#x r1=%#x r2=%#x r3=%#x r4=%#x r12=%#x - callback stopped",
                 c->id, type == UC_MEM_WRITE_UNMAPPED ? "write" : "read",
                 (unsigned long long)address, size, pc, sp, lr, w2, w1,
                 r0, r1, r2, r3, r4, r12);
        c->stop = 1;
        return;
    }
    const char *where = "";
    if (pc >= EMU_THUNK_BASE && pc < EMU_THUNK_BASE + EMU_THUNK_SIZE) {
        uint32_t slot = (pc - EMU_THUNK_BASE) / THUNK_SLOT;
        if (slot < e->thunks.count) where = e->thunks.entries[slot].name;
        LOGE("unmapped %s at %#llx (size %d) pc=%#x in thunk \"%s\" (slot %u)",
             type == UC_MEM_WRITE_UNMAPPED ? "write" : "read",
             (unsigned long long)address, size, pc, where, slot);
        c->stop = 1;
        return;
    }
    LOGE("unmapped %s at %#llx (size %d) pc=%#x",
         type == UC_MEM_WRITE_UNMAPPED ? "write" : "read",
         (unsigned long long)address, size, pc);
    // Round 98: the resume at libmono+0x10efb4 is immediately preceded by this
    // read at 0 from libunity+0x121a74. Its caller chain and arguments say which
    // guest access it is, i.e. whether the faulting frame was already broken
    // before the resume or only after it.
    if (address == 0 && type == UC_MEM_READ_UNMAPPED) {
        // Round 100: this is the one report the block probe was armed for, so
        // name the instruction it last saw and remove the hook. If nothing of
        // the block ran, say that too: then the reported pc is not the fault.
        if (probe_block_armed_) {
            char b3[112];
            if (probe_block_hits_)
                LOGE("blockprobe: the read at 0 follows instruction #%d pc=%#x "
                     "[%s] word=%08x (one shot; disarmed)",
                     probe_block_hits_, probe_block_last_pc_,
                     describe_addr(e, probe_block_last_pc_, b3, sizeof b3),
                     probe_block_last_word_);
            else
                LOGE("blockprobe: the read at 0 happened before any instruction "
                     "of the probed block ran (reported pc=%#x); disarmed", pc);
            probe_block_armed_ = 0;
            probe_block_done_ = 1;
            if (probe_block_uc_) uc_hook_del(probe_block_uc_, probe_block_hook_);
            probe_block_hook_ = 0;
        }
        uint32_t r0 = 0, r1 = 0, r2 = 0, r3 = 0, r11 = 0, sp = 0, lr = 0;
        uc_reg_read(uc, UC_ARM_REG_R0, &r0);
        uc_reg_read(uc, UC_ARM_REG_R1, &r1);
        uc_reg_read(uc, UC_ARM_REG_R2, &r2);
        uc_reg_read(uc, UC_ARM_REG_R3, &r3);
        uc_reg_read(uc, UC_ARM_REG_R11, &r11);
        uc_reg_read(uc, UC_ARM_REG_SP, &sp);
        uc_reg_read(uc, UC_ARM_REG_LR, &lr);
        char b1[112], b2[112];
        LOGE("unmapped-0 context: thread %u pc=%#x [%s] lr=%#x [%s] sp=%#x r11=%#x "
             "r0=%#x r1=%#x r2=%#x r3=%#x",
             c->id, pc, describe_addr(e, pc, b1, sizeof b1), lr,
             describe_addr(e, lr, b2, sizeof b2), sp, r11, r0, r1, r2, r3);
        emu_stack_chain(e, sp, "unmapped-0");
        // Round 101: the provenance of the address that was read, and every
        // write the watch saw (or that it saw none at all).
        heapwhere_report(e);
        site_sample_report();
        manager_report(e);
        if (armhost_copylog_hi)
            LOGE("copylog: %llu host copies during the run, %llu overlapped "
                 "[%#x, %#x)%s",
                 (unsigned long long)armhost_copy_total_,
                 (unsigned long long)armhost_copy_hits_, armhost_copylog_lo,
                 armhost_copylog_hi,
                 armhost_copy_hits_ ? "" : " (no host copy touched the range)");
        if (watch_addr_)
            LOGE("watch: %d writes to %#x during the run, %d of them non-zero%s",
                 watch_hits_, watch_addr_, watch_nonzero_,
                 watch_hits_ ? "" : " (the watched word was never written)");
        if (watch_addr_)
            LOGE("watch coverage: %llu temp CPUs created, %llu had the watch "
                 "hook, %llu armed late, %d stores seen from a temp CPU",
                 (unsigned long long)temp_cpus_created_,
                 (unsigned long long)temp_cpus_watched_,
                 (unsigned long long)temp_cpus_late_armed_, watch_temp_hits_);
        if (codeprobe_off_)
            LOGE("codeprobe: %d instructions traced (active=%d done=%d cpu=%u)",
                 codeprobe_hits_, codeprobe_active_, codeprobe_done_,
                 codeprobe_cpu_id_);
        if (arenawatch_hi_)
            LOGE("arenawatch: %d store(s) into [%#x, %#x) | window open=%d, "
                 "%d CPU(s) armed, all-cpu=%d%s",
                 arenawatch_hits_, arenawatch_lo_, arenawatch_hi_,
                 arena_window_, arenawatch_cpus_, arena_all_,
                 arenawatch_hits_ ? ""
                                  : " (no CPU store into the block in the "
                                    "armed window)");
    }
    if (address && address < 0x1000 && type == UC_MEM_READ_UNMAPPED)
        null_offset_report(e, uc, address);
    dump_hist(c, 8);
    // Round 150: deliver the guest's SIGSEGV before giving up on the thread.
    // This is what a kernel does for a normal guest access to guest memory, and
    // it is the only path by which Mono can raise NullReferenceException. When
    // the handler redirected the thread the faulting engine is already set to the
    // handler's context and the run loop resumes there, so the fault is not an
    // error at all.
    if (guest_sigsegv_deliver(e, c, uc, type, address, size)) return;
    // Survey mode: rather than abort the frame at its first bad pointer, map a
    // zero page and let it continue. Every fault is logged, so the whole list of
    // what breaks in one frame becomes visible instead of only the first item.
    // Only for diagnosis - a zero page makes the guest read zeros, not truth.
    if (softfault_ && soft_pages_ < 96) {
        uint64_t page = address & ~0xFFFull;
        if (uc_mem_map(uc, page, 0x1000, UC_PROT_ALL) == UC_ERR_OK) {
            soft_pages_++;
            char b3[112];
            LOGE("soft fault %d: zero page at %#llx for pc=%#x [%s]",
                 soft_pages_, (unsigned long long)page, pc,
                 describe_addr(c->e, pc, b3, sizeof b3));
            return;
        }
    }
    c->stop = 1;
}

// Guest `svc`: emulate the syscall and continue after it. Unicorn stops the
// emulation when an interrupt is reported, so the restart is left to the loop in
// emu_call_cpu (resume_pending).
static void hook_intr(uc_engine *uc, uint32_t intno, void *user) {
    emu_cpu *c = (emu_cpu *)user;
    uint32_t pc = 0, insn = 0, nr = 0, r0 = 0, r1 = 0, r2 = 0;
    uc_reg_read(uc, UC_ARM_REG_PC, &pc);
    memcpy(&insn, (const void *)(uintptr_t)(pc & ~3u), 4);
    uc_reg_read(uc, UC_ARM_REG_R7, &nr);
    uc_reg_read(uc, UC_ARM_REG_R0, &r0);
    uc_reg_read(uc, UC_ARM_REG_R1, &r1);
    uc_reg_read(uc, UC_ARM_REG_R2, &r2);
    uint32_t next = ((insn & 0x0FFFFFFFu) == 0x0F000000u) ? pc + 4 : pc;
    switch (nr) {
    case 0x0f0005u: {                       // __ARM_NR_set_tls
        uint32_t tls = r0;
        uc_reg_write(uc, UC_ARM_REG_C13_C0_3, &tls);
        LOGE("svc: set_tls(%#x)", tls);
        break;
    }
    case 0x0f0002u:                          // __ARM_NR_cacheflush
    {
        // A cacheflush whose frame pointer is zero was made from a leaf (or by a
        // tail call), and resuming at pc + 4 then runs whatever follows it - at
        // libmono+0x10efb4 that is another function's epilogue, `sub sp,r11,#8`
        // with r11 == 0, which faults on 0xfffffff8. Log enough to tell the two
        // cases apart, and do not resume past a frame that does not exist.
        uint32_t sp = 0, lr = 0, fp = 0;
        uc_reg_read(uc, UC_ARM_REG_SP, &sp);
        uc_reg_read(uc, UC_ARM_REG_LR, &lr);
        uc_reg_read(uc, UC_ARM_REG_R11, &fp);
        LOGE("svc: cacheflush(%#x, %#x) pc=%#x sp=%#x lr=%#x fp=%#x cpu=%u uc=%p "
             "depth=%d", r0, r1, pc, sp, lr, fp, c->id, (void *)uc, c->exec_n);
        // Round 144: record the range, so an INSN_INVALID can say whether the page
        // it faulted on was ever covered by a flush.
        flush_note(r0, r1, pc, (int)c->id);
        // Round 143: the request names *this* engine. It used to be a global, so a
        // cacheflush here could be flushed away by another thread's run loop and
        // this engine would keep executing translations of the bytes Mono had just
        // overwritten.
        c->tb_flush_needed = 1;
        if (!fp) {
            LOGE("svc: leaf frame (fp=0); not resuming past the svc");
            if (c) c->stop = 1;
            uint32_t out = 0x80010000u;      // sentinel: end the guest call
            uc_reg_write(uc, UC_ARM_REG_PC, &out);
            return;
        }
        break;
    }
        c->tb_flush_needed = 1;
        break;
    case 224: case 20: {                     // gettid / getpid
        uint32_t v = (nr == 224) ? (uint32_t)gettid() : (uint32_t)getpid();
        uc_reg_write(uc, UC_ARM_REG_R0, &v);
        break;
    }
    default:
        LOGE("svc: unhandled syscall %u (%#x) r0=%#x intno=%u", nr, nr, r0, intno);
        break;
    }
    uc_reg_write(uc, UC_ARM_REG_PC, &next);
    c->resume_pending = 1;
    c->resume_pc = next;
    c->resume_gen = c->run_gen;      // round 99: the run this request belongs to
    c->resume_why = (nr == 0x0f0002u) ? "interrupt hook, svc cacheflush"
                                      : "interrupt hook, other svc";
    c->tb_flush_needed = 1;
    c->stop = 0;
}

// Provided by hostlibc.c: the guest's registered handler for a signal.
int host_sig_handler(int sig, uint32_t *handler, uint32_t *flags);

static void deliver_signal(emu *e, emu_cpu *c, int sig, const uint32_t *regs);

// A signal for a guest thread that is *not* currently in the emulator (a Java
// thread that entered the guest through a JNI trampoline and has since returned,
// or a guest thread parked between calls) can never reach a block boundary, so
// the collector would wait for it for ever. Such a thread is acknowledged
// directly: its handler runs here, synchronously, with its saved context.
//
// Round 122: only for a target that genuinely cannot poll. A thread in the guest
// reaches a block boundary, and a thread inside a host call wakes every 20 ms and
// delivers pending signals itself (round 118); delivering synchronously to either
// made the collector run guest code that never returns and deadlock inside its own
// tkill (round 121).
static uint64_t sig_queued_, sig_boundary_, sig_wakeup_, sig_sync_;
static uint64_t sig_nested_, sig_depth_overflow_, sig24_seen_, sig24_logged_;
static uint64_t sig_fallback_;
// Round 125: host-call wakeups that saw a pending signal and therefore ended
// their wait so the guest could reach a block boundary (a tick count, not a count
// of EINTR returns).
static uint64_t sig_pending_ticks_;
// Round 148: sends that reached a thread which can never run guest code again
// (answered ESRCH, so GC_suspend_all does not count them and the collection can
// finish) and sends queued for a parked-but-live thread instead of being run on
// the delivering thread.
static uint64_t sig_gone_, sig_parked_queued_;
// Round 157: a signal sent to a CPU that is inside uc_emu_start at this very
// moment. Every sender is a guest thunk and the execution lock admits one engine
// at a time, so a signal that arrives while the target is *executing guest code*
// (in_emu and not in a host call) is the case the per-block hook used to cover; it
// is counted rather than assumed. A target blocked in a host call is the common
// case and is delivered at that call's return (or from the wait itself).
static uint64_t sig_running_, sig_running_temp_, sig_inhost_;
static int sig_sync_danger_logged_, sig_depth_logged_, sig_gone_logged_,
           sig_parked_logged_, sig_inplace_logged_;

// Round 126: sigsuspend() is the one host call a *guest* signal has to be able to
// interrupt, so its accounting is kept where hook_signal() can also see it: a
// suspension that ends for a pending signal only counts as a delivery when the
// block boundary then actually delivers that signal (susp_deliveries_).
uint64_t susp_calls_, susp_sleeps_, susp_wakes_, susp_blocked_, susp_deliveries_;
int susp_live_;
int64_t susp_max_ms_, susp_total_ms_;
uint32_t susp_mask_;

// Round 124: the same resolution as before, but every step that decides where a
// signal goes is now reported to the caller, so the tkill log can say which CPU
// a tid resolved to and what happened to the signal. A tkill that returns 0
// without reaching a CPU is the shape that leaves GC_stop_world waiting for an
// ack that can never be posted.
static int host_task_exists(unsigned tid);
int host_sig_pending_traced(uint32_t thread_id, int sig, host_sig_trace *t) {
    emu *e = armhost_cpu ? armhost_cpu->e : 0;
    if (t) {
        t->cpu_id = -1;
        t->via_cpu_id = -1;
        t->cpu_guest_tid = 0;
        t->match = "none";
        t->disp = "rejected";
    }
    if (!e || sig <= 0 || sig >= 64) return 0;
    // Round 122: since round 121 the guest's thread ids are host tids (that is
    // what pthread_self returns), so a tid must be matched against guest_tid, not
    // against the small CPU slot number. With the slot mapping every tkill landed
    // on the caller, i.e. the collector suspended itself and deadlocked (log220).
    emu_cpu *c = 0;
    const char *match = "none";
    for (int i = 0; i < EMU_MAX_THREADS && !c; i++) {
        emu_cpu *x = e->cpus[i];
        if (x && x->guest_tid == thread_id) {
            c = x;
            match = "guest_tid";
        }
    }
    if (!c && e->main_cpu.guest_tid == thread_id) {
        c = &e->main_cpu;
        match = "main";
    }
    if (!c && thread_id <= 1) {
        c = &e->main_cpu;
        match = "tid<=1";
    }
    if (!c && thread_id <= EMU_MAX_THREADS) {
        c = emu_cpu_by_id(e, thread_id);
        if (c) match = "slot";
    }
    if (!c) {
        c = armhost_cpu;
        match = "fallback(caller)";
    }
    if (!c) return 0;
    if (!strcmp(match, "fallback(caller)")) sig_fallback_++;
    if (t) {
        t->cpu_id = (int)c->id;
        t->cpu_guest_tid = c->guest_tid;
        t->match = match;
    }
    if (sig == 24) sig24_seen_++;
    // Round 157: does this signal reach a CPU that is executing *guest code* right
    // now? (Sending to one's own CPU is not that case - the sender is the running
    // engine, and it will see the bit at its own next boundary. A target blocked
    // in a host call is counted separately: that call's return delivers it.)
    if (c != armhost_cpu && c->exec_n > 0) {
        if (c->in_host) sig_inhost_++;
        else if (c->is_temp) sig_running_temp_++;
        else sig_running_++;
    }
    // Round 148: a thread that has taken its exit path can never run guest code
    // again, so it can neither take a queued signal nor run a handler on the
    // delivering thread's stack. Answering such a tkill with success is exactly
    // what deadlocked round 147: the collector ran the suspend handler on its own
    // stack, the handler posted its ack and then waited in sigsuspend for the
    // SIGXCPU that only the collector - now inside the delivery - could ever send.
    //
    // The kernel's answer for a dead tid is ESRCH, and Mono's GC_suspend_all
    // decrements its ack count for exactly EPERM/ESRCH/EINVAL
    // (libmono+0x2c362c, handoff/GC_STOP_WORLD_ANALYSIS.md section 2), so ESRCH
    // makes the collection finish instead of waiting for an acknowledgement that
    // cannot exist. `exiting` covers the window between the emulator stopping and
    // the host thread disappearing - the window round 147 was hit in.
    if (c != armhost_cpu && (c->exited || c->exiting || !c->uc)) {
        sig_gone_++;
        if (t) {
            t->via_cpu_id = -1;
            t->disp = "gone(ESRCH)";
        }
        if (sig_gone_logged_ < 8) {
            sig_gone_logged_++;
            char b[112];
            LOGE("tkill for thread %u (tid=%u, signal %d) answered ESRCH: the thread "
                 "%s, its host thread is %s (last host call %s, pc=%#x [%s]) and it "
                 "can never acknowledge a suspend",
                 c->id, c->guest_tid, sig,
                 c->exited ? "has exited"
                           : (c->exiting ? "is exiting" : "has no engine"),
                 host_task_exists(c->guest_tid) ? "still listed" : "gone",
                 (c->hist_i > 0 && c->hist[(c->hist_i - 1) & 15].name)
                     ? c->hist[(c->hist_i - 1) & 15].name
                     : "none",
                 c->pc, describe_addr(e, c->pc, b, sizeof b));
        }
        return 0;
    }
    // Round 123: a delivery is already running this thread's handler on a temp
    // CPU. The resume (SIGXCPU) must be queued on *that* CPU, or nothing can
    // deliver it into the nested handler - the temp CPU runs the handler and the
    // target's own CPU struct is not executing. Round 127: depth must be exactly
    // 1 - depth 0 means no delivery is live on this CPU, so delivery_temp (whose
    // temporary CPU has been freed) must not be used.
    if (c->delivery_temp && c->delivery_depth == 1) {
        sig_nested_++;
        if (t) {
            t->via_cpu_id = (int)c->delivery_temp->id;
            t->disp = "nested";
        }
        if (sig == 24 && sig24_logged_ < 32) {
            sig24_logged_++;
            LOGE("SIGXCPU for thread %u tid=%u -> nested delivery CPU %u",
                 c->id, c->guest_tid, c->delivery_temp->id);
        }
        __sync_fetch_and_or(&c->delivery_temp->pending_sig, 1ull << sig);
        return 1;
    }
    if (c->delivery_depth >= 2) {
        sig_depth_overflow_++;
        if (t) {
            t->via_cpu_id = (int)c->id;
            t->disp = "depth2-queued";
        }
        if (!sig_depth_logged_) {
            sig_depth_logged_ = 1;
            LOGE("delivery depth 2 exceeded for thread %u (signal %d): queued on "
                 "the thread instead of nesting again",
                 c->id, sig);
        }
        sig_queued_++;
        __sync_fetch_and_or(&c->pending_sig, 1ull << sig);
        return 1;
    }
    if (c != armhost_cpu && !c->in_emu && !c->in_host) {
        // Round 148: the round-121 shape, decided instead of attempted. A parked
        // thread's handler suspends in sigsuspend until the *resume* signal
        // arrives, and that signal is sent by the collector - i.e. by the very
        // guest call the delivering thread is inside. Running the handler here can
        // therefore only wait for something this thread itself has to send, which
        // is the round-147 freeze. The target is alive (a dead one never gets here,
        // see the ESRCH branch above), so queue the signal: it takes it at its next
        // block boundary (hook_signal) or host-call wakeup (rounds 118/125).
        if (armhost_cpu && armhost_cpu->in_emu) {
            sig_parked_queued_++;
            if (t) {
                t->via_cpu_id = (int)c->id;
                t->disp = "queued(parked)";
            }
            if (sig_parked_logged_ < 8) {
                sig_parked_logged_++;
                char b[112];
                LOGE("parked thread %u (tid=%u, signal %d) while the sender thread %u "
                     "is inside a guest call: queued on the target instead of the "
                     "round-121 synchronous delivery (last host call %s, pc=%#x [%s], "
                     "sp=%#x)",
                     c->id, c->guest_tid, sig, armhost_cpu->id,
                     (c->hist_i > 0 && c->hist[(c->hist_i - 1) & 15].name)
                         ? c->hist[(c->hist_i - 1) & 15].name
                         : "none",
                     c->pc, describe_addr(e, c->pc, b, sizeof b), c->sp);
            }
            __sync_fetch_and_or(&c->pending_sig, 1ull << sig);
            return 1;
        }
        uint32_t regs[17];
        memset(regs, 0, sizeof regs);
        regs[13] = c->sp;
        regs[14] = c->lr;
        regs[15] = c->pc;
        sig_sync_++;
        if (t) {
            t->via_cpu_id = (int)c->id;
            t->disp = "sync";
        }
        // No guest call is being interrupted on the delivering thread, so this
        // delivery cannot stall a collector that the handler waits for. (The
        // round-121 shape is the branch above; it is refused, not attempted.)
        if (sig == 24 && sig24_logged_ < 32) {
            sig24_logged_++;
            LOGE("SIGXCPU for thread %u tid=%u -> synchronous delivery "
                 "(host-initiated; no guest call on the sender)",
                 c->id, c->guest_tid);
        }
        deliver_signal(e, c, sig, regs);
        return 1;
    }
    sig_queued_++;
    if (t) {
        t->via_cpu_id = (int)c->id;
        t->disp = "queued";
    }
    if (sig == 24 && sig24_logged_ < 32) {
        sig24_logged_++;
        LOGE("SIGXCPU for thread %u tid=%u -> queued (%s)", c->id, c->guest_tid,
             c->in_host ? "in a host call" : "in the guest");
    }
    __sync_fetch_and_or(&c->pending_sig, 1ull << sig);
    return 1;
}

int host_sig_pending(uint32_t thread_id, int sig) {
    return host_sig_pending_traced(thread_id, sig, 0);
}

void emu_sig_stats(uint64_t *v) {
    if (!v) return;
    v[0] = sig_queued_;
    v[1] = sig_boundary_;
    v[2] = sig_wakeup_;
    v[3] = sig_sync_;
    v[4] = sig_nested_;
    v[5] = sig_depth_overflow_;
    v[6] = sig24_seen_;
    v[7] = sig_fallback_;
    v[8] = sig_pending_ticks_;
    v[9] = sig_gone_;            // round 148: dead target, answered ESRCH
    v[10] = sig_parked_queued_;  // round 148: parked target, queued not delivered
}

// Round 120: the handler runs on a dedicated 64 KiB stack taken from the guest
// heap, so it is inside the arena every engine maps. The temp-stack slot
// arithmetic put it just below the thread-stack region and the handler faulted
// on its own frame there; the override below replaces that stack explicitly.
static _Thread_local uint32_t temp_stack_override_;
// Round 156: the temporary-call depth that override was set for. A delivery sets
// it immediately before its own emu_call_on_temp_cpu(), so only that call (and
// not a nested call made from inside the handler) may run on the delivery's
// stack.
static _Thread_local int temp_override_depth_ = -1;
// Nesting of temporary calls on this host thread (a delivery inside a bsearch
// inside a delivery). Kept next to the override because the override is scoped
// to a depth.
static _Thread_local int temp_call_depth_;
// Round 127: how many deliveries deep this host thread is, so the per-delivery
// stack log reports the nesting depth even though each level runs on its own
// temporary CPU (whose delivery_depth starts at zero).
static _Thread_local int delivery_nesting_;
// Round 120: honor the Thumb bit only for the delivered signal handler. Doing it
// for every temp-CPU call put a startup callback into Thumb mode by mistake and
// the guest flooded the log with svc 0 (3.3M lines in one capture).
static _Thread_local int temp_thumb_entry_;
// Round 121: a delivery must run with the *suspended* thread's context (identity,
// pthread-key values, TLS), not the delivering host thread's.
static _Thread_local emu_cpu *temp_context_from_;
static uint64_t deliveries_ran_, deliveries_ok_;
static int delivery_logged_;
static int temp_stack_logged_;
static int temp_block_logged_;

// --- round 125: a delivery must never hold the execution lock invisibly -------
// The handler runs on a temporary CPU while the delivering host thread holds the
// global execution lock, so a handler that waits for the collector keeps that
// lock for ever (round 124: `deliveries ok=0`, exec lock held 25 s by the
// delivery). This state lets a 100 ms watchdog name the holder, its guest tid and
// the guest pc the handler is spinning at instead of leaving the cycle invisible.
static volatile int delivery_live_;
static volatile uint32_t delivery_guest_tid_, delivery_handler_, delivery_pc_;
static volatile int64_t delivery_since_ms_;

int emu_in_delivery(void) { return delivery_live_ != 0; }
// Round 126: a delivery whose time is spent inside a legitimate sigsuspend (the
// lock is released there) is not the round-124 deadlock; the watchdog reports it
// separately and counts it here, for the dump line.
static int watchdog_suspended_;


// --- round 127: one signal stack per live delivery ---------------------------
// Round 126 gave every delivery the same 64 KiB signal stack, so a nested
// delivery (SIGXCPU arriving while Boehm's suspend handler is still live)
// descended into the outer handler's frame: the saved `me` slot at [fp-24]
// became a code address and the handler never observed signal==24. Each *live*
// delivery now gets a region of its own from a pool carved out of the guest
// heap, and a nested delivery skips the region its parent is still using.
#define DELIVERY_STACK_SIZE 0x10000u
#define DELIVERY_STACK_POOL 8
#define DELIVERY_STACK_MAX  32
static struct {
    uint32_t base, top;
    int used;
} delivery_stacks_[DELIVERY_STACK_MAX];
static int delivery_stack_count_;
static int delivery_stack_in_use_, delivery_stack_peak_, delivery_stack_exhausted_;
static pthread_mutex_t delivery_stack_lock_ = PTHREAD_MUTEX_INITIALIZER;

// Carve one more 64 KiB region from the guest heap. Caller holds
// delivery_stack_lock_.
static int delivery_stack_carve(emu *e) {
    if (delivery_stack_count_ >= DELIVERY_STACK_MAX) {
        LOGE("signal stack pool: at the %d-region limit (in-use=%d)",
             DELIVERY_STACK_MAX, delivery_stack_in_use_);
        return -1;
    }
    uint32_t p = emu_alloc(e, DELIVERY_STACK_SIZE);
    if (!p) {
        LOGE("signal stack pool: emu_alloc(%u KiB) failed (regions=%d, in-use=%d)",
             DELIVERY_STACK_SIZE >> 10, delivery_stack_count_,
             delivery_stack_in_use_);
        return -1;
    }
    int i = delivery_stack_count_++;
    delivery_stacks_[i].base = p;
    delivery_stacks_[i].top = (p + DELIVERY_STACK_SIZE) & ~7u;
    delivery_stacks_[i].used = 0;
    LOGE("signal stack pool: region %d = %#x..%#x (64 KiB from the guest heap, "
         "regions=%d)", i, delivery_stacks_[i].base, delivery_stacks_[i].top,
         delivery_stack_count_);
    return i;
}

// Hand out a free region, never `skip` (the parent delivery's region). The pool's
// eight regions are carved on first use; an exhausted pool allocates one more
// rather than reuse a region that a live handler is still running on.
static int delivery_stack_acquire(emu *e, int skip, uint32_t *base,
                                  uint32_t *top) {
    int idx = -1;
    pthread_mutex_lock(&delivery_stack_lock_);
    while (delivery_stack_count_ < DELIVERY_STACK_POOL &&
           delivery_stack_carve(e) >= 0) {
    }
    for (int i = 0; i < delivery_stack_count_; i++) {
        if (i != skip && !delivery_stacks_[i].used) {
            idx = i;
            break;
        }
    }
    if (idx < 0) {
        delivery_stack_exhausted_++;
        LOGE("signal stack pool exhausted: in-use=%d regions=%d; allocating one "
             "more instead of reusing a live region", delivery_stack_in_use_,
             delivery_stack_count_);
        idx = delivery_stack_carve(e);
        if (idx < 0) {
            LOGE("signal stack pool: no region available (in-use=%d regions=%d); "
                 "this delivery falls back to the caller's temporary stack",
                 delivery_stack_in_use_, delivery_stack_count_);
            pthread_mutex_unlock(&delivery_stack_lock_);
            return -1;
        }
    }
    delivery_stacks_[idx].used = 1;
    delivery_stack_in_use_++;
    if (delivery_stack_in_use_ > delivery_stack_peak_)
        delivery_stack_peak_ = delivery_stack_in_use_;
    if (base) *base = delivery_stacks_[idx].base;
    if (top) *top = delivery_stacks_[idx].top;
    pthread_mutex_unlock(&delivery_stack_lock_);
    return idx;
}

static void delivery_stack_release(int idx) {
    if (idx < 0) return;
    pthread_mutex_lock(&delivery_stack_lock_);
    if (idx < delivery_stack_count_ && delivery_stacks_[idx].used) {
        delivery_stacks_[idx].used = 0;
        delivery_stack_in_use_--;
    }
    pthread_mutex_unlock(&delivery_stack_lock_);
}

// Round 125: the owner fields must follow the lock through the suspend/resume
// cycle as well, or a delivery that starts at depth 1 (thread in guest code ->
// hook_signal -> temp CPU) is attributed to nobody and the watchdog is blind
// exactly during the deadlock it exists to expose.
static void exec_note_owner(uint32_t id, uint32_t pc);

// Build the 32-bit bionic ucontext_t (uc_flags, uc_link, stack_t, sigset_t,
// struct sigcontext) with the interrupted register set - Boehm's suspend handler
// reads pc/sp from it to scan the thread's stack - and run the guest handler on a
// temporary CPU. `regs` is r0..r12, sp, lr, pc, cpsr.
//
// Round 150: when `f` (a guest memory fault) is given, the frame also carries a
// siginfo_t just below the ucontext - the way a kernel's signal frame does - and
// the sigcontext is read back afterwards into `out_regs` (17 words, same order),
// because a SIGSEGV handler is allowed to redirect the interrupted thread.
// Returns 1 when the handler ran to completion, 0 when it could not be delivered
// or faulted itself.
static int deliver_signal_ctx(emu *e, emu_cpu *c, int sig, const uint32_t *regs,
                              const emu_guest_fault *f, uint32_t *out_regs) {
    uint32_t h = 0, flags = 0;
    if (!host_sig_handler(sig, &h, &flags)) {
        LOGE("signal %d: no handler installed", sig);
        return 0;
    }
    if (h <= 1) {
        LOGE("signal %d: %s", sig, h ? "ignored" : "default action");
        return 0;
    }
    uint32_t arena_hi = EMU_ARENA_BASE + e->arena_size;
    // Round 150: the frame's real size. ARM32 bionic's ucontext_t is
    // {uc_flags, uc_link, stack_t uc_stack, mcontext_t uc_mcontext,
    //  sigset_t uc_sigmask, 120 bytes of padding, uc_regspace[128]} - 744 bytes -
    // and the kernel's ARM struct ucontext puts uc_mcontext *before* uc_sigmask.
    // Until this round the sigcontext was written at offset 28, i.e. 8 bytes too
    // high (and the whole frame was only 0x100 bytes). Every handler therefore
    // read zeroes for arm_pc/arm_sp: Boehm's suspend handler tolerated it, but
    // mono_handle_native_sigsegv read ip=0, found no JIT info for it, and
    // returned without doing anything - which is exactly what the first
    // measurement of this round showed.
    uint32_t ucp = (regs[13] - EMU_SIGFRAME_SIZE) & ~7u;
    if (!ucp || ucp + EMU_SIGFRAME_SIZE > arena_hi || ucp < EMU_ARENA_BASE) {
        LOGE("signal %d: no stack space for the ucontext (sp=%#x)", sig, regs[13]);
        return 0;
    }
    // Round 150: the siginfo a SA_SIGINFO handler reads. bionic's 32-bit
    // siginfo_t puts si_signo at 0, si_errno at 4, si_code at 8 and si_addr at
    // 12; Mono's handler decides from si_code/si_addr whether the fault is a
    // managed null reference, so these four words have to be true.
    uint32_t sip = 0;
    if (f) {
        sip = (ucp - 0x90u) & ~7u;
        if (sip < EMU_ARENA_BASE || sip + 0x80u > arena_hi) {
            LOGE("signal %d: no stack space for the siginfo (sp=%#x)", sig, regs[13]);
            return 0;
        }
        uint32_t *si = (uint32_t *)(uintptr_t)sip;
        memset(si, 0, 0x80);
        si[0] = (uint32_t)sig;                  // si_signo
        si[1] = 0;                              // si_errno
        si[2] = f->prot ? 2u : 1u;              // SEGV_ACCERR / SEGV_MAPERR
        si[3] = f->addr;                        // si_addr
    }
    uint32_t *w = (uint32_t *)(uintptr_t)ucp;
    memset(w, 0, EMU_SIGFRAME_SIZE);
    // uc_stack (offset 8): no alternate signal stack is emulated, so SS_DISABLE.
    w[3] = 2u;
    uint32_t *sc = w + 5;                 // sigcontext (mcontext) at offset 20
    for (int i = 0; i <= 10; i++) sc[3 + i] = regs[i];
    sc[14] = regs[11];                    // arm_fp
    sc[15] = regs[12];                    // arm_ip
    sc[16] = regs[13];                    // arm_sp
    sc[17] = regs[14];                    // arm_lr
    sc[18] = regs[15];                    // arm_pc
    sc[19] = regs[16];                    // arm_cpsr
    sc[20] = f ? f->addr : 0;             // fault_address
    uint32_t a[3] = { (uint32_t)sig, sip, ucp };
    if (f)
        LOGE("signal %d -> guest handler %#x (pc=%#x sp=%#x flags=%#x "
             "entry_thumb=%d) siginfo=%#x si_code=%d si_addr=%#x ucontext=%#x",
             sig, h, regs[15], regs[13], flags, (h & 1) != 0, sip,
             f->prot ? 2 : 1, f->addr, ucp);
    else
        LOGE("signal %d -> guest handler %#x (pc=%#x sp=%#x flags=%#x "
             "entry_thumb=%d)", sig, h, regs[15], regs[13], flags, (h & 1) != 0);
    // Round 127: this delivery gets a signal-stack region of its own, never the
    // one its parent (the handler it interrupted) is still running on.
    int depth = ++delivery_nesting_;
    int parent = c->delivery_stack;
    uint32_t region_base = 0, region_top = 0;
    int region = delivery_stack_acquire(e, parent, &region_base, &region_top);
    uint32_t prev_override = temp_stack_override_;
    // Round 135: a depth-1 delivery (the one that interrupts a real thread -
    // Boehm's suspend handler) runs on the interrupted thread's *own* stack, just
    // below the interrupted sp, the way a kernel signal frame does. This is not
    // stack hygiene: GC_suspend_handler stores its own frame address in
    // me->stop_info.stack_ptr (GC_thread+0x14), and GC_push_all_stacks later scans
    // [stack_ptr, stack_end) word by word. With the handler on the 64 KiB delivery
    // region carved from the guest heap, that range ran from ~0x865ad3e0 (heap) to
    // the thread's stack top ~0xbc200000 - about 900 MiB - which is the 13,470 ms
    // stop-the-world stall of round 134. Inside the thread's own stack the same
    // scan is a few KiB and still covers every live frame (they are above sp).
    // Nested deliveries (depth >= 2) keep the pool region: round 127 proved a
    // nested handler must not descend into its parent's frame.
    uint32_t handler_top = region >= 0 ? region_top : prev_override;
    int own_stack = 0;
    if (depth == 1 && c && !c->is_temp && c != &e->main_cpu && c->stack_base) {
        uint32_t floor = c->stack_base - EMU_THREAD_SIZE + 0x2000u;
        if (regs[13] > floor && regs[13] <= c->stack_base) {
            handler_top = (regs[13] - 0x800u) & ~7u;
            own_stack = 1;
        }
    }
    if (region >= 0) {
        LOGE("delivery stack: region %d base=%#x top=%#x depth=%d parent=%d "
             "in-use=%d peak=%d | handler top=%#x (%s) interrupted sp=%#x",
             region, region_base, region_top, depth, parent,
             delivery_stack_in_use_, delivery_stack_peak_, handler_top,
             own_stack ? "thread's own stack" : "delivery region", regs[13]);
    } else {
        LOGE("delivery stack: none available (depth=%d parent=%d); this delivery "
             "uses the caller's temporary stack", depth, parent);
    }
    uint64_t faults_before = temp_faults_;
    deliveries_ran_++;
    // Round 125: record what this delivery is and what it interrupted; it stays
    // live until the handler returns, so the lock watchdog can name it.
    __sync_add_and_fetch(&delivery_live_, 1);
    delivery_guest_tid_ = c->guest_tid;
    delivery_handler_ = h;
    delivery_pc_ = h;
    delivery_since_ms_ = now_ms();
    // The delivery is what holds the execution lock from this instant on (it
    // starts at depth 1 when the target is in guest code, and at depth 2 when it
    // is nested). Attribute it, so the dump and the watchdog name the handler
    // rather than a stale earlier holder.
    exec_note_owner(c->id, regs[15]);
    if (c->in_host && c->hist_i > 0) {
        static int host_call_logged;
        if (host_call_logged < 8) {
            host_call_logged++;
            const char *nm = c->hist[(c->hist_i - 1) & 15].name;
            LOGE("delivery start: guest_tid=%u thread %u handler=%#x interrupted "
                 "host call %s (thunk pc=%#x lr=%#x)",
                 c->guest_tid, c->id, h, nm ? nm : "?", c->pc, c->lr);
        }
    }
    // Round 121: the handler must see the suspended thread's identity and
    // pthread-key values, not the delivering host thread's. Round 127: save the
    // outer delivery's context, not just clear it - a nested delivery overrides
    // this thread-local, and the outer emu_call_on_temp_cpu() still has to clear
    // *its* CPU's delivery_temp when the outer handler returns.
    emu_cpu *prev_context = temp_context_from_;
    temp_context_from_ = c;
    // Round 156: the override is for this delivery's own call only (see
    // temp_override_depth_), and is restored with the outer delivery's on return.
    int prev_override_depth = temp_override_depth_;
    temp_stack_override_ = handler_top;
    temp_override_depth_ = temp_call_depth_;
    temp_thumb_entry_ = 1;
    c->delivery_depth++;
    c->delivery_stack = region >= 0 ? region : parent;
    // Round 150 diagnostic: trace two deliveries - one known-good (Boehm's SIGPWR,
    // which does reach its handler) and the SIGSEGV one - so one capture carries
    // both the working chain and the one that does nothing, from the same code.
    // One shot per signal: SIGPWR is delivered 34 times and would eat the budget.
    if (sigtrace_wanted() &&
        ((sig == 11 && !sigtrace_sgv_done_) || (sig == 30 && !sigtrace_pw_done_))) {
        if (sig == 11) sigtrace_sgv_done_ = 1; else sigtrace_pw_done_ = 1;
        sigtrace_arm_ = 1;
    }
    emu_call_on_temp_cpu(e, h, a, 3);
    sigtrace_arm_ = 0;
    c->delivery_stack = parent;
    c->delivery_depth--;
    __sync_sub_and_fetch(&delivery_live_, 1);
    temp_thumb_entry_ = 0;
    temp_context_from_ = prev_context;
    if (!delivery_logged_) {
        delivery_logged_ = 1;
        LOGE("delivery context: guest_tid=%u (thread %u) tls0=%#x tls1=%#x",
             c->guest_tid, c->id, c->tls_values[0], c->tls_values[1]);
    }
    int ok = (temp_faults_ == faults_before);
    if (ok) {
        deliveries_ok_++;
        LOGE("delivery completed: guest_tid=%u handler=%#x (ok=%llu/ran=%llu)%s",
             c->guest_tid, h, (unsigned long long)deliveries_ok_,
             (unsigned long long)deliveries_ran_,
             f ? " - a guest memory fault was turned into a guest signal" : "");
    } else if (f) {
        sigsegv_handler_faults_++;
        LOGE("sigsegv: the SIGSEGV handler %#x faulted itself (delivery faults "
             "%llu); the fault stays fatal", h,
             (unsigned long long)temp_faults_);
    }
    // Round 150: the handler may have rewritten the sigcontext (Mono points pc at
    // its throw stub and r0 at the exception object). Read it back so the run can
    // resume where the handler sent the thread - exactly what the kernel does when
    // a signal handler returns.
    if (f && ok && out_regs) {
        for (int i = 0; i <= 10; i++) out_regs[i] = sc[3 + i];
        out_regs[11] = sc[14];            // arm_fp
        out_regs[12] = sc[15];            // arm_ip
        out_regs[13] = sc[16];            // arm_sp
        out_regs[14] = sc[17];            // arm_lr
        out_regs[15] = sc[18];            // arm_pc
        out_regs[16] = sc[19];            // arm_cpsr
    }
    if (f) {
        // Round 150 diagnostic: every word the handler could have rewritten.
        LOGE("sigtrace: ucontext after handler: %08x %08x %08x %08x | %08x %08x "
             "%08x %08x | %08x %08x %08x %08x (uc_flags, uc_link, stack, "
             "sigcontext[0..3])",
             w[0], w[1], w[2], w[3], w[5], w[6], w[7], w[8], w[9], w[10], w[11],
             w[12]);
    }
    // Round 127: the resume handler (SIGXCPU) has returned by now; log the
    // signal field the suspend loop is about to read, before the interrupted
    // handler resumes. With the frame intact this is the value it polls.
    if (sig == 24)
        hostlibc_resume_probe(e, c->guest_tid, "after resume delivery");
    temp_stack_override_ = prev_override;
    temp_override_depth_ = prev_override_depth;
    delivery_stack_release(region);
    delivery_nesting_--;
    return ok;
}

// Every pre-round-150 caller (Boehm's suspend/resume signals, and any other
// guest signal delivered at a block boundary or in place) neither needs a
// siginfo nor a resumed context: those handlers return and the interrupted code
// continues unchanged.
static void deliver_signal(emu *e, emu_cpu *c, int sig, const uint32_t *regs) {
    (void)deliver_signal_ctx(e, c, sig, regs, 0, 0);
}

// Round 150 diagnostic: one traced instruction inside a delivered fault handler.
static void hook_sigtrace(uc_engine *uc, uint64_t address, uint32_t size,
                          void *user) {
    emu_cpu *c = (emu_cpu *)user;
    (void)size;
    if (!c || sigtrace_hits_ >= 140) return;
    uint32_t sp = 0, lr = 0, r0 = 0, r1 = 0, r2 = 0, r3 = 0, r4 = 0;
    uc_reg_read(uc, UC_ARM_REG_SP, &sp);
    uc_reg_read(uc, UC_ARM_REG_LR, &lr);
    uc_reg_read(uc, UC_ARM_REG_R0, &r0);
    uc_reg_read(uc, UC_ARM_REG_R1, &r1);
    uc_reg_read(uc, UC_ARM_REG_R2, &r2);
    uc_reg_read(uc, UC_ARM_REG_R3, &r3);
    uc_reg_read(uc, UC_ARM_REG_R4, &r4);
    char b[112];
    LOGE("sigtrace %llu: pc=%#x [%s] sp=%#x lr=%#x r0=%#x r1=%#x r2=%#x r3=%#x "
         "r4=%#x",
         (unsigned long long)sigtrace_hits_, (uint32_t)address,
         describe_addr(c->e, (uint32_t)address, b, sizeof b), sp, lr, r0, r1, r2, r3,
         r4);
    // The dispatcher is `lsls r3,sig,#2; ldr rX,[pc,#lit]; add rX,pc;
    // ldr r3,[rX,r3]; cmp r3,#0; beq ret; blx r3`. At the `cmp` the table base is
    // in r4 and the entry (signal 11) has already been loaded, so dump the whole
    // table: it says which signals have a real handler registered.
    if (sigtrace_hits_ == 7 && r4) {
        uint32_t tab[32];
        if (uc_mem_read(uc, r4, tab, sizeof tab) == UC_ERR_OK) {
            for (int k = 0; k < 32; k += 8)
                LOGE("sigtrace: table[%2d..%2d] at %#x = %08x %08x %08x %08x "
                     "%08x %08x %08x %08x",
                     k, k + 7, r4 + (uint32_t)k * 4u, tab[k], tab[k + 1], tab[k + 2],
                     tab[k + 3], tab[k + 4], tab[k + 5], tab[k + 6], tab[k + 7]);
        } else {
            LOGE("sigtrace: table at %#x is not readable through the engine", r4);
        }
    }
    sigtrace_hits_++;
}

static int sigtrace_wanted(void) {
    if (sigtrace_on_ < 0) {
        char prop[32] = "";
        __system_property_get("armhost.sigtrace", prop);
        sigtrace_on_ = prop[0] ? (atoi(prop) != 0) : 1;
    }
    return sigtrace_on_;
}

// Round 150: run the guest's SIGSEGV handler for a memory fault this thread took
// in guest code, the way a kernel does, and tell the run loop where the handler
// sent the thread. Returns 1 when the run must resume at c->fault_resume_pc, 0
// when the fault has to stay fatal (no handler, handler ignored/default, handler
// faulted, or handler returned without redirecting the thread).
static int guest_sigsegv_deliver(emu *e, emu_cpu *c, uc_engine *uc,
                                 uc_mem_type type, uint64_t address, int size) {
    if (sigsegv_off_ || !e || !c || c->is_temp || !uc) return 0;
    emu_guest_fault f;
    switch (type) {
    case UC_MEM_READ_UNMAPPED:
    case UC_MEM_FETCH_UNMAPPED:
        f.write = 0; f.prot = 0; break;
    case UC_MEM_WRITE_UNMAPPED:
        f.write = 1; f.prot = 0; break;
    case UC_MEM_READ_PROT:
    case UC_MEM_FETCH_PROT:
        f.write = 0; f.prot = 1; break;
    case UC_MEM_WRITE_PROT:
        f.write = 1; f.prot = 1; break;
    default:
        return 0;
    }
    uint32_t regs[17];
    memset(regs, 0, sizeof regs);
    for (int i = 0; i < 13; i++) uc_reg_read(uc, UC_ARM_REG_R0 + i, &regs[i]);
    uc_reg_read(uc, UC_ARM_REG_SP, &regs[13]);
    uc_reg_read(uc, UC_ARM_REG_LR, &regs[14]);
    uc_reg_read(uc, UC_ARM_REG_PC, &regs[15]);
    uc_reg_read(uc, UC_ARM_REG_CPSR, &regs[16]);
    // A fault whose pc is in the thunk table is one of *our* host calls, not a
    // guest access; the fatal path above has already named it.
    if (regs[15] >= EMU_THUNK_BASE && regs[15] < EMU_THUNK_BASE + EMU_THUNK_SIZE)
        return 0;
    uint32_t h = 0, flags = 0;
    if (!host_sig_handler(11, &h, &flags) || h <= 1) {
        if (!sigsegv_nohandler_logged_) {
            sigsegv_nohandler_logged_ = 1;
            LOGE("sigsegv: no guest handler recorded for signal 11 (handler=%#x); "
                 "the fault at %#llx (pc=%#x) stays a fatal cpu error", h,
                 (unsigned long long)address, regs[15]);
        }
        sigsegv_nohandler_++;
        return 0;
    }
    // A handler that faults on its own frame must not nest for ever: at most two
    // SIGSEGV deliveries may be live on one host thread (the outer one, and one
    // raised inside that handler).
    if (sigsegv_live_ >= 2) {
        if (!sigsegv_guard_logged_) {
            sigsegv_guard_logged_ = 1;
            LOGE("sigsegv: refusing a third nested SIGSEGV delivery on this host "
                 "thread (pc=%#x address=%#llx sp=%#x)", regs[15],
                 (unsigned long long)address, regs[13]);
        }
        sigsegv_guard_++;
        return 0;
    }
    // Livelock guard: the same instruction faulting from the same stack means the
    // handler keeps sending the thread back to the access that faults, which a
    // real kernel would spin on for ever.
    if (regs[15] == c->sigsegv_last_pc && regs[13] == c->sigsegv_last_sp) {
        if (++c->sigsegv_same > EMU_SIGSEGV_STREAK_MAX) {
            if (!sigsegv_guard_logged_) {
                sigsegv_guard_logged_ = 1;
                LOGE("sigsegv: %d consecutive SIGSEGVs at pc=%#x sp=%#x (si_addr="
                     "%#x); refusing the delivery so the fault is named instead of "
                     "spinning", c->sigsegv_same, regs[15], regs[13],
                     (unsigned)address);
            }
            sigsegv_guard_++;
            return 0;
        }
    } else {
        c->sigsegv_same = 0;
    }
    c->sigsegv_last_pc = regs[15];
    c->sigsegv_last_sp = regs[13];
    f.addr = (uint32_t)address;
    f.size = size;
    // Round 150: name the managed method once, before the first delivery. The JIT
    // info table has no entry for the tiny getter the null came out of, but this
    // at least names the method the faulting instruction belongs to.
    if (!sigsegv_name_done_) {
        sigsegv_name_done_ = 1;
        fault_name_method(c, regs[15], "sigsegv: pc");
    }
    if (sigsegv_log_budget_ > 0) {
        sigsegv_log_budget_--;
        char b1[112], b2[112];
        LOGE("sigsegv: delivering SIGSEGV si_addr=%#x (%s, size %d, %s) pc=%#x [%s] "
             "sp=%#x lr=%#x [%s] r0=%#x r1=%#x r2=%#x -> guest handler %#x%s "
             "(delivery #%llu)",
             (unsigned)address, f.write ? "write" : "read", size,
             f.prot ? "SEGV_ACCERR" : "SEGV_MAPERR", regs[15],
             describe_addr(e, regs[15], b1, sizeof b1), regs[13], regs[14],
             describe_addr(e, regs[14], b2, sizeof b2), regs[0], regs[1], regs[2],
             h, (flags & 4) ? " (SA_SIGINFO)" : "",
             (unsigned long long)(sigsegv_delivered_ + 1));
        // Round 263: bounded STACK SCAN instead of the fp chain (round 262 showed the
        // fp chain is unusable in Mono JIT code - the far bound was a stack address).
        // Read up to 64 words from the interrupted sp, never outside the validated
        // stack window, and name the first 6 values that describe_addr() resolves to a
        // code symbol. Everything stays bounded and validated.
        char b3[112], b4[112];
        uint32_t obj = regs[0];
        uint32_t sp = regs[13];
        int tid = (int)gettid();
        LOGE("sigsegv: fault tid=%d pc=%#x [%s] si_addr=%#x lr=%#x [%s]",
             tid, regs[15], describe_addr(e, regs[15], b3, sizeof b3),
             (unsigned)address, regs[14], describe_addr(e, regs[14], b4, sizeof b4));
        {
            int sp_ok = sp && !(sp & 3) && sp >= EMU_ARENA_BASE &&
                        (uint64_t)sp + 64 * 4 <= (uint64_t)EMU_ARENA_BASE + EMU_ARENA_SIZE;
            if (!sp_ok) {
                LOGE("sigsegv: stack scan skipped: sp=%#x is not inside the guest arena", sp);
            } else {
                int named = 0;
                // Round 291: name the call PATH, not just the leaf. For a libmono fault
                // scan further down the stack and print a family tag next to each frame, so
                // the runtime API the game called (reflection/type/class/array/jit) is
                // visible even when the leaf symbol is an unrelated local function.
                int limit = 64;
                int max_named = 6;
                if (strstr(b3, "mono") || strstr(b3, "libmono")) {

                    limit = 160;
                    max_named = 14;
                }
                for (int i = 0; i < limit && named < max_named; i++) {
                    uint32_t v = *(const uint32_t *)(uintptr_t)(sp + (uint32_t)i * 4);
                    if (v < 0x1000) continue;
                    const char *d = describe_addr(e, v, b4, sizeof b4);
                    if (strstr(d, ".so+") || strstr(d, "lib")) {
                        const char *fam = "other";
                        if (strstr(d, "mono_class_")) fam = "mono_class_*";
                        else if (strstr(d, "mono_type_")) fam = "mono_type_*";
                        else if (strstr(d, "mono_reflection_")) fam = "mono_reflection_*";
                        else if (strstr(d, "mono_array_")) fam = "mono_array_*";
                        else if (strstr(d, "mono_runtime_")) fam = "mono_runtime_*";
                        else if (strstr(d, "mono_jit_")) fam = "mono_jit_*";
                        else if (strstr(d, "mono_metadata_")) fam = "mono_metadata_*";
                        else if (strstr(d, "mono_object")) fam = "mono_object*";
                        else if (strstr(d, "mono_gc_")) fam = "mono_gc_*";
                        else if (strstr(d, "mono_")) fam = "mono_other";
                        else if (strstr(d, "libunity")) fam = "libunity";
                        LOGE("sigsegv: stack[%d] %#x -> %s  [%s]", i, v, d, fam);
                        // Round 292: for a mono_ldtoken frame, dump the caller's 16 spilled
                        // words (the token and MonoClass* usually sit there), plus the
                        // faulting instruction word at pc, to read the token value.
                        if (strstr(d, "mono_ldtoken")) {
                            const uint32_t *tw = (const uint32_t *)(uintptr_t)v;
                            LOGE("sigsegv: ldtoken-frame %#x words %08x %08x %08x %08x %08x %08x %08x %08x",
                                 v, tw[0], tw[1], tw[2], tw[3], tw[4], tw[5], tw[6], tw[7]);
                            LOGE("sigsegv: ldtoken-frame %#x words+8 %08x %08x %08x %08x %08x %08x %08x %08x",
                                 v, tw[8], tw[9], tw[10], tw[11], tw[12], tw[13], tw[14], tw[15]);
                            LOGE("sigsegv: faulting insn at %#x = %08x", regs[15],
                                 *(const uint32_t *)(uintptr_t)regs[15]);
                        }
                        named++;
                    }
                }
                if (!named) LOGE("sigsegv: stack scan found no code addresses in 64 words from sp=%#x", sp);
            }
        }
        // Round 264: r1 register dump (the metadata/class pointer the faulting lookup used),
        // plus r4..r10. Raw bytes and a location verdict only - no classifier.
        {
            uint32_t r1 = regs[1];
            int r1_in_arena = r1 >= EMU_ARENA_BASE &&
                              (uint64_t)r1 + 16 <= (uint64_t)EMU_ARENA_BASE + EMU_ARENA_SIZE;
            if (r1_in_arena) {
                const uint32_t *w = (const uint32_t *)(uintptr_t)r1;
                LOGE("sigsegv: faulting r1=%#x [%s] -> inside the guest arena; words %08x %08x %08x %08x",
                     r1, describe_addr(e, r1, b3, sizeof b3), w[0], w[1], w[2], w[3]);
            } else {
                LOGE("sigsegv: faulting r1=%#x [%s] -> outside the guest arena",
                     r1, describe_addr(e, r1, b3, sizeof b3));
            }
            LOGE("sigsegv: registers r4=%#x r5=%#x r6=%#x r7=%#x r8=%#x r9=%#x r10=%#x",
                 regs[4], regs[5], regs[6], regs[7], regs[8], regs[9], regs[10]);
            // Round 290: a fault inside mono_type_get_underlying_type (round 289, pc
            // libmono+0x14023c) is a type-handle problem, and the handle is usually in a
            // callee-saved register rather than r0. Dump the first words of every
            // callee-saved register that points into the arena, bounded and validated
            // the same way as the existing r0/r1 walker, so a valid MonoType with a bad
            // underlying-type field can be told apart from a garbage pointer.
            for (int ri = 4; ri <= 10; ri++) {
                uint32_t rv = regs[ri];
                if (rv < EMU_ARENA_BASE ||
                    (uint64_t)rv + 16 > (uint64_t)EMU_ARENA_BASE + EMU_ARENA_SIZE)
                    continue;
                const uint32_t *rw = (const uint32_t *)(uintptr_t)rv;
                LOGE("sigsegv: callee r%d=%#x [%s] -> words %08x %08x %08x %08x",
                     ri, rv, describe_addr(e, rv, b3, sizeof b3),
                     rw[0], rw[1], rw[2], rw[3]);
            }
        }
        {
            int in_arena = obj >= EMU_ARENA_BASE &&
                           (uint64_t)obj + 32 <= (uint64_t)EMU_ARENA_BASE + EMU_ARENA_SIZE;
            int near_stack = obj + 0x100000u > regs[13] && obj < regs[13] + 0x100000u;
            const char *where = in_arena
                ? (near_stack ? "guest arena, in the faulting thread's stack window"
                              : "guest arena (heap/heap-adjacent)")
                : "outside the guest arena and the stack window";
            if (in_arena) {
                const uint32_t *w = (const uint32_t *)(uintptr_t)obj;
                LOGE("sigsegv: faulting r0=%#x [%s] -> %s; words %08x %08x %08x %08x",
                     obj, describe_addr(e, obj, b3, sizeof b3), where,
                     w[0], w[1], w[2], w[3]);
            } else {
                LOGE("sigsegv: faulting r0=%#x [%s] -> %s",
                     obj, describe_addr(e, obj, b3, sizeof b3), where);
            }
        }
    }
    uint32_t out[17];
    memset(out, 0, sizeof out);
    sigsegv_live_++;
    sigsegv_delivered_++;
    int ok = deliver_signal_ctx(e, c, 11, regs, &f, out);
    sigsegv_live_--;
    if (!ok) {
        LOGE("sigsegv: VERDICT FATAL - the guest handler could not be delivered (fault stays fatal)");
        return 0;
    }
    int moved = (out[15] != regs[15]) || (out[13] != regs[13]) ||
                (out[16] != regs[16]) || (out[0] != regs[0]);
    if (!moved) {
        sigsegv_unmodified_++;
        LOGE("sigsegv: handler %#x returned without redirecting the thread "
             "(pc=%#x sp=%#x r0=%#x cpsr=%#x); nothing to resume, the fault stays "
             "fatal", h, out[15], out[13], out[0], out[16]);
        LOGE("sigsegv: VERDICT FATAL - the thread was not redirected");
        return 0;
    }
    LOGE("sigsegv: VERDICT CAUGHT - the guest handler redirected the thread to %#x (execution continues)",
         out[15]);
    if (sigsegv_resume_log_ > 0) {
        sigsegv_resume_log_--;
        char b1[112], b2[112];
        LOGE("sigsegv: handler redirected the thread: pc %#x [%s] -> %#x [%s], "
             "sp %#x -> %#x, r0 %#x -> %#x, cpsr %#x -> %#x (deliveries=%llu "
             "resumes=%llu)",
             regs[15], describe_addr(e, regs[15], b1, sizeof b1), out[15],
             describe_addr(e, out[15], b2, sizeof b2), regs[13], out[13], regs[0],
             out[0], regs[16], out[16],
             (unsigned long long)sigsegv_delivered_,
             (unsigned long long)(sigsegv_resumed_ + 1));
    }
    uint32_t new_pc = out[15];
    uint32_t cpsr = out[16];
    int thumb = (new_pc & 1) != 0;
    if (thumb) cpsr |= 0x20u; else cpsr &= ~0x20u;
    // Round 156: settle the mode *before* the banked registers are written, and
    // keep guest code in user mode. Unicorn's cpsr_write calls switch_mode() when
    // the mode bits change, and R13/R14 are banked per mode: writing CPSR after
    // SP/LR left the resumed thread running with the other bank's SP/LR (the
    // "sp does not belong to the code it is executing" shape of the recurring
    // UC_ERR_INSN_INVALID). A CPSR the handler took from a ucontext can carry
    // SVC mode (the ARM reset value 0x1d3), which is never right for guest code.
    {
        uint32_t mode = cpsr & 0x1fu;
        cpsr = (cpsr & ~0x1fu) | 0x10u;
        uc_reg_write(uc, UC_ARM_REG_CPSR, &cpsr);
        if (mode != 0x10u && entry_mode_logged_ < 8) {
            entry_mode_logged_++;
            LOGE("guest resume %#x on cpu %u (temp=%d): ucontext CPSR mode %#x, "
                 "resuming in user mode with %#x", new_pc, c->id, c->is_temp, mode,
                 cpsr);
        }
    }
    for (int i = 0; i < 13; i++) uc_reg_write(uc, UC_ARM_REG_R0 + i, &out[i]);
    uc_reg_write(uc, UC_ARM_REG_SP, &out[13]);
    uc_reg_write(uc, UC_ARM_REG_LR, &out[14]);
    {
        uint32_t pcv = new_pc & ~1u;
        uc_reg_write(uc, UC_ARM_REG_PC, &pcv);
    }
    // Unicorn is in the middle of a faulting instruction, so this run has to end;
    // `fault_resume` is what makes the run loop continue at the handler's pc
    // instead of reporting the fault as a dead thread.
    c->fault_resume = 1;
    c->fault_resume_pc = thumb ? (new_pc | 1u) : new_pc;
    c->stop = 1;
    sigsegv_resumed_++;
    return 1;
}

// Deliver pending guest signals at a block boundary: build the 32-bit bionic
// ucontext_t (uc_flags, uc_link, stack_t, sigset_t, struct sigcontext) with the
// *interrupted* register set - Boehm's suspend handler reads pc/sp from it to
// scan the thread's stack - and call the guest handler on a temporary CPU.
//
// Round 157: this body used to run from a UC_HOOK_BLOCK installed on every engine,
// i.e. one host call per translated block - 5.6 M/s in the login window. Priced by
// `armhost.blockbench` (same engine, same loops, hook on and off) that call costs
// 1.37 ns on a 2-instruction block and nothing measurable on a 32-instruction one,
// i.e. <=0.7% of a frame at 5.6 M blocks/s: the instrument says the hook is not the
// frame's cost (section 2 of handoff/rounds/157.md). It is now reached from
// the two block boundaries every guest thread passes anyway: the top of a run
// loop (before uc_emu_start, so "a signal that arrived while this CPU was not
// running") and the tail of a thunk dispatch (a host call returning to guest code,
// which is where Boehm's sigsuspend loop has to be interrupted). `delivery_pc` is
// the boundary's pc when the caller knows it (a run that has not started yet);
// 0 means "read it from the engine" (a host call returning).
static int emu_deliver_pending_at(emu *e, emu_cpu *c, uc_engine *uc,
                                  uint32_t delivery_pc) {
    (void)e;
    if (!c || !c->pending_sig) return 0;
    uint64_t bits = __sync_lock_test_and_set(&c->pending_sig, 0);
    if (!bits) return 0;
    // Round 126: did a sigsuspend return for this pending signal? Then this is the
    // delivery the suspension was waiting for - the one Boehm's suspend handler
    // needs (SIGXCPU) to leave its loop.
    if (c->sig_woke) {
        c->sig_woke = 0;
        __sync_fetch_and_add(&susp_deliveries_, 1);
    }
    int n = 0;
    for (int sig = 1; sig < 64 && bits; sig++) {
        if (!(bits & (1ull << sig))) continue;
        uint32_t regs[17];
        memset(regs, 0, sizeof regs);
        for (int i = 0; i < 13; i++)
            uc_reg_read(uc, UC_ARM_REG_R0 + i, &regs[i]);
        uc_reg_read(uc, UC_ARM_REG_SP, &regs[13]);
        uc_reg_read(uc, UC_ARM_REG_LR, &regs[14]);
        if (delivery_pc)
            regs[15] = delivery_pc;
        else
            uc_reg_read(uc, UC_ARM_REG_PC, &regs[15]);
        uc_reg_read(uc, UC_ARM_REG_CPSR, &regs[16]);
        sig_boundary_++;
        deliver_signal(c->e, c, sig, regs);
        n++;
    }
    return n;
}

// Round 157: the old per-block delivery. Installed only with
// `armhost.blockhook=1` now, so the same build can measure both paths; the
// counters it fed (sig_boundary_, susp_deliveries_) are the same ones the new
// boundaries increment.
static void hook_signal(uc_engine *uc, uint64_t address, uint32_t size,
                        void *user) {
    emu_cpu *c = (emu_cpu *)user;
    emu *e = c->e;
    (void)size;
    // Round 125: the delivery's live pc, for the lock watchdog (a handler that
    // never returns would otherwise be reported only as "pc=0").
    if (c->is_temp && delivery_live_) delivery_pc_ = (uint32_t)address;
    if (c->is_temp && !temp_block_logged_) {
        temp_block_logged_ = 1;
        uint32_t sp = 0, lr = 0, r11 = 0, pc = 0;
        uc_reg_read(uc, UC_ARM_REG_SP, &sp);
        uc_reg_read(uc, UC_ARM_REG_LR, &lr);
        uc_reg_read(uc, UC_ARM_REG_R11, &r11);
        uc_reg_read(uc, UC_ARM_REG_PC, &pc);
        LOGE("tempcpu first block: pc=%#x sp=%#x lr=%#x r11=%#x", pc, sp, lr, r11);
    }
    if (!c->pending_sig) return;
    emu_deliver_pending_at(e, c, uc, 0);
}

// Round 148: deliver this thread's pending signals from inside a host call that has
// no block boundary to reach. A thread waiting for a guest mutex is the case that
// forced it: the collector that suspends it can be the thread *holding* that mutex,
// so the ack has to be posted from the wait itself - a real kernel interrupts the
// blocked thread there. The handler runs on a temporary CPU with this thread's saved
// host-call context (sp/lr/pc), so Boehm's stack scan still sees the interrupted
// thread, and the execution lock is released for the whole suspension (round 126).
int emu_deliver_pending_here(emu *e) {
    emu_cpu *c = armhost_cpu;
    if (!c || !c->pending_sig || c->is_temp) return 0;
    uint64_t bits = __sync_lock_test_and_set(&c->pending_sig, 0);
    if (!bits) return 0;
    if (c->sig_woke) {
        c->sig_woke = 0;
        __sync_fetch_and_add(&susp_deliveries_, 1);
    }
    int n = 0;
    for (int sig = 1; sig < 64 && bits; sig++) {
        if (!(bits & (1ull << sig))) continue;
        uint32_t regs[17];
        memset(regs, 0, sizeof regs);
        regs[13] = c->sp;
        regs[14] = c->lr;
        regs[15] = c->pc;
        sig_boundary_++;
        if (sig_inplace_logged_ < 8) {
            sig_inplace_logged_++;
            LOGE("delivering signal %d in place: thread %u tid=%u is blocked in a "
                 "host call at pc=%#x sp=%#x (no block boundary to reach)",
                 sig, c->id, c->guest_tid, c->pc, c->sp);
        }
        deliver_signal(e, c, sig, regs);
        n++;
    }
    return n;
}

// --- round 125: end the host call; deliver at the next block boundary --------
// A signal for a thread that has guest code to run is no longer delivered from
// inside its host-call wakeup. The wakeup only says "a signal is pending"; the
// blocking handler returns EINTR, the thread returns to guest code, and
// hook_signal() delivers the signal at its next block boundary with the target's
// own identity, TLS and signal stack - the way a real signal runs on the
// interrupted thread.
//
// Rounds 118-124 delivered it here, which nested the handler inside another
// thread's host call: the temp-CPU call that runs the handler takes the global
// execution lock and keeps it for the whole handler, and Boehm's suspend handler
// waits for the collector - so the collector could never run (round 124:
// `deliveries ok=0`, exec lock held by the delivery for 25 s, sem blocked
// counter frozen while the ack was consumed).
//
// A thread that can never run guest code again (no engine, no boundary to reach -
// the round-65 idle case) is still delivered synchronously from
// host_sig_pending_traced().
//
// sig_pending_ticks_ counts blocked wakeups that *saw* a pending bit (the wait
// then ends with EINTR); it is not a count of EINTR returns.
int emu_sig_pending_on(emu_cpu *c) {
    if (!c || !c->e) return 0;
    if (!c->pending_sig) return 0;
    sig_pending_ticks_++;
    return 1;
}

void emu_blocked_stats(emu *e, uint64_t *v) {
    if (!v) return;
    uint64_t calls = 0, wake = 0, deliv = 0, tmo = 0;
    for (int i = 0; i < EMU_MAX_THREADS; i++) {
        emu_cpu *c = e->cpus[i];
        if (!c) continue;
        calls += c->blocked_calls;
        wake += c->blocked_wakeups;
        deliv += c->blocked_deliveries;
        tmo += c->blocked_timeouts;
    }
    calls += e->main_cpu.blocked_calls;
    wake += e->main_cpu.blocked_wakeups;
    deliv += e->main_cpu.blocked_deliveries;
    tmo += e->main_cpu.blocked_timeouts;
    v[0] = calls;
    v[1] = wake;
    v[2] = deliv;
    v[3] = tmo;
    emu_cpu *t2 = emu_cpu_by_id(e, 2);
    v[4] = t2 ? t2->blocked_calls : 0;
    v[5] = t2 ? t2->blocked_wakeups : 0;
    v[6] = t2 ? t2->blocked_deliveries : 0;
    v[7] = t2 ? t2->blocked_timeouts : 0;
}

static void hook_step(uc_engine *uc, uint64_t address, uint32_t size,
                      void *user) {
    emu_cpu *c = (emu_cpu *)user;
    (void)uc; (void)size;
    c->ring[c->ring_i++ % 96] = (uint32_t)address;
    c->blocks++;
    c->pc = (uint32_t)address;
    if (step_at_ && !step_armed_ && (uint32_t)address == step_at_) {
        step_armed_ = 1;
        step_budget_ = step_n_;
        LOGE("step trace armed at %#x for %d instructions", step_at_, step_n_);
    }
    if (step_budget_ > 0) {
        step_budget_--;
        if (pathfilter_) {
            uint32_t insn = 0;
            memcpy(&insn, (const void *)(uintptr_t)address, 4);
            if ((insn & 0x0F000000u) == 0x0B000000u) {          // bl <imm24>
                int32_t off = (int32_t)(insn << 8) >> 6;        // sign-extend
                uint32_t target = (uint32_t)address + 8 + (uint32_t)off;
                char b1[96], b2[96];
                LOGE("[call] %s -> %s",
                     describe_addr(c->e, (uint32_t)address, b1, sizeof b1),
                     describe_addr(c->e, target, b2, sizeof b2));
            } else if ((insn & 0x0FFFFFF0u) == 0x012FFF30u) {   // blx <reg>
                static uint32_t last_blx_pc;
                uint32_t reg = insn & 0xF;
                uint32_t target = 0;
                uc_reg_read(uc, UC_ARM_REG_R0 + reg, &target);
                if (last_blx_pc != (uint32_t)address) {
                    last_blx_pc = (uint32_t)address;
                    char b2[96];
                    LOGE("[call] %#x -> blx r%u = %s", (uint32_t)address, reg,
                         describe_addr(c->e, target, b2, sizeof b2));
                }
            }
            return;
        }
        uint32_t sp = 0, lr = 0, a0 = 0, a1 = 0, a2 = 0, a3 = 0;
        uc_reg_read(uc, UC_ARM_REG_SP, &sp);
        uc_reg_read(uc, UC_ARM_REG_LR, &lr);
        uc_reg_read(uc, UC_ARM_REG_R0, &a0);
        uc_reg_read(uc, UC_ARM_REG_R1, &a1);
        uc_reg_read(uc, UC_ARM_REG_R2, &a2);
        uc_reg_read(uc, UC_ARM_REG_R3, &a3);
        LOGE("[step] %#llx sp=%#x lr=%#x r0=%#x r1=%#x r2=%#x r3=%#x",
             (unsigned long long)address, sp, lr, a0, a1, a2, a3);
    }
}

// Watches for the 0x0C0C0C0C fill value being written, which is how a field
// that a later lookup trips over gets into a structure. Registered lazily,
// because a write hook on every store slows the guest down enormously.
// `armhost.watchval <hex>`: report every store of that exact 4-byte value
// anywhere in the arena. A wrong *value* in a global (Mono's cached page size
// holding an instruction word, for instance) is otherwise only visible at the
// far end, when something computed from it explodes.
static uint32_t watch_val_;
static int watch_val_armed_;

static void hook_fill_write(uc_engine *uc, uc_mem_type type, uint64_t address,
                            int size, int64_t value, void *user) {
    emu_cpu *c = (emu_cpu *)user;
    (void)type;
    uint32_t want = watch_val_ ? watch_val_ : 0x0C0C0C0Cu;
    // Round 106: 64-bit stores can carry the value in either half.
    int hit = (size == 4 && (uint32_t)value == want);
    if (size == 8 &&
        ((uint32_t)value == want || (uint32_t)((uint64_t)value >> 32) == want))
        hit = 1;
    if (!hit) return;
    uint32_t pc = 0, lr = 0, sp = 0, insn = 0, r[4] = {0, 0, 0, 0};
    uint32_t callee[8] = {0};
    uc_reg_read(uc, UC_ARM_REG_PC, &pc);
    uc_reg_read(uc, UC_ARM_REG_LR, &lr);
    uc_reg_read(uc, UC_ARM_REG_SP, &sp);
    uc_reg_read(uc, UC_ARM_REG_R0, &r[0]);
    uc_reg_read(uc, UC_ARM_REG_R1, &r[1]);
    uc_reg_read(uc, UC_ARM_REG_R2, &r[2]);
    uc_reg_read(uc, UC_ARM_REG_R3, &r[3]);
    uc_reg_read(uc, UC_ARM_REG_R4, &callee[0]);
    uc_reg_read(uc, UC_ARM_REG_R5, &callee[1]);
    uc_reg_read(uc, UC_ARM_REG_R6, &callee[2]);
    uc_reg_read(uc, UC_ARM_REG_R7, &callee[3]);
    uc_reg_read(uc, UC_ARM_REG_R8, &callee[4]);
    uc_reg_read(uc, UC_ARM_REG_R9, &callee[5]);
    uc_reg_read(uc, UC_ARM_REG_R10, &callee[6]);
    uc_reg_read(uc, UC_ARM_REG_R11, &callee[7]);
    static uint32_t seen[256];
    static int nseen;
    for (int i = 0; i < nseen; i++) if (seen[i] == pc) return;
    if (nseen < 256) seen[nseen++] = pc;
    char b[128], b2[128];
    memcpy(&insn, (const void *)(uintptr_t)pc, 4);
    if (watch_val_)
        LOGE("watchval %#x stored at %#llx size=%d cpu=%u temp=%d by pc=%s",
             want, (unsigned long long)address, size, c ? c->id : 0,
             c ? c->is_temp : 0, describe_addr(c->e, pc, b, sizeof b));
    LOGE("fill 0x0C0C0C0C stored at %#llx size=%d cpu=%u temp=%d: pc=%s lr=%s "
         "sp=%#x insn=%08x r0=%#x r1=%#x r2=%#x r3=%#x r4=%#x r5=%#x r6=%#x "
         "r7=%#x r8=%#x r9=%#x r10=%#x r11=%#x",
         (unsigned long long)address, size, c ? c->id : 0, c ? c->is_temp : 0,
         describe_addr(c->e, pc, b, sizeof b),
         describe_addr(c->e, lr, b2, sizeof b2), sp, insn, r[0], r[1], r[2], r[3],
         callee[0], callee[1], callee[2], callee[3], callee[4], callee[5],
         callee[6], callee[7]);
    dump_hist(c, 5);
}

// ---------------------------------------------------------------------------
// symbol resolution
// ---------------------------------------------------------------------------

static uint32_t resolve_cb(void *ctx, const char *name) {
    emu *e = (emu *)ctx;
    if (!name || !*name) return 0;

    uint32_t data = host_data_symbol(e, name);
    if (data) return data;

    uint32_t code_len = 0;
    const void *code = host_code_thunk(name, &code_len);
    if (code) return thunk_get_code(&e->thunks, name, code, code_len);

    uint32_t local = emu_sym(e, name);
    if (local) return local;

    // Nothing known by that name: hand out a thunk. For a *function* import that
    // is exactly right, but for a *data* import it is catastrophic: the guest
    // dereferences the thunk and reads its first instruction (0xE12FFF1E, `bx lr`)
    // as the variable's value. That is how Mono's cached page size became an
    // instruction word, which then made mono_valloc ask mmap for 3.78 GB.
    {
        static char seen[64][48];
        static int nseen;
        int known = 0;
        for (int i = 0; i < nseen; i++)
            if (!strcmp(seen[i], name)) { known = 1; break; }
        if (!known) {
            if (nseen < 64) snprintf(seen[nseen++], sizeof seen[0], "%.47s", name);
            LOGE("import %s has no definition here: resolved to a thunk "
                 "(fine for a function, broken for a variable)", name);
        }
    }
    return thunk_get(&e->thunks, name);
}

uint32_t emu_sym(emu *e, const char *name) {
    for (int m = 0; m < e->nmods; m++) {
        uint32_t a = emu_sym_module(e, m, name);
        if (a) return a;
    }
    return 0;
}

uint32_t emu_sym_module(emu *e, int module_index, const char *name) {
    if (module_index < 0 || module_index >= e->nmods) return 0;
    emu_module *mod = &e->mods[module_index];
    if (!mod->used) return 0;
    const uint8_t *image = (const uint8_t *)(uintptr_t)mod->base;
    for (uint32_t i = 1; i < mod->info.nsyms; i++) {
        const char *n = elf32_sym_name(image, &mod->info, i);
        if (!n || strcmp(n, name)) continue;
        uint32_t sym = mod->info.symtab + i * ELF32_SYM_SIZE;
        // Round 157: the symbol table is a guest structure; read it through the
        // image window instead of trusting the index.
        if (!elf32_in_image(&mod->info, sym, ELF32_SYM_SIZE)) {
            loader_bad_ptr("symtab entry (emu_sym)", mod->base + sym,
                           ELF32_SYM_SIZE);
            continue;
        }
        uint16_t shndx = (uint16_t)(image[sym + 14] | (image[sym + 15] << 8));
        if (!shndx) continue;
        uint32_t value = (uint32_t)image[sym + 4] |
                         ((uint32_t)image[sym + 5] << 8) |
                         ((uint32_t)image[sym + 6] << 16) |
                         ((uint32_t)image[sym + 7] << 24);
        return mod->base + value;
    }
    return 0;
}

// ---------------------------------------------------------------------------
// loading
// ---------------------------------------------------------------------------

uint32_t emu_load(emu *e, const char *path) {
    return emu_load_at(e, path, EMU_MODULE_BASE + (uint32_t)e->nmods * EMU_MODULE_STRIDE);
}

// ---------------------------------------------------------------------------
// round 157: loader-side guest pointer range checks
// ---------------------------------------------------------------------------
//
// The phone build crashes on a guest pointer *below* the arena base dereferenced
// during libmono's load (parked until the phone is free again). Every pointer the
// loader takes from an image - the module map, DT_INIT_ARRAY/DT_INIT, a symbol
// table index, a relocation target - is a guest address used as a host address,
// so on the x86 build this is a latent-bug detector: refuse, count and name it
// instead of faulting. `loader: bad-guest-ptr=N` is the line to grep; 0 is the
// expected answer.
static uint64_t loader_bad_ptr_;
static int loader_bad_logged_;

static void loader_bad_ptr(const char *what, uint32_t p, uint32_t len) {
    uint64_t n = __sync_add_and_fetch(&loader_bad_ptr_, 1);
    if (loader_bad_logged_ < 16) {
        loader_bad_logged_++;
        LOGE("loader: bad-guest-ptr=%llu %s ptr=%#x len=%u arena=[%#x,%#x)",
             (unsigned long long)n, what ? what : "?", p, len, EMU_ARENA_BASE,
             EMU_ARENA_BASE + EMU_ARENA_SIZE);
    }
}

// The arena is mapped at its guest address, so a guest pointer is a usable host
// pointer exactly when it lies inside it.
static uint32_t loader_arena_lo(void) {
    return armhost_arena_base ? armhost_arena_base : EMU_ARENA_BASE;
}

static uint32_t loader_arena_hi(emu *e) {
    return loader_arena_lo() + (e && e->arena_size ? e->arena_size : EMU_ARENA_SIZE);
}

static int guest_ptr_ok(emu *e, uint32_t p, uint32_t len, const char *what) {
    uint32_t lo = loader_arena_lo(), hi = loader_arena_hi(e);
    if (p >= lo && p < hi && len <= hi - p) return 1;
    loader_bad_ptr(what, p, len);
    return 0;
}

static void loader_elf32_bad(void *ctx, uint32_t vaddr, uint32_t len,
                             const char *what) {
    emu_module *m = (emu_module *)ctx;
    uint32_t base = m ? m->base : 0;
    loader_bad_ptr(what, base + vaddr, len);
}

uint32_t emu_load_at(emu *e, const char *path, uint32_t base) {
    FILE *f = fopen(path, "rb");
    if (!f) { LOGE("cannot open %s", path); return 0; }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    if (!buf) { fclose(f); return 0; }
    if (fread(buf, 1, (size_t)sz, f) != (size_t)sz) { fclose(f); free(buf); return 0; }
    fclose(f);

    int v = elf32_validate(buf, (size_t)sz);
    if (v) { LOGE("%s: not an ELF32 ARM object (%d)", path, v); free(buf); return 0; }

    uint32_t lo = 0, hi = 0;
    if (elf32_load_span(buf, &lo, &hi)) { free(buf); return 0; }
    base += lo;

    if (base < EMU_ARENA_BASE || base + hi - lo > EMU_ARENA_BASE + EMU_ARENA_SIZE) {
        LOGE("%s: image does not fit the arena", path);
        free(buf);
        return 0;
    }

    uint32_t phoff = *(uint32_t *)(buf + 28);
    uint16_t phnum = *(uint16_t *)(buf + 44);
    uint16_t phentsize = *(uint16_t *)(buf + 42);
    // Round 144: the executable segments, unioned, for the code-write census.
    uint32_t exec_lo = 0, exec_hi = 0;

    for (uint16_t i = 0; i < phnum; i++) {
        const uint8_t *ph = buf + phoff + (uint32_t)i * phentsize;
        uint32_t p_type = *(const uint32_t *)ph;
        if (p_type != PT_LOAD) continue;
        uint32_t off = *(const uint32_t *)(ph + 4);
        uint32_t vaddr = *(const uint32_t *)(ph + 8);
        uint32_t filesz = *(const uint32_t *)(ph + 16);
        uint32_t memsz = *(const uint32_t *)(ph + 20);
        uint32_t flags = *(const uint32_t *)(ph + 24);
        if (filesz > memsz || off + filesz > (uint32_t)sz) {
            LOGE("%s: malformed PT_LOAD", path);
            free(buf);
            return 0;
        }
        memcpy((void *)(uintptr_t)(base + vaddr), buf + off, filesz);
        memset((void *)(uintptr_t)(base + vaddr + filesz), 0, memsz - filesz);
        if (flags & 1u) {                       // PF_X
            uint32_t elo = base + vaddr, ehi = elo + memsz;
            if (!exec_lo || elo < exec_lo) exec_lo = elo;
            if (ehi > exec_hi) exec_hi = ehi;
        }
    }
    // A raw `svc 0` (a guest syscall) cannot be executed by the emulator: it is
    // an SWI and Unicorn has no kernel behind it. It is handled by UC_HOOK_INTR
    // (see hook_intr) rather than by patching the instruction: patching it to a
    // `bl` clobbered lr, and Mono's cacheflush wrapper still needs lr at its
    // epilogue, so it returned to itself for ever (sp marching down until it
    // faulted). SVC leaves lr alone, so the hook is the correct mechanism.

    free(buf);

    emu_module *m = &e->mods[e->nmods];
    memset(m, 0, sizeof *m);
    m->used = 1;
    m->base = base;
    m->span = hi - lo;
    m->exec_lo = exec_lo;
    m->exec_hi = exec_hi;
    LOGE("%s loaded at %#x (span %#x, exec [%#x,%#x))", path, base, m->span,
         exec_lo, exec_hi);
    snprintf(m->path, sizeof m->path, "%s", path);

    uint8_t *image = (uint8_t *)(uintptr_t)base;
    // Round 157: the elf32 side reports refused guest pointers through this.
    m->info.on_bad = loader_elf32_bad;
    m->info.on_bad_ctx = m;
    if (elf32_parse(image, base, &m->info)) {
        LOGE("%s: dynamic section not understood", path);
        m->used = 0;
        return 0;
    }

    elf32_dyn_value(image, base, DT_INIT_ARRAY, &m->init_array);
    elf32_dyn_value(image, base, DT_INIT_ARRAYSZ, &m->init_array_sz);
    elf32_dyn_value(image, base, DT_INIT, &m->init_fn);
    if (m->init_array) m->init_array += base;
    if (m->init_fn) m->init_fn += base;
    // Round 157: both are guest pointers the constructors are called through. A
    // DT_INIT_ARRAY that did not survive relocation (or a bad DT_INIT) is exactly
    // the "guest pointer the loader dereferences" the phone crash points at.
    if (m->init_array &&
        !guest_ptr_ok(e, m->init_array, m->init_array_sz ? m->init_array_sz : 4,
                      "DT_INIT_ARRAY")) {
        m->init_array = 0;
        m->init_array_sz = 0;
    }
    if (m->init_fn && !guest_ptr_ok(e, m->init_fn, 4, "DT_INIT")) m->init_fn = 0;

    uint32_t unhandled = 0;
    int rel = elf32_relocate(image, &m->info, resolve_cb, e, &unhandled);
    if (rel < 0) {
        LOGE("%s: relocation table malformed", path);
        m->used = 0;
        return 0;
    }
    elf32_exidx(image, base, &m->exidx_addr, &m->exidx_count);
    if (m->exidx_addr && m->exidx_count &&
        !guest_ptr_ok(e, m->exidx_addr, m->exidx_count * 8, "PT_ARM_EXIDX")) {
        m->exidx_addr = 0;
        m->exidx_count = 0;
    }
    if (m->info.bad_ptr) {
        uint64_t n = __sync_fetch_and_add(&loader_bad_ptr_, m->info.bad_ptr);
        LOGE("loader: bad-guest-ptr=%llu after loading %s (%u refused pointers in "
             "its dynamic table, relocations or symbols)", (unsigned long long)n,
             path, m->info.bad_ptr);
    }

    char detour_prop[96];
    if (strstr(path, "libunity")) {
        // Round 162: Property-gated detour for libunity empty shader uniform upload crash at 0x4b8d14/0x4b9188.
        if (__system_property_get("armhost.unitydetour", detour_prop) > 0 && atoi(detour_prop) != 0) {
            uint32_t *p4b8d14 = (uint32_t *)(image + 0x4b8d14);
            uint32_t *p4b9188 = (uint32_t *)(image + 0x4b9188);
            uint32_t *detour1 = (uint32_t *)(image + 0x10acbc0);
            uint32_t *detour2 = (uint32_t *)(image + 0x10acbe0);

            if (*p4b8d14 == 0xe7b60000 && *p4b9188 == 0xe92d41f0) {
                *p4b8d14 = 0xea2fcfa9; // b 0x10acbc0
                detour1[0] = 0xe7b60000; // ldr r0, [r6, r0]!
                detour1[1] = 0xe3500000; // cmp r0, #0
                detour1[2] = 0x0a000001; // beq skip (0x10acbd4)
                detour1[3] = 0xebd0316d; // bl 0x4b9188
                detour1[4] = 0xead03051; // b 0x4b8d1c
                detour1[5] = 0xead03162; // b 0x4b9164 (epilogue: add sp, sp, #76; pop)

                *p4b9188 = 0xea2fce94; // b 0x10acbe0
                detour2[0] = 0xe3500000; // cmp r0, #0
                detour2[1] = 0x012fff1e; // bxeq lr
                detour2[2] = 0xe92d41f0; // push {r4, r5, r6, r7, r8, lr}
                detour2[3] = 0xe24dd008; // sub sp, sp, #8
                detour2[4] = 0xead03166; // b 0x4b9190

                LOGE("libunity: patched empty shader uniform upload segfault at 0x4b8d14 and 0x4b9188 (armhost.unitydetour=1)");
            } else {
                LOGE("libunity: opcodes at 0x4b8d14 (%#x) or 0x4b9188 (%#x) did not match expected",
                     *p4b8d14, *p4b9188);
            }
        }
    }

    if (strstr(path, "libmono")) {
        // Round 162: Property-gated detour for libmono NULL assembly crash at 0x134588.
        if (__system_property_get("armhost.mononull", detour_prop) > 0 && atoi(detour_prop) != 0) {
            uint32_t *p134588 = (uint32_t *)(image + 0x134588);
            uint32_t *detour = (uint32_t *)(image + 0x2d8564);

            if (*p134588 == 0xe51b3018) {
                *p134588 = 0xea068ff5; // b 0x2d8564
                detour[0] = 0xe3530000; // cmp r3, #0
                detour[1] = 0x0af9701b; // beq 0x1345dc
                detour[2] = 0xe5d3304a; // ldrb r3, [r3, #0x4a]
                detour[3] = 0xe3530000; // cmp r3, #0
                detour[4] = 0x1af97018; // bne 0x1345dc
                detour[5] = 0xeaf97006; // b 0x134598

                LOGE("libmono: patched NULL assembly segfault at 0x134588 (armhost.mononull=1)");
            } else {
                LOGE("libmono: opcode at 0x134588 (%#x) did not match expected", *p134588);
            }
        }
    }

    // The CPU may already have translated code from a previous module at this
    // address; drop those blocks so the new image is what runs. Round 143: never
    // invalidate an engine that is executing on another host thread - Unicorn's
    // invalidation walks and rewrites that engine's page table, and the range is
    // applied at the owner's own next safe point instead.
    emu_remove_cache_safe(&e->main_cpu, base, base + m->span);
    for (int i = 0; i < EMU_MAX_THREADS; i++) {
        emu_cpu *c = e->cpus[i];
        if (c && c->uc) emu_remove_cache_safe(c, base, base + m->span);
    }

    e->nmods++;
    LOGI("loaded %s at %#x (%d relocs, %u unhandled, %u symbols, %u thunks)",
         path, base, rel, unhandled, m->info.nsyms, e->thunks.count);
    return base;
}

void emu_run_ctors(emu *e, emu_module *m) {
    // When this runs from inside a host thunk (a guest dlopen), the guest CPU is
    // suspended inside a Unicorn hook, and Unicorn is not re-entrant. The
    // constructors therefore run on a temporary CPU of their own: a separate
    // uc_engine that shares the arena, so the memory they initialise is the same.
    emu_cpu *tmp = 0;
    emu_cpu *prev = armhost_cpu;
    if (prev && prev->in_host) {
        // A stack of its own, below the module area and clear of the main and
        // thread stacks (0x0A000000..0x0F000000).
        tmp = emu_cpu_new(e, EMU_ARENA_BASE + 0x0FF00000u);
        if (!tmp) { LOGE("cannot run constructors of %s (no CPU)", m->path); return; }
        // Same logical thread: gettid()/pthread_self() must not change, or
        // per-thread state written by a constructor is invisible to the caller.
        tmp->id = prev->id;
        copy_thread_context(tmp, prev);
        armhost_cpu = tmp;
        LOGI("running constructors of %s on a temporary CPU (called from a thunk)",
             m->path);
    }

    if (m->init_fn) {
        if (!guest_ptr_ok(e, m->init_fn, 4, "DT_INIT (ctor)")) {
            m->init_fn = 0;
        } else {
            LOGI("DT_INIT %#x", m->init_fn);
            emu_call(e, m->init_fn, 0, 0);
        }
    }
    if (m->init_array && m->init_array_sz) {
        uint32_t n = m->init_array_sz / 4;
        // Round 157: the table and every entry in it are guest pointers; a
        // constructor called through a bad one faults inside the guest with no
        // name. Refuse, count and name it instead.
        if (!guest_ptr_ok(e, m->init_array, m->init_array_sz, "DT_INIT_ARRAY (ctors)"))
            return;
        int verbose_ctors = getenv("ARMHOST_TRACE_CTORS") != 0;
        const char *budget = getenv("ARMHOST_CTOR_BUDGET");
        instruction_budget_ = budget ? strtoull(budget, 0, 0) : 0;
        // Tracing every constructor of a 17 MB library is too much output; this
        // turns it on only from constructor N, which is how a hang gets located.
        const char *from = getenv("ARMHOST_TRACE_FROM");
        int trace_from = from ? atoi(from) : -1;
        LOGI("%u constructors at %#x", n, m->init_array);
        for (uint32_t i = 0; i < n; i++) {
            uint32_t fn = ((uint32_t *)(uintptr_t)m->init_array)[i];
            if (!fn) continue;
            if (!guest_ptr_ok(e, fn, 4, "ctor entry")) continue;
            if (e->trace || verbose_ctors)
                LOGE("ctor %u/%u fn=%#x", i, n, fn);
            if (trace_from >= 0 && (int)i >= trace_from) e->trace = 1;
            emu_call(e, fn, 0, 0);
            if (armhost_cpu && armhost_cpu->stop) break;
        }
    }

    if (tmp) {
        armhost_cpu = prev;
        emu_cpu_delete(tmp);
        free(tmp);
    }
}

// ---------------------------------------------------------------------------
// calling guest code
// ---------------------------------------------------------------------------

// Guest address -> "module+offset" or "thunk:name" for logging.
const char *describe_addr(emu *e, uint32_t a, char *buf, size_t n) {
    if (a >= EMU_THUNK_BASE && a < EMU_THUNK_BASE + EMU_THUNK_SIZE) {
        uint32_t slot = (a - EMU_THUNK_BASE) / THUNK_SLOT;
        const char *nm = slot < e->thunks.count ? e->thunks.entries[slot].name : "?";
        snprintf(buf, n, "thunk:%s+%u", nm, (a - EMU_THUNK_BASE) % THUNK_SLOT);
        return buf;
    }
    for (int m = 0; m < e->nmods; m++) {
        emu_module *mo = &e->mods[m];
        if (mo->used && a >= mo->base && a < mo->base + mo->span) {
            const char *base = strrchr(mo->path, '/');
            const char *mod = base ? base + 1 : mo->path;
            uint32_t off = a - mo->base;
            // Nearest preceding exported symbol turns "libunity.so+0x3a8fbc"
            // into something a disassembler can be pointed at.
            const uint32_t *syms =
                (const uint32_t *)(uintptr_t)(mo->base + mo->info.symtab);
            uint32_t best = 0, best_off = 0xffffffffu;
            for (uint32_t i = 1; syms && i < mo->info.nsyms; i++) {
                uint32_t val = syms[i * 4 + 1];              // st_value
                uint16_t shndx = (uint16_t)(syms[i * 4 + 3] >> 16);
                if (!shndx || val > off) continue;
                if (off - val < best_off) { best_off = off - val; best = i; }
            }
            const char *nm = best ? elf32_sym_name((const uint8_t *)(uintptr_t)mo->base,
                                                   &mo->info, best) : 0;
            if (nm && *nm)
                snprintf(buf, n, "%s+%#x(%s+%#x)", mod, off, nm, best_off);
            else
                snprintf(buf, n, "%s+%#x", mod, off);
            return buf;
        }
    }
    snprintf(buf, n, "%#x", a);
    return buf;
}

// A fault that repeats every frame would push everything else out of logcat, so
// the detail (registers, stack scan, block ring) is printed only the first few
// times for a given address.
#define FAULT_SITES 16
static struct { uint32_t pc; int seen; } fault_sites_[FAULT_SITES];
static int fault_site_count_;

static int fault_first_times(uint32_t pc) {
    for (int i = 0; i < fault_site_count_; i++)
        if (fault_sites_[i].pc == pc) return ++fault_sites_[i].seen <= 3;
    if (fault_site_count_ < FAULT_SITES) {
        fault_sites_[fault_site_count_].pc = pc;
        fault_sites_[fault_site_count_].seen = 1;
        fault_site_count_++;
        return 1;
    }
    return 0;
}

// ---------------------------------------------------------------------------
// Round 144: executable-page evidence for an INSN_INVALID / decode fault
// ---------------------------------------------------------------------------
// The round-143 report had to guess whether the three UC_ERR_INSN_INVALID faults
// at libunity+0x3898bc were an ARM/Thumb mix-up, a half-written JIT page or a
// stale translation, because the only bytes it printed came from the host alias
// *after* the run had stopped. The evidence needed to decide is: the pc and its
// module, the CPSR (T bit and mode), the 32 bytes around pc read through the
// engine, whether pc is module text or a Mono allocation in the guest heap,
// whether a guest store touched that page, and the last svc cacheflush covering
// it. All of it is collected here, once, and printed by the fault path and by
// the hint path.

// Guest stores into executable pages. Unicorn only consults memory-write hooks
// on its store slow path, which is taken exactly for pages that hold translated
// code (TLB_NOTDIRTY), so a hook bounded to the module slots costs nothing for
// heap and stack stores and sees precisely the self-modifying-code events.
#define CODE_WRITE_RING 64
typedef struct code_write_ent {
    uint32_t addr, size, value, pc, lr;
    int cpu;
    int64_t ms;
} code_write_ent;
static code_write_ent code_writes_[CODE_WRITE_RING];
static int code_writes_i_;
static uint64_t code_writes_total_;
static uint64_t code_writes_ignored_;   // stores seen into non-executable module pages
static uint32_t code_write_last_addr_, code_write_last_pc_;
static int64_t code_write_last_ms_;

static void code_write_note(emu_cpu *c, uint32_t addr, uint32_t size,
                            uint32_t value, uint32_t pc, uint32_t lr) {
    code_write_ent *w = &code_writes_[code_writes_i_ % CODE_WRITE_RING];
    w->addr = addr;
    w->size = size;
    w->value = value;
    w->pc = pc;
    w->lr = lr;
    w->cpu = c ? (int)c->id : -1;
    w->ms = now_ms();
    code_writes_i_++;
    code_writes_total_++;
    code_write_last_addr_ = addr;
    code_write_last_pc_ = pc;
    code_write_last_ms_ = w->ms;
}

// Is `a` inside the executable PT_LOAD range of any loaded module? This is the
// filter that makes the code-write census affordable: Unicorn invokes the hook
// for a store into any page that holds translated code, and a module's .data is
// just such a page once something has executed from the same page - but a store
// there is data traffic, not self-modifying code. Measured before the filter:
// ~380,000 callbacks/s (rounded to module slots), all but a handful into .data;
// after it, only the writes into text are recorded.
static int in_exec_module(emu *e, uint32_t a) {
    for (int i = 0; i < e->nmods; i++) {
        emu_module *m = &e->mods[i];
        if (m->used && m->exec_lo && a >= m->exec_lo && a < m->exec_hi) return 1;
    }
    return 0;
}

// The UC_HOOK_MEM_WRITE callback for module text. Unicorn calls this only when a
// store landed on a page that holds translated code (the self-modifying-code slow
// path), so what it records is "guest code was written", not ordinary data.
static void hook_code_write(uc_engine *uc, uc_mem_type type, uint64_t address,
                            int size, int64_t value, void *user) {
    emu_cpu *c = (emu_cpu *)user;
    (void)type;
    if (!c || !in_exec_module(c->e, (uint32_t)address)) {
        __sync_fetch_and_add(&code_writes_ignored_, 1);
        return;
    }
    uint32_t pc = 0, lr = 0;
    uc_reg_read(uc, UC_ARM_REG_PC, &pc);
    uc_reg_read(uc, UC_ARM_REG_LR, &lr);
    code_write_note(c, (uint32_t)address, (uint32_t)(size > 0 ? size : 1),
                    (uint32_t)value, pc, lr);
}

// A guest store into the 4 KiB page that contains `addr`, as "ms ago", or -1 for
// "never in this run". Written pages are what hypotheses (b) and (c) need.
static int64_t code_write_age_ms(uint32_t addr, code_write_ent *out) {
    uint32_t page = addr & ~0xFFFu;
    int n = code_writes_i_ < CODE_WRITE_RING ? code_writes_i_ : CODE_WRITE_RING;
    for (int k = 1; k <= n; k++) {
        code_write_ent *w = &code_writes_[(code_writes_i_ - k) % CODE_WRITE_RING];
        if (w->addr + w->size <= page || w->addr >= page + 0x1000u) continue;
        if (out) *out = *w;
        return now_ms() - w->ms;
    }
    return -1;
}

// The last `svc __ARM_NR_cacheflush(start, end, flags)` that covered a page. A
// page Mono has just published must have a cacheflush after its last write; a
// fault on a page with no cacheflush at all cannot be stale published code.
#define FLUSH_RING 16
typedef struct flush_ent {
    uint32_t lo, hi, pc;
    int cpu;
    int64_t ms;
} flush_ent;
static flush_ent flush_ring_[FLUSH_RING];
static int flush_ring_i_;
static uint64_t flush_total_;

static void flush_note(uint32_t lo, uint32_t hi, uint32_t pc, int cpu) {
    flush_ent *f = &flush_ring_[flush_ring_i_ % FLUSH_RING];
    f->lo = lo;
    f->hi = hi;
    f->pc = pc;
    f->cpu = cpu;
    f->ms = now_ms();
    flush_ring_i_++;
    flush_total_++;
}

static const flush_ent *flush_last_for(uint32_t addr) {
    int n = flush_ring_i_ < FLUSH_RING ? flush_ring_i_ : FLUSH_RING;
    for (int k = 1; k <= n; k++) {
        const flush_ent *f = &flush_ring_[(flush_ring_i_ - k) % FLUSH_RING];
        uint32_t hi = f->hi ? f->hi : f->lo + 0x1000u;
        if (addr >= f->lo && addr < hi) return f;
    }
    return 0;
}

static void fault_forensics(emu_cpu *c, uint32_t pc, uint32_t cpsr, const char *tag) {
    emu *e = c->e;
    char b1[112];
    int thumb = (cpsr >> 5) & 1;
    static const char *const modes[16] = {
        "USR", "FIQ", "IRQ", "SVC", "MON", "?", "?", "ABT",
        "?", "?", "?", "UND", "?", "?", "?", "SYS"
    };
    uint32_t mode = cpsr & 0x1f;
    LOGE("%s: pc=%#x [%s] cpsr=%#x -> %s, mode=%s(0x%x)", tag, pc,
         describe_addr(e, pc, b1, sizeof b1), cpsr, thumb ? "THUMB" : "ARM",
         mode < 16 ? modes[mode] : "?", mode);
    // 16 bytes before and 16 bytes from pc, read *through the engine*: the host
    // alias would show the same memory but says nothing about what Unicorn's
    // own read path sees, which is the point of a decode fault.
    uint32_t w[8];
    int ok[8];
    for (int i = 0; i < 8; i++) {
        uint32_t a = pc - 16u + (uint32_t)i * 4u;
        ok[i] = uc_mem_read(c->uc, a, &w[i], 4) == UC_ERR_OK;
    }
    {
        char line[160];
        int off = 0;
        for (int i = 0; i < 4; i++)
            off += snprintf(line + off, sizeof line - off, "%08x ",
                            ok[i] ? w[i] : 0xdeadbeefu);
        LOGE("%s: bytes [pc-16,pc): %s", tag, line);
        off = 0;
        for (int i = 4; i < 8; i++)
            off += snprintf(line + off, sizeof line - off, "%08x ",
                            ok[i] ? w[i] : 0xdeadbeefu);
        LOGE("%s: bytes [pc,pc+16): %s", tag, line);
    }
    // The instruction immediately before pc. QEMU's hint handling sets the guest
    // pc to pc_next before raising EXCP_YIELD, so a hint is the one instruction
    // that can make Unicorn report an invalid instruction *after* itself.
    {
        uint32_t back = pc - (thumb ? 2u : 4u);
        uint32_t insn = 0;
        int real = uc_mem_read(c->uc, back, &insn, thumb ? 2u : 4u) == UC_ERR_OK;
        if (thumb) insn &= 0xffffu;
        int hint = real &&
            (thumb ? ((insn & 0xFF0Fu) == 0xBF00u)
                   : ((insn & 0xFFFFFF00u) == 0xE320F000u));
        LOGE("%s: instruction at pc-%u: %08x [%s] (a hint makes Unicorn report the "
             "instruction *after* it as INSN_INVALID)",
             tag, thumb ? 2u : 4u, insn,
             hint ? "A32/T32 hint encoding (nop/yield/wfe/wfi/sev/sevl)" : "not a hint");
    }
    {
        int in_heap = (pc >= EMU_HEAP_BASE && pc < heap_top_);
        int in_mod = 0;
        for (int m = 0; m < e->nmods; m++)
            if (e->mods[m].used && pc >= e->mods[m].base &&
                pc < e->mods[m].base + e->mods[m].span) in_mod = 1;
        LOGE("%s: pc region: module text=%d | guest heap [%#x,%#x) (Mono JIT "
             "mmap/code-manager allocations)=%d",
             tag, in_mod, EMU_HEAP_BASE, heap_top_, in_heap);
    }
    {
        code_write_ent cw;
        int64_t age = code_write_age_ms(pc, &cw);
        if (age < 0)
            LOGE("%s: the 4 KiB page at %#x was never written by a guest store in "
                 "this run (code-page stores seen: %llu)", tag, pc & ~0xFFFu,
                 (unsigned long long)code_writes_total_);
        else
            LOGE("%s: the page at %#x was written by a guest store %lld ms ago: "
                 "addr=%#x size=%d value=%08x pc=%#x [%s] cpu=%d (code-page stores "
                 "seen: %llu)", tag, pc & ~0xFFFu, (long long)age, cw.addr, cw.size,
                 cw.value, cw.pc, describe_addr(e, cw.pc, b1, sizeof b1), cw.cpu,
                 (unsigned long long)code_writes_total_);
        const flush_ent *f = flush_last_for(pc);
        if (!f)
            LOGE("%s: no svc cacheflush ever covered pc (cacheflushes this run: %llu)",
                 tag, (unsigned long long)flush_total_);
        else
            LOGE("%s: last svc cacheflush covering pc: %lld ms ago [%#x,%#x) from "
                 "pc=%#x cpu=%d", tag, (long long)(now_ms() - f->ms), f->lo, f->hi,
                 f->pc, f->cpu);
    }
}

// The `yield`/`wfe` hint path.
static uint64_t hint_skipped_;
static uint32_t hint_last_pc_, hint_last_insn_;
static uint64_t insn_invalid_real_;
static int hint_logged_;

static void hook_insn_invalid_note_real(void) {
    __sync_fetch_and_add(&insn_invalid_real_, 1);
}

static bool hook_insn_invalid(uc_engine *uc, void *user) {
    emu_cpu *c = (emu_cpu *)user;
    if (!c) return false;
    uint32_t pc = 0, cpsr = 0;
    if (uc_reg_read(uc, UC_ARM_REG_PC, &pc) != UC_ERR_OK) return false;
    uc_reg_read(uc, UC_ARM_REG_CPSR, &cpsr);
    int thumb = (cpsr >> 5) & 1;
    uint32_t back = pc - (thumb ? 2u : 4u);
    uint32_t insn = 0;
    if (uc_mem_read(uc, back, &insn, thumb ? 2u : 4u) != UC_ERR_OK) return false;
    if (thumb) insn &= 0xffffu;
    // A32: 0xE320F000|imm (nop/yield/wfe/wfi/sev); T32: 0xBF00|imm8<<4.
    int is_hint = thumb ? ((insn & 0xFF0Fu) == 0xBF00u)
                        : ((insn & 0xFFFFFF00u) == 0xE320F000u);
    if (!is_hint) {
        // A genuinely undefined instruction: leave Unicorn's answer alone and let
        // the run loop report it with the same evidence as before.
        hook_insn_invalid_note_real();
        return false;
    }
    c->hint_skipped++;
    c->hint_last_pc = pc;
    c->hint_last_insn = insn;
    hint_last_pc_ = pc;
    hint_last_insn_ = insn;
    uint64_t n = __sync_fetch_and_add(&hint_skipped_, 1) + 1;
    if (hint_logged_ < 12) {
        hint_logged_++;
        char b1[112], b2[96];
        uint32_t lr = 0;
        uc_reg_read(uc, UC_ARM_REG_LR, &lr);
        LOGE("yield hint #%llu: cpu %u reported UC_ERR_INSN_INVALID at pc=%#x [%s] "
             "but pc-%u holds the hint %08x; lr=%#x [%s]. The hint has no "
             "architectural effect, so this run yields the host thread and "
             "resumes at pc instead of killing the worker.",
             (unsigned long long)n, c->id, pc,
             describe_addr(c->e, pc, b1, sizeof b1), thumb ? 2u : 4u, insn, lr,
             describe_addr(c->e, lr, b2, sizeof b2));
        fault_forensics(c, pc, cpsr, "yield hint");
    }
    // The guest asked the scheduler to run somebody else. Here the right to run
    // guest code is a *global* lock (Unicorn cannot translate from two host
    // threads at once), so a worker that yields inside a spin loop while holding
    // it starves every other guest thread. Measured in the round-144 smoke run:
    // cpu 9 ran 29,669,079 translated blocks in the four seconds before a dump
    // (~7.4 M/s, all of it the yield loop) while twenty other threads sat in
    // sem_wait/mutex_lock, and the frame thread could not even reach the point
    // where it enqueues the next command. So the hint releases the execution
    // lock for the duration of the host yield, exactly as every blocking host
    // call already does. No engine is touched: this CPU's exec_n is still > 0
    // while it is suspended, so a flush/stop/close aimed at it stays deferred
    // (the round-143 invariant).
    emu_exec_suspend();
    sched_yield();
    emu_exec_resume();
    c->resume_pending = 1;
    c->resume_pc = pc;
    c->resume_gen = c->run_gen;
    c->resume_why = kHintResumeWhy;
    // true = "caught": Unicorn keeps invalid_error clear and ends the run at pc,
    // and the loop in emu_call_cpu continues from there.
    return true;
}

// Installed on every engine: the hint fix and the executable-page write census.
// Both are cheap - the write hook is only consulted on Unicorn's store slow path,
// which is exactly the writes into pages that hold translated code.
static void arm_insn_hooks(emu_cpu *c) {
    if (!c || !c->uc) return;
    uc_hook hh;
    if (uc_hook_add(c->uc, &hh, UC_HOOK_INSN_INVALID, (void *)hook_insn_invalid, c,
                    1, 0) != UC_ERR_OK)
        LOGE("insn-invalid hook: uc_hook_add failed on cpu %u", c->id);
    if (uc_hook_add(c->uc, &hh, UC_HOOK_MEM_WRITE, (void *)hook_code_write, c,
                    (uint64_t)EMU_MODULE_BASE,
                    (uint64_t)(EMU_MODULE_BASE +
                               (uint64_t)EMU_MAX_MODULES * EMU_MODULE_STRIDE - 1)) !=
        UC_ERR_OK)
        LOGE("code-write hook: uc_hook_add failed on cpu %u", c->id);
}

// ---------------------------------------------------------------------------
// Round 146: what the faulting instruction was, and which managed method the JIT
// code belongs to.
//
// The round-145 fault was "unmapped read at 0 (size 4) pc=0x95afa404", and the
// bytes at pc (`e58b003c e1a01000 e591e000 ebffccaa`) contain no load from 0:
// `str r0,[r11,#0x3c]`, `mov r1,r0`, `ldr lr,[r1]`, `bl`. So either Unicorn's pc
// is not the faulting instruction, or the page changed under the dump. The hint
// path already proved Unicorn reports the instruction *after* the one it stopped
// on, so the search below covers [pc-8, pc+12] and prints every load/store whose
// effective address is 0 with the registers the fault dump has. It also decodes
// the `bl` at pc-4 (the call whose return value was the null) and resolves its
// target through Mono's own code manager.
static int methodname_enabled(void) {
    static int on = -1;
    if (on < 0) {
        char prop[32] = "";
        __system_property_get("armhost.methodname", prop);
        on = prop[0] ? (atoi(prop) != 0) : 1;
    }
    return on;
}

// mono_jit_info_table_find(domain, ip) -> MonoJitInfo*, then
// mono_jit_info_get_method(ji) -> MonoMethod*, then mono_method_full_name(m, 1).
// Every one of these is in libmono's dynamic symbol table (VER_1); when a lookup
// fails the missing name is printed instead of guessing.
static void fault_name_method(emu_cpu *c, uint32_t ip, const char *tag) {
    static int attempts;
    emu *e = c->e;
    if (!methodname_enabled()) return;
    if (attempts >= 2) return;
    if (!ip || ip < EMU_HEAP_BASE || (uint64_t)ip >= (uint64_t)heap_top_) {
        LOGE("%s: %#x is outside the guest heap, not Mono JIT code", tag, ip);
        return;
    }
    uint32_t dom_fn = emu_sym(e, "mono_domain_get");
    uint32_t find_fn = emu_sym(e, "mono_jit_info_table_find");
    uint32_t gm_fn = emu_sym(e, "mono_jit_info_get_method");
    uint32_t name_fn = emu_sym(e, "mono_method_full_name");
    if (!dom_fn || !find_fn || !gm_fn || !name_fn) {
        LOGE("%s: mono code-manager symbols missing (domain_get=%#x "
             "jit_info_table_find=%#x jit_info_get_method=%#x "
             "method_full_name=%#x)", tag, dom_fn, find_fn, gm_fn, name_fn);
        return;
    }
    attempts++;
    uint32_t dom = emu_call_on_temp_cpu(e, dom_fn, 0, 0);
    uint32_t a[2] = { dom, ip };
    uint32_t ji = emu_call_on_temp_cpu(e, find_fn, a, 2);
    if (!ji) {
        LOGE("%s: mono_jit_info_table_find(domain=%#x, ip=%#x) -> 0: the ip is "
             "not in the JIT info table", tag, dom, ip);
        return;
    }
    uint32_t m1[1] = { ji };
    uint32_t meth = emu_call_on_temp_cpu(e, gm_fn, m1, 1);
    if (!meth) {
        LOGE("%s: mono_jit_info_get_method(%#x) -> 0", tag, ji);
        return;
    }
    uint32_t n2[2] = { meth, 1 };
    uint32_t sp = emu_call_on_temp_cpu(e, name_fn, n2, 2);
    char nm[224];
    guest_cstr(e, sp, nm, sizeof nm);
    LOGE("%s: ip=%#x is JIT code of \"%s\" (ji=%#x method=%#x)", tag, ip,
         sp ? nm : "(no name)", ji, meth);
}

// Decode the ARM data-processing/immediate-offset LDR/STR forms in
// [pc-8, pc+12] and print the ones whose effective address is 0, i.e. the
// instruction that could have produced "unmapped read at 0".
static void fault_decode_zero_load(emu_cpu *c, uint32_t pc, const uint32_t *r) {
    for (uint32_t at = pc - 8u; at <= pc + 12u; at += 4u) {
        uint32_t w = 0;
        if (uc_mem_read(c->uc, at, &w, 4) != UC_ERR_OK) continue;
        if ((w & 0x0C000000u) != 0x04000000u) continue;   // LDR/STR immediate
        if ((w >> 25) & 1) continue;                      // register offset
        int P = (int)((w >> 24) & 1), U = (int)((w >> 23) & 1);
        int B = (int)((w >> 22) & 1), L = (int)((w >> 20) & 1);
        uint32_t rn = (w >> 16) & 0xf, rd = (w >> 12) & 0xf;
        uint32_t off = w & 0xfffu;
        uint32_t base = (rn == 15) ? at + 8u : r[rn];
        if (!P) continue;                 // post-indexed: base itself
        uint64_t ea = U ? (uint64_t)base + off : (uint64_t)base - (uint64_t)off;
        if (ea != 0) continue;
        int size = B ? 1 : 4;
        LOGE("fault: %s at %#x: %s r%d, [r%u, %s%#x] with r%u=%#x -> address 0 "
             "(%d-byte %s at 0)%s", at == pc ? "instruction at pc" :
             (at < pc ? "instruction BEFORE pc" : "instruction AFTER pc"), at,
             L ? "ldr" : "str", rd, rn, U ? "+" : "-", off, rn, base, size,
             L ? "read" : "write",
             at == pc ? "" : " - Unicorn's pc is not the faulting instruction");
    }
}

// The `bl` at `at`: target = at + 8 + (sign-extended imm24 << 2).
static uint32_t fault_bl_target(emu_cpu *c, uint32_t at) {
    uint32_t w = 0;
    if (uc_mem_read(c->uc, at, &w, 4) != UC_ERR_OK) return 0;
    if ((w & 0x0F000000u) != 0x0B000000u) return 0;
    int32_t off = (int32_t)(w << 8) >> 6;      // sign-extend imm24 and multiply by 4
    return at + 8u + (uint32_t)off;
}

void emu_dump_fault(emu_cpu *c, uc_err err) {
    uint32_t pc = 0, lr = 0, sp = 0, cpsr = 0;
    uc_reg_read(c->uc, UC_ARM_REG_PC, &pc);
    uc_reg_read(c->uc, UC_ARM_REG_LR, &lr);
    uc_reg_read(c->uc, UC_ARM_REG_SP, &sp);
    uc_reg_read(c->uc, UC_ARM_REG_CPSR, &cpsr);
    int detail = fault_first_times(pc);
    char b1[96], b2[96];
    if (!detail) {
        LOGE("cpu error %s at pc=%#x [%s] (repeated)", uc_strerror(err), pc,
             describe_addr(c->e, pc, b1, sizeof b1));
        return;
    }
    LOGE("cpu error %s (%d) thread %u pc=%#x [%s] lr=%#x [%s] sp=%#x cpsr=%#x t=%d (host calls %llu)",
         uc_strerror(err), err, c->id, pc, describe_addr(c->e, pc, b1, sizeof b1),
         lr, describe_addr(c->e, lr, b2, sizeof b2), sp, cpsr, (cpsr >> 5) & 1,
         (unsigned long long)c->host_calls);
    if (pc >= EMU_THUNK_BASE && pc < EMU_THUNK_BASE + EMU_THUNK_SIZE) {
        LOGE("fault inside the thunk table, slot %u offset %u",
             (pc - EMU_THUNK_BASE) / THUNK_SLOT, (pc - EMU_THUNK_BASE) % THUNK_SLOT);
    }
    emu_heap_report("fault");
    // Round 156: what this CPU was asked to run, and on which stack. The recurring
    // UC_ERR_INSN_INVALID on a nested call (pc inside the thread-stack region, sp
    // outside it) cannot be explained from pc/lr/sp alone: it needs the entry
    // point, the arguments, whether the thread was inside a host call, and which
    // stack the lease chose. Everything below is recorded by
    // emu_call_on_temp_cpu/emu_call_cpu at entry.
    if (c->is_temp) {
        char b0[112];
        LOGE("temp call at fault: fn=%#x [%s] nargs=%d args=%08x %08x %08x %08x | "
             "in_host=%d nested=%d delivered=%d | stack top=%#x override=%#x "
             "depth=%d pool_slot=%d lr_entry=%#x",
             c->entry_fn, describe_addr(c->e, c->entry_fn, b0, sizeof b0),
             c->entry_nargs, c->entry_arg[0], c->entry_arg[1], c->entry_arg[2],
             c->entry_arg[3], c->in_host, c->entry_nested, c->entry_delivery,
             c->stack_base, c->entry_override, c->entry_depth, c->entry_lease,
             c->entry_lr);
        // The temp stack this lease used, and whether the thread-stack region it
        // does not own is what the pc points into.
        uint32_t tlo = EMU_TEMP_STACK, thi = EMU_STACK_TOP;
        LOGE("temp call stack: pc %s the temporary-stack window %#x..%#x; sp %s it | "
             "arena=%#x..%#x thread-stack=%#x..%#x",
             (pc >= tlo && pc < thi) ? "is inside" : "is NOT inside", tlo, thi,
             (sp >= tlo && sp < thi) ? "is inside" : "is outside",
             EMU_ARENA_BASE, EMU_ARENA_BASE + c->e->arena_size, EMU_THREAD_STACK,
             EMU_THREAD_STACK + EMU_THREAD_BYTES);
    }
    uint32_t r[13];
    for (int i = 0; i < 13; i++) uc_reg_read(c->uc, UC_ARM_REG_R0 + i, &r[i]);
    for (int i = 0; i < 13; i += 4) {
        char line[320];
        int off = 0;
        for (int k = 0; k < 4 && i + k < 13; k++)
            if (off < (int)sizeof line - 48) off += snprintf(line + off, sizeof line - off, "r%d=%08x[%s] ", i + k, r[i + k],
                            describe_addr(c->e, r[i + k], b1, sizeof b1));
        LOGE("  %s", line);
    }
    uint32_t arena_lo = EMU_ARENA_BASE;
    uint32_t arena_hi = EMU_ARENA_BASE + c->e->arena_size;
    // Round 144: 64-bit bounds here too - `sp + 0x300` wraps for a garbage sp.
    int sp_ok = (sp >= arena_lo && (uint64_t)sp + 0x300u < (uint64_t)arena_hi);
    if (pc >= arena_lo && (uint64_t)pc + 16u < (uint64_t)arena_hi) {
        // Round 144: read through the engine, not through the host alias. What a
        // decode fault has to be judged on is what Unicorn's own read path returns
        // for the pc, and only uc_mem_read asks that.
        uint32_t w[4] = {0, 0, 0, 0};
        int okw = 1;
        for (int i = 0; i < 4; i++)
            if (uc_mem_read(c->uc, (pc & ~3u) + (uint32_t)i * 4u, &w[i], 4) !=
                UC_ERR_OK) okw = 0;
        LOGE("code at pc: %08x %08x %08x %08x%s", w[0], w[1], w[2], w[3],
             okw ? "" : " (unreadable through the engine)");
        fault_forensics(c, pc, cpsr, "fault");
        // Round 146: the instruction that could read 0, the call that returned
        // the null, and the managed method the JIT code belongs to.
        fault_decode_zero_load(c, pc, r);
        {
            uint32_t t4 = fault_bl_target(c, pc - 4u);
            uint32_t t0 = fault_bl_target(c, pc);
            if (t4) {
                char b[112];
                LOGE("fault: the bl at pc-4 targets %#x [%s] - its return value "
                     "(r0=%#x) is what the code below dereferenced", t4,
                     describe_addr(c->e, t4, b, sizeof b), r[0]);
                fault_name_method(c, t4, "fault: bl pc-4");
            }
            if (t0)
                LOGE("fault: the instruction at pc is a bl to %#x (r0=%#x is "
                     "not yet its result)", t0, r[0]);
        }
        fault_name_method(c, pc, "fault: pc");
    }
    // Temporary probe: the null a per-frame copy gets comes from a GOT slot in
    // libunity; printing it names the global the engine never filled in.
    for (int m = 0; m < c->e->nmods; m++) {
        emu_module *mo = &c->e->mods[m];
        if (!mo->used || pc < mo->base || pc >= mo->base + mo->span) continue;
        uint32_t off = pc - mo->base;
        if (off == 0x51ed74 || off == 0x103e24) {
            const uint32_t *got = (const uint32_t *)(uintptr_t)(mo->base + 0x11053a0);
            LOGE("probe: %s got[%#x] = %08x [%s]", mo->path, 0x11053a0, *got,
                 describe_addr(c->e, *got, b1, sizeof b1));
        }
    }
    // Block ring: oldest first, so the tail shows the path that led to the fault.
    int start = c->ring_i - 40;
    if (start < 0) start = 0;
    for (int i = start; i < c->ring_i; i++) {
        uint32_t a = c->ring[i % 96];
        if (!a) continue;
        LOGE("  ..%08x %s", a, describe_addr(c->e, a, b1, sizeof b1));
    }
    // Stack scan: ARM keeps return addresses in the stack, so the words that
    // point into a module are (almost always) the call chain. Not a real
    // unwinder, but it names the frames without one.
    int shown = 0;
    for (uint32_t p = sp_ok ? sp : 0; sp_ok && p < sp + 0x400 && shown < 20; p += 4) {
        uint32_t v = *(const uint32_t *)(uintptr_t)p;
        if (v < EMU_MODULE_BASE) continue;
        int in_mod = 0;
        for (int m = 0; m < c->e->nmods; m++)
            if (c->e->mods[m].used && v >= c->e->mods[m].base &&
                v < c->e->mods[m].base + c->e->mods[m].span) in_mod = 1;
        if (!in_mod) continue;
        LOGE("  stack[%#x] = %08x %s", p - sp, v, describe_addr(c->e, v, b1, sizeof b1));
        shown++;
    }
    // Raw stack window: the return-address scan above only shows words that
    // point into a module. The frames themselves - pointers, string fragments,
    // structure fields - are what a fault like "a path's bytes used as a
    // pointer" has to be read from, so dump them as words and as text.
    for (uint32_t p = sp_ok ? sp : 0; sp_ok && p < sp + 0x100; p += 16) {
        const uint32_t *w = (const uint32_t *)(uintptr_t)p;
        char txt[20];
        for (int k = 0; k < 16; k++) {
            char ch = ((const char *)(uintptr_t)p)[k];
            txt[k] = (ch >= 32 && ch < 127) ? ch : '.';
        }
        txt[16] = 0;
        LOGE("  stk[%+d] %08x %08x %08x %08x | %s", (int)(p - sp), w[0], w[1],
             w[2], w[3], txt);
    }

    // Host-call history, oldest first: the last line is what the guest was in
    // when it died, with any argument that is a printable guest string shown.
    int hstart = c->hist_i > 16 ? c->hist_i - 16 : 0;
    for (int i = hstart; i < c->hist_i; i++) {
        const char *nm = c->hist[i & 15].name;
        uint32_t *a = c->hist[i & 15].a;
        char a0[80] = "", a1[80] = "";
        for (int k = 0; k < 4; k++) {
            uint32_t p = a[k];
            if (!p || p < EMU_ARENA_BASE || p >= EMU_ARENA_BASE + c->e->arena_size) continue;
            const char *cp2 = (const char *)(uintptr_t)p;
            int printable = 1, len = 0;
            for (; len < 60; len++) {
                char ch = cp2[len];
                if (!ch) break;
                if (ch < 32 || ch > 126) { printable = 0; break; }
            }
            if (!printable || len < 3) continue;
            if (!a0[0]) snprintf(a0, sizeof a0, " arg%d=\"%.60s\"", k, cp2);
            else if (!a1[0]) snprintf(a1, sizeof a1, " arg%d=\"%.60s\"", k, cp2);
        }
        LOGE("  hist: %s(%#x, %#x, %#x, %#x) -> %#x%s%s", nm ? nm : "?",
             a[0], a[1], a[2], a[3], c->hist[i & 15].ret, a0, a1);
    }
    // A register that points nowhere but is not null is usually a fill pattern
    // the guest read out of a structure. Finding where that value lives says
    // whether it is a fill or a stale pointer.
    for (int i = 0; i < 13; i++) {
        uint32_t v = r[i];
        if (v < 0x10000) continue;
        if (v >= EMU_ARENA_BASE && v < EMU_ARENA_BASE + c->e->arena_size) continue;
        if (v >= EMU_THUNK_BASE && v < EMU_THUNK_BASE + EMU_THUNK_SIZE) continue;
        int hits = 0;
        for (uint32_t p = EMU_HEAP_BASE; p + 4 <= heap_top_ && hits < 3; p += 4) {
            if (*(const uint32_t *)(uintptr_t)p != v) continue;
            LOGE("  r%d value %08x also at heap %#x", i, v, p);
            hits++;
        }
    }
    // Pointers into structures: the words around them say what was clobbered.
    for (int i = 0; i < 13; i++) {
        uint32_t v = r[i];
        if (v < EMU_HEAP_BASE || (uint64_t)v + 64 > (uint64_t)heap_top_) continue;
        char line[192];
        int off = 0;
        const uint32_t *w = (const uint32_t *)(uintptr_t)(v & ~3u);
        for (int k = 0; k < 8; k++)
            if (off < (int)sizeof line - 48) off += snprintf(line + off, sizeof line - off, "%08x ", w[k]);
        LOGE("  [r%d=%#x] %s", i, v, line);
    }
}

// The TCG backend cannot be driven from two host threads at once: two engines
// translating concurrently corrupt the shared code cache and abort in
// tcg_gen_code (seen as SIGABRT inside libunicorn when Unity's gfx thread and
// the UI thread call in together). Every guest execution holds this lock, so
// only one engine runs at a time. It is recursive because a host handler may
// re-enter the guest (JNI callbacks, constructors, pthread_once).
static pthread_mutex_t exec_lock;
static pthread_once_t exec_lock_once = PTHREAD_ONCE_INIT;
// A host handler that blocks has to let the other guest threads keep running:
// the thread that would signal it can never translate while the lock is held,
// which deadlocks the guest against itself. Every blocking handler therefore
// drops the lock for the duration of the wait and takes it back afterwards.
static _Thread_local int exec_depth;
// Round 136: > 0 while this thread is inside a host call that has released the
// execution lock (a blocking wait), so the watchdog can tell "blocked and let
// everyone else run" from "holds the lock and froze the world".
static _Thread_local int exec_suspend_count;
static _Thread_local int suspend_saved[8];
static _Thread_local int suspend_top;

static void exec_lock_init(void) {
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&exec_lock, &a);
    pthread_mutexattr_destroy(&a);
}
// Who holds the execution lock. Every guest thread must hold it to run
// translated code, so "the frame stopped" is either a guest wait (the lock is
// free) or a thread parked in the interpreter (the lock is held).
static volatile uint32_t exec_owner_id = 0xffffffffu;
static volatile uint32_t exec_owner_pc;
static volatile int64_t exec_owner_since_ms;

// Round 155: nanosecond monotonic clock for the execution-lock accounting. Only
// taken after a trylock has already failed, so the uncontended path (the common
// one, and the one every guest syscall takes) pays nothing.
static int64_t now_ns_(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + (int64_t)ts.tv_nsec;
}

// Attributes one contended acquisition to the CPU that paid for it.
static void exec_note_wait(int64_t t0) {
    emu_cpu *c = armhost_cpu;
    if (!c || t0 <= 0) return;
    int64_t d = now_ns_() - t0;
    if (d <= 0) return;
    __sync_fetch_and_add(&c->exec_wait_ns, (uint64_t)d);
    __sync_fetch_and_add(&c->exec_wait_n, 1);
    if ((uint64_t)d > c->exec_wait_max_ns) c->exec_wait_max_ns = (uint64_t)d;
}

// port64: priority for API threads. The lock is taken by trylock + 2 ms sleep polling, which
// is unfair: a guest worker (CRI decoder/mixer) drops and retakes it within microseconds, so a
// thread calling in from outside (the game's CRI calls) starved for up to seconds per call.
// Threads marked with emu_exec_set_priority(1) block on the mutex directly and, while one of
// them waits, unmarked threads hold off before (re)taking the lock.
static _Thread_local int exec_prio;
static volatile int exec_prio_waiters;
void emu_exec_set_priority(int on) { exec_prio = on; }
static void exec_yield_to_prio(void) {
    if (exec_prio || exec_depth > 0) return;
    struct timespec ts = {0, 200 * 1000};
    for (int i = 0; __atomic_load_n(&exec_prio_waiters, __ATOMIC_ACQUIRE) > 0 && i < 500; i++)
        nanosleep(&ts, 0);  // bounded (100 ms) so a stuck waiter can never stop the guest
}
static int exec_prio_lock(void) {
    if (!exec_prio) return 0;
    if (pthread_mutex_trylock(&exec_lock) == 0) return 1;
    int64_t t0 = now_ns_();
    __atomic_add_fetch(&exec_prio_waiters, 1, __ATOMIC_ACQ_REL);
    pthread_mutex_lock(&exec_lock);
    __atomic_sub_fetch(&exec_prio_waiters, 1, __ATOMIC_ACQ_REL);
    exec_note_wait(t0);
    return 1;
}

static void exec_enter(void) {
    pthread_once(&exec_lock_once, exec_lock_init);
    int64_t wait_t0 = 0;
    if (exec_prio_lock()) goto locked;
    exec_yield_to_prio();
    if (pthread_mutex_trylock(&exec_lock) != 0) {
        // Waiting on the lock is normal for a moment; waiting for a long time
        // means some other guest thread is parked inside the interpreter, and
        // that is worth knowing about.
        static _Thread_local int reported;
        struct timespec ts = {0, 2 * 1000 * 1000};
        wait_t0 = now_ns_();
        for (int i = 0;; i++) {
            if (pthread_mutex_trylock(&exec_lock) == 0) break;
            nanosleep(&ts, 0);
            if (i == 250 && (!reported || (i % 2500) == 0)) {
                reported = 1;
                char b1[112], b2[112];
                emu *e2 = armhost_cpu ? armhost_cpu->e : 0;
                LOGE("guest thread %u waited %d ms for the execution lock, held by "
                     "thread %u from pc=%#x [%s] for %lld ms (I am at pc=%#x [%s])",
                     armhost_cpu ? armhost_cpu->id : 0, i * 2, exec_owner_id,
                     exec_owner_pc,
                     e2 ? describe_addr(e2, exec_owner_pc, b1, sizeof b1) : "?",
                     (long long)(now_ms() - exec_owner_since_ms),
                     armhost_cpu ? armhost_cpu->pc : 0,
                     (e2 && armhost_cpu) ? describe_addr(e2, armhost_cpu->pc, b2, sizeof b2) : "?");
            }
        }
    }
    if (wait_t0) exec_note_wait(wait_t0);
locked:
    exec_depth++;
    if (exec_depth == 1) {
        exec_owner_id = armhost_cpu ? armhost_cpu->id : 0xfffffff0u;
        exec_owner_pc = armhost_cpu ? armhost_cpu->pc : 0;
        exec_owner_since_ms = now_ms();
    }
}
static void exec_leave(void) {
    exec_depth--;
    if (exec_depth == 0) exec_owner_id = 0xffffffffu;
    pthread_mutex_unlock(&exec_lock);
}

// Round 125: a delivery that starts while its target is between two host calls
// holds the lock at a depth exec_enter() will not re-record (1 -> 2), so the
// attribution is made where the delivery starts instead.
static void exec_note_owner(uint32_t id, uint32_t pc) {
    exec_owner_id = id;
    exec_owner_pc = pc;
    exec_owner_since_ms = now_ms();
}

// Flushing from inside a hook invalidates the translated block the CPU is
// currently running in, and QEMU then crashes in host code (that was a
// `host crash: signal 11 at 0x0` immediately after the cacheflush svc). The
// request is therefore deferred to the next safe point: right before the next
// uc_emu_start, and after the guest call that asked for it has returned.
// Set when a guest handler asked for a flush *and* an immediate resume address:
// the safe sequence is stop -> flush -> restart at that address, because
// invalidating the cache from inside a hook frees the block the CPU is in.
// Set by an interrupt hook (a guest svc) that fixed the guest state and wants
// emulation to continue at `resume_pc`.

void emu_dump_ring(emu *e, int n) {
    emu_cpu *c = armhost_cpu;
    if (!e || !c || c->ring_i <= 0) {
        LOGE("ring: empty (enable armhost.threaddump=1 to fill it)");
        return;
    }
    char buf[512];
    int off = 0;
    int start = c->ring_i > n ? c->ring_i - n : 0;
    for (int i = start; i < c->ring_i && off < (int)sizeof buf - 12; i++) {
        uint32_t a = c->ring[i % 96];
        if (!a) continue;
        char sym[80];
        describe_addr(e, a, sym, sizeof sym);
        if (off < (int)sizeof buf - 48) off += snprintf(buf + off, sizeof buf - off, "%s | ", sym);
    }
    LOGE("ring: %s", buf);
}

void emu_stack_chain(emu *e, uint32_t sp, const char *tag) {
    if (!e || !sp) return;
    uint32_t hi = EMU_ARENA_BASE + e->arena_size;
    if (sp < EMU_ARENA_BASE || sp + 0x300u > hi) return;
    char buf[512];
    int off = 0, n = 0;
    for (uint32_t p = sp; p < sp + 0x300u && n < 12; p += 4) {
        uint32_t v = *(const uint32_t *)(uintptr_t)p;
        if (v < EMU_MODULE_BASE) continue;
        int in_mod = 0;
        for (int m = 0; m < e->nmods; m++)
            if (e->mods[m].used && v >= e->mods[m].base &&
                v < e->mods[m].base + e->mods[m].span) in_mod = 1;
        if (!in_mod) continue;
        if (off >= (int)sizeof buf - 100) break;   // keep the size positive
        char sym[96];
        describe_addr(e, v, sym, sizeof sym);
        int w = snprintf(buf + off, sizeof buf - off, "%s <- ", sym);
        if (w > 0) off += w;
        n++;
    }
    if (off) LOGE("%s call chain: %s", tag ? tag : "guest", buf);
}

void emu_flush_tb(void) {
    // Round 143: a flush request names one engine. With a calling CPU it is that
    // CPU's engine; without one it means "every engine", which the flag below
    // expresses (the first CPU to reach a safe point consumes it).
    if (armhost_cpu) armhost_cpu->tb_flush_needed = 1;
    else tb_flush_all = 1;
}

// Round 98 (review 097): "frame is intact" was tested against the whole arena
// (lo .. EMU_MODULE_BASE+span), but every guest thread's stack lives inside the
// arena, so a foreign sp - or even 0xfffffff8, once masked by that check - could
// pass. A resume may only continue a frame that belongs to the calling CPU's own
// stack, which emu_stack_bounds already knows for pthread_attr_getstack.
static int resume_refusals_;
static int resume_refusal_logged_;

static int sp_in_cpu_stack(emu_cpu *cpu, uint32_t sp, uint32_t *lo, uint32_t *hi) {
    *lo = 0;
    *hi = 0;
    if (!cpu || !emu_stack_bounds(cpu, lo, hi)) return 0;
    return sp >= *lo && sp < *hi;
}

// Called from a handler that just published code (cacheflush/mprotect): flush
// the cache and continue at `pc` (the instruction the caller would return to).
// `why` names the requesting path for the round-98 resume probe.
void emu_flush_tb_and_resume(uc_engine *uc, uint32_t pc, const char *why) {
    if (!uc) return;
    // Round 143: this is called from a host thunk, i.e. with uc_emu_start() on the
    // stack of the engine that made the request - that is legitimate (the hook
    // asks for a stop, the invalidation itself is deferred to the loop top). What
    // is *not* legitimate is doing it to an engine another host thread is
    // executing: uc_emu_stop writes the CPU state of a running engine and the
    // flush then invalidates its page table underneath it.
    emu_cpu *owner = eng_owner(uc);
    if (owner && eng_running_elsewhere(owner)) {
        __sync_fetch_and_add(&eng_stop_foreign_, 1);
        if (eng_log_budget_ > 0) {
            eng_log_budget_--;
            LOGE("flush+resume(%s) refused: engine %p belongs to cpu %u, which is "
                 "executing on host tid %u (this is tid %u)",
                 why ? why : "?", (void *)uc, owner->id, owner->exec_tid,
                 (uint32_t)gettid());
        }
        eng_ev_add("resume-foreign", uc, owner, owner->exec_tid);
        return;
    }
    tb_flush_resume_why = why ? why : "?";
    uint32_t lr = 0, sp = 0;
    uc_reg_read(uc, UC_ARM_REG_LR, &lr);
    uc_reg_read(uc, UC_ARM_REG_SP, &sp);
    emu_cpu *cpu = armhost_cpu;            // the CPU whose host call is asking
    emu *e = cpu ? cpu->e : 0;
    uint32_t arena_hi = EMU_ARENA_BASE + (e ? e->arena_size : EMU_ARENA_SIZE);
    uint32_t lo = 0, hi = 0;
    int lr_ok = lr && lr >= EMU_MODULE_BASE && lr < arena_hi;
    int sp_ok = sp_in_cpu_stack(cpu, sp, &lo, &hi);
    if (!lr_ok || !sp_ok) {
        // Flush the cache (deferred to the next safe point, like every other
        // request) but do not jump into a frame that cannot be this CPU's: a
        // visible stop is better than a fault that hides which call died.
        resume_refusals_++;
        if (!resume_refusal_logged_) {
            resume_refusal_logged_ = 1;
            LOGE("resume refused (%s): sp=%#x outside this CPU's stack [%#x, %#x) "
                 "or lr=%#x not a module return (pc=%#x); flushing and stopping the call",
                 why ? why : "?", sp, lo, hi, lr, pc);
        }
        if (cpu) cpu->tb_flush_needed = 1;
        else tb_flush_all = 1;
        if (cpu) {
            cpu->stop = 1;
            eng_ev_add("stop", uc, cpu, 1);
            uc_emu_stop(uc);
        }
        return;
    }
    if (cpu) cpu->tb_flush_needed = 1;
    else tb_flush_all = 1;
    tb_flush_resume = 1;
    tb_flush_resume_pc = lr ? lr : pc;
    tb_flush_resume_gen = cpu ? cpu->run_gen : 0;   // round 99: request lifetime
    tb_flush_resume_cpu = cpu;
    __sync_fetch_and_add(&eng_stop_, 1);
    eng_ev_add("stop", uc, cpu, tb_flush_resume_pc);
    uc_emu_stop(uc);
}

// Round 99 (review 098): a resume request must not outlive the run that created
// it. Round 98 measured the failure: an interrupt-hook cacheflush request stayed
// pending when the run ended in hook_unmapped, and the resume loop replayed it
// into the faulting libunity frame (r11=0), producing sp=0xfffffff8 and the
// UC_ERR_MAP. Each request now records the CPU generation of the uc_emu_start
// that created it (run_gen, bumped for every run). At the safe point after a run
// the request is used only when it belongs to that run and the run ended at a
// point where a request can be continued; otherwise it is dropped here - once,
// with its mechanism, requested pc and both generations.
static unsigned resume_drop_intr_;
static unsigned resume_drop_mprotect_;
static unsigned resume_drop_svc_;

static unsigned *resume_drop_counter(const char *why) {
    if (why && !strncmp(why, "interrupt hook", 14)) return &resume_drop_intr_;
    if (why && !strcmp(why, "mprotect")) return &resume_drop_mprotect_;
    return &resume_drop_svc_;
}

static void resume_drop(emu_cpu *c, const char *why, uint32_t pc, uint32_t req_gen,
                        const char *reason) {
    unsigned *n = resume_drop_counter(why);
    (*n)++;
    LOGE("resume dropped #%u (%s) pc=%#x gen=%u (run %u): %s "
         "[totals interrupt=%u mprotect=%u svc=%u]",
         *n, why ? why : "?", pc, req_gen, c ? c->run_gen : 0, reason,
         resume_drop_intr_, resume_drop_mprotect_, resume_drop_svc_);
}

// Called at a safe point, i.e. between uc_emu_start runs of *this* CPU. Round
// 143: it takes the CPU, not a bare engine, because the request is per engine -
// and because the one thing that must never happen is an invalidation of an engine
// that is executing (Unicorn walks and rewrites that engine's page table; a TB
// pointer taken out of it while it is being rebuilt is exactly the
// `page_collection_lock_arm` fault this round is about).
void emu_flush_tb_now(emu_cpu *c) {
    if (!c || !c->uc) return;
    if (c->exec_n) {
        // The flush sits at the top of the run loop, so this cannot happen by
        // design; if it ever does, the request stays pending instead of
        // invalidating a live engine.
        __sync_fetch_and_add(&eng_flush_in_run_, 1);
        if (eng_log_budget_ > 0) {
            eng_log_budget_--;
            LOGE("tb flush deferred: cpu %u is still inside uc_emu_start (depth %d, "
                 "host tid %u)", c->id, c->exec_n, c->exec_tid);
        }
        return;
    }
    if (c->tb_flush_needed || tb_flush_all) {
        c->tb_flush_needed = 0;
        tb_flush_all = 0;
        __sync_fetch_and_add(&eng_flush_, 1);
        __sync_fetch_and_add(&eng_mut_, 1);
        eng_mut_note("tb-flush", c, c->run_gen, 0);
        eng_ev_add("flush", c->uc, c, c->run_gen);
        if (uc_ctl(c->uc, UC_CTL_WRITE(UC_CTL_TB_FLUSH, 0)) != UC_ERR_OK)
            LOGE("tb flush failed");
    }
    // A remove-cache range that was deferred because another thread owned this
    // engine is applied here, at the owner's own safe point. It does not wait for
    // a flush request of its own: a range that is never applied leaves the engine
    // executing translations of code that has been replaced.
    if (c->cache_rm_hi > c->cache_rm_lo) {
        uint32_t lo = c->cache_rm_lo, hi = c->cache_rm_hi;
        c->cache_rm_lo = c->cache_rm_hi = 0;
        __sync_fetch_and_add(&eng_rmcache_deferred_, 1);
        __sync_fetch_and_add(&eng_mut_late_, 1);
        __sync_fetch_and_add(&eng_mut_, 1);
        eng_mut_note("rmcache-late", c, lo, hi);
        eng_ev_add("rmcache-late", c->uc, c, hi - lo);
        uc_ctl_remove_cache(c->uc, lo, hi);
    }
}

// Round 125: the owner fields must follow the lock through the suspend/resume
// cycle as well, or a delivery that starts at depth 1 (thread in guest code ->
// hook_signal -> temp CPU) is attributed to nobody and the watchdog is blind
// exactly during the deadlock it exists to expose. A suspend with d > 0 really
// releases the lock; a resume with d > 0 really takes it.
void emu_exec_suspend(void) {
    int d = exec_depth;
    for (int i = 0; i < d; i++) pthread_mutex_unlock(&exec_lock);
    exec_depth = 0;
    if (d > 0) { exec_owner_id = 0xffffffffu; exec_suspend_count++; }
    if (suspend_top < 8) suspend_saved[suspend_top++] = d;
}

void emu_exec_resume(void) {
    int d = suspend_top > 0 ? suspend_saved[--suspend_top] : 0;
    // Round 155: this is where a blocking syscall pays to come back. Taking the
    // lock is measured only when the trylock fails (the contended case), so the
    // cost of the measurement is nothing when the world is idle.
    int64_t wait_t0 = 0;
    if (d > 0 && !exec_prio) exec_yield_to_prio();  // exec_depth is 0 here (suspended)
    for (int i = 0; i < d; i++) {
        if (pthread_mutex_trylock(&exec_lock) != 0) {
            if (!wait_t0) wait_t0 = now_ns_();
            if (exec_prio) __atomic_add_fetch(&exec_prio_waiters, 1, __ATOMIC_ACQ_REL);
            pthread_mutex_lock(&exec_lock);
            if (exec_prio) __atomic_sub_fetch(&exec_prio_waiters, 1, __ATOMIC_ACQ_REL);
        }
    }
    if (wait_t0) exec_note_wait(wait_t0);
    exec_depth = d;
    if (d > 0) {
        if (exec_suspend_count > 0) exec_suspend_count--;
        exec_owner_id = armhost_cpu ? armhost_cpu->id : 0xfffffff0u;
        exec_owner_pc = armhost_cpu ? armhost_cpu->pc : 0;
        exec_owner_since_ms = now_ms();
    }
}

// Round 136: how many times this thread has taken the execution lock. A host call
// reached from a code hook always finds >= 1; the JNI bridge logs the depth it
// dispatches a slot at, which is the measurement behind "is the lock held while
// the guest is inside ART".
int emu_exec_depth(void) { return exec_depth; }

uint32_t emu_call_cpu(emu_cpu *c, uint32_t fn, const uint32_t *args, int nargs) {
    if (!c || !c->uc) { LOGE("emu_call_cpu: no CPU"); return 0; }
    if (!fn) { LOGE("emu_call(NULL)"); return 0; }
    // Round 156: the entry half of a temporary call's cost (the probes and the
    // execution lock) is timed separately, because it is not part of the register
    // traffic or of uc_emu_start and it is the second-largest part measured.
    int cost = c->is_temp && cost_enabled();
    int64_t cost_t = 0;
    if (cost) { cost_self(); cost_t = cost_now(); }
    // Round 100: the block probe is armed on thread 2 only, at the first entry
    // into guest code after libunity is loaded (the CPU may exist before it).
    if (probe_block_off_ && !probe_block_armed_ && !probe_block_done_ &&
        c->id == 2)
        arm_block_probe(c);
    maybe_arm_watch(c);
    maybe_arm_codeprobe(c);
    maybe_arm_uprobe(c);
    maybe_arm_recprobe(c);

    exec_enter();
    emu_cpu *prev = armhost_cpu;
    armhost_cpu = c;
    if (cost) { COST_MARK(COST_ENTER, cost_t); cost_t = cost_now(); }

    // A host handler calling back into guest code (pthread_once is done in ARM,
    // but JNI callbacks will need this) must not destroy the outer register set.
    // Round 156: only a call made from inside a host call can need the saved
    // state, so the ~700-byte struct copy is made only then - a temporary CPU is
    // never in_host at entry (temp_cpu_reset_state clears it), and every nested
    // call made on behalf of a Java->guest native pays this copy for nothing.
    emu_cpu saved;
    int nested = c->in_host;
    if (nested) memcpy(&saved, c, sizeof saved);
    // Round 156: the entry state a fault report needs (see emu.h).
    c->entry_nested = nested;
    c->entry_lr = EMU_SENTINEL;

    uint32_t regs[4] = {0, 0, 0, 0};
    for (int i = 0; i < nargs && i < 4; i++) regs[i] = args[i];
    // Each CPU has its own stack: a nested call (constructors run on a temporary
    // CPU) must not reuse the stack of the engine that is currently suspended.
    uint32_t sp = (c->stack_base ? c->stack_base : EMU_STACK_TOP) & ~7u;
    // Round 142: arguments 5..n belong on the guest stack (AAPCS: the callee
    // reads them at [sp] and everything past it). Until this round they were
    // silently dropped - only r0..r3 were written - so every host -> guest call
    // with more than four arguments arrived with zeros for the rest. The proxy
    // path is such a call: JNIBridge.invoke(ptr, clazz, method, args) becomes
    // (env, self, ptr_lo, ptr_hi, clazz, method, args), seven words, and the
    // guest's AndroidJavaProxy::invoke therefore saw a NULL Method and a NULL
    // args array on every single callback. That is why Handler$Callback
    // .handleMessage "returned false" in rounds 136-141 (it was a null return
    // from the no-method path) and why the UnityChoreographer message was
    // dropped: the frame thread's latch at libunity+0x545390 waits for a
    // handshake the guest could never complete.
    int nstack = nargs > 4 ? nargs - 4 : 0;
    if (nstack > 0 && nstack <= 32) {
        uint32_t bytes = ((uint32_t)nstack * 4u + 7u) & ~7u;
        if (bytes <= sp - EMU_HEAP_BASE) {
            sp -= bytes;
            memcpy((void *)(uintptr_t)sp, &args[4], (size_t)nstack * 4u);
        } else {
            LOGE("emu_call: %d stack arguments do not fit below sp=%#x", nstack, sp);
        }
    }
    uint32_t lr = EMU_SENTINEL;

    // Round 156: the register traffic of a call, timed separately (only for the
    // temporary CPUs a nested call runs on, and only under armhost.cost=1).
    if (cost) { COST_MARK(COST_REGS, cost_t); cost_t = cost_now(); }
    // Round 156: the mode bits are settled *before* SP/LR are written, and the
    // entry mode is always user mode.
    //
    // Two defects met here. (1) Unicorn's cpsr_write switches the register bank
    // when the mode bits change (CPSRWriteByUnicorn -> switch_mode), and R13/R14
    // are banked per mode, so a CPSR write that changes the mode *after* SP/LR
    // were written leaves the guest running with the other bank's SP/LR - exactly
    // the reported shape "pc is inside the thread-stack region while sp is
    // outside it". (2) A CPU whose CPSR was never set by guest code still holds
    // the ARM reset value 0x1d3 (SVC mode, A/I/F set), and a temporary CPU
    // inherits its parent's CPSR; a nested call made from such a CPU therefore
    // ran the guest in SVC mode with a stale banked SP/LR. Guest code is user
    // code, so the call now always enters in USR mode with the parent's flags,
    // and says so once when the inherited mode was not USR.
    uint32_t entry = fn;
    {
        uint32_t cpsr = 0, in_mode = 0;
        int is_thumb = (entry & 1) != 0 && temp_thumb_entry_;
        if (uc_reg_read(c->uc, UC_ARM_REG_CPSR, &cpsr) == UC_ERR_OK) {
            in_mode = cpsr & 0x1fu;
            cpsr = (cpsr & ~0x1fu) | 0x10u;      // user mode
            if (is_thumb) cpsr |= 0x20u;
            else cpsr &= ~0x20u;
            uc_reg_write(c->uc, UC_ARM_REG_CPSR, &cpsr);
            if (in_mode != 0x10u && entry_mode_logged_ < 8) {
                entry_mode_logged_++;
                LOGE("guest call entry %#x on cpu %u (temp=%d): inherited CPSR mode "
                     "%#x, entering in user mode with %#x", fn, c->id, c->is_temp,
                     in_mode, cpsr);
            }
        }
        // Unicorn picks the instruction set for the run from the start address's
        // low bit, so a Thumb entry keeps bit 0; clearing it while setting CPSR.T
        // still started in ARM mode (0x2c3f1c was executed as `stmpl r3!`).
        if (is_thumb) entry = fn | 1u;
    }
    uc_reg_write(c->uc, UC_ARM_REG_R0, &regs[0]);
    uc_reg_write(c->uc, UC_ARM_REG_R1, &regs[1]);
    uc_reg_write(c->uc, UC_ARM_REG_R2, &regs[2]);
    uc_reg_write(c->uc, UC_ARM_REG_R3, &regs[3]);
    uc_reg_write(c->uc, UC_ARM_REG_SP, &sp);
    uc_reg_write(c->uc, UC_ARM_REG_LR, &lr);
    if (cost) { COST_MARK(COST_REGS, cost_t); cost_t = cost_now(); }
    c->stop = 0;
    uc_err err;
    // Round 150: trace a delivered SIGSEGV handler (diagnostic; see
    // hook_sigtrace). Installed on the temporary engine for exactly one run.
    uc_hook sigtrace_hook = 0;
    if (sigtrace_arm_ && c->is_temp && sigtrace_budget_ > 0 && sigtrace_wanted()) {
        sigtrace_arm_ = 0;
        // A code hook is consulted at *translation* time, and a pooled engine may
        // already hold translations of the handler's blocks, so the cache has to
        // go first. This engine is not executing (it is about to be leased), so
        // the flush is at a safe point.
        c->tb_flush_needed = 1;
        emu_flush_tb_now(c);
        uc_err herr2 = uc_hook_add(c->uc, &sigtrace_hook, UC_HOOK_CODE,
                                   (void *)hook_sigtrace, c, 0, 0xffffffffull);
        if (herr2 != UC_ERR_OK) {
            LOGE("sigtrace: uc_hook_add failed (%s) on engine %p", uc_strerror(herr2),
                 (void *)c->uc);
            sigtrace_hook = 0;
        } else {
            sigtrace_budget_--;
            sigtrace_hits_ = 0;
            LOGE("sigtrace: tracing the fault handler at %#x on engine %p (cpu %u)",
                 fn, (void *)c->uc, c->id);
        }
    }
    for (;;) {
        c->stop = 0;
        emu_flush_tb_now(c);
        // Round 157: the boundary before this run starts. A signal that arrived
        // while this CPU was not executing (the only time another thread can send
        // one: every sender is a guest thunk and the execution lock admits one
        // engine at a time) is delivered here, with the entry registers this call
        // is about to start from - a block boundary, without a per-block hook.
        if (c->pending_sig) emu_deliver_pending_at(c->e, c, c->uc, entry);
        // Round 157: what "install the block hook only while a signal is pending"
        // would cost, measured where it would have to happen - at a safe point on
        // the engine that will run the next block.
        if (hookbench_ && !hookbench_done_ && c->id == 2 &&
            now_ms() - hookbench_start_ms_ > (int64_t)hookbench_ * 1000) {
            hookbench_done_ = 1;
            int64_t h0 = bb_now_ns();
            uc_hook hb2 = 0;
            uc_err herr2 = uc_hook_add(c->uc, &hb2, UC_HOOK_BLOCK,
                                       (void *)hook_signal, c, 0, 0xffffffffull);
            uc_ctl(c->uc, UC_CTL_WRITE(UC_CTL_TB_FLUSH, 0));
            int64_t h1 = bb_now_ns();
            uc_hook_del(c->uc, hb2);
            uc_ctl(c->uc, UC_CTL_WRITE(UC_CTL_TB_FLUSH, 0));
            int64_t h2t = bb_now_ns();
            LOGE("hookbench: cpu 2 live engine (run %u, %llu host calls): "
                 "add+flush %.3f ms, del+flush %.3f ms%s",
                 c->run_gen, (unsigned long long)c->host_calls,
                 (double)(h1 - h0) / 1e6, (double)(h2t - h1) / 1e6,
                 herr2 == UC_ERR_OK ? "" : " (hook add failed)");
        }
        c->in_emu = 1;
        c->run_gen++;                     // the generation of this uc_emu_start
        // Round 143: publish "an engine is executing here" for the whole run, so a
        // flush/stop/close aimed at this engine from anywhere (including this very
        // thread) can be refused instead of corrupting the page table. A non-zero
        // exec_tid on entry is a re-entrant uc_emu_start on one engine, which
        // Unicorn cannot survive (it would share nested_level and the exit slot).
        if (c->exec_n) {
            __sync_fetch_and_add(&eng_reentrant_, 1);
            if (eng_log_budget_ > 0) {
                eng_log_budget_--;
                LOGE("RE-ENTRANT uc_emu_start on engine %p (cpu %u): already running "
                     "on host tid %u at depth %d (this is tid %u)",
                     (void *)c->uc, c->id, c->exec_tid, c->exec_n, (uint32_t)gettid());
            }
            eng_ev_add("reentrant", c->uc, c, c->exec_n);
        }
        c->exec_tid = (uint32_t)gettid();
        c->exec_n++;
        __sync_fetch_and_add(&eng_start_, 1);
        eng_run_note(c, 0, entry, c->run_gen);
        eng_ev_add("start", c->uc, c, entry);
        err = uc_emu_start(c->uc, entry, EMU_SENTINEL, 0, instruction_budget_);
        if (cost) { COST_MARK(COST_START, cost_t); cost_t = cost_now(); }
        if (sigtrace_hook) {
            uc_hook_del(c->uc, sigtrace_hook);
            sigtrace_hook = 0;
        }
        c->exec_n--;
        c->exec_tid = c->exec_n > 0 ? (uint32_t)gettid() : 0;
        eng_run_note(c, 1, (uint32_t)err, c->run_gen);
        eng_ev_add("end", c->uc, c, (uint32_t)err);
        c->in_emu = 0;
        uint32_t pc_now = 0;
        uc_reg_read(c->uc, UC_ARM_REG_PC, &pc_now);
        int run_failed = (err != UC_ERR_OK) || c->stop;
        int run_returned = !run_failed && pc_now == EMU_SENTINEL;
        int want = 0;
        uint32_t next = 0;
        int from_flush = 0, from_intr = 0;
        int hint_resume = 0;    // round 144: this resume is a `yield` hint
        uint32_t flush_pc = 0, intr_pc = 0;
        if (c->fault_resume) {
            // Round 150: the run ended on a guest memory fault that was delivered
            // to the guest's own SIGSEGV handler, and the handler rewrote the
            // ucontext (Mono points pc/sp at its exception-throw stub). The
            // kernel's equivalent is "return from the signal handler", so resume
            // where the handler chose; the engine's registers are already that
            // context. Any other request this run made is void - the fault ended
            // it - and is dropped with the usual accounting.
            c->fault_resume = 0;
            want = 1;
            next = c->fault_resume_pc;
            c->stop = 0;
            if (tb_flush_resume && tb_flush_resume_cpu == c) {
                tb_flush_resume = 0;
                resume_drop(c, tb_flush_resume_why, tb_flush_resume_pc,
                            tb_flush_resume_gen, "the run ended in a guest SIGSEGV");
            }
            if (c->resume_pending) {
                c->resume_pending = 0;
                resume_drop(c, c->resume_why ? c->resume_why : "interrupt hook",
                            c->resume_pc, c->resume_gen,
                            "the run ended in a guest SIGSEGV");
            }
        } else if (run_failed || run_returned) {
            // The run is over: a resume request created in it is void. Drop it
            // here (once, named) instead of replaying it into a frame that no
            // longer exists - round 98 replayed one 2.6 s after its run stopped.
            // A flush request owned by another CPU belongs to that CPU's loop
            // and is left alone, not taken over.
            const char *why = run_failed ? "the run ended on c->stop or an error"
                                         : "the guest call returned to its caller";
            if (tb_flush_resume && tb_flush_resume_cpu == c) {
                tb_flush_resume = 0;
                resume_drop(c, tb_flush_resume_why, tb_flush_resume_pc,
                            tb_flush_resume_gen, why);
            }
            if (c->resume_pending) {
                c->resume_pending = 0;
                resume_drop(c, c->resume_why ? c->resume_why : "interrupt hook",
                            c->resume_pc, c->resume_gen, why);
            }
        } else {
            // A run stopped before its end (uc_emu_stop asked from a handler).
            // Only a request that belongs to this very run and to this CPU may
            // continue it; anything older is dropped with the same accounting.
            if (tb_flush_resume && tb_flush_resume_cpu == c) {
                tb_flush_resume = 0;
                from_flush = 1;
                flush_pc = tb_flush_resume_pc;
                if (tb_flush_resume_gen == c->run_gen) {
                    want = 1;
                    next = flush_pc;
                } else {
                    resume_drop(c, tb_flush_resume_why, flush_pc, tb_flush_resume_gen,
                                "created in an earlier run");
                }
            }
            if (c->resume_pending) {
                c->resume_pending = 0;
                from_intr = 1;
                intr_pc = c->resume_pc;
                if (want) {
                    // The flush request is the one that stopped this run; an svc
                    // request left over from the same run did not ask for that.
                    resume_drop(c, c->resume_why ? c->resume_why : "interrupt hook",
                                intr_pc, c->resume_gen,
                                "superseded by the flush request that stopped the run");
                } else if (c->resume_gen == c->run_gen) {
                    want = 1;
                    next = intr_pc;
                    // Round 144: a single `yield` in a spin loop must not print
                    // "resuming guest at ..." thousands of times.
                    hint_resume = (c->resume_why == kHintResumeWhy);
                } else {
                    resume_drop(c, c->resume_why ? c->resume_why : "interrupt hook",
                                intr_pc, c->resume_gen, "created in an earlier run");
                }
            }
        }
        // Round 143: a pending flush for *this* engine (whose request belongs to
        // it) is honoured by the loop top, not here; the old global check made a
        // CPU stop its run for a request another CPU had made.
        if (!want) break;
        // One-shot round-98 probe: name the request that resumed into
        // libmono+0x10efb4 and the state the resumed frame inherits. The two
        // flags are captured before they are cleared, because either can win and
        // the second one overwrites `next`.
        if (!resume_probe_done_ && next == RESUME_PROBE_PC) {
            resume_probe_done_ = 1;
            uint32_t r0 = 0, r1 = 0, r2 = 0, r3 = 0, r11 = 0, sp = 0, lr = 0;
            uint32_t insn = 0;
            char insn_s[16];
            uc_reg_read(c->uc, UC_ARM_REG_R0, &r0);
            uc_reg_read(c->uc, UC_ARM_REG_R1, &r1);
            uc_reg_read(c->uc, UC_ARM_REG_R2, &r2);
            uc_reg_read(c->uc, UC_ARM_REG_R3, &r3);
            uc_reg_read(c->uc, UC_ARM_REG_R11, &r11);
            uc_reg_read(c->uc, UC_ARM_REG_SP, &sp);
            uc_reg_read(c->uc, UC_ARM_REG_LR, &lr);
            if (uc_mem_read(c->uc, next, &insn, sizeof insn) == UC_ERR_OK)
                snprintf(insn_s, sizeof insn_s, "%08x", insn);
            else
                snprintf(insn_s, sizeof insn_s, "unreadable");
            char b1[112], b2[112];
            LOGE("resume probe: thread %u nested=%d next=%#x [%s] "
                 "flush_resume=%d (pc=%#x why=%s) intr_resume=%d (pc=%#x why=%s) "
                 "insn=%s r0=%#x r1=%#x r2=%#x r3=%#x r11=%#x sp=%#x lr=%#x [%s]",
                 c->id, nested, next, describe_addr(c->e, next, b1, sizeof b1),
                 from_flush, flush_pc, tb_flush_resume_why,
                 from_intr, intr_pc, c->resume_why ? c->resume_why : "?",
                 insn_s, r0, r1, r2, r3, r11, sp, lr,
                 describe_addr(c->e, lr, b2, sizeof b2));
        }
        // The cache is flushed at the top of this loop (if a handler published
        // code) and emulation continues where the guest was told to go.
        entry = next;
        c->stop = 0;
        if (!hint_resume) LOGE("resuming guest at %#x", entry);
    }
    if (cost) { COST_MARK(COST_RUNEXIT, cost_t); cost_t = cost_now(); }
    armhost_last_call_stopped = c->stop || err != UC_ERR_OK;
    if (err) {
        emu_dump_fault(c, err);
        c->stop = 1;
        if (nested) *c = saved;
        armhost_cpu = prev;
        exec_leave();
        return 0;
    }
    if (instruction_budget_) {
        uint32_t pc = 0;
        uc_reg_read(c->uc, UC_ARM_REG_PC, &pc);
        if (pc != EMU_SENTINEL) {
            LOGE("function %#x did not return within %llu instructions (pc=%#x)",
                 fn, (unsigned long long)instruction_budget_, pc);
        }
    }
    uint32_t r0 = 0;
    uc_reg_read(c->uc, UC_ARM_REG_R0, &r0);
    // Round 139: keep the second word too, before a nested call restores the
    // saved CPU state over it. A softfp `long long`/`double` return is r0:r1.
    uint32_t r1 = 0;
    uc_reg_read(c->uc, UC_ARM_REG_R1, &r1);
    if (cost) { COST_MARK(COST_READ, cost_t); }
    armhost_last_call_ret1 = (err == UC_ERR_OK) ? r1 : 0;
    if (nested) {
        c->stop = saved.stop;
        c->ret = saved.ret;
        armhost_cpu = prev;
    } else {
        armhost_cpu = prev;
        if (c->e->trace) {
            uint32_t pc = 0;
            uc_reg_read(c->uc, UC_ARM_REG_PC, &pc);
            LOGE("call %#x returned (pc=%#x r0=%#x host=%llu)", fn, pc, r0,
                 (unsigned long long)c->host_calls);
        }
    }
    exec_leave();
    return r0;
}

// Copies the per-thread CPU state that guest code reads through coprocessor
// registers. bionic keeps errno and the stack guard in TLS, reached through
// TPIDRURO, so a temporary CPU without it faults on a small offset like 0x10.
static void copy_thread_context(emu_cpu *dst, emu_cpu *src) {
    if (!dst || !src || !dst->uc || !src->uc) return;
    uint32_t v = 0;
    if (uc_reg_read(src->uc, UC_ARM_REG_C13_C0_3, &v) == UC_ERR_OK) {
        uc_reg_write(dst->uc, UC_ARM_REG_C13_C0_3, &v);
        LOGI("temporary CPU inherits TPIDRURO=%#x", v);
    }
    if (uc_reg_read(src->uc, UC_ARM_REG_C13_C0_2, &v) == UC_ERR_OK)
        uc_reg_write(dst->uc, UC_ARM_REG_C13_C0_2, &v);
    if (uc_reg_read(src->uc, UC_ARM_REG_CPSR, &v) == UC_ERR_OK)
        uc_reg_write(dst->uc, UC_ARM_REG_CPSR, &v);
}

// A guest address to watch for writes, set from `armhost.watch` (hex). Used to
// catch whoever overwrites a specific stack slot. The declarations are at the
// top of the file so a late arm can run from the host->guest entry path.

static void hook_watch_write(uc_engine *uc, uc_mem_type type, uint64_t address,
                             int size, int64_t value, void *user) {
    emu_cpu *c = (emu_cpu *)user;
    (void)type;
    uint32_t pc = 0;
    uc_reg_read(uc, UC_ARM_REG_PC, &pc);
    uint32_t v = (uint32_t)value;
    // Round 101: `armhost.watchall=1` logs EVERY write to the watched range,
    // including stores of 0. The filter below is for string/pointer clobber
    // hunting and hides exactly the store this round is looking for. The value
    // is read back from the watched word because a 16-byte store's `value` is
    // not the four bytes at the watched address.
    if (watch_all_) {
        uint32_t now = 0;
        memcpy(&now, (const void *)(uintptr_t)watch_addr_, 4);
        uint32_t lr = 0, sp = 0;
        uc_reg_read(uc, UC_ARM_REG_LR, &lr);
        uc_reg_read(uc, UC_ARM_REG_SP, &sp);
        if (now) watch_nonzero_++;
        if (c->is_temp) watch_temp_hits_++;
        watch_hits_++;
        if (watch_hits_ <= 64) {
            char b1[112], b2[112];
            LOGE("watch: write %#llx value=%#llx size %d cpu=%u temp=%d pc=%#x "
                 "[%s] lr=%#x [%s] word@%#x=%08x",
                 (unsigned long long)address, (unsigned long long)value, size,
                 c->id, c->is_temp, pc,
                 describe_addr(c->e, pc, b1, sizeof b1), lr,
                 describe_addr(c->e, lr, b2, sizeof b2), watch_addr_, now);
            if (watch_hits_ <= 8) emu_stack_chain(c->e, sp, "watch");
        }
        return;
    }
    // `armhost.strwatch` narrows the report to stores of four printable
    // characters, i.e. text being written into the watched range. That is what
    // a string copied over a pointer slot looks like, and it keeps the volume
    // low enough that logcat does not drop the interesting line.
    if (strwatch_) {
        // Text arrives in 4-byte stores from a byte loop, in 8-byte stores from
        // a word copy and in 16-byte stores from a NEON copy, so the memory is
        // read back after the store instead of decoding the hook's value.
        if (size != 4 && size != 8 && size != 16) return;
        const char *mem = (const char *)(uintptr_t)address;
        char txt[17];
        int printable = 0;
        for (int i = 0; i < size; i++) {
            unsigned char ch = (unsigned char)mem[i];
            txt[i] = (ch >= 32 && ch < 127) ? (char)ch : '.';
            if (ch >= 32 && ch < 127) printable++;
        }
        txt[size] = 0;
        if (printable < 8) return;
        char b2[112];
        LOGE("strwatch: %#llx size %d \"%s\" from %s",
             (unsigned long long)address, size, txt,
             describe_addr(c->e, pc, b2, sizeof b2));
        return;
    }
    // Otherwise: only the writes that put a *non-pointer* value into the watched
    // range are interesting - those are how a pointer slot ends up holding
    // string bytes.
    if (size == 4) {
        uint32_t base = (uint32_t)(uintptr_t)c->e->arena;
        uint32_t limit = base + c->e->arena_size;
        if (!v || (v >= base && v < limit) || v < 0x10000) return;
    }
    char b[112];
    LOGE("watch: write %#llx = %#llx size %d from %s", (unsigned long long)address,
         (unsigned long long)value, size, describe_addr(c->e, pc, b, sizeof b));
}

// Round 101: `armhost.watchafter=<seconds>` arms the watched range late, per
// CPU, from the CPU's own host->guest entry. A write hook costs throughput, so
// a run that must reach a fault 20+ s in can pay for it only after the early
// initialisation it is not interested in has finished.
static void maybe_arm_watch(emu_cpu *c) {
    if (!watch_addr_ || !watch_after_ms_ || !c || !c->uc) return;
    if (watch_late_cpu_[c->id & 63]) return;
    if (now_ms() < watch_after_ms_) return;
    uc_hook hw;
    uint64_t hi = (uint64_t)watch_addr_ + (watch_len_ ? watch_len_ : 8) - 1;
    if (uc_hook_add(c->uc, &hw, UC_HOOK_MEM_WRITE, (void *)hook_watch_write, c,
                    (uint64_t)watch_addr_, hi) == UC_ERR_OK) {
        watch_late_cpu_[c->id & 63] = 1;
        LOGE("watch: armed late on thread %u at +%lld ms", c->id,
             (long long)(now_ms() - watch_start_ms_));
    }
}

static uint32_t temp_stack_seq;

// Round 156: a stack slot is *claimed*, not rolled. The old arithmetic took
// `temp_stack_seq++ & 15`, so with ~60 host threads and up to four engines each,
// two nested calls that were live at the same time could land on one 1 MiB
// region - one writing its frame over the other's saved lr. Sixteen slots are
// claimed with a CAS on a bitmap, so a slot is only reused after its lease ends;
// the rolling index remains as the last resort when all sixteen are in use (and
// says so in the tempcpu dump line).
#define TEMP_STACK_SLOTS 16
static uint32_t temp_stack_busy_;
static uint64_t temp_stack_exhausted_;

static int temp_stack_claim(void) {
    uint32_t cur = temp_stack_busy_;
    for (int spin = 0; spin < 64; spin++) {
        uint32_t free_bits = (~cur) & ((1u << TEMP_STACK_SLOTS) - 1u);
        if (!free_bits) return -1;
        int i = __builtin_ctz(free_bits);
        if (__sync_bool_compare_and_swap(&temp_stack_busy_, cur, cur | (1u << i)))
            return i;
        cur = temp_stack_busy_;
    }
    return -1;
}

static void temp_stack_release(int i) {
    if (i >= 0) __sync_fetch_and_and(&temp_stack_busy_, ~(1u << i));
}

// Round 130: a temporary CPU is a whole Unicorn engine - uc_open, a fresh TCG
// context, four register writes, uc_mem_map_ptr of the whole 1.5 GiB arena and
// five hooks. emu_call_on_temp_cpu() used to build one per nested guest call,
// and h_bsearch() makes one such call per comparison, so every metadata bsearch
// comparison paid for a new engine and a new 1.5 GiB region map. Each host
// thread now keeps a small pool of engines (at most EMU_TEMP_POOL); an engine is
// leased for one nested call, restored to the register state emu_cpu_new() left
// it in, and returned to the pool. Nesting is correct by construction: a leased
// entry is marked in use, so a delivery inside a bsearch inside a delivery gets
// a different engine, and a lease the pool cannot serve (nesting deeper than the
// pool, or a failed context restore) falls back to the old create-and-destroy
// path instead of failing.
#define EMU_TEMP_POOL 4
typedef struct {
    emu_cpu *cpu;
    uc_context *ctx;   // register state right after emu_cpu_new()'s setup
} temp_pool_ent;
static _Thread_local temp_pool_ent temp_pool_[EMU_TEMP_POOL];
static _Thread_local int temp_pool_used_[EMU_TEMP_POOL];
static _Thread_local int temp_pool_n_;      // entries ever created by this thread

// The struct state a fresh (calloc'd) temporary CPU would have, except the
// fields emu_call_on_temp_cpu() sets for every lease anyway. The engine's
// registers come from the saved uc_context, not from here.
static void temp_cpu_reset_state(emu_cpu *t) {
    t->stop = 0;
    t->in_host = 0;
    t->in_emu = 0;
    t->exited = 0;
    // Round 148: a leased engine is a fresh thread context, not the dying thread's:
    // it must neither inherit the cleanup stack head (its records live on the
    // interrupted thread's stack) nor look like it is exiting.
    t->exiting = 0;
    t->cleanup_stack = 0;
    t->pending_sig = 0;
    t->delivery_temp = 0;
    t->delivery_depth = 0;
    t->delivery_stack = -1;
    t->guest_tid = 0;
    t->errno_addr = 0;
    t->sig_mask = 0;
    t->sig_woke = 0;
    t->sig_suspended = 0;
    t->resume_pending = 0;
    t->ret = 0;
    t->ret2 = 0;
    t->sp = 0;
    t->lr = 0;
    t->pc = 0;
    t->fp = 0;
    memset(t->arg, 0, sizeof t->arg);
    memset(t->tls_values, 0, sizeof t->tls_values);
    // watch_armed / arenawatch_armed / watching stay: the hooks installed on
    // this engine are still installed, so their flags must still match.
}

// Drops a pool entry whose context cannot be restored. The engine is closed and
// the slot is left empty (indices are never moved: an outer lease may still hold
// a later index). A thread that breaks all four engines simply falls back to
// create-and-destroy for the rest of its life, it never fails a call.
static void temp_pool_kill(int i) {
    if (temp_pool_[i].cpu) {
        if (temp_pool_[i].ctx) uc_context_free(temp_pool_[i].ctx);
        emu_cpu_delete(temp_pool_[i].cpu);
        free(temp_pool_[i].cpu);
    }
    temp_pool_[i].cpu = 0;
    temp_pool_[i].ctx = 0;
    temp_pool_used_[i] = 0;
}

uint32_t emu_call_on_temp_cpu(emu *e, uint32_t fn, const uint32_t *args, int nargs) {
    emu_cpu *prev = armhost_cpu;
    // Round 156: part timers (see cost_enabled). Off in a normal run.
    int cost = cost_enabled();
    int64_t ct = 0;
    if (cost) { cost_self(); ct = cost_now(); }
    // Every temporary CPU needs a stack of its own: two nested calls on
    // different threads must not share one.
    int depth = ++temp_call_depth_;
    // Round 156: the override belongs to the *delivery's own* call, not to every
    // call made while the delivery is in progress. It used to apply to any nested
    // call on this host thread, so a call made from inside the handler (a JNI
    // function that comes back into the guest) ran its frames down from the same
    // top as the live handler - two engines writing one stack. It is now honoured
    // only at the depth it was set for.
    int overridden = temp_stack_override_ && temp_override_depth_ == depth - 1;
    int slot = -1;
    uint32_t top;
    if (overridden) {
        top = temp_stack_override_;
    } else {
        slot = temp_stack_claim();
        if (slot < 0) {
            // All sixteen regions are live. Do not fail the call; fall back to
            // the old rolling index and count it, because this is the one case
            // where two live leases can share a stack.
            slot = (int)(__sync_add_and_fetch(&temp_stack_seq, 1) & 15);
            __sync_fetch_and_add(&temp_stack_exhausted_, 1);
        }
        top = EMU_TEMP_STACK + (uint32_t)slot * 0x00100000u + 0x000F0000u;
    }
    {
        int old = temp_cpu_maxdepth_;
        while (depth > old &&
               !__sync_bool_compare_and_swap(&temp_cpu_maxdepth_, old, depth))
            old = temp_cpu_maxdepth_;
    }
    // Lease a free pooled engine, or create this thread's next one.
    int lease = -1;         // pool index, -1 when not using the pool
    int fresh = 0;          // this lease created the engine
    // Round 135: never lease the engine this thread is executing right now. A
    // reused entry used to be left unmarked ("free") for the whole lease, so a
    // nested call found it, reset it, and src and tmp became the same object:
    // temp_cpu_reset_state() zeroed guest_tid, the nested delivery inherited 0
    // from itself, pthread_self() returned 0, GC_lookup_thread(0) was NULL and
    // Boehm's resume handler faulted storing me->signal at 0xc (thread 33). The
    // mark after the lease is the fix; this skip is the belt.
    for (int i = 0; i < temp_pool_n_; i++) {
        if (!temp_pool_[i].cpu) continue;
        if (temp_pool_[i].cpu == prev) {
            // Count only the case the pre-fix scan would have taken: the running
            // engine *and* flagged free. With the mark fixed it is always in use,
            // so this stays 0 and the counter is a regression alarm, not noise.
            if (!temp_pool_used_[i]) temp_cpu_skipped_running_++;
            continue;
        }
        if (!temp_pool_used_[i]) { lease = i; break; }
    }
    if (cost) { COST_MARK(COST_LEASE, ct); ct = cost_now(); }
    if (lease < 0 && temp_pool_n_ < EMU_TEMP_POOL) {
        emu_cpu *t = emu_cpu_new(e, top);
        if (t) {
            uc_context *ctx = 0;
            if (uc_context_alloc(t->uc, &ctx) == UC_ERR_OK &&
                uc_context_save(t->uc, ctx) == UC_ERR_OK) {
                lease = temp_pool_n_++;
                temp_pool_[lease].cpu = t;
                temp_pool_[lease].ctx = ctx;
                temp_pool_used_[lease] = 1;
                fresh = 1;
                __sync_fetch_and_add(&temp_cpus_created_, 1);
                if (temp_cpus_logged_ < 8) {
                    temp_cpus_logged_++;
                    LOGE("tempcpu #%llu: engine created for thread %u "
                         "(pool slot %d, watch=%d, late-armed=%llu)",
                         (unsigned long long)temp_cpus_created_, prev ? prev->id : 0,
                         lease, t->watch_armed,
                         (unsigned long long)temp_cpus_late_armed_);
                }
            } else {
                if (ctx) uc_context_free(ctx);
                emu_cpu_delete(t);
                free(t);
                if (!temp_cpu_restore_failed_++)
                    LOGE("tempcpu pool: cannot snapshot a new engine; temporary "
                         "calls fall back to create-and-destroy");
            }
        } else if (!temp_cpu_pool_logged_++) {
            LOGE("tempcpu pool: cannot create a pooled engine; temporary calls "
                 "fall back to create-and-destroy");
        }
    }
    emu_cpu *tmp = 0;
    if (lease >= 0 && !fresh) {
        // Reuse: registers back to the state right after emu_cpu_new()'s setup,
        // struct fields back to what a fresh CPU would have.
        if (uc_context_restore(temp_pool_[lease].cpu->uc, temp_pool_[lease].ctx) !=
            UC_ERR_OK) {
            if (!temp_cpu_restore_failed_++)
                LOGE("tempcpu pool: uc_context_restore failed on pool slot %d; "
                     "the engine is dropped and this call falls back", lease);
            temp_pool_kill(lease);
            lease = -1;
        } else {
            tmp = temp_pool_[lease].cpu;
            temp_cpu_reset_state(tmp);
            __sync_fetch_and_add(&temp_cpu_reused_, 1);
        }
    } else if (lease >= 0) {
        tmp = temp_pool_[lease].cpu;
        temp_cpu_reset_state(tmp);   // a just-created engine is already fresh
    }
    if (cost) { COST_MARK(COST_CTX, ct); ct = cost_now(); }
    if (!tmp) {
        // Pool exhausted (nesting deeper than EMU_TEMP_POOL) or unusable: the
        // pre-round-130 path, create and destroy per call. Never fail a call that
        // used to run.
        __sync_fetch_and_add(&temp_cpu_fallbacks_, 1);
        if (temp_cpu_fallbacks_ <= 8)
            LOGE("tempcpu pool: no pooled engine available at depth %d (%d "
                 "created on this thread); falling back to create-and-destroy",
                 depth, temp_pool_n_);
        tmp = emu_cpu_new(e, top);
        if (!tmp) {
            LOGE("no CPU for a nested guest call");
            temp_call_depth_--;
            temp_stack_release(slot);
            return 0;
        }
        __sync_fetch_and_add(&temp_cpus_created_, 1);
    }
    // Round 135: a pooled entry is marked in use for the whole lease, whether it
    // was just created or restored. Only the fresh branch used to mark it, so a
    // *reused* engine stayed "free" while it ran, and the next nested call on this
    // host thread leased the same engine again (see the skip above).
    if (lease >= 0) temp_pool_used_[lease] = 1;
    __sync_add_and_fetch(&temp_cpu_live_, 1);
    if (!temp_stack_logged_) {
        temp_stack_logged_ = 1;
        uint32_t probe = 0;
        uc_err pr = uc_mem_read(tmp->uc, (uint64_t)(top - 4), &probe, 4);
        LOGE("tempcpu stack: top=%#x override=%d mapped_in_temp_engine=%d", top,
             temp_stack_override_ != 0, pr == UC_ERR_OK);
    }
    tmp->id = prev ? prev->id : 0;
    tmp->is_temp = 1;
    tmp->stack_base = top;   // a reused engine gets this lease's stack, not the old
    // Round 156: record what this CPU is being asked to run, for the fault report.
    tmp->entry_fn = fn;
    tmp->entry_nargs = nargs;
    tmp->entry_arg[0] = nargs > 0 ? args[0] : 0;
    tmp->entry_arg[1] = nargs > 1 ? args[1] : 0;
    tmp->entry_arg[2] = nargs > 2 ? args[2] : 0;
    tmp->entry_arg[3] = nargs > 3 ? args[3] : 0;
    tmp->entry_override = temp_stack_override_;
    tmp->entry_nested = 0;
    tmp->entry_delivery = temp_context_from_ != 0;
    tmp->entry_depth = depth;
    tmp->entry_lease = lease;
    tmp->entry_lr = 0;
    // Round 128: a scratch errno cell until the inheritance below names the
    // thread this delivery was started for.
    tmp->errno_addr = host_errno_cell(ERRNO_TEMP_SLOT);
    // Round 127: the region the parent delivery is live on, so a signal delivered
    // at this CPU's block boundary cannot reuse it.
    tmp->delivery_stack = -1;
    // Round 121: a delivery runs with the suspended thread's context - identity,
    // pthread-key values and TPIDRURO - not the delivering host thread's.
    {
        emu_cpu *src = temp_context_from_ ? temp_context_from_ : prev;
        if (src) {
            tmp->guest_tid = src->guest_tid;
            memcpy(tmp->tls_values, src->tls_values, sizeof tmp->tls_values);
            tmp->delivery_stack = src->delivery_stack;
            // Round 128: a handler must see (and write) the interrupted thread's
            // errno, not a cell of its own.
            if (src->errno_addr) tmp->errno_addr = src->errno_addr;
        }
    }
    // Round 135: the identity chain of a delivery in one line, taken at the
    // instant the handler's CPU is built. A delivery must run with the interrupted
    // thread's identity: `temp_context_from_` is the CPU the signal was delivered
    // for, and src==tmp means the pool handed the delivery the very engine its
    // parent is executing on (round 134's NULL GC_thread: guest_tid became 0 and
    // GC_lookup_thread(0) returned NULL, so `me->signal = 24` faulted at 0xc).
    // The guest's own lookup is probed read-only in the same bucket it uses.
    if (temp_context_from_) {
        static int ident_logged;
        if (ident_logged < 24) {
            ident_logged++;
            emu_cpu *src = temp_context_from_;
            LOGE("delivery identity #%d: delivering host tid=%u | interrupted cpu %u "
                 "guest_tid=%u | temp_context_from_ cpu %u guest_tid=%u%s | temp cpu "
                 "guest_tid=%u tls0=%#x tls1=%#x errno=%#x stack=%#x | lease=%d "
                 "fresh=%d pool_n=%d src==tmp=%d",
                 ident_logged, (unsigned)gettid(), prev ? prev->id : 0,
                 prev ? prev->guest_tid : 0, src->id, src->guest_tid,
                 src->is_temp ? " (itself a temp CPU)" : "", tmp->guest_tid,
                 tmp->tls_values[0], tmp->tls_values[1], tmp->errno_addr,
                 tmp->stack_base, lease, fresh, temp_pool_n_, src == tmp);
            hostlibc_delivery_identity(e, tmp->guest_tid, "delivery start");
        }
    }
    // Round 104: an audit of watch coverage. emu_cpu_new should already have
    // installed the hook; if it did not (for any reason), install it here rather
    // than let a store on this CPU be silently invisible.
    if (tmp->watch_armed) {
        temp_cpus_watched_++;
    } else if (watch_addr_ && !watch_after_ms_) {
        uc_hook hw;
        uint64_t hi = (uint64_t)watch_addr_ + (watch_len_ ? watch_len_ : 8) - 1;
        if (uc_hook_add(tmp->uc, &hw, UC_HOOK_MEM_WRITE,
                        (void *)hook_watch_write, tmp, (uint64_t)watch_addr_,
                        hi) == UC_ERR_OK) {
            tmp->watch_armed = 1;
            temp_cpus_late_armed_++;
            temp_cpus_watched_++;
        }
    }
    copy_thread_context(tmp, temp_context_from_ ? temp_context_from_ : prev);
    // Round 143: a leased engine must not be one that is still executing, and the
    // lease itself must be visible to the ledger (the release below checks it).
    if (tmp->exec_n) {
        __sync_fetch_and_add(&eng_lease_busy_, 1);
        LOGE("tempcpu lease of an engine that is still executing: engine %p, cpu %u, "
             "host tid %u, depth %d (this is tid %u)", (void *)tmp->uc, tmp->id,
             tmp->exec_tid, tmp->exec_n, (uint32_t)gettid());
        eng_ev_add("lease-busy", tmp->uc, tmp, tmp->exec_tid);
    }
    __sync_fetch_and_add(&eng_lease_, 1);
    // A lease never inherits the previous run's pending flush/invalidation.
    tmp->tb_flush_needed = 0;
    tmp->cache_rm_lo = tmp->cache_rm_hi = 0;
    eng_ev_add("lease", tmp->uc, tmp, lease >= 0 ? (uint32_t)lease : 0xffffffffu);
    // Round 123: while the handler runs on this temp CPU, signals for the target
    // (the SIGXCPU resume) must be queued here, not on the target's idle CPU.
    if (temp_context_from_) temp_context_from_->delivery_temp = tmp;
    if (cost) { COST_MARK(COST_IDENT, ct); ct = cost_now(); }
    armhost_cpu = tmp;
    uint32_t r = emu_call_cpu(tmp, fn, args, nargs);
    if (cost) { COST_MARK(COST_EXEC, ct); ct = cost_now(); }
    if (tmp->exec_n) {
        // The engine is being handed back while its uc_emu_start is still live.
        // That is the round-135 family: whatever leases it next would reset the
        // register state under the running call.
        __sync_fetch_and_add(&eng_release_running_, 1);
        LOGE("tempcpu release of an engine that is still executing: engine %p, cpu %u, "
             "host tid %u, depth %d (this is tid %u)", (void *)tmp->uc, tmp->id,
             tmp->exec_tid, tmp->exec_n, (uint32_t)gettid());
        eng_ev_add("unlease-busy", tmp->uc, tmp, tmp->exec_tid);
    }
    eng_ev_add("unlease", tmp->uc, tmp, lease >= 0 ? (uint32_t)lease : 0xffffffffu);
    if (temp_context_from_) temp_context_from_->delivery_temp = 0;
    armhost_cpu = prev;
    __sync_sub_and_fetch(&temp_cpu_live_, 1);
    if (lease >= 0) {
        // Return the engine to the pool: its in-use mark is the only thing that
        // keeps a nested call from leasing it.
        temp_pool_used_[lease] = 0;
    } else {
        emu_cpu_delete(tmp);
        free(tmp);
    }
    temp_call_depth_--;
    temp_stack_release(slot);
    if (cost) { COST_MARK(COST_REL, ct); }
    return r;
}

// Every host thread that calls into the guest needs its own guest CPU: sharing
// one means sharing one guest stack, so a Java thread calling in while another
// thread sits inside a host call overwrites the first thread's frames (the
// "poisoned structure" faults came from exactly that).
emu_cpu *emu_cpu_for_thread(emu *e) {
    static _Thread_local emu_cpu *mine;
    if (mine && mine->e == e) return mine;
    int slot = -1;
    pthread_mutex_lock(&e->lock);
    for (int i = 0; i < EMU_MAX_THREADS; i++)
        if (!e->cpus[i]) { slot = i; break; }
    pthread_mutex_unlock(&e->lock);
    if (slot < 0) {
        LOGE("no CPU slot for a host thread; falling back to the main CPU");
        return &e->main_cpu;
    }
    uint32_t stack_base = EMU_THREAD_STACK + (uint32_t)slot * EMU_THREAD_SIZE
                          + EMU_THREAD_SIZE - 32;
    emu_cpu *c = emu_cpu_new(e, stack_base);
    if (!c) return &e->main_cpu;
    c->id = (uint32_t)(slot + 1);
    c->errno_addr = host_errno_cell(slot + 1);   // round 128: unique per slot
    c->started_ms = now_ms();                    // round 142
    // Round 121: this CPU belongs to the calling host thread, so its identity is
    // that thread's tid (the value pthread_self has returned since round 80).
    c->guest_tid = (uint32_t)gettid();
    c->host = pthread_self();
    c->joinable = 0;
    pthread_mutex_lock(&e->lock);
    e->cpus[slot] = c;
    pthread_mutex_unlock(&e->lock);
    mine = c;
    LOGI("host thread got guest CPU %u (stack top %#x)", c->id, stack_base);
    return c;
}

uint32_t emu_call(emu *e, uint32_t fn, const uint32_t *args, int nargs) {
    emu_cpu *c = armhost_cpu;
    // Every host -> guest entry passes through here, so this is where a
    // guest -> Java -> guest recursion becomes visible: each round trip costs
    // host stack, and the UnityMain thread only has 1 MiB of it.
    static _Thread_local int call_depth;
    call_depth++;
    if (call_depth > 12) {
        char b[112];
        LOGE("guest call depth %d: %#x %s", call_depth, fn,
             describe_addr(e, fn, b, sizeof b));
    }
    // A host handler calling back in (JNI callbacks) cannot reuse the engine
    // that is suspended inside its own hook, so it gets a temporary CPU.
    if (c && c->in_host) {
        uint32_t r = emu_call_on_temp_cpu(e, fn, args, nargs);
        call_depth--;
        return r;
    }
    if (!c) c = emu_cpu_for_thread(e);
    uint32_t r = emu_call_cpu(c, fn, args, nargs);
    call_depth--;
    return r;
}

void emu_start_step_trace(int instructions) { step_budget_ = instructions; }

// ---------------------------------------------------------------------------
// CPUs and threads
// ---------------------------------------------------------------------------

emu_cpu *emu_cpu_new(emu *e, uint32_t stack_base) {
    emu_cpu *c = (emu_cpu *)calloc(1, sizeof *c);
    if (!c) return 0;
    c->e = e;
    c->stack_base = stack_base;
    c->delivery_stack = -1;
    // Round 129: no census table here - emu_cpu_new() also creates temporary CPUs
    // for deliveries, and those are made once per nested guest call (a bsearch
    // comparator can be thousands/s). A real thread's table is allocated lazily
    // by its first host call (census_note), gated on armhost.threaddump.
    // Round 128: errno is per thread, but a CPU created here does not know its
    // slot yet - the two callers below set it from the live slot index, so the
    // cells are unique by construction. Until then h_errno falls back to the
    // shared cell, which is only ever read before the CPU runs guest code.
    if (uc_open(UC_ARCH_ARM, UC_MODE_ARM, &c->uc)) {
        LOGE("uc_open failed for a new thread");
        free(c);
        return 0;
    }
    uc_ctl_set_cpu_model(c->uc, UC_CPU_ARM_CORTEX_A15);
    uint32_t cpacr = 0x00F00000, fpexc = 0x40000000;
    uc_reg_write(c->uc, UC_ARM_REG_C1_C0_2, &cpacr);
    uc_reg_write(c->uc, UC_ARM_REG_FPEXC, &fpexc);
    if (uc_mem_map_ptr(c->uc, EMU_ARENA_BASE, EMU_ARENA_SIZE, UC_PROT_ALL,
                       e->arena)) {
        LOGE("uc_mem_map_ptr failed for a new thread");
        uc_close(c->uc);
        free(c);
        return 0;
    }
    // Round 143: register the engine before it can run anything, so every later
    // flush/stop/close can be aimed at (and checked against) its owning CPU.
    eng_register(c);
    __sync_fetch_and_add(&eng_open_, 1);
    eng_ev_add("open", c->uc, c, 0);
    uc_hook hh;
    // Round 157: only with armhost.blockhook=1 (see emu_init). Unicorn consults
    // hooks at *translation* time, so this must be decided before any guest code
    // runs on the engine - which is why it is a property read at creation and not
    // a flag that could be flipped while a thread is running.
    if (blockhook_)
        uc_hook_add(c->uc, &hh, UC_HOOK_BLOCK, (void *)hook_signal, c, 0,
                    0xffffffffull);
    uc_hook_add(c->uc, &hh, UC_HOOK_INTR, (void *)hook_intr, c, 0, 0);
    uc_hook_add(c->uc, &hh, UC_HOOK_CODE, (void *)hook_code, c,
                EMU_THUNK_BASE, EMU_THUNK_BASE + EMU_THUNK_SIZE - 1);
    // Round 150: fetch and protection faults are guest SIGSEGVs too, so the same
    // hook covers unmapped *and* protected accesses (a real kernel reports
    // SEGV_MAPERR and SEGV_ACCERR through the one signal).
    uc_hook_add(c->uc, &hh, UC_HOOK_MEM_UNMAPPED | UC_HOOK_MEM_PROT,
                (void *)hook_unmapped, c, 0, 0xffffffffull);
    if (e->trace) {
        uc_hook_add(c->uc, &hh, UC_HOOK_CODE, (void *)hook_step, c,
                    0x00000000ull, 0xffffffffull);
    }
    if (watch_addr_ && !watch_after_ms_) {
        if (uc_hook_add(c->uc, &hh, UC_HOOK_MEM_WRITE, (void *)hook_watch_write,
                        c, (uint64_t)watch_addr_,
                        (uint64_t)(watch_addr_ +
                                   (watch_len_ ? watch_len_ : 8) - 1)) ==
            UC_ERR_OK)
            c->watch_armed = 1;
    }
    arm_cfgprobe(c);
    arm_strprobe(c);
    arm_lookprobe(c);
    // Round 109: push/grow traces, installed before the CPU's first instruction
    // because Unicorn checks code hooks at translation time.
    if (pushtrace_off_) {
        uint32_t a = libunity_base(c->e) + pushtrace_off_;
        uc_hook_add(c->uc, &pushtrace_hook_, UC_HOOK_CODE,
                    (void *)hook_pushtrace, c, a, a + 3);
    }
    if (growtrace_off_) {
        uint32_t a = libunity_base(c->e) + growtrace_off_;
        uc_hook_add(c->uc, &growtrace_hook_, UC_HOOK_CODE,
                    (void *)hook_growtrace, c, a, a + 3);
    }
    if (growprobe_off1_ && growprobe_off2_) {
        uint32_t b = libunity_base(c->e);
        uint32_t lo = (growprobe_off1_ < growprobe_off2_) ? growprobe_off1_
                                                         : growprobe_off2_;
        uint32_t hi = (growprobe_off1_ < growprobe_off2_) ? growprobe_off2_
                                                         : growprobe_off1_;
        uc_hook_add(c->uc, &growprobe_hook_, UC_HOOK_CODE,
                    (void *)hook_growprobe, c, b + lo, b + hi + 3);
    }
    if (blxprobe_off_) {
        uint32_t b = libunity_base(c->e);
        uc_hook_add(c->uc, &blxprobe_hook_, UC_HOOK_CODE,
                    (void *)hook_blxprobe, c, b + blxprobe_off_,
                    b + blxprobe_off_ + 0x30);
    }
    if (copyprobe_off_) {
        uint32_t a = libunity_base(c->e) + copyprobe_off_;
        uc_hook_add(c->uc, &copyprobe_hook_, UC_HOOK_CODE,
                    (void *)hook_copyprobe, c, a, a + 3);
    }
    if (allocprobe_ret_off_) {
        uint32_t b = libunity_base(c->e);
        uc_hook_add(c->uc, &allocprobe_ret_hook_, UC_HOOK_CODE,
                    (void *)hook_allocprobe_ret, c, b + allocprobe_ret_off_,
                    b + allocprobe_ret_off_ + 3);
        uc_hook_add(c->uc, &allocprobe_move_hook_, UC_HOOK_CODE,
                    (void *)hook_allocprobe_move, c, b + allocprobe_move_off_,
                    b + allocprobe_move_off_ + 3);
    }
    // Round 106: the value watch (and the fillwatch) must cover every CPU, not
    // only the main one. Before this, `armhost.watchval` was installed only on
    // the main CPU in emu_init, so a store from a guest thread was invisible.
    if (fillwatch_ || watch_val_) {
        uint64_t lo = watch_val_ ? (uint64_t)EMU_ARENA_BASE
                                 : (uint64_t)EMU_HEAP_BASE;
        uint64_t hi = watch_val_ ? (uint64_t)(EMU_ARENA_BASE + EMU_ARENA_SIZE - 1)
                                 : (uint64_t)(EMU_HEAP_BASE + EMU_HEAP_SIZE - 1);
        if (uc_hook_add(c->uc, &hh, UC_HOOK_MEM_WRITE, (void *)hook_fill_write,
                        c, lo, hi) == UC_ERR_OK)
            watch_val_armed_ = 1;
    }
    // Round 106: a CPU created while the arena-watch window is open is armed
    // too, so "all CPUs" includes threads that start after the allocation.
    if (arena_window_ && arena_all_) arm_arenawatch_cpu(c);
    {
        char prop[32];
        if (__system_property_get("armhost.threaddump", prop) > 0 && atoi(prop) != 0)
            uc_hook_add(c->uc, &hh, UC_HOOK_BLOCK, (void *)hook_step, c, 0,
                        0xffffffffull);
    }
    // Round 144: every engine gets the `yield` hint handler and the executable-page
    // write census, including temporary delivery CPUs.
    arm_insn_hooks(c);
    return c;
}

void emu_cpu_delete(emu_cpu *c) {
    if (!c) return;
    free(c->callers);           // round 129: census table + interval set
    free(c->caller_ival);
    c->callers = 0;
    c->caller_ival = 0;
    if (c->uc) {
        // Round 143: uc_close frees the engine's TCG context, its page table and
        // the engine struct itself. Doing that to an engine whose uc_emu_start is
        // still on a stack turns every later store in that run into a
        // use-after-free - the shape of the round-142 crash. Such an engine is
        // leaked (and named) instead: a leak costs memory, a close costs the
        // process.
        if (c->exec_tid) {
            __sync_fetch_and_add(&eng_close_running_, 1);
            LOGE("uc_close REFUSED: engine %p (cpu %u, temp=%d) is executing on "
                 "host tid %u (this is tid %u, depth %d); the engine is leaked "
                 "instead of freed", (void *)c->uc, c->id, c->is_temp, c->exec_tid,
                 (uint32_t)gettid(), c->exec_n);
            eng_ev_add("close-refused", c->uc, c, c->exec_tid);
            c->uc = 0;
            return;
        }
        __sync_fetch_and_add(&eng_close_, 1);
        eng_ev_add("close", c->uc, c, c->is_temp);
        eng_unregister(c->uc);
        uc_close(c->uc);
    }
    c->uc = 0;
}

static void *thread_trampoline(void *p) {
    emu_cpu *c = (emu_cpu *)p;
    armhost_cpu = c;
    // Round 121: the identity this CPU reports to the guest (pthread_self,
    // gettid) is the host tid of the thread that runs it - the value round 80
    // made pthread_self return, which /proc/self/task lists.
    c->guest_tid = (uint32_t)gettid();
    if (probe_block_off_ && !probe_block_armed_ && !probe_block_done_ &&
        c->id == 2)
        arm_block_probe(c);
    maybe_arm_watch(c);
    maybe_arm_codeprobe(c);
    maybe_arm_uprobe(c);
    maybe_arm_recprobe(c);
    uint32_t arg = c->arg[0];
    uint32_t fn = c->entry;
    uint32_t sp = (c->stack_base & ~7u);
    uint32_t lr = EMU_SENTINEL;
    uint32_t zero = 0;

    uc_reg_write(c->uc, UC_ARM_REG_R0, &arg);
    uc_reg_write(c->uc, UC_ARM_REG_R1, &zero);
    uc_reg_write(c->uc, UC_ARM_REG_R2, &zero);
    uc_reg_write(c->uc, UC_ARM_REG_R3, &zero);
    uc_reg_write(c->uc, UC_ARM_REG_SP, &sp);
    uc_reg_write(c->uc, UC_ARM_REG_LR, &lr);

    exec_enter();
    // Round 144: a pthread entry has no caller to resume it, so when a run ends at
    // a `yield` hint (EXCP_YIELD, caught by hook_insn_invalid) the trampoline has
    // to continue at the pc the hint left behind. Before this, the run ended with
    // err==UC_ERR_INSN_INVALID and the worker died; with the hint caught it ends
    // with err==UC_ERR_OK before the sentinel and the worker silently returned.
    // Only the hint reason resumes here: a uc_emu_stop from any other hook keeps
    // its old "the thread's entry is done" meaning.
    uint32_t run_pc = fn;
    for (;;) {
        emu_flush_tb_now(c);
        // Round 157: the same pre-run boundary as emu_call_cpu - this is the loop
        // that runs a guest pthread, so it is where a thread parked between two
        // host calls takes its pending signal.
        if (c->pending_sig) emu_deliver_pending_at(c->e, c, c->uc, run_pc);
        c->in_emu = 1;
        c->run_gen++;                     // round 99: generation of this run
        // Round 143: same publication as in emu_call_cpu - this is the other place
        // a uc_emu_start can be entered, and the ledger must see it.
        c->exec_tid = (uint32_t)gettid();
        c->exec_n++;
        __sync_fetch_and_add(&eng_start_, 1);
        eng_run_note(c, 0, run_pc, c->run_gen);
        eng_ev_add("start", c->uc, c, run_pc);
        uc_err err = uc_emu_start(c->uc, run_pc, EMU_SENTINEL, 0, 0);
        c->exec_n--;
        c->exec_tid = c->exec_n > 0 ? (uint32_t)gettid() : 0;
        eng_run_note(c, 1, (uint32_t)err, c->run_gen);
        eng_ev_add("end", c->uc, c, (uint32_t)err);
        c->in_emu = 0;
        if (err) {
            // Round 150: the same rule as emu_call_cpu - a fault that was
            // delivered to the guest's SIGSEGV handler is a signal return, and the
            // handler's ucontext says where the thread continues.
            if (c->fault_resume) {
                c->fault_resume = 0;
                run_pc = c->fault_resume_pc;
                c->stop = 0;
                LOGE("sigsegv: thread %u resumes at %#x from its SIGSEGV handler",
                     c->id, run_pc);
                continue;
            }
            emu_dump_fault(c, err);
            break;
        }
        uint32_t pc_now = 0;
        uc_reg_read(c->uc, UC_ARM_REG_PC, &pc_now);
        if (pc_now == EMU_SENTINEL) break;          // the entry function returned
        if (!c->resume_pending || c->resume_gen != c->run_gen ||
            c->resume_why != kHintResumeWhy)
            break;                                   // stopped for some other reason
        run_pc = c->resume_pc;
        c->resume_pending = 0;
    }
    exec_leave();

    uint32_t r0 = 0;
    uc_reg_read(c->uc, UC_ARM_REG_R0, &r0);
    c->retval = r0;
    // Round 148: a thread whose entry returned goes through the same bionic exit
    // path as one that called pthread_exit - the cleanup stack and then the pthread
    // key destructors. Mono's GC uses both to unregister a dying thread; without
    // them the collector keeps a GC_thread node for a tid whose host thread is gone
    // and every stop-the-world after that waits for an acknowledgement that cannot
    // be posted (the round-147 freeze).
    hostlibc_thread_exit(c->e, c, "entry returned");
    c->exited = 1;
    return 0;
}

int emu_thread_start(emu *e, uint32_t entry, uint32_t arg, uint32_t *out_id,
                     uint32_t *out_host_thread) {
    if (!entry) return -1;
    pthread_mutex_lock(&e->lock);
    int slot = -1;
    for (int i = 0; i < EMU_MAX_THREADS; i++) {
        if (!e->cpus[i]) { slot = i; break; }
    }
    emu_cpu *reap = 0;
    int reap_kept = 0;
    if (slot < 0) {
        // Round 142: a detached thread that has exited can never be joined, so
        // its slot and its engine are dead weight. Reclaim the slot instead of
        // failing pthread_create with EAGAIN (a guest reads that as "the worker
        // never started"). The row moves to the retired list, so the thread is
        // still reported as one that existed and exited.
        for (int i = 0; i < EMU_MAX_THREADS; i++) {
            emu_cpu *x = e->cpus[i];
            if (!x || !x->exited || x->joinable) continue;
            e->cpus[i] = 0;
            x->exit_ms = now_ms();
            slot = i;
            reap = x;
            if (e->nretired < EMU_MAX_THREADS) {
                e->retired[e->nretired++] = x;
                reap_kept = 1;
            }
            LOGE("guest thread slot %d reclaimed from an exited detached thread "
                 "(%u); no free slot was left", i, x->id);
            break;
        }
    }
    if (slot < 0) { pthread_mutex_unlock(&e->lock); return -1; }

    uint32_t stack_base = EMU_THREAD_STACK + (uint32_t)slot * EMU_THREAD_SIZE
                          + EMU_THREAD_SIZE - 32;
    emu_cpu *c = emu_cpu_new(e, stack_base);
    if (!c) { pthread_mutex_unlock(&e->lock); return -1; }
    c->id = (uint32_t)(slot + 1);
    c->errno_addr = host_errno_cell(slot + 1);   // round 128: unique per slot
    c->started_ms = now_ms();                    // round 142: age in the dump
    c->entry = entry;
    c->arg[0] = arg;
    c->joinable = 1;
    e->cpus[slot] = c;
    {
        // The entry address names the thread: Unity's workers start at its own
        // thread trampolines, so "which worker was created and which never was"
        // can be read straight out of the log.
        char b1[112];
        LOGE("guest thread %u started at %#x [%s] (arg %#x)", c->id, entry,
             describe_addr(e, entry, b1, sizeof b1), arg);
    }
    pthread_mutex_unlock(&e->lock);
    if (reap) {
        emu_cpu_delete(reap);   // close the dead engine, keep the row if retired
        if (!reap_kept) free(reap);
    }

    if (pthread_create(&c->host, 0, thread_trampoline, c) != 0) {
        LOGE("guest pthread_create: host thread spawn failed");
        pthread_mutex_lock(&e->lock);
        e->cpus[slot] = 0;
        pthread_mutex_unlock(&e->lock);
        emu_cpu_delete(c);
        free(c);
        return -1;
    }
    if (out_id) *out_id = c->id;
    if (out_host_thread) *out_host_thread = c->id;
    return 0;
}

emu_cpu *emu_cpu_by_id(emu *e, uint32_t id) {
    if (!id || id > EMU_MAX_THREADS) return 0;
    return e->cpus[id - 1];
}

// Round 129: the measurement that decides STUCK vs SLOW. Per interval it prints
// host calls/s and translated blocks/s (does anything move?) and the number of
// *distinct* caller LRs seen since the previous dump (is the movement new work,
// or the same call site over and over?). Then the hottest caller LRs, each with
// its thunk and the runtime's own module+offset label - nearest-export names are
// not identifications, so the offset is the identification here.
static void dump_caller_census(emu *e, emu_cpu *c) {
    if (!c->callers) return;
    int64_t now = now_ms();
    int64_t dt = now - c->caller_prev_ms;
    uint64_t dcalls = c->host_calls - c->caller_prev_calls;
    uint32_t dblocks = c->blocks - c->caller_prev_blocks;
    if (!c->caller_prev_valid || dt <= 0) {
        dt = 1;
        dcalls = c->host_calls;
        dblocks = c->blocks;
    }
    uint32_t distinct = c->caller_ival_used;
    int capped = c->caller_ival_capped;
    // One walk for the per-LR interval deltas (also feeds the "recorded calls"
    // figure, which is less than dcalls only if the LR was evicted).
    uint64_t recorded = 0;
    for (uint32_t i = 0; i < EMU_CALLER_SLOTS; i++) {
        emu_caller_ent *en = &c->callers[i];
        if (!en->lr) continue;
        en->delta = en->count - en->prev;
        en->prev = en->count;
        recorded += en->delta;
    }
    LOGE("  cpu %u progress: interval=%.2f s host calls=%llu (%llu/s) blocks=%llu "
         "(%llu/s) distinct callers in interval=%u%s | total calls=%llu "
         "recorded=%llu evictions=%u",
         c->id, (double)dt / 1000.0, (unsigned long long)dcalls,
         (unsigned long long)(dcalls * 1000u / (uint64_t)dt),
         (unsigned long long)dblocks,
         (unsigned long long)((uint64_t)dblocks * 1000u / (uint64_t)dt),
         distinct, capped ? " (capped)" : "", (unsigned long long)c->host_calls,
         (unsigned long long)recorded, c->callers_evictions);
    // Top 24 by cumulative count, single pass with a short insertion list (a
    // full sort per dump over 8192 slots x 30 CPUs would dominate the dump).
    // Idle CPUs only get the progress line: no calls in the interval means the
    // cumulative list is unchanged and repeating it 30 times per dump is noise.
    uint32_t tl[24], tc[24], td[24];
    const char *tn[24];
    int shown = 0;
    for (uint32_t i = 0; recorded && i < EMU_CALLER_SLOTS; i++) {
        emu_caller_ent *en = &c->callers[i];
        if (!en->lr) continue;
        if (shown == 24 && en->count <= tc[23]) continue;
        uint32_t clr = en->lr, cc = en->count, cd = en->delta;
        const char *cn = en->thunk;
        int pos = shown < 24 ? shown : 23;
        while (pos > 0 && tc[pos - 1] < cc) {
            tc[pos] = tc[pos - 1];
            tl[pos] = tl[pos - 1];
            td[pos] = td[pos - 1];
            tn[pos] = tn[pos - 1];
            pos--;
        }
        tc[pos] = cc;
        tl[pos] = clr;
        td[pos] = cd;
        tn[pos] = cn;
        if (shown < 24) shown++;
    }
    if (shown) {
        LOGE("  cpu %u caller census: top %d of %u stored caller LRs (%llu calls in "
             "interval):",
             c->id, shown, c->callers_used, (unsigned long long)recorded);
        for (int i = 0; i < shown; i++) {
            char lb[112];
            describe_addr(e, tl[i], lb, sizeof lb);
            LOGE("    cpu %u caller #%d lr=%#x [%s] via %s count=%u (+%u, %.1f%%)",
                 c->id, i + 1, tl[i], lb, tn[i] ? tn[i] : "?", tc[i], td[i],
                 dcalls ? 100.0 * (double)td[i] / (double)dcalls : 0.0);
        }
    }
    // Baseline for the next interval; the distinct-LR set is interval-only.
    c->caller_prev_valid = 1;
    c->caller_prev_calls = c->host_calls;
    c->caller_prev_blocks = c->blocks;
    c->caller_prev_ms = now;
    memset(c->caller_ival, 0, EMU_CALLER_IVAL * sizeof *c->caller_ival);
    c->caller_ival_used = 0;
    c->caller_ival_capped = 0;
}

// Round 142: does this host tid still exist? (defined with the /proc inventory
// below, but dump_one_thread needs it for the per-row alive/gone label)
static int host_task_exists(unsigned tid);

// Where every guest thread is, without touching its engine: pc/lr/sp are cached
// at each host call and each block, which is enough to see who waits for whom
// when the render pump stops.
static void dump_one_thread(emu *e, emu_cpu *c) {
    char b1[112], b2[112];
    char last[3][40] = {"", "", ""};
    int n = 0;
    for (int i = c->hist_i > 3 ? c->hist_i - 3 : 0; i < c->hist_i; i++) {
        const char *nm = c->hist[i & 15].name ? c->hist[i & 15].name : "?";
        if (n < 3) snprintf(last[n], sizeof last[0], "%s", nm);
        n++;
    }
    // How many blocks this thread ran since the previous dump: zero means it is
    // not executing, and in_emu says whether it is parked inside the interpreter
    // or inside a host handler.
    static uint32_t prev_blocks[EMU_MAX_THREADS + 1];
    static int prev_valid[EMU_MAX_THREADS + 1];
    int slot = c->id <= EMU_MAX_THREADS ? c->id : EMU_MAX_THREADS;
    uint32_t delta = prev_valid[slot] ? c->blocks - prev_blocks[slot] : 0;
    prev_blocks[slot] = c->blocks;
    prev_valid[slot] = 1;
    LOGE("  thread %u%s: %s pc=%#x [%s] lr=%#x [%s] sp=%#x calls=%llu blocks=%u (+%u) host-tid=%u (%s, up %llds)  last: %s %s %s",
         c->id,
         c->exited ? " (exited)" : (c->exiting ? " (exiting)" : ""),
         c->in_emu ? "RUNNING" : (c->in_host ? "IN-HOST-CALL" : "idle"),
         c->pc,
         describe_addr(e, c->pc, b1, sizeof b1), c->lr,
         describe_addr(e, c->lr, b2, sizeof b2), c->sp,
         (unsigned long long)c->host_calls, c->blocks, delta,
         // Round 139/142: the tid recorded when this CPU was bound to its host
         // thread - NOT gettid(), which is the thread doing the dumping. Round
         // 142 also checks it still exists: a row whose host thread is gone is
         // labelled `gone` instead of silently looking alive.
         (unsigned)c->guest_tid,
         (!c->guest_tid) ? "no tid"
                         : (host_task_exists(c->guest_tid) ? "alive" : "gone"),
         (long long)((now_ms() - c->started_ms) / 1000),
         last[0], last[1], last[2]);
    dump_caller_census(e, c);   // round 129: loop vs progress for this thread
    // Guest call chain. libunity is built with a frame pointer, so r11 points at
    // a chain of { saved r11, return address } records - a real backtrace instead
    // of scanning the stack for words that look like code.
    if (c->fp) {
        char chain[512];
        int off = 0;
        uint32_t fp = c->fp;
        for (int depth = 0; depth < 12 && fp; depth++) {
            if (fp < EMU_ARENA_BASE + 0x09000000u ||
                fp >= EMU_ARENA_BASE + e->arena_size - 8)
                break;
            uint32_t next = *(const uint32_t *)(uintptr_t)fp;
            uint32_t ret = *(const uint32_t *)(uintptr_t)(fp + 4);
            if (ret < EMU_MODULE_BASE) break;
            char sym[96];
            describe_addr(e, ret, sym, sizeof sym);
            if (off < (int)sizeof chain - 48) off += snprintf(chain + off, sizeof chain - off, "%s <- ", sym);
            if (next <= fp) break;
            fp = next;
        }
        if (off) LOGE("    chain: %s", chain);
    }
    // Recent blocks, oldest first: a guest thread that never calls a host
    // function (a spin on an atomic, for instance) is invisible otherwise.
    if (c->ring_i > 0) {
        char line[400];
        int off = 0;
        int start = c->ring_i > 12 ? c->ring_i - 12 : 0;
        for (int i = start; i < c->ring_i && off < (int)sizeof line - 12; i++) {
            uint32_t a = c->ring[i % 96];
            if (!a) continue;
            if (off < (int)sizeof line - 48) off += snprintf(line + off, sizeof line - off, "%x ", a);
        }
        LOGE("    blocks: %s", line);
    }
}

uint64_t emu_raise_ignored;
// ---------------------------------------------------------------------------
// Round 142: the authoritative host-thread inventory.
//
// The guest CPU rows below are only the threads this runtime created. The
// process also has Java threads (UnityMain, UnityChoreographer, the ART GC and
// binder threads) and host threads that never called into the guest; and a guest
// CPU row can be absent for an honest reason - the guest thread was joined and
// its slot recycled. /proc/self/task lists what really exists, with the kernel's
// state and comm name, so "the accept thread is not in the dump" can be answered
// instead of guessed. It also proves whether the host tid a CPU recorded is
// still a live thread.
// ---------------------------------------------------------------------------
static int host_task_state(unsigned tid, char *comm, size_t comm_n) {
    char path[64], buf[512];
    snprintf(path, sizeof path, "/proc/self/task/%u/comm", tid);
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    if (comm && comm_n) {
        if (!fgets(buf, sizeof buf, f)) buf[0] = 0;
        size_t n = strlen(buf);
        while (n && (buf[n - 1] == '\n' || buf[n - 1] == '\r')) buf[--n] = 0;
        snprintf(comm, comm_n, "%s", buf);
    }
    fclose(f);
    snprintf(path, sizeof path, "/proc/self/task/%u/stat", tid);
    f = fopen(path, "r");
    if (!f) return -1;
    if (!fgets(buf, sizeof buf, f)) buf[0] = 0;
    fclose(f);
    char *rp = strrchr(buf, ')');
    if (!rp || rp[1] != ' ') return -1;
    return (unsigned char)rp[2];
}

static int host_task_exists(unsigned tid) {
    char path[64];
    struct stat st;
    snprintf(path, sizeof path, "/proc/self/task/%u", tid);
    return stat(path, &st) == 0;
}

static void dump_host_task_inventory(emu *e) {
    DIR *d = opendir("/proc/self/task");
    if (!d) {
        LOGE("host tasks: /proc/self/task unreadable (errno=%d)", errno);
        return;
    }
    LOGE("host tasks (/proc/self/task): every live host thread, its kernel state "
         "and the guest cpu bound to it:");
    struct dirent *de;
    int n = 0, unbound = 0;
    while ((de = readdir(d))) {
        if (!isdigit((unsigned char)de->d_name[0])) continue;
        unsigned tid = (unsigned)atoi(de->d_name);
        if (!tid) continue;
        char comm[64] = "?";
        int st = host_task_state(tid, comm, sizeof comm);
        int cpu = -1;
        if (e->main_cpu.guest_tid == tid) cpu = 0;
        else
            for (int i = 0; i < EMU_MAX_THREADS; i++) {
                emu_cpu *c = e->cpus[i];
                if (c && c->guest_tid == tid) { cpu = (int)c->id; break; }
            }
        if (cpu < 0) {
            unbound++;
            LOGE("  host task %u state=%c comm=%s -> no guest cpu (Java or runtime "
                 "host thread)", tid, st > 0 ? st : '?', comm);
        } else {
            LOGE("  host task %u state=%c comm=%s -> guest cpu %d", tid,
                 st > 0 ? st : '?', comm, cpu);
        }
        n++;
    }
    closedir(d);
    LOGE("host tasks: %d alive, %d without a guest cpu", n, unbound);
    // The reverse check: a guest cpu whose host thread is gone must say so, not
    // disappear from the inventory.
    for (int i = 0; i < EMU_MAX_THREADS; i++) {
        emu_cpu *c = e->cpus[i];
        if (!c || !c->guest_tid) continue;
        if (!host_task_exists(c->guest_tid))
            LOGE("  guest cpu %u: host thread %u is NOT in /proc/self/task%s",
                 c->id, c->guest_tid, c->exited ? " (its run has ended)"
                                                : " (BUG: still marked live)");
    }
    if (e->nretired) {
        LOGE("retired guest threads (joined; kept so a thread that existed and "
             "exited cannot be mistaken for one that never existed):");
        for (int i = 0; i < e->nretired; i++) {
            emu_cpu *c = e->retired[i];
            char b[96];
            LOGE("  retired #%d: thread %u entry=%#x [%s] host-tid=%u started=%lldms "
                 "ran=%lldms calls=%llu blocks=%u retval=%#x",
                 i, c->id, c->entry, describe_addr(e, c->entry, b, sizeof b),
                 (unsigned)c->guest_tid, (long long)c->started_ms,
                 (long long)(c->exit_ms - c->started_ms),
                 (unsigned long long)c->host_calls, c->blocks, c->retval);
        }
    }
}

void emu_dump_threads(emu *e) {
    char b3[112];
    // Heap accounting: Unity logs "System out of memory!" during rendering, so the
    // question is whether the bump pointer keeps climbing (a leak) or plateaus
    // (one big reservation the allocator is honouring).
    {
        uint32_t used = (heap_top_ > EMU_HEAP_BASE) ? (heap_top_ - EMU_HEAP_BASE) : 0;
        LOGE("heap: %u MiB used of %u MiB | alloc %llu KiB in %llu (bump %llu KiB in "
             "%llu, reuse %llu KiB, reserve-at %llu KiB in %llu) | free %llu KiB in "
             "%llu (dropped %llu KiB in %llu, slots %d/%d) | >=1MiB %llu KiB in %llu",
             used >> 20, EMU_HEAP_SIZE >> 20,
             (unsigned long long)(alloc_bytes_ >> 10), (unsigned long long)alloc_count_,
             (unsigned long long)(carve_bytes_ >> 10), (unsigned long long)carve_count_,
             (unsigned long long)(reuse_bytes_ >> 10),
             (unsigned long long)(at_bytes_ >> 10), (unsigned long long)at_count_,
             (unsigned long long)(free_bytes_ >> 10), (unsigned long long)free_count_total_,
             (unsigned long long)(free_dropped_ >> 10), (unsigned long long)free_drop_count_,
             free_slots_peak_, FREE_SLOTS,
             (unsigned long long)(big_bytes_ >> 10), (unsigned long long)big_count_);
        {
            uint64_t accounted = carve_bytes_ + at_bytes_;
            uint64_t gap = (uint64_t)used > accounted ? (uint64_t)used - accounted : 0;
            {
                uint32_t pb = heap_pool_base();
                uint32_t used = pool_top_ > pb ? pool_top_ - pb : 0;
                LOGE("heap: pool %u KiB used of %u KiB (blocks <= %u B, only when full)",
                     used >> 10, HEAP_POOL_SIZE >> 10, HEAP_POOL_MAX);
                {
                    char line[400];
                    int o2 = 0;
                    o2 += snprintf(line + o2, sizeof line - o2, "%llu failed:",
                                   (unsigned long long)fail_total_);
                    for (int i = 0; i < fail_sizes_n_ && i < 10 &&
                                    o2 < (int)sizeof line - 40; i++)
                        o2 += snprintf(line + o2, sizeof line - o2, " %u=%llu",
                                       fail_sizes_[i].need,
                                       (unsigned long long)fail_sizes_[i].count);
                    LOGE("heap: %s", line);
                }
            }
            LOGE("heap: max alloc %u KiB at pc=%#x [%s] | gap %llu KiB",
                 max_alloc_bytes_ >> 10, max_alloc_pc_,
                 describe_addr(e, max_alloc_pc_, b3, sizeof b3),
                 (unsigned long long)(gap >> 10));
        }
        {
            // Top allocators by bytes. A single site holding most of the heap is
            // a loop/leak to fix; a long flat list is asset bulk, which needs a
            // different lever.
            int idx[HEAP_SITES];
            for (int i = 0; i < sites_n_; i++) idx[i] = i;
            int shown = sites_n_ < 8 ? sites_n_ : 8;
            for (int a = 0; a < shown; a++) {
                int best = a;
                for (int b = a + 1; b < sites_n_; b++)
                    if (sites_[idx[b]].bytes > sites_[idx[best]].bytes) best = b;
                int t2 = idx[a]; idx[a] = idx[best]; idx[best] = t2;
            }
            char line[560];
            int off = 0;
            for (int a = 0; a < shown && off < (int)sizeof line - 140; a++) {
                char sb[100];
                describe_addr(e, sites_[idx[a]].site, sb, sizeof sb);
                int w = snprintf(line + off, sizeof line - off, "%s %lluKi/%llu | ",
                                 sb,
                                 (unsigned long long)(sites_[idx[a]].bytes >> 10),
                                 (unsigned long long)sites_[idx[a]].count);
                if (w > 0) off += w;
            }
            line[off < (int)sizeof line ? off : (int)sizeof line - 1] = 0;
            LOGE("heap: top sites (caller of malloc): %s", line);
        }
        {
            int idx[HEAP_UP_SITES];
            for (int i = 0; i < sites2_n_; i++) idx[i] = i;
            int shown = sites2_n_ < 10 ? sites2_n_ : 10;
            for (int a = 0; a < shown; a++) {
                int best = a;
                for (int b = a + 1; b < sites2_n_; b++)
                    if (sites2_[idx[b]].bytes > sites2_[idx[best]].bytes) best = b;
                int t2 = idx[a]; idx[a] = idx[best]; idx[best] = t2;
            }
            char line[560];
            int off = 0;
            for (int a = 0; a < shown && off < (int)sizeof line - 140; a++) {
                char sb[100];
                describe_addr(e, sites2_[idx[a]].site, sb, sizeof sb);
                int w = snprintf(line + off, sizeof line - off, "%s %lluKi/%llu | ",
                                 sb,
                                 (unsigned long long)(sites2_[idx[a]].bytes >> 10),
                                 (unsigned long long)sites2_[idx[a]].count);
                if (w > 0) off += w;
            }
            line[off < (int)sizeof line ? off : (int)sizeof line - 1] = 0;
            LOGE("heap: top sites (one frame up, %d seen/%d kept/%d dropped): %s",
                 sites2_seen_, sites2_n_, sites2_dropped_, line);
        }
    }
    {
        // Round 95/96: the bsearch binding was changed from a stub to the real
        // guest-comparator implementation; the split counters decide whether the
        // comparator ran at all and what it returned. cfg_calls_ is the
        // compile-context count (only meaningful when armhost.cfgprobe is armed).
        uint64_t v[6] = {0, 0, 0, 0, 0, 0};
        hostlibc_bsearch_stats(v);
        LOGE("bsearch: entered=%llu early=%llu cmp=%llu (<0=%llu ==0=%llu >0=%llu) "
             "| cfg calls=%llu",
             (unsigned long long)v[0], (unsigned long long)v[1],
             (unsigned long long)v[2], (unsigned long long)v[3],
             (unsigned long long)v[4], (unsigned long long)v[5],
             (unsigned long long)cfg_calls_);
    }
    {
        // Round 114: the zlib import was previously a `bx lr` thunk, so the
        // guest decompressed nothing and looped. These totals make the real
        // binding auditable: which entry points ran and what inflate returned.
        // Round 134 adds the time spent inside inflate itself, so the loader's
        // rate can be split into decompression and everything else.
        uint64_t z[11] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
        hostlibc_zlib_stats(z);
        LOGE("zlib: inflateInit2_=%llu inflate=%llu inflateEnd=%llu | inflate "
             "rets Z_OK=%llu STREAM_END=%llu BUF_ERROR=%llu DATA_ERROR=%llu "
             "STREAM_ERROR=%llu other=%llu | inflate time=%llu ms (max %llu us)",
             (unsigned long long)z[0], (unsigned long long)z[1],
             (unsigned long long)z[2], (unsigned long long)z[3],
             (unsigned long long)z[4], (unsigned long long)z[5],
             (unsigned long long)z[6], (unsigned long long)z[7],
             (unsigned long long)z[8], (unsigned long long)(z[9] / 1000000),
             (unsigned long long)(z[10] / 1000));
    }
    {
        // Round 134: the nanosleep census. Unity's Sleep(0.01) was a no-op until
        // this round (the timespec pointer was read as tv_sec/tv_nsec), so the
        // requested-versus-slept pair is the direct evidence that it now sleeps.
        uint64_t ns[7] = {0, 0, 0, 0, 0, 0, 0};
        hostlibc_nanosleep_stats(ns);
        LOGE("nanosleep: calls=%llu req=%llu ms slept=%llu ms clamped=%llu bad=%llu "
             "eintr=%llu rem-written=%llu",
             (unsigned long long)ns[0], (unsigned long long)(ns[1] / 1000000),
             (unsigned long long)(ns[2] / 1000000), (unsigned long long)ns[3],
             (unsigned long long)ns[4], (unsigned long long)ns[5],
             (unsigned long long)ns[6]);
    }
    // Round 134: per-descriptor and per-path file I/O accounting, which is what
    // says whether the asset loader crawls because of our file layer or because
    // the guest asks slowly.
    hostlibc_io_dump();
    {
        // Round 115: EGL handle translation must be auditable. calls counts
        // entries that ran egl_prepare(); rejected counts null/unknown handles
        // that were refused instead of being forwarded to the driver.
        // Round 145: the swap line now reports the driver's answer, not just the
        // guest's call: ok/fail are EGL_TRUE/EGL_FALSE returns, null is the
        // number of calls that found no host function (it was printed as
        // "(no host fn=N)" and read backwards), and win=created/destroyed
        // separates a dead surface from a black frame.
        uint64_t g[26] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                          0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
        egl_stats(g);
        LOGE("egl: entry calls=%llu rejected=%llu | handles minted=%llu "
             "translated=%llu unknown=%llu table-full=%llu | eglSwapBuffers "
             "shim=%llu null=%llu ok=%llu fail=%llu last=%llu err=%#llx | "
             "win=%llu created/%llu destroyed | thunk=%u",
             (unsigned long long)g[0], (unsigned long long)g[1],
             (unsigned long long)g[2], (unsigned long long)g[3],
             (unsigned long long)g[4], (unsigned long long)g[5],
             (unsigned long long)g[6], (unsigned long long)g[7],
             (unsigned long long)g[8], (unsigned long long)g[9],
             (unsigned long long)g[12], (unsigned long long)g[13],
             (unsigned long long)g[10], (unsigned long long)g[11],
             hostlibc_swap_thunk_calls());
        // Round 146: the content half of the same question. presents counts
        // eglSwapBuffers entries; sampled counts the ones whose back buffer was
        // read back; nonblack counts samples that had any non-black pixel;
        // first-content is the present number where content first appeared
        // (0 = never). draws/clears/gl-calls are the whole run.
        LOGE("gl content: presents=%llu sampled=%llu nonblack=%llu first-content="
             "%llu | gl-calls=%llu draws=%llu clears=%llu | game glGetError "
             "returned an error %llu times | texstorage=%llu texsub=%llu "
             "texbytes=%llu fmt-substitute=%#x",
             (unsigned long long)g[14], (unsigned long long)g[15],
             (unsigned long long)g[16], (unsigned long long)g[17],
             (unsigned long long)g[20], (unsigned long long)g[18],
             (unsigned long long)g[19], (unsigned long long)g[21],
             (unsigned long long)g[22], (unsigned long long)g[23],
             (unsigned long long)g[24], (unsigned)g[25]);
    }
    {
        // Round 132: the GL surface. eglGetProcAddress requests are split into
        // supported (a thunk was returned) and unsupported (logged once, 0
        // returned); the generated table reports how many of its 264 names the
        // driver actually resolved, and how often a resolved name was missing.
        uint64_t p[4] = {0, 0, 0, 0};
        uint64_t gg[5] = {0, 0, 0, 0, 0};
        egl_proc_stats(p);
        gles_gen_stats(gg);
        LOGE("gl proc: requested=%llu thunked=%llu unsupported=%llu distinct-"
             "unsupported=%llu | driver resolved=%llu missing=%llu missing-calls="
             "%llu map staged=%llu failed=%llu",
             (unsigned long long)p[0], (unsigned long long)p[1],
             (unsigned long long)p[2], (unsigned long long)p[3],
             (unsigned long long)gg[0], (unsigned long long)gg[1],
             (unsigned long long)gg[2], (unsigned long long)gg[3],
             (unsigned long long)gg[4]);
    }
    {
        // Round 116: generic native forwarding. registered counts methods the
        // guest registered that now have a host trampoline; forwarded counts
        // Java->guest calls; failed counts stopped calls and unsupported shapes.
        uint64_t nv[4] = {0, 0, 0, 0};
        jnibridge_native_stats(nv);
        LOGE("natives: registered=%llu forwarded=%llu failed=%llu classes=%llu",
             (unsigned long long)nv[0], (unsigned long long)nv[1],
             (unsigned long long)nv[2], (unsigned long long)nv[3]);
    }
    {
        // Round 117: the synchronisation tables grow and recycle slots. used/
        // allocated shows the live set against the slot array; new/destroy/reuse
        // show growth and recycling, and fail counts any allocation failure.
        uint64_t sv[10] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
        hostlibc_sync_stats(sv);
        LOGE("sync: mutex=%llu/%llu cond=%llu/%llu sem=%llu/%llu | new=%llu "
             "destroy=%llu reuse=%llu fail=%llu",
             (unsigned long long)sv[0], (unsigned long long)sv[1],
             (unsigned long long)sv[2], (unsigned long long)sv[3],
             (unsigned long long)sv[4], (unsigned long long)sv[5],
             (unsigned long long)sv[6], (unsigned long long)sv[7],
             (unsigned long long)sv[8], (unsigned long long)sv[9]);
    }
    {
        // Round 118: blocking host calls wake every 20 ms and deliver pending
        // guest signals themselves. deliveries > 0 means a collector's signal
        // reached a thread that was parked inside a host call.
        uint64_t bv[8] = {0, 0, 0, 0, 0, 0, 0, 0};
        emu_blocked_stats(e, bv);
        LOGE("blocked: calls=%llu wakeups=%llu deliveries=%llu timeouts=%llu | "
             "thread2 calls=%llu wakeups=%llu deliveries=%llu timeouts=%llu",
             (unsigned long long)bv[0], (unsigned long long)bv[1],
             (unsigned long long)bv[2], (unsigned long long)bv[3],
             (unsigned long long)bv[4], (unsigned long long)bv[5],
             (unsigned long long)bv[6], (unsigned long long)bv[7]);
    }
    // Round 119: per-semaphore census, sorted by sem_wait count.
    hostlibc_sem_census(e);
    // Round 144: the other half of a stall - the guest mutexes that are held or
    // waited for, with the holder named (cpu/tid/depth).
    hostlibc_mutex_census(e);
    // Round 133: the last 64 wait/post/trywait events (which event came last
    // before a waiter blocked, and whether a post arrived while nobody waited),
    // and the object around each semaphore with a live waiter.
    hostlibc_sem_events(e);
    hostlibc_sem_context(e);
    // Round 142: the condition-variable equivalent. The frame thread parks in
    // pthread_cond_wait at libunity+0x545390 and nothing wakes it, so the same
    // evidence that found the semaphore edge in round 133 is printed for conds:
    // per-object waits/wakes/timeouts/signals/lost and the last 64 events with
    // their guest call sites, then the object around a live waiter.
    hostlibc_cond_census(e);
    hostlibc_cond_events(e);
    hostlibc_cond_context(e);
    // Round 133: the player-loop words the frame thread reads per iteration.
    hostlibc_loop_probe(e);
    // Round 128: errno writes and the per-CPU cells behind __errno().
    hostlibc_errno_report(e);
    // Round 138: the socket/name-resolution per-entry-point ok/errno tally and
    // the qsort comparator count.
    hostlibc_socket_report();
    // Round 128: opens per assembly path (was written in round 127 but never
    // called, so the 79,586-open spin had no per-path counter in the log).
    host_asm_report();
    // Round 136: the *.config file surface (open/fopen/stat/access/read with
    // result, errno and the size the guest sees).
    hostlibc_config_report();
    // Round 121: signal deliveries and their outcome (a delivery that faults is
    // counted by hook_unmapped and is not a success).
    LOGE("deliveries: ran=%llu ok=%llu faults=%llu | stacks in-use=%d peak=%d "
         "exhausted=%d regions=%d",
         (unsigned long long)deliveries_ran_, (unsigned long long)deliveries_ok_,
         (unsigned long long)temp_faults_, delivery_stack_in_use_,
         delivery_stack_peak_, delivery_stack_exhausted_, delivery_stack_count_);
    // Round 155: execution-lock contention. `contended` counts the acquisitions
    // that had to wait (either entering a guest call or coming back from a
    // blocking host call - a socket read drops this lock and takes it back), and
    // `waited` is what they cost. This is the price of "one engine runs at a
    // time" paid per host call; a 1-byte-at-a-time socket reader pays it per
    // byte, so this line is where a 3 s HTTP round trip that the server answered
    // in 0.1 s shows up.
    {
        uint64_t cn = 0, cns = 0, cmx = 0;
        unsigned cworst = 0;
        pthread_mutex_lock(&e->lock);
        for (int i = 0; i < EMU_MAX_THREADS; i++) {
            emu_cpu *c = e->cpus[i];
            if (!c) continue;
            cn += c->exec_wait_n;
            cns += c->exec_wait_ns;
            if (c->exec_wait_max_ns > cmx) { cmx = c->exec_wait_max_ns; cworst = c->id; }
        }
        pthread_mutex_unlock(&e->lock);
        LOGE("exec lock: contended=%llu waited=%llu ms max=%llu ms (thread %u)",
             (unsigned long long)cn, (unsigned long long)(cns / 1000000ULL),
             (unsigned long long)(cmx / 1000000ULL), cworst);
    }
    // Round 150: guest memory faults that became a guest SIGSEGV. `delivered` is
    // every delivery attempted, `resumed` the ones whose handler redirected the
    // thread (a resumed fault is *not* a cpu error), `unmodified` the handlers
    // that returned without touching the ucontext, and `guarded` the livelock /
    // nesting refusals.
    LOGE("sigsegv: delivered=%llu resumed=%llu unmodified=%llu no-handler=%llu "
         "guarded=%llu handler-faulted=%llu | off=%d",
         (unsigned long long)sigsegv_delivered_, (unsigned long long)sigsegv_resumed_,
         (unsigned long long)sigsegv_unmodified_,
         (unsigned long long)sigsegv_nohandler_, (unsigned long long)sigsegv_guard_,
         (unsigned long long)sigsegv_handler_faults_, sigsegv_off_);
    // Round 130: the temporary-CPU pool. `created` should stay at a handful per
    // host thread while `reused` follows the nested-call rate; `fallback` > 0
    // means nesting exceeded the pool (or an engine could not be restored).
    LOGE("tempcpu: created=%llu reused=%llu live=%d fallback=%llu maxdepth=%d "
         "skipped-running=%llu stack-exhausted=%llu",
         (unsigned long long)temp_cpus_created_,
         (unsigned long long)temp_cpu_reused_, temp_cpu_live_,
         (unsigned long long)temp_cpu_fallbacks_, temp_cpu_maxdepth_,
         (unsigned long long)temp_cpu_skipped_running_,
         (unsigned long long)temp_stack_exhausted_);
    // Round 156: where a nested host<->guest call's cost goes (only with
    // armhost.cost=1; see cost_dump).
    if (cost_enabled()) cost_dump();
    // Round 143: the engine ledger. Every number here must stay 0 except open,
    // close, starts and flush: close-refused / reentrant / flush-in-run /
    // stop-foreign / lease-busy / release-running are all "an engine was touched
    // while it was executing", i.e. the class of defect the round-142 crash is.
    LOGE("engines: open=%llu close=%llu close-refused=%llu starts=%llu "
         "reentrant=%llu flush=%llu flush-in-run=%llu stop=%llu stop-foreign=%llu | "
         "leases=%llu lease-busy=%llu release-running=%llu | rmcache=%llu "
         "deferred=%llu foreign=%llu | tb-ops=%llu deferred-in-run=%llu "
         "applied-late=%llu",
         (unsigned long long)eng_open_, (unsigned long long)eng_close_,
         (unsigned long long)eng_close_running_, (unsigned long long)eng_start_,
         (unsigned long long)eng_reentrant_, (unsigned long long)eng_flush_,
         (unsigned long long)eng_flush_in_run_, (unsigned long long)eng_stop_,
         (unsigned long long)eng_stop_foreign_, (unsigned long long)eng_lease_,
         (unsigned long long)eng_lease_busy_,
         (unsigned long long)eng_release_running_, (unsigned long long)eng_rmcache_,
         (unsigned long long)eng_rmcache_deferred_,
         (unsigned long long)eng_rmcache_foreign_,
         (unsigned long long)eng_mut_, (unsigned long long)eng_mut_in_run_,
         (unsigned long long)eng_mut_late_);
    // Round 131: every JNIEnv slot the bridge could not answer, with hit counts.
    // This replaces the one-shot "unimplemented JNIEnv slot N" as the way gaps are
    // found: one capture now lists all of them and how often each was reached.
    {
        char slots[420];
        int distinct = arm_jni_slot_census(slots, (int)sizeof slots);
        LOGE("jni: unimplemented slots: %s | total=%llu distinct=%d", slots,
             (unsigned long long)arm_jni_slot_total(), distinct);
    }
    // Round 136: JNIEnv wall clock per slot (calls / total ms / max ms). This is
    // the table that names one CallVoidMethodV that never returned.
    {
        char t[420];
        arm_jni_time_dump(t, (int)sizeof t);
        LOGE("jni time: %s", t);
    }
    // Round 153: the reference ledger (handles minted / live / claims / released /
    // re-acquired / mis-marshalled arguments, and the guest local frames). A
    // handle that goes stale, or a guest handle handed to ART untranslated,
    // changes one of these numbers; the per-event lines carry slot and guest pc.
    {
        char r[512];
        int n = arm_jni_ref_dump(r, (int)sizeof r);
        if (n > 0) LOGE("jni refs: %s", r);
    }
    // Round 154: the direct-ByteBuffer staging cache (UnityWebRequest's
    // uploadCallback/downloadCallback). `cache full` is the failure that left the
    // guest with a raw Java buffer it could not address.
    {
        char r[320];
        arm_jni_buffer_dump(r, (int)sizeof r);
        LOGE("native buffers: %s", r);
    }
    // Round 136: the >2 s host-call watchdog's verdict, and the longest single
    // host call of the run (with its arguments), so a silent stall cannot recur.
    if (host_call_slowest_ms_ > 0 || host_call_slow_logged_)
        LOGE("host call watchdog: %u call(s) over 2000 ms | slowest %s(%#x, %#x, %#x, "
             "%#x) %lld ms",
             host_call_slow_logged_, host_call_slowest_name_,
             host_call_slowest_arg_[0], host_call_slowest_arg_[1],
             host_call_slowest_arg_[2], host_call_slowest_arg_[3],
             (long long)host_call_slowest_ms_);
    else
        LOGE("host call watchdog: no host call over 2000 ms");
    // Round 130: wall clock per host thunk, so the next round can see whether a
    // thunk is still expensive after a change instead of only how often it ran.
    if (host_time_calls_total_) {
        int idx[HOST_TIME_TOP], shown = 0;
        for (uint32_t i = 0; i < THUNK_CAPACITY; i++) {
            if (!host_time_n_[i]) continue;
            if (shown == HOST_TIME_TOP && host_time_us_[i] <= host_time_us_[idx[shown - 1]])
                continue;
            int pos = shown < HOST_TIME_TOP ? shown : HOST_TIME_TOP - 1;
            while (pos > 0 && host_time_us_[idx[pos - 1]] < host_time_us_[i]) {
                idx[pos] = idx[pos - 1];
                pos--;
            }
            idx[pos] = (int)i;
            if (shown < HOST_TIME_TOP) shown++;
        }
        LOGE("host call time: %llu calls, %llu ms total (CLOCK_MONOTONIC around "
             "the outermost dispatch) | top %d by wall clock:",
             (unsigned long long)host_time_calls_total_,
             (unsigned long long)(host_time_us_total_ / 1000), shown);
        for (int i = 0; i < shown; i++) {
            int k = idx[i];
            LOGE("  host time #%d %s: %llu ms in %llu calls (%.1f%%, %llu us avg, "
                 "max %llu ms)",
                 i + 1, e->thunks.entries[k].name,
                 (unsigned long long)(host_time_us_[k] / 1000),
                 (unsigned long long)host_time_n_[k],
                 host_time_us_total_
                     ? 100.0 * (double)host_time_us_[k] / (double)host_time_us_total_
                     : 0.0,
                 (unsigned long long)(host_time_us_[k] / host_time_n_[k]),
                 (unsigned long long)(host_time_max_us_[k] / 1000));
        }
        // The longest single call per thunk, ranked by maximum: the total above
        // hides "one call never came back" behind many fast ones.
        {
            int mid[4], mshown = 0;
            for (uint32_t i = 0; i < THUNK_CAPACITY; i++) {
                if (!host_time_n_[i] || !host_time_max_us_[i]) continue;
                if (mshown == 4 &&
                    host_time_max_us_[i] <= host_time_max_us_[mid[mshown - 1]]) continue;
                int pos = mshown < 4 ? mshown : 3;
                while (pos > 0 && host_time_max_us_[mid[pos - 1]] < host_time_max_us_[i]) {
                    mid[pos] = mid[pos - 1];
                    pos--;
                }
                mid[pos] = (int)i;
                if (mshown < 4) mshown++;
            }
            for (int i = 0; i < mshown; i++) {
                int k = mid[i];
                LOGE("  host call longest #%d %s: %llu ms in one call of %llu "
                     "(args %#x, %#x, %#x, %#x)",
                     i + 1, e->thunks.entries[k].name,
                     (unsigned long long)(host_time_max_us_[k] / 1000),
                     (unsigned long long)host_time_n_[k],
                     (unsigned)host_time_max_arg_[k][0],
                     (unsigned)host_time_max_arg_[k][1],
                     (unsigned)host_time_max_arg_[k][2],
                     (unsigned)host_time_max_arg_[k][3]);
            }
        }
    }
    // Round 130: the string pairs compared from libunity.so+0x421484, repeated
    // (loop over a fixed key set) or distinct (progress through a list).
    if (strcmp_probe_calls_) {
        int idx[8], shown = 0;
        for (int i = 0; i < strcmp_pairs_n_; i++) {
            if (shown == 8 && strcmp_pair_[i].count <= strcmp_pair_[idx[shown - 1]].count)
                continue;
            int pos = shown < 8 ? shown : 7;
            while (pos > 0 && strcmp_pair_[idx[pos - 1]].count < strcmp_pair_[i].count) {
                idx[pos] = idx[pos - 1];
                pos--;
            }
            idx[pos] = i;
            if (shown < 8) shown++;
        }
        char line[512];
        int off = 0;
        for (int i = 0; i < shown && off < (int)sizeof line - 160; i++)
            off += snprintf(line + off, sizeof line - off, " | \"%s\" vs \"%s\" x%u",
                            strcmp_pair_[idx[i]].sa, strcmp_pair_[idx[i]].sb,
                            strcmp_pair_[idx[i]].count);
        uint64_t dnew = strcmp_new_pairs_ - strcmp_new_prev_;
        strcmp_new_prev_ = strcmp_new_pairs_;
        // `(set full)` means one probe run of STRCMP_SET_PROBE entries was full,
        // so the distinct count stopped growing there: it is a lower bound, not
        // the size of the set. The 8192-slot table itself is nowhere near full.
        LOGE("strcmp pairs: calls=%llu printed=%d dropped=%llu | distinct pairs "
             "seen=%d%s (+%llu new pairs since last dump) | repeats:%s",
             (unsigned long long)strcmp_probe_calls_, strcmp_pairs_n_,
             (unsigned long long)strcmp_probe_dropped_, strcmp_set_n_,
             strcmp_set_capped_ ? " (set full)" : "",
             (unsigned long long)dnew, line);
    }
    // Round 122: where the signals go - queued for a target that will poll,
    // delivered at a block boundary, delivered on a 20 ms host-wait wakeup, or
    // delivered synchronously to a parked thread.
    // Round 148: `gone` counts tkill targets that had already exited (answered
    // ESRCH, which Mono's GC does not wait for) and `parkedq` counts parked targets
    // that were queued instead of being run on the sending thread.
    LOGE("signals: queued=%llu boundary=%llu wakeup=%llu sync=%llu nested=%llu "
         "depth2=%llu sig24=%llu pendingticks=%llu gone=%llu parkedq=%llu "
         "inhost=%llu running=%llu runningtemp=%llu",
         (unsigned long long)sig_queued_, (unsigned long long)sig_boundary_,
         (unsigned long long)sig_wakeup_, (unsigned long long)sig_sync_,
         (unsigned long long)sig_nested_, (unsigned long long)sig_depth_overflow_,
         (unsigned long long)sig24_seen_, (unsigned long long)sig_pending_ticks_,
         (unsigned long long)sig_gone_, (unsigned long long)sig_parked_queued_,
         (unsigned long long)sig_inhost_, (unsigned long long)sig_running_,
         (unsigned long long)sig_running_temp_);
    // Round 157: the loader's guest-pointer range checks. 0 means every pointer
    // the loader dereferenced was inside the arena (the phone build's crash is a
    // pointer below it, during libmono's load).
    LOGE("loader: bad-guest-ptr=%llu (guest pointers below %#x or above the arena "
         "end refused by the module map, relocation and symbol paths; %d of them "
         "logged)", (unsigned long long)loader_bad_ptr_, EMU_ARENA_BASE,
         loader_bad_logged_);
    // Round 126: a real sigsuspend releases the execution lock while it waits, so
    // the collector can run. calls/sleeps/wakes say whether it was entered, waited
    // and got out; deliveries counts the wakes whose signal the block boundary then
    // delivered; longest/total say how long the handler really suspended; live > 0
    // at the dump means a handler is still parked in sigsuspend now.
    LOGE("sigsuspend: calls=%llu sleeps=%llu wakes=%llu blocked=%llu deliveries=%llu "
         "live=%d mask=%#x | longest=%lld ms total=%lld ms | watchdog-suspended=%d",
         (unsigned long long)susp_calls_, (unsigned long long)susp_sleeps_,
         (unsigned long long)susp_wakes_, (unsigned long long)susp_blocked_,
         (unsigned long long)susp_deliveries_, susp_live_, susp_mask_,
         (long long)susp_max_ms_, (long long)susp_total_ms_, watchdog_suspended_);
    // Round 123: every thread's signal state, so the report names who is still
    // outstanding instead of one number.
    for (int i = -1; i < EMU_MAX_THREADS; i++) {
        emu_cpu *x = i < 0 ? &e->main_cpu : e->cpus[i];
        if (!x) continue;
        LOGE("sigstate: thread %u tid=%u %s pending=%#llx deliver=%d%s%s mask=%#x",
             x->id, x->guest_tid,
             x->in_emu ? "in-guest" : (x->in_host ? "in-host" : "idle"),
             (unsigned long long)x->pending_sig, x->delivery_depth,
             x->delivery_temp ? " handler-running" : "",
             x->sig_suspended ? " sigsuspended" : "", x->sig_mask);
    }
    // Round 124: every tkill this run has issued (tid as the guest passed it,
    // resolved CPU, disposition, return value), then the collector's GC_thread
    // table walked exactly as GC_suspend_all walks it.
    hostlibc_tkill_dump();
    // Round 151: every sigaction call and the handler the caller actually asked
    // for (Mono's wrapper saves that pointer in the caller's frame).
    hostlibc_sigaction_dump();
    hostlibc_gc_walk(e, "threaddump");
    if (heap_owner_id != 0xffffffffu)
        LOGE("heap lock: held by thread %u from pc=%#x [%s] for %lld ms; waiter %u",
             heap_owner_id, heap_owner_pc,
             describe_addr(e, heap_owner_pc, b3, sizeof b3),
             (long long)(now_ms() - heap_owner_since_ms),
             heap_waiter_id == 0xffffffffu ? 0u : heap_waiter_id);
    else
        LOGE("heap lock: free");
    if (exec_owner_id != 0xffffffffu)
        LOGE("exec lock: held by thread %u from pc=%#x [%s] for %lld ms",
             exec_owner_id, exec_owner_pc,
             describe_addr(e, exec_owner_pc, b3, sizeof b3),
             (long long)(now_ms() - exec_owner_since_ms));
    else
        LOGE("exec lock: free");
    // Round 99: requests that were refused or dropped at a safe point. Anything
    // dropped after the run that created it ended is counted here, so the next
    // report can quote a total even if logcat lost a line.
    LOGE("resume requests: dropped interrupt=%u mprotect=%u svc=%u | refusals=%d",
         resume_drop_intr_, resume_drop_mprotect_, resume_drop_svc_, resume_refusals_);
    // Round 144: how many `yield`/`wfe` hints Unicorn reported as
    // UC_ERR_INSN_INVALID and were resumed past, and how many genuinely undefined
    // instructions remain. hints>0 real=0 is the healthy shape; a real>0 is a real
    // decode fault and gets the full forensics above.
    {
        uint64_t hint_cpu = 0;
        for (int i = 0; i < EMU_MAX_THREADS; i++)
            if (e->cpus[i]) hint_cpu += e->cpus[i]->hint_skipped;
        hint_cpu += e->main_cpu.hint_skipped;
        LOGE("insn invalid: hints-skipped=%llu (per-cpu sum %llu) real=%llu | last "
             "hint pc=%#x insn=%08x | executable-page stores=%llu (filtered %llu) "
             "last=%#x from pc=%#x (%lld ms ago) | cacheflushes=%llu",
             (unsigned long long)hint_skipped_, (unsigned long long)hint_cpu,
             (unsigned long long)insn_invalid_real_, hint_last_pc_, hint_last_insn_,
             (unsigned long long)code_writes_total_,
             (unsigned long long)code_writes_ignored_, code_write_last_addr_,
             code_write_last_pc_,
             code_write_last_ms_ ? (long long)(now_ms() - code_write_last_ms_) : -1ll,
             (unsigned long long)flush_total_);
    }
    dump_host_task_inventory(e);
    {
        // Round 152: the table was the blocker, so the dump says how full it is
        // and how many guest pthread_create calls were refused (EAGAIN reaches
        // managed code as `SystemException: Thread creation failed` from
        // System.Threading.Thread.Start).
        int used = 0;
        for (int i = 0; i < EMU_MAX_THREADS; i++)
            if (e->cpus[i]) used++;
        LOGE("thread table: %d/%d slots in use, %d retired | pthread_create "
             "refused=%llu (EAGAIN) | stack region %#x..%#x (%u MiB)",
             used, EMU_MAX_THREADS, e->nretired,
             (unsigned long long)hostlibc_pthread_create_failures(),
             EMU_THREAD_STACK, EMU_THREAD_STACK + EMU_THREAD_BYTES,
             (unsigned)EMU_THREAD_BYTES >> 20);
    }
    LOGE("threads:");
    dump_one_thread(e, &e->main_cpu);
    for (int i = 0; i < EMU_MAX_THREADS; i++) {
        emu_cpu *c = e->cpus[i];
        if (!c) continue;
        dump_one_thread(e, c);
    }
}

// `armhost.threaddump=1`: print where every guest thread is, every few seconds.
// A stalled frame shows up here as one thread in a host wait and the others
// idle, which says whether the guest is deadlocked or busy.
static void *threaddump_main(void *arg) {
    emu *e = (emu *)arg;
    for (;;) {
        sleep(4);
        emu_dump_threads(e);
    }
    return 0;
}

static void start_threaddump(emu *e) {
    char prop[32];
    if (__system_property_get("armhost.threaddump", prop) <= 0 || atoi(prop) == 0)
        return;
    pthread_t t;
    if (pthread_create(&t, 0, threaddump_main, e) == 0) {
        pthread_detach(t);
        LOGE("thread dump every 4 s");
    }
}

// Round 156: the cost accounting must be readable *without* armhost.threaddump,
// because that property also arms a UC_HOOK_BLOCK on every engine and a caller
// census, which change the very numbers being measured. So the cost line has a
// timer of its own.
static void *cost_timer_main(void *arg) {
    (void)arg;
    for (;;) {
        sleep(4);
        cost_dump();
    }
    return 0;
}

static void start_cost_timer(void) {
    if (!cost_enabled()) return;
    pthread_t t;
    if (pthread_create(&t, 0, cost_timer_main, 0) == 0) {
        pthread_detach(t);
        LOGE("cost dump every 4 s (armhost.cost=1)");
    }
}

// Round 125: the execution lock must never be held invisibly by a delivery. A
// handler that waits for the collector keeps the lock for ever - that is the
// round-124 deadlock - so this watchdog names the holder (guest tid, handler and
// the live pc the handler is spinning at) within ~200 ms instead of leaving it to
// the 4 s thread dump, where it read only "pc=0".
static int watchdog_logged_, watchdog_warned_;
static void *lock_watchdog_main(void *arg) {
    emu *e = (emu *)arg;
    for (;;) {
        usleep(100 * 1000);
        // Round 136: any host call that has been running for more than 2 s. This
        // is the failure class of rounds 126/128 (a blocking handler that never
        // woke) and of round 135 (one CallVoidMethodV that sat for 78 s with the
        // execution lock held, so every other guest thread stopped). Named here
        // while it is stuck, with the arguments the guest passed.
        for (int i = 0; i < HOST_CALL_WATCH_SLOTS; i++) {
            host_call_watch *w = &host_call_watch_[i];
            if (!w->active || w->logged) continue;
            int64_t el = now_ms() - w->start_ms;
            int released = w->suspends && *w->suspends > 0;
            // A call that released the execution lock is a legitimate block (a
            // sem_wait with the world still running) and only worth a line if it
            // lasts half a minute; a call that *holds* the lock is the defect this
            // watchdog exists for, so 2 s is already too long.
            if (el < (released ? 30000 : 2000)) continue;
            w->logged = 1;
            if (el > host_call_slowest_ms_) {
                host_call_slowest_ms_ = el;
                snprintf(host_call_slowest_name_, sizeof host_call_slowest_name_,
                         "%s", w->name ? w->name : "?");
                for (int k = 0; k < 4; k++) host_call_slowest_arg_[k] = w->arg[k];
            }
            if (host_call_slow_logged_ >= 24) continue;
            host_call_slow_logged_++;
            char b[96];
            LOGE("host call watchdog: thread %u in %s(%#x, %#x, %#x, %#x) for %lld ms "
                 "| %s; entered with the execution lock at depth %d; exec lock now: "
                 "owner=%u pc=%#x [%s] held %lld ms",
                 (unsigned)w->id, w->name ? w->name : "?",
                 (unsigned)w->arg[0], (unsigned)w->arg[1], (unsigned)w->arg[2],
                 (unsigned)w->arg[3], (long long)el,
                 released ? "the call released the lock and is waiting"
                          : "THE LOCK IS HELD",
                 (int)w->depth,
                 exec_owner_id, exec_owner_pc,
                 describe_addr(e, exec_owner_pc, b, sizeof b),
                 exec_owner_id == 0xffffffffu ? 0LL
                                              : (long long)(now_ms() - exec_owner_since_ms));
        }
        if (!delivery_live_) {
            // One warning must not silence a later, different deadlock.
            watchdog_warned_ = 0;
            continue;
        }
        // Age is measured from the delivery's own start: the exec_owner_* fields
        // can still go stale (a host call that never resumes), but a delivery
        // that is still inside emu_call_on_temp_cpu after 200 ms is the shape
        // that deadlocks the collector, whose own re-lock cannot proceed.
        int64_t live = now_ms() - delivery_since_ms_;
        if (live < 200 || watchdog_warned_) continue;
        watchdog_warned_ = 1;
        if (susp_live_ > 0) {
            // Round 126: this delivery is not holding the execution lock - it is
            // inside sigsuspend, which released the lock for exactly this reason.
            // A handler that waits for the collector legitimately lives longer than
            // 200 ms (the whole stop-the-world), so that is reported as what it is
            // and not as the lock-hold defect the watchdog exists to catch.
            watchdog_suspended_++;
            if (watchdog_logged_ < 8) {
                watchdog_logged_++;
                char b[96], b2[96];
                LOGE("lock watchdog: delivery suspended in sigsuspend for %lld ms "
                     "(guest_tid=%u handler=%#x live pc=%#x [%s]); the lock is not "
                     "held by the delivery (owner=%u pc=%#x [%s])",
                     (long long)live, delivery_guest_tid_, delivery_handler_,
                     delivery_pc_, describe_addr(e, delivery_pc_, b, sizeof b),
                     exec_owner_id, exec_owner_pc,
                     describe_addr(e, exec_owner_pc, b2, sizeof b2));
            }
            continue;
        }
        if (watchdog_logged_ >= 8) continue;
        watchdog_logged_++;
        char b[96], b2[96];
        uint32_t owner = exec_owner_id;
        LOGE("lock watchdog: delivery still running after %lld ms "
             "(guest_tid=%u handler=%#x live pc=%#x [%s]); exec lock owner=%u "
             "pc=%#x [%s] held %lld ms",
             (long long)live, delivery_guest_tid_, delivery_handler_,
             delivery_pc_, describe_addr(e, delivery_pc_, b, sizeof b), owner,
             exec_owner_pc, describe_addr(e, exec_owner_pc, b2, sizeof b2),
             (long long)(now_ms() - exec_owner_since_ms));
    }
    return 0;
}

static void start_lock_watchdog(emu *e) {
    pthread_t t;
    if (pthread_create(&t, 0, lock_watchdog_main, e) == 0) {
        pthread_detach(t);
        LOGE("exec lock watchdog every 100 ms");
    }
}

int emu_thread_join(emu *e, uint32_t id, uint32_t *retval) {
    emu_cpu *c = emu_cpu_by_id(e, id);
    if (!c) return -1;
    if (pthread_join(c->host, 0) != 0) return -1;
    if (retval) *retval = c->retval;
    pthread_mutex_lock(&e->lock);
    e->cpus[id - 1] = 0;
    // Round 142: keep the joined thread as a retired row instead of dropping it
    // on the floor. The slot is free for reuse either way (the guest id may come
    // back), but "the thread that used to be here ran and exited" stays visible.
    c->exit_ms = now_ms();
    int kept = 0;
    if (e->nretired < EMU_MAX_THREADS) {
        e->retired[e->nretired++] = c;
        kept = 1;
    }
    pthread_mutex_unlock(&e->lock);
    emu_cpu_delete(c);   // closes the engine, frees the census tables
    if (!kept) free(c);
    return 0;
}

// ---------------------------------------------------------------------------
// the guest's dynamic loader
// ---------------------------------------------------------------------------

static const char *base_name(const char *path) {
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

static int loaded_by_name(emu *e, const char *path) {
    const char *want = base_name(path);
    for (int i = 0; i < e->nmods; i++) {
        if (!e->mods[i].used) continue;
        if (!strcmp(base_name(e->mods[i].path), want)) return i;
    }
    return -1;
}

void emu_set_libdir(emu *e, const char *dir) {
    snprintf(e->libdir, sizeof e->libdir, "%s", dir ? dir : "");
}

uint32_t emu_dlopen(emu *e, const char *path, int flags) {
    (void)flags;
    if (!path || !*path) {
        snprintf(e->dlerror, sizeof e->dlerror, "dlopen(NULL)");
        return 0;
    }

    int already = loaded_by_name(e, path);
    if (already >= 0) {
        LOGI("dlopen(%s): already at %#x", path, e->mods[already].base);
        return e->mods[already].base;
    }

    // Try the path as given, then the extracted guest library directory, and
    // then the Android linker's own spellings: the engine calls dlopen("mono")
    // and dlopen("mono.so") for the *same* file that is installed as
    // libmono.so, so "lib" + name + ".so" has to be tried as well.
    char candidate[400], with_lib[400], with_so[400];
    const char *bn = base_name(path);
    candidate[0] = with_lib[0] = with_so[0] = 0;
    if (e->libdir[0]) {
        snprintf(candidate, sizeof candidate, "%s/%s", e->libdir, bn);
        if (strchr(bn, '.'))
            snprintf(with_lib, sizeof with_lib, "%s/%s", e->libdir, bn);
        else
            snprintf(with_lib, sizeof with_lib, "%s/lib%s.so", e->libdir, bn);
        if (!strchr(bn, '.'))
            snprintf(with_so, sizeof with_so, "%s/%s.so", e->libdir, bn);
        else
            snprintf(with_so, sizeof with_so, "%s/lib%s", e->libdir, bn);
    }
    const char *tries[4] = { path, candidate, with_lib, with_so };

    for (int i = 0; i < 4; i++) {
        if (!tries[i] || !tries[i][0]) continue;
        FILE *f = fopen(tries[i], "rb");
        if (!f) continue;
        fclose(f);
        int slot = e->nmods;
        uint32_t base = emu_load(e, tries[i]);
        if (!base) {
            snprintf(e->dlerror, sizeof e->dlerror, "cannot load %s", tries[i]);
            return 0;
        }
        probe_module_loaded(e, tries[i], base);
        emu_run_ctors(e, &e->mods[slot]);
        LOGI("dlopen(%s) -> %#x", tries[i], base);
        return base;
    }

    // Anything else is a system library: the host provides its symbols.
    if (!strncmp(base_name(path), "lib", 3)) {
        LOGI("dlopen(%s): host-provided library", path);
        return EMU_SYSTEM_HANDLE;
    }

    snprintf(e->dlerror, sizeof e->dlerror, "library \"%s\" not found", path);
    LOGE("dlopen(%s) failed", path);
    return 0;
}

uint32_t emu_dlsym(emu *e, uint32_t handle, const char *name) {
    if (!name) return 0;
    if (handle == EMU_SYSTEM_HANDLE) {
        // The guest gets a thunk; host_call decides whether we know the name.
        return thunk_get(&e->thunks, name);
    }
    for (int i = 0; i < e->nmods; i++) {
        if (!e->mods[i].used || e->mods[i].base != handle) continue;
        uint32_t sym = emu_sym_module(e, i, name);
        // JNI_OnLoad is handed over as a thunk so it can be run on a temporary
        // CPU: the guest calls it from inside our dlopen thunk, where the CPU
        // that is asking is suspended inside a Unicorn hook.
        if (sym && !strcmp(name, "JNI_OnLoad")) {
            e->pending_onload = sym;
            return thunk_get(&e->thunks, "guest:JNI_OnLoad");
        }
        return sym;
    }
    return emu_sym(e, name);
}

const char *emu_dlerror(emu *e) { return e->dlerror; }

// ---------------------------------------------------------------------------
// setup
// ---------------------------------------------------------------------------

// Candidate reservations below 4 GiB. A 64-bit Android process often has
// something already mapped low (BlueStacks' ARM translator, for one), so the
// base has to be negotiated rather than assumed.
static const uint32_t kArenaCandidates[] = {
    0x10000000u, 0x20000000u, 0x30000000u, 0x40000000u,
    0x50000000u, 0x60000000u, 0x70000000u, 0x80000000u,
    0x90000000u, 0xA0000000u, 0xB0000000u, 0xC0000000u,
    0xD0000000u, 0x08000000u, 0xF0000000u,
};


// A host-side crash (our own handler dereferencing bad guest data) never reaches
// emu_dump_fault, so the last host calls of the crashing thread are dumped here
// before the default handler takes over and produces the tombstone.
static void eng_state_dump(const char *why);
static void eng_ring_dump(const char *why);
static void crash_handler(int sig, siginfo_t *si, void *uc) {
    (void)uc;
    emu_cpu *c = armhost_cpu;
    char line[256];
    int n = snprintf(line, sizeof line,
                     "[armhost] host crash: signal %d at %p (guest cpu %u)\n",
                     sig, si ? si->si_addr : 0, c ? c->id : 0);
    write(2, line, (size_t)n);
    __android_log_write(ANDROID_LOG_ERROR, "armhost", line);
    // Round 149: the registers of the faulting instruction. For `signal 11 at 0x0`
    // in cpu_exec_arm's tb_add_jump() -> tb_set_jmp_target() the four that matter
    // are r12 = the TB being patched (last_tb), r13 = the TB jumped to, and
    // rcx + rdx = tb->jmp_target_arg[n] + tb->tc.ptr - the store address the
    // signal names. This is what tells a freed TB (tc.ptr == 0) from garbage.
#if defined(__x86_64__)
    if (uc) {
        ucontext_t *u = (ucontext_t *)uc;
        greg_t *g = u->uc_mcontext.gregs;
        n = snprintf(line, sizeof line,
                     "[armhost]   regs: rax=%llx rbx=%llx rcx=%llx rdx=%llx "
                     "rsi=%llx rdi=%llx r12=%llx r13=%llx r14=%llx rip=%llx\n",
                     (unsigned long long)g[REG_RAX], (unsigned long long)g[REG_RBX],
                     (unsigned long long)g[REG_RCX], (unsigned long long)g[REG_RDX],
                     (unsigned long long)g[REG_RSI], (unsigned long long)g[REG_RDI],
                     (unsigned long long)g[REG_R12], (unsigned long long)g[REG_R13],
                     (unsigned long long)g[REG_R14], (unsigned long long)g[REG_RIP]);
        write(2, line, (size_t)n);
        __android_log_write(ANDROID_LOG_ERROR, "armhost", line);
        // Round 190: name the host function instead of inferring it from the
        // address. Round 186 read "0x10 is emu_cpu.arg[0], so armhost_cpu is
        // NULL", cost a build and a run, and was wrong. dladdr answers it.
        {
            Dl_info di;
            void *hr = (void *)(uintptr_t)g[REG_RIP];
            if (dladdr(hr, &di) && di.dli_fname) {
                unsigned long off =
                    (unsigned long)((const char *)hr - (const char *)di.dli_fbase);
                n = snprintf(line, sizeof line,
                             "[armhost]   host pc: %s+%#lx (%s)\n",
                             di.dli_fname, off,
                             di.dli_sname ? di.dli_sname : "?");
                write(2, line, (size_t)n);
                __android_log_write(ANDROID_LOG_ERROR, "armhost", line);
            }
        }
        if (g[REG_R12]) {
            const uint64_t *tb = (const uint64_t *)(uintptr_t)g[REG_R12];
            n = snprintf(line, sizeof line,
                         "[armhost]   last_tb %p: [0x10]=%llx [0x18]=%llx "
                         "[0x48]=%llx [0x58]=%llx [0x60]=%llx [0x80]=%llx\n",
                         (void *)(uintptr_t)g[REG_R12],
                         (unsigned long long)tb[0x10 / 8],
                         (unsigned long long)tb[0x18 / 8],
                         (unsigned long long)tb[0x48 / 8],
                         (unsigned long long)tb[0x58 / 8],
                         (unsigned long long)tb[0x60 / 8],
                         (unsigned long long)tb[0x80 / 8]);
            write(2, line, (size_t)n);
            __android_log_write(ANDROID_LOG_ERROR, "armhost", line);
        }
    }
#endif
    if (c) {
        int start = c->hist_i > 12 ? c->hist_i - 12 : 0;
        for (int i = start; i < c->hist_i; i++) {
            uint32_t *a = c->hist[i & 15].a;
            n = snprintf(line, sizeof line, "[armhost]   hist %s(%#x, %#x, %#x, %#x)\n",
                         c->hist[i & 15].name ? c->hist[i & 15].name : "?",
                         a[0], a[1], a[2], a[3]);
            write(2, line, (size_t)n);
            __android_log_write(ANDROID_LOG_ERROR, "armhost", line);
        }
        n = snprintf(line, sizeof line,
                     "[armhost]   engine: cpu=%u uc=%p exec_tid=%u depth=%d in_emu=%d "
                     "in_host=%d temp=%d run_gen=%u blocks=%u\n",
                     c->id, (void *)c->uc, c->exec_tid, c->exec_n, c->in_emu,
                     c->in_host, c->is_temp, c->run_gen, c->blocks);
        write(2, line, (size_t)n);
        __android_log_write(ANDROID_LOG_ERROR, "armhost", line);
    }
    // Round 143: which engines were being flushed/stopped/leased and on which host
    // thread, in order, so the crash can be read backwards.
    eng_state_dump("host crash");
    eng_ring_dump("host crash");
    // Round 149: every TB operation (with the depth the engine was at) and the last
    // uc_emu_start entries/exits - the two records that decide whether an engine
    // was mutated while it was executing.
    eng_mut_dump("host crash");
    eng_run_dump("host crash");
    signal(sig, SIG_DFL);
    raise(sig);
}

// Round 143: the interleaving that led to a host crash, printed where the crash is
// (the 4 s dump never gets the chance if the process dies between dumps).
static void eng_state_dump(const char *why) {
    char line[512];
    int n = snprintf(line, sizeof line,
                     "[armhost] engines (%s): open=%llu close=%llu close-refused=%llu "
                     "starts=%llu reentrant=%llu flush=%llu flush-in-run=%llu "
                     "stop=%llu stop-foreign=%llu | leases=%llu lease-busy=%llu "
                     "release-running=%llu | rmcache=%llu deferred=%llu foreign=%llu | "
                     "tb-ops=%llu deferred-in-run=%llu applied-late=%llu\n",
                     why ? why : "?", (unsigned long long)eng_open_,
                     (unsigned long long)eng_close_,
                     (unsigned long long)eng_close_running_,
                     (unsigned long long)eng_start_,
                     (unsigned long long)eng_reentrant_,
                     (unsigned long long)eng_flush_,
                     (unsigned long long)eng_flush_in_run_,
                     (unsigned long long)eng_stop_,
                     (unsigned long long)eng_stop_foreign_,
                     (unsigned long long)eng_lease_,
                     (unsigned long long)eng_lease_busy_,
                     (unsigned long long)eng_release_running_,
                     (unsigned long long)eng_rmcache_,
                     (unsigned long long)eng_rmcache_deferred_,
                     (unsigned long long)eng_rmcache_foreign_,
                     (unsigned long long)eng_mut_,
                     (unsigned long long)eng_mut_in_run_,
                     (unsigned long long)eng_mut_late_);
    if (n > 0) {
        write(2, line, (size_t)n);
        __android_log_write(ANDROID_LOG_ERROR, "armhost", line);
    }
}

static void install_crash_handler(void) {
    static int done;
    if (done) return;
    done = 1;
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = crash_handler;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &sa, 0);
    sigaction(SIGBUS, &sa, 0);
    sigaction(SIGABRT, &sa, 0);
}

int emu_init(emu *e, int trace) {
    install_crash_handler();
    // Round 158: identify the *binary that is running*, not the one we think we
    // installed. On this BlueStacks image an `adb install` command returns
    // "Success" and the package commit lands ~2 minutes later, force-stopping a
    // live run mid-capture; two captures were therefore spent measuring an APK
    // older than the tree. Every future capture carries this line, so a
    // mismatch is visible instead of inferred from a log format.
    LOGE("armhost build: %s %s (%d-bit host, pid %d)", __DATE__, __TIME__,
         (int)(8 * sizeof(void *)), (int)getpid());
    {
        char prop[64];
        // Round 157: the per-block signal delivery hook is off unless asked for.
        blockhook_ = __system_property_get("armhost.blockhook", prop) > 0 &&
                     atoi(prop) != 0;
        LOGE("signal delivery: %s", blockhook_
                 ? "per-block UC_HOOK_BLOCK (armhost.blockhook=1)"
                 : "run boundary + thunk return (no per-block hook)");
        if (__system_property_get("armhost.hookbench", prop) > 0) {
            hookbench_ = atoi(prop);
            hookbench_start_ms_ = now_ms();
            if (hookbench_)
                LOGE("hookbench: will time add+flush/del+flush on thread 2 after %d s",
                     hookbench_);
        }
        // Round 149: `armhost.englog=<n>` prints every uc_emu_start entry and exit
        // (engine pointer, cpu id, host tid, depth) for a short reproduction run;
        // `=1` means "everything of this run". The ring records the last 512 in any
        // case, and the crash handler dumps it.
        if (__system_property_get("armhost.englog", prop) > 0) {
            int v = atoi(prop);
            englog_ = v <= 0 ? 0 : (v == 1 ? 400000 : v);
            LOGE("run log: printing up to %d uc_emu_start entries/exits", englog_);
        }
        if (__system_property_get("armhost.watch", prop) > 0)
            watch_addr_ = (uint32_t)strtoul(prop, 0, 16);
        if (__system_property_get("armhost.watchlen", prop) > 0)
            watch_len_ = (uint32_t)strtoul(prop, 0, 16);
        if (__system_property_get("armhost.watchall", prop) > 0)
            watch_all_ = atoi(prop) != 0;
        if (__system_property_get("armhost.watchafter", prop) > 0) {
            watch_start_ms_ = now_ms();
            watch_after_ms_ = watch_start_ms_ +
                              (int64_t)strtoul(prop, 0, 0) * 1000;
        }
        if (watch_addr_)
            LOGE("watching guest writes at %#x%s%s", watch_addr_,
                 watch_all_ ? ", every store including zero" : "",
                 watch_after_ms_ ? ", armed late" : "");
        if (__system_property_get("armhost.heapwhere", prop) > 0)
            heapwhere_target_ = (uint32_t)strtoul(prop, 0, 16);
        if (heapwhere_target_)
            LOGE("will locate %#x in the allocator", heapwhere_target_);
        if (__system_property_get("armhost.copylog", prop) > 0)
            armhost_copylog_lo = (uint32_t)strtoul(prop, 0, 16);
        if (__system_property_get("armhost.copylen", prop) > 0 &&
            armhost_copylog_lo)
            armhost_copylog_hi =
                armhost_copylog_lo + (uint32_t)strtoul(prop, 0, 16);
        if (armhost_copylog_hi)
            LOGE("will log host copies that overlap [%#x, %#x)",
                 armhost_copylog_lo, armhost_copylog_hi);
        if (__system_property_get("armhost.sitesample", prop) > 0) {
            char *comma = strchr(prop, ',');
            if (comma) {
                *comma = 0;
                site_sample_need_ = (uint32_t)strtoul(comma + 1, 0, 16);
            }
            site_sample_off_ = (uint32_t)strtoul(prop, 0, 16);
        }
        if (site_sample_off_)
            LOGE("will sample the first %d allocations at libunity+%#x "
                 "(need filter %#x)", SITE_SAMPLES, site_sample_off_,
                 site_sample_need_);
        if (__system_property_get("armhost.managerslot", prop) > 0)
            manager_slot_off_ = (uint32_t)strtoul(prop, 0, 16);
        if (manager_slot_off_)
            LOGE("will dump the manager at libunity+%#x and its table at the "
                 "fault", manager_slot_off_);
        if (__system_property_get("armhost.pushtrace", prop) > 0) {
            char *comma = strchr(prop, ',');
            if (comma) {
                *comma = 0;
                pushtrace_max_ = (uint32_t)strtoul(comma + 1, 0, 10);
            }
            pushtrace_off_ = (uint32_t)strtoul(prop, 0, 16);
            if (!pushtrace_max_) pushtrace_max_ = 12;
            LOGE("will trace the first %u element stores at libunity+%#x",
                 pushtrace_max_, pushtrace_off_);
        }
        if (__system_property_get("armhost.growtrace", prop) > 0) {
            char *comma = strchr(prop, ',');
            if (comma) {
                *comma = 0;
                growtrace_max_ = (uint32_t)strtoul(comma + 1, 0, 10);
            }
            growtrace_off_ = (uint32_t)strtoul(prop, 0, 16);
            if (!growtrace_max_) growtrace_max_ = 32;
            LOGE("will trace the first %u growths at libunity+%#x",
                 growtrace_max_, growtrace_off_);
        }
        if (__system_property_get("armhost.growprobe", prop) > 0) {
            char *comma = strchr(prop, ',');
            if (comma) {
                *comma = 0;
                growprobe_off2_ = (uint32_t)strtoul(comma + 1, 0, 16);
            }
            growprobe_off1_ = (uint32_t)strtoul(prop, 0, 16);
            LOGE("will probe the growth call at libunity+%#x and its return at "
                 "libunity+%#x", growprobe_off1_, growprobe_off2_);
        }
        if (__system_property_get("armhost.blxprobe", prop) > 0) {
            blxprobe_off_ = (uint32_t)strtoul(prop, 0, 16);
            LOGE("will probe the virtual call at libunity+%#x and trace its "
                 "target", blxprobe_off_);
        }
        if (__system_property_get("armhost.copyprobe", prop) > 0) {
            char *comma = strchr(prop, ',');
            if (comma) {
                *comma = 0;
                copyprobe_max_ = (uint32_t)strtoul(comma + 1, 0, 10);
            }
            copyprobe_off_ = (uint32_t)strtoul(prop, 0, 16);
            if (!copyprobe_max_) copyprobe_max_ = 32;
            LOGE("will log the first %u copies at libunity+%#x",
                 copyprobe_max_, copyprobe_off_);
        }
        if (__system_property_get("armhost.allocprobe", prop) > 0) {
            char *comma = strchr(prop, ',');
            if (comma) {
                *comma = 0;
                allocprobe_move_off_ = (uint32_t)strtoul(comma + 1, 0, 16);
            }
            allocprobe_ret_off_ = (uint32_t)strtoul(prop, 0, 16);
            LOGE("will probe the realloc return at libunity+%#x and the "
                 "manager's move return at libunity+%#x, first %d calls",
                 allocprobe_ret_off_, allocprobe_move_off_, ALLOCPROBE_MAX);
        }
        if (__system_property_get("armhost.arenawatch", prop) > 0) {
            char *comma = strchr(prop, ',');
            if (comma) {
                *comma = 0;
                arenawatch_lo_ = (uint32_t)strtoul(prop, 0, 16);
                arenawatch_hi_ =
                    arenawatch_lo_ + (uint32_t)strtoul(comma + 1, 0, 16);
            }
        }
        if (__system_property_get("armhost.arenaall", prop) > 0)
            arena_all_ = atoi(prop) != 0;
        if (arenawatch_hi_)
            LOGE("will arm a whole-arena store watch at the target allocation, "
                 "filtering [%#x, %#x), %s", arenawatch_lo_, arenawatch_hi_,
                 arena_all_ ? "ALL CPUs" : "the allocating CPU only");
        if (__system_property_get("armhost.codeprobe", prop) > 0) {
            char *comma = strchr(prop, ',');
            if (comma) {
                *comma = 0;
                codeprobe_off_ = (uint32_t)strtoul(prop, 0, 16);
                codeprobe_len_ = (uint32_t)strtoul(comma + 1, 0, 16);
            }
        }
        if (codeprobe_off_ && codeprobe_len_)
            LOGE("will trace every instruction at libunity+%#x for %#x bytes, "
                 "armed from the target allocation", codeprobe_off_,
                 codeprobe_len_);
        if (__system_property_get("armhost.watchval", prop) > 0)
            watch_val_ = (uint32_t)strtoul(prop, 0, 16);
        if (watch_val_) LOGE("watching for stores of %#x", watch_val_);
        if (__system_property_get("armhost.fillwatch", prop) > 0)
            fillwatch_ = atoi(prop) != 0;
        if (fillwatch_) LOGE("watching the heap for the 0x0C0C0C0C fill");
        if (__system_property_get("armhost.memwatch", prop) > 0)
            armhost_memwatch = atoi(prop) != 0;
        if (armhost_memwatch) LOGE("reporting bulk copies into the guest stacks");
        if (__system_property_get("armhost.strwatch", prop) > 0)
            strwatch_ = atoi(prop) != 0;
        if (strwatch_) LOGE("reporting text stores into the watched range");
        if (__system_property_get("armhost.stepat", prop) > 0)
            step_at_ = (uint32_t)strtoul(prop, 0, 16);
        if (__system_property_get("armhost.stepn", prop) > 0)
            step_n_ = atoi(prop);
        if (step_at_) LOGE("will trace from %#x for %d instructions", step_at_, step_n_);
        if (__system_property_get("armhost.pathfilter", prop) > 0)
            pathfilter_ = atoi(prop) != 0;
        if (__system_property_get("armhost.cfgprobe", prop) > 0)
            probe_cfg_off_ = (uint32_t)strtoul(prop, 0, 0);
        if (__system_property_get("armhost.blockprobe", prop) > 0)
            probe_block_off_ = (uint32_t)strtoul(prop, 0, 16);
        if (probe_block_off_)
            LOGE("will probe every instruction at libunity+%#x until the read at 0",
                 probe_block_off_);
        // Round 154: `armhost.uprobe=<off>[,<off>...]` (hex libunity offsets).
        if (__system_property_get("armhost.uprobe", prop) > 0) {
            const char *p = prop;
            while (*p && uprobe_n_ < UPROBE_MAX) {
                char *end = 0;
                unsigned long v = strtoul(p, &end, 16);
                if (end == p) break;
                uprobe_off_[uprobe_n_++] = (uint32_t)v;
                p = (*end == ',') ? end + 1 : end;
            }
            for (int i = 0; i < uprobe_n_; i++)
                LOGE("uprobe %d: will log libunity+%#x", i + 1, uprobe_off_[i]);
        }
        // Round 155: `armhost.recprobe=<hex off>` (or `=1` for the default
        // 0x49f014): dump the deserializer's record and the stream bytes it came
        // from (see hook_recprobe).
        if (__system_property_get("armhost.recprobe", prop) > 0) {
            recprobe_on_ = 1;
            long rv = strtol(prop, 0, 16);
            if (rv > 1) recprobe_off_ = (uint32_t)rv;
            LOGE("recprobe: will dump the record source at libunity+%#x",
                 recprobe_off_);
        }
        if (__system_property_get("armhost.strprobe", prop) > 0)
            probe_str_off_ = (uint32_t)strtoul(prop, 0, 0);
        if (probe_str_off_)
            LOGE("will probe the guest string at libmono+%#x for 3 calls",
                 probe_str_off_);
        if (__system_property_get("armhost.lookprobe", prop) > 0)
            probe_look_off_ = (uint32_t)strtoul(prop, 0, 0);
        if (probe_look_off_)
            LOGE("will probe the call/return at libmono+%#x for 3 calls",
                 probe_look_off_);
        if (pathfilter_) LOGE("instruction trace is in call-graph mode");
        if (__system_property_get("armhost.softfault", prop) > 0)
            softfault_ = atoi(prop) != 0;
        if (softfault_) LOGE("soft-fault survey mode: bad pointers get a zero page");
        // Round 150: deliver a guest memory fault to the guest's own SIGSEGV
        // handler instead of failing the run. On by default; `=0` restores the
        // old fatal behaviour for one measurement.
        if (__system_property_get("armhost.sigsegv", prop) > 0)
            sigsegv_off_ = atoi(prop) == 0;
        if (sigsegv_off_)
            LOGE("guest SIGSEGV delivery DISABLED: a guest memory fault stays a "
                 "fatal cpu error");
    }
    memset(e, 0, sizeof *e);
    verbose_ = trace;
    e->trace = trace;
    // Recursive: the heap and the sync tables are guarded by this lock, and a
    // host handler that calls back into the guest (a JNI callback, a dlsym'd
    // entry point) can re-enter a handler that takes it again. A non-recursive
    // mutex turns that into a self-deadlock, which is what froze the render
    // thread inside free().
    {
        pthread_mutexattr_t attr;
        pthread_mutexattr_init(&attr);
        pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
        pthread_mutex_init(&e->lock, &attr);
        pthread_mutexattr_destroy(&attr);
    }

    void *p = MAP_FAILED;
    for (size_t i = 0; i < sizeof kArenaCandidates / sizeof kArenaCandidates[0]; i++) {
        uint32_t base = kArenaCandidates[i];
        if (base + EMU_ARENA_SIZE > 0xFFFFF000u) continue;
        p = mmap((void *)(uintptr_t)base, EMU_ARENA_SIZE,
                 PROT_READ | PROT_WRITE,
                 MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE,
                 -1, 0);
        if (p != MAP_FAILED) {
        // Round 183: kernels before 4.17 do not know MAP_FIXED_NOREPLACE and
        // silently treat the address as a hint, so a successful mmap can land
        // anywhere. Measured on LDPlayer9 (Android 9): 0x763812d73000 instead of
        // 0x10000000, after which the landing check below refuses to run - the app
        // starts and never draws, with no crash to explain it. Drop that mapping
        // and force the address with MAP_FIXED; the NOREPLACE attempt has just
        // proved the range is free, so this cannot steal a live mapping.
        if (p != MAP_FAILED && p != (void *)(uintptr_t)base) {
            LOGI("arena: MAP_FIXED_NOREPLACE ignored for %#x (landed %p), retrying with MAP_FIXED", base, p);
            munmap(p, EMU_ARENA_SIZE);
            p = mmap((void *)(uintptr_t)base, EMU_ARENA_SIZE,
                     PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED,
                     -1, 0);
        }            armhost_arena_base = base;
            LOGI("arena reserved at %#x (%.0f MiB)", base, EMU_ARENA_SIZE / 1048576.0);
            break;
        }
        LOGI("arena candidate %#x unavailable (%s)", base, strerror(errno));
    }
    if (p == MAP_FAILED) {
        LOGE("could not reserve %u MiB below 4 GiB for the guest arena",
             EMU_ARENA_SIZE / (1024u * 1024u));
        return -1;
    }
    e->arena = (uint8_t *)p;
    e->arena_size = EMU_ARENA_SIZE;
    if (e->arena != (uint8_t *)(uintptr_t)armhost_arena_base) {
        LOGE("arena landed at %p, not %#x: guest pointers are not host pointers",
             (void *)e->arena, armhost_arena_base);
        return -1;
    }
    heap_top_ = EMU_HEAP_BASE + 32;
    free_count_ = 0;

    e->main_cpu.e = e;
    e->main_cpu.id = 0;
    e->main_cpu.guest_tid = (uint32_t)gettid();
    e->main_cpu.started_ms = now_ms();     // round 142: the dump prints its age
    e->main_cpu.stack_base = EMU_STACK_TOP - 32;
    e->main_cpu.delivery_stack = -1;
    e->main_cpu.errno_addr = host_errno_cell(0);   // round 128: slot 0 = main
    // Round 129: the census table is allocated lazily on this CPU's first host
    // call, so it costs nothing when armhost.threaddump is off.
    uc_err err = uc_open(UC_ARCH_ARM, UC_MODE_ARM, &e->main_cpu.uc);
    if (err) { LOGE("uc_open: %s", uc_strerror(err)); return -1; }

    uc_ctl_set_cpu_model(e->main_cpu.uc, UC_CPU_ARM_CORTEX_A15);
    uint32_t cpacr = 0x00F00000, fpexc = 0x40000000;
    uc_reg_write(e->main_cpu.uc, UC_ARM_REG_C1_C0_2, &cpacr);
    uc_reg_write(e->main_cpu.uc, UC_ARM_REG_FPEXC, &fpexc);

    err = uc_mem_map_ptr(e->main_cpu.uc, EMU_ARENA_BASE, EMU_ARENA_SIZE,
                         UC_PROT_ALL, e->arena);
    if (err) { LOGE("uc_mem_map_ptr: %s", uc_strerror(err)); return -1; }

    if (thunk_init(&e->thunks, e->arena + (EMU_THUNK_BASE - EMU_ARENA_BASE),
                   EMU_THUNK_SIZE, EMU_THUNK_BASE)) {
        LOGE("thunk_init failed");
        return -1;
    }

    host_init(e);

    // Round 157: price the per-block hook before anything else is installed on
    // this engine (armhost.blockbench=1 only). It leaves the engine with no block
    // hook and a flushed cache, which is the state the registrations below expect.
    blockbench(e);

    uc_hook hh;
    if (blockhook_)
        uc_hook_add(e->main_cpu.uc, &hh, UC_HOOK_BLOCK, (void *)hook_signal,
                    &e->main_cpu, 0, 0xffffffffull);
    uc_hook_add(e->main_cpu.uc, &hh, UC_HOOK_INTR, (void *)hook_intr,
                &e->main_cpu, 0, 0);
    uc_err herr = uc_hook_add(e->main_cpu.uc, &hh, UC_HOOK_CODE,
                              (void *)hook_code, &e->main_cpu,
                              EMU_THUNK_BASE, EMU_THUNK_BASE + EMU_THUNK_SIZE - 1);
    if (herr) LOGE("code hook: %s", uc_strerror(herr));
    herr = uc_hook_add(e->main_cpu.uc, &hh,
                       UC_HOOK_MEM_UNMAPPED | UC_HOOK_MEM_PROT,
                       (void *)hook_unmapped, &e->main_cpu, 0, 0xffffffffull);
    if (herr) LOGE("unmapped hook: %s", uc_strerror(herr));
    if (trace) {
        herr = uc_hook_add(e->main_cpu.uc, &hh, UC_HOOK_CODE, (void *)hook_step,
                           &e->main_cpu, 0x00000000ull, 0xffffffffull);
        if (herr) LOGE("step hook: %s", uc_strerror(herr));
        const char *steps = getenv("ARMHOST_STEP");
        if (steps) step_budget_ = atoi(steps);
    }
    if (fillwatch_ || watch_val_) {
        uint64_t lo = watch_val_ ? EMU_ARENA_BASE : (uint64_t)EMU_HEAP_BASE;
        uint64_t hi = watch_val_ ? (uint64_t)(EMU_ARENA_BASE + EMU_ARENA_SIZE - 1)
                                 : (uint64_t)(EMU_HEAP_BASE + EMU_HEAP_SIZE - 1);
        herr = uc_hook_add(e->main_cpu.uc, &hh, UC_HOOK_MEM_WRITE,
                           (void *)hook_fill_write, &e->main_cpu, lo, hi);
        if (herr) LOGE("fill hook: %s", uc_strerror(herr));
        watch_val_armed_ = 1;
    }
    // Round 109: the push/grow traces must also cover the main CPU, which runs
    // part of the registry work before/after the guest threads.
    if (pushtrace_off_) {
        uint32_t a = libunity_base(e) + pushtrace_off_;
        uc_hook_add(e->main_cpu.uc, &pushtrace_hook_, UC_HOOK_CODE,
                    (void *)hook_pushtrace, &e->main_cpu, a, a + 3);
    }
    if (growtrace_off_) {
        uint32_t a = libunity_base(e) + growtrace_off_;
        uc_hook_add(e->main_cpu.uc, &growtrace_hook_, UC_HOOK_CODE,
                    (void *)hook_growtrace, &e->main_cpu, a, a + 3);
    }
    if (growprobe_off1_ && growprobe_off2_) {
        uint32_t b = libunity_base(e);
        uint32_t lo = (growprobe_off1_ < growprobe_off2_) ? growprobe_off1_
                                                         : growprobe_off2_;
        uint32_t hi = (growprobe_off1_ < growprobe_off2_) ? growprobe_off2_
                                                         : growprobe_off1_;
        uc_hook_add(e->main_cpu.uc, &growprobe_hook_, UC_HOOK_CODE,
                    (void *)hook_growprobe, &e->main_cpu, b + lo, b + hi + 3);
    }
    if (blxprobe_off_) {
        uint32_t b = libunity_base(e);
        uc_hook_add(e->main_cpu.uc, &blxprobe_hook_, UC_HOOK_CODE,
                    (void *)hook_blxprobe, &e->main_cpu,
                    b + blxprobe_off_, b + blxprobe_off_ + 0x30);
    }
    if (copyprobe_off_) {
        uint32_t a = libunity_base(e) + copyprobe_off_;
        uc_hook_add(e->main_cpu.uc, &copyprobe_hook_, UC_HOOK_CODE,
                    (void *)hook_copyprobe, &e->main_cpu, a, a + 3);
    }
    if (allocprobe_ret_off_) {
        uint32_t b = libunity_base(e);
        uc_hook_add(e->main_cpu.uc, &allocprobe_ret_hook_, UC_HOOK_CODE,
                    (void *)hook_allocprobe_ret, &e->main_cpu,
                    b + allocprobe_ret_off_, b + allocprobe_ret_off_ + 3);
        uc_hook_add(e->main_cpu.uc, &allocprobe_move_hook_, UC_HOOK_CODE,
                    (void *)hook_allocprobe_move, &e->main_cpu,
                    b + allocprobe_move_off_, b + allocprobe_move_off_ + 3);
    }
    // Round 101: the watched range must include the main CPU, which runs the
    // engine's own initialisation before any guest thread exists. Before this,
    // `armhost.watch` was installed only on CPUs created with emu_cpu_new, so a
    // write from thread 0 was invisible.
    if (watch_addr_ && !watch_after_ms_) {
        herr = uc_hook_add(e->main_cpu.uc, &hh, UC_HOOK_MEM_WRITE,
                           (void *)hook_watch_write, &e->main_cpu,
                           (uint64_t)watch_addr_,
                           (uint64_t)(watch_addr_ +
                                      (watch_len_ ? watch_len_ : 8) - 1));
        if (herr) LOGE("watch hook (main CPU): %s", uc_strerror(herr));
        else {
            e->main_cpu.watch_armed = 1;
            LOGE("watch: main CPU armed at %#x", watch_addr_);
        }
    }
    {
        char prop[32];
        if (__system_property_get("armhost.threaddump", prop) > 0 && atoi(prop) != 0) {
            uc_hook hb;
            uc_hook_add(e->main_cpu.uc, &hb, UC_HOOK_BLOCK, (void *)hook_step,
                        &e->main_cpu, 0, 0xffffffffull);
        }
    }
    // Round 144: the main CPU needs the `yield` hint handler too - it runs guest
    // code through JNI trampolines before any thread exists.
    arm_insn_hooks(&e->main_cpu);
    start_threaddump(e);
    start_lock_watchdog(e);
    start_cost_timer();
    // Round 141: the phone test's evidence starts here - device, build, the
    // arena that was really mapped, and the process's VmSize/VmRSS before any
    // guest code runs.
    armhost_log_banner(armhost_arena_base, e->arena_size, 1);
    // Round 156: the nested-call cost benchmark, before the guest can compete for
    // the execution lock (armhost.costbench=1 only).
    costbench(e);
    return 0;
}

void emu_fini(emu *e) {
    for (int i = 0; i < EMU_MAX_THREADS; i++) {
        if (!e->cpus[i]) continue;
        // A worker parked on a semaphore never returns on its own.
#ifdef __ANDROID__
        // bionic has no pthread_cancel. Detach and leak: the guest is done and
        // the process is on its way out, so the thread is not worth tearing
        // down (and closing its engine underneath it would crash). Round 138:
        // a thread the guest already detached (pthread_detach) must not be
        // detached a second time.
        if (e->cpus[i]->joinable) pthread_detach(e->cpus[i]->host);
#else
        if (e->cpus[i]->joinable) {
            pthread_cancel(e->cpus[i]->host);
            pthread_join(e->cpus[i]->host, 0);
        }
        emu_cpu_delete(e->cpus[i]);
        free(e->cpus[i]);
#endif
        e->cpus[i] = 0;
    }
    if (e->main_cpu.uc) { uc_close(e->main_cpu.uc); e->main_cpu.uc = 0; }
    // Round 142: retired rows (joined / reclaimed threads) keep no engine.
    for (int i = 0; i < e->nretired; i++) free(e->retired[i]);
    e->nretired = 0;
    free(e->main_cpu.callers);   // round 129
    free(e->main_cpu.caller_ival);
    e->main_cpu.callers = 0;
    e->main_cpu.caller_ival = 0;
    if (e->arena) { munmap(e->arena, e->arena_size); e->arena = 0; }
    pthread_mutex_destroy(&e->lock);
}


