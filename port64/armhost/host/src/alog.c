// armhost - logcat + file logger. See alog.h for why this exists.
//
// One record is one line: "<CLOCK_REALTIME ms> <local time> <pid> <tid> I/tag: text".
// Each record is a single write(2) on an O_APPEND descriptor under a mutex, so
// the lines from concurrent guest/host threads never interleave and a process
// crash cannot lose a line that was already written. fdatasync() runs at most
// every 200 ms, which bounds the loss to a power cut (a crash loses nothing).
//
// Rotation: when the file reaches 64 MiB it is renamed to "<path>.1" (one old
// generation is kept) and a fresh file is opened. If the rename fails, the
// threshold grows by another 64 MiB instead of re-rotating on every line.

#include "alog.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#if !defined(__ANDROID__)
#include <sys/syscall.h>
#else
#include <sys/system_properties.h>
#endif

#define LOG_MAX_BYTES (64ull * 1024ull * 1024ull)
#define LOG_PATH_MAX 512
#define LOG_LINE_MAX 8192
#define LOG_MSG_MAX 4096
#define LOG_SYNC_MS 200
#define LOG_RETRY_MS 5000

// Task 1a: only used when nativeSetLogPath() never ran.
#define LOG_FALLBACK_PATH \
    "/storage/emulated/0/Android/data/com.kzn.armhost/files/armhost.log"

typedef struct {
    int fd;
    char path[LOG_PATH_MAX];
    unsigned long long bytes;
    unsigned long long rotate_at;
    long long last_try_ms;
    int mirror_of_path;      // this sink is the fallback for an unusable path
} log_sink;

// fd must start at -1, not 0: a zero-initialised sink would treat the process's
// stdin as an open log file and write every record into it (and never into the
// real file) until the first successful open.
static log_sink g_ext = { .fd = -1 };   // primary: app-specific external files dir
static log_sink g_int = { .fd = -1 };   // optional mirror: app-internal files dir
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_banner_done;
static long long g_last_sync_ms;

static pid_t current_tid(void) {
#ifdef __ANDROID__
    return gettid();
#else
    return (pid_t)syscall(SYS_gettid);
#endif
}

static long long now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts) != 0) return 0;
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static char level_char(int prio) {
    switch (prio) {
    case 2: return 'V';
    case 3: return 'D';
    case 4: return 'I';
    case 5: return 'W';
    case 6: return 'E';
    case 7: return 'F';
    default: return '?';
    }
}

// mkdir -p on the parent directories of path (the file itself is not created).
static void mkdir_parents(const char *path) {
    char tmp[LOG_PATH_MAX];
    size_t n = strlen(path);
    if (n == 0 || n >= sizeof tmp) return;
    memcpy(tmp, path, n + 1);
    for (char *p = tmp + 1; *p; p++) {
        if (*p != '/') continue;
        *p = 0;
        if (mkdir(tmp, 0770) != 0 && errno != EEXIST) {
            // Keep walking: a later component may still be creatable, and the
            // open() below reports the useful error.
        }
        *p = '/';
    }
}

// Opens (creating if needed) and appends to path. Returns 0 on success.
static int sink_open(log_sink *s, const char *path) {
    if (!path || !*path || strlen(path) >= sizeof s->path) return -1;
    mkdir_parents(path);
    int fd = open(path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0660);
    if (fd < 0) return -1;
    struct stat st;
    unsigned long long bytes =
        (fstat(fd, &st) == 0 && st.st_size > 0) ? (unsigned long long)st.st_size : 0;
    int old = s->fd;
    s->fd = fd;
    snprintf(s->path, sizeof s->path, "%s", path);
    s->bytes = bytes;
    // A file that is already over the limit (a previous run) rotates soon, but
    // never on every single line if a rename is impossible.
    s->rotate_at = (bytes >= LOG_MAX_BYTES) ? bytes + LOG_MAX_BYTES : LOG_MAX_BYTES;
    if (old >= 0) close(old);
    return 0;
}

static void sink_rotate(log_sink *s) {
    if (s->fd < 0) return;
    char old[LOG_PATH_MAX + 8];
    int n = snprintf(old, sizeof old, "%s.1", s->path);
    if (n <= 0 || (size_t)n >= sizeof old) {
        s->rotate_at = s->bytes + LOG_MAX_BYTES;
        return;
    }
    close(s->fd);
    s->fd = -1;
    unlink(old);
    int renamed = rename(s->path, old) == 0;
    int fd = open(s->path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0660);
    s->fd = fd;
    if (fd < 0) {
        s->bytes = 0;
        return;
    }
    s->bytes = 0;
    if (!renamed) {
        // The old file could not be moved aside: keep appending, but do not try
        // again until another 64 MiB has arrived.
        struct stat st;
        if (fstat(fd, &st) == 0 && st.st_size > 0)
            s->bytes = (unsigned long long)st.st_size;
        s->rotate_at = s->bytes + LOG_MAX_BYTES;
    } else {
        s->rotate_at = LOG_MAX_BYTES;
    }
}

