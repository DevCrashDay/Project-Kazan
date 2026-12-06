// armhost - one log sink for logcat *and* a file the phone's owner can pull.
//
// Round 141: the phone test has no root and no accessible logcat after the
// process dies, so every runtime LOGE/LOGI is mirrored to
// <external files dir>/armhost.log (the directory belongs to the app, so no
// permission is involved) and, belt and braces, to <internal files dir>/armhost.log
// (readable with `adb shell run-as com.kzn.armhost cat files/armhost.log`).
//
// The path is passed from Java via nativeSetLogPath() so it is never hardcoded
// in the normal case; the literal fallback in alog.c exists only for a run where
// that call never happened.

#ifndef ARMHOST_ALOG_H
#define ARMHOST_ALOG_H

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __ANDROID__
#include <android/log.h>
#else
// The native (glibc) development build has no liblog; the values match bionic's
// so the same call sites compile unchanged.
#define ANDROID_LOG_INFO 4
#define ANDROID_LOG_ERROR 6
#endif

#ifdef __cplusplus
extern "C" {
#endif

// Identifies the artifact under test in the startup banner. __DATE__/__TIME__
// are the compile time of this translation unit, i.e. of the shipped runtime.
#define ARMHOST_BUILD_VERSION "armhost-r141 built " __DATE__ " " __TIME__

// Primary sink: the full path of the external log file (created, parents made).
void armhost_log_set_path(const char *path);
// Optional second sink: the internal files copy used by `run-as` on a phone.
void armhost_log_set_internal_path(const char *path);

// logcat first (text unchanged), then the same tag/text into the file(s).
void armhost_log(int prio, const char *tag, const char *fmt, ...);
void armhost_log_v(int prio, const char *tag, const char *fmt, va_list ap);

// One startup banner per process: ABI/model/SDK, build string, the arena that
// was mapped and whether it initialised, and VmSize/VmRSS.
void armhost_log_banner(uint32_t arena_base, uint32_t arena_size, int arena_ok);

#ifdef __cplusplus
}
#endif

#endif