static void sink_write(log_sink *s, const char *line, size_t n) {
    if (s->fd < 0) return;
    ssize_t w = write(s->fd, line, n);
    if (w > 0) s->bytes += (unsigned long long)w;
    if (s->bytes >= s->rotate_at) sink_rotate(s);
}

// Called with g_lock held. Opens the primary file if it is not open yet: the
// Java-provided path first, then the literal fallback (task 1a).
static void ensure_primary_locked(long long now) {
    if (g_ext.fd >= 0) return;
    if (g_ext.last_try_ms && now - g_ext.last_try_ms < LOG_RETRY_MS) return;
    g_ext.last_try_ms = now;
#ifdef __ANDROID__
    // The literal fallback is a device path; the native dev build must not try
    // to create directories under /storage.
    if (g_ext.path[0]) {
        if (sink_open(&g_ext, g_ext.path) == 0) return;
        if (!g_ext.mirror_of_path) {
            g_ext.mirror_of_path = 1;
            sink_open(&g_ext, LOG_FALLBACK_PATH);
            return;
        }
    }
    if (!g_ext.path[0]) {
        snprintf(g_ext.path, sizeof g_ext.path, "%s", LOG_FALLBACK_PATH);
        sink_open(&g_ext, g_ext.path);
    }
#else
    if (g_ext.path[0]) sink_open(&g_ext, g_ext.path);
#endif
}

void armhost_log_set_path(const char *path) {
    if (!path || !*path) return;
    int ok;
    pthread_mutex_lock(&g_lock);
    if (strcmp(path, g_ext.path) == 0) {
        ok = g_ext.fd >= 0 ? 0 : sink_open(&g_ext, path);
    } else {
        if (g_ext.fd >= 0) {
            close(g_ext.fd);
            g_ext.fd = -1;
        }
        snprintf(g_ext.path, sizeof g_ext.path, "%s", path);
        g_ext.bytes = 0;
        g_ext.rotate_at = LOG_MAX_BYTES;
        g_ext.last_try_ms = 0;
        g_ext.mirror_of_path = 0;
        ok = sink_open(&g_ext, path);
    }
    pthread_mutex_unlock(&g_lock);
    if (ok == 0)
        armhost_log(ANDROID_LOG_INFO, "armhost", "log: file sink -> %s", path);
    else
        armhost_log(ANDROID_LOG_ERROR, "armhost",
                    "log: cannot open %s (errno=%d), logcat only", path, errno);
}

void armhost_log_set_internal_path(const char *path) {
    if (!path || !*path) return;
    int ok;
    pthread_mutex_lock(&g_lock);
    if (strcmp(path, g_int.path) == 0) {
        ok = g_int.fd >= 0 ? 0 : sink_open(&g_int, path);
    } else {
        if (g_int.fd >= 0) {
            close(g_int.fd);
            g_int.fd = -1;
        }
        snprintf(g_int.path, sizeof g_int.path, "%s", path);
        g_int.bytes = 0;
        g_int.rotate_at = LOG_MAX_BYTES;
        g_int.last_try_ms = 0;
        ok = sink_open(&g_int, path);
    }
    pthread_mutex_unlock(&g_lock);
    if (ok == 0)
        armhost_log(ANDROID_LOG_INFO, "armhost", "log: internal mirror -> %s", path);
    else
        armhost_log(ANDROID_LOG_ERROR, "armhost",
                    "log: cannot open internal %s (errno=%d)", path, errno);
}

void armhost_log_v(int prio, const char *tag, const char *fmt, va_list ap) {
    if (!tag) tag = "armhost";
    if (!fmt) fmt = "";

    // Every consumer gets its own copy: passing a va_list to a function that
    // walks it (here liblog's vprint) leaves the original indeterminate, so a
    // va_copy() afterwards is too late (that crashed the first build with a
    // %s reading 0x10 in vsnprintf).
    va_list ap_cat, ap_msg;
    va_copy(ap_cat, ap);
    va_copy(ap_msg, ap);

    // The logcat text must stay exactly what it was before this round: same
    // priority, tag and format string, formatted by the platform itself.
#ifdef __ANDROID__
    __android_log_vprint(prio, tag, fmt, ap_cat);
#else
    fprintf(stderr, "[%s] ", tag);
    vfprintf(stderr, fmt, ap_cat);
    fputc('\n', stderr);
#endif
    va_end(ap_cat);

    char msg[LOG_MSG_MAX];
    int n = vsnprintf(msg, sizeof msg, fmt, ap_msg);
    va_end(ap_msg);
    if (n < 0) msg[0] = 0;
    if ((size_t)n >= sizeof msg) n = (int)sizeof msg - 1;
    if (n <= 0) return;

    // One record is one line: an embedded newline (some diagnostics print a
    // block) becomes a space in the file copy; logcat keeps it untouched.
    for (int i = 0; i < n; i++)
        if (msg[i] == '\n' || msg[i] == '\r') msg[i] = ' ';

    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts) != 0) return;
    struct tm tmv;
    time_t sec = (time_t)ts.tv_sec;
    localtime_r(&sec, &tmv);
    char when[32];
    if (strftime(when, sizeof when, "%Y-%m-%d %H:%M:%S", &tmv) == 0) when[0] = 0;
    long long ms = (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;

    char line[LOG_LINE_MAX];
    int m = snprintf(line, sizeof line, "%lld %s.%03ld %d %d %c/%s: %s\n",
                     ms, when, ts.tv_nsec / 1000000, (int)getpid(),
                     (int)current_tid(), level_char(prio), tag, msg);
    if (m <= 0) return;
    if ((size_t)m >= sizeof line) {
        m = (int)sizeof line - 2;
        line[m - 1] = '\n';
    }

    pthread_mutex_lock(&g_lock);
    long long now = ms;
    ensure_primary_locked(now);
    sink_write(&g_ext, line, (size_t)m);
    sink_write(&g_int, line, (size_t)m);
    if (now - g_last_sync_ms >= LOG_SYNC_MS) {
        if (g_ext.fd >= 0) fdatasync(g_ext.fd);
        if (g_int.fd >= 0) fdatasync(g_int.fd);
        g_last_sync_ms = now;
    }
    pthread_mutex_unlock(&g_lock);
}

void armhost_log(int prio, const char *tag, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    armhost_log_v(prio, tag, fmt, ap);
    va_end(ap);
}

static void prop(char *dst, size_t n, const char *name) {
    dst[0] = 0;
#ifdef __ANDROID__
    if (__system_property_get(name, dst) <= 0) dst[0] = 0;
#else
    (void)name;
#endif
    if (!dst[0]) snprintf(dst, n, "?");
}

static void read_vm(char *vmsize, size_t n1, char *vmrss, size_t n2) {
    snprintf(vmsize, n1, "?");
    snprintf(vmrss, n2, "?");
    FILE *f = fopen("/proc/self/status", "r");
    if (!f) return;
    char line[256];
    while (fgets(line, sizeof line, f)) {
        if (strncmp(line, "VmSize:", 7) == 0)
            snprintf(vmsize, n1, "%s", line + 7);
        else if (strncmp(line, "VmRSS:", 6) == 0)
            snprintf(vmrss, n2, "%s", line + 6);
    }
    fclose(f);
    // Trim the newline and the unit padding the kernel pads with.
    for (char *p = vmsize; *p; p++) if (*p == '\n') { *p = 0; break; }
    for (char *p = vmrss; *p; p++) if (*p == '\n') { *p = 0; break; }
}

void armhost_log_banner(uint32_t arena_base, uint32_t arena_size, int arena_ok) {
    int first;
    pthread_mutex_lock(&g_lock);
    first = !g_banner_done;
    g_banner_done = 1;
    pthread_mutex_unlock(&g_lock);

    unsigned mib = arena_size / (1024u * 1024u);
    if (!first) {
        armhost_log(ANDROID_LOG_INFO, "armhost",
                    "arena: init #2 base=%#x size=%u MiB (%.2f GiB) initialised=%s",
                    arena_base, mib, arena_size / 1073741824.0,
                    arena_ok ? "yes" : "no");
        return;
    }

    char abi[96], model[96], sdk[32];
    prop(abi, sizeof abi, "ro.product.cpu.abi");
    prop(model, sizeof model, "ro.product.model");
    prop(sdk, sizeof sdk, "ro.build.version.sdk");
    char vmsize[48], vmrss[48];
    read_vm(vmsize, sizeof vmsize, vmrss, sizeof vmrss);

    armhost_log(ANDROID_LOG_INFO, "armhost",
                "================ armhost startup ================");
    armhost_log(ANDROID_LOG_INFO, "armhost", "build: %s", ARMHOST_BUILD_VERSION);
    armhost_log(ANDROID_LOG_INFO, "armhost", "device: abi=%s model=%s sdk=%s",
                abi, model, sdk);
    armhost_log(ANDROID_LOG_INFO, "armhost",
                "arena: mapped base=%#x size=%u MiB (%.2f GiB) initialised=%s",
                arena_base, mib, arena_size / 1073741824.0,
                arena_ok ? "yes" : "no");
    armhost_log(ANDROID_LOG_INFO, "armhost", "vm: VmSize=%s VmRSS=%s",
                vmsize, vmrss);
    armhost_log(ANDROID_LOG_INFO, "armhost",
                "===============================================");
}
