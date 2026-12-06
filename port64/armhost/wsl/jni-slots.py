#!/usr/bin/env python3
# Print the JNINativeInterface slot table (index -> function name) from bionic's
# jni.h, which is how the slot numbers in the logs are decoded.
import re, sys, os

path = os.environ.get(
    "JNI_H",
    os.path.expanduser("~/ndk/android-ndk-r27c/toolchains/llvm/prebuilt/linux-x86_64/"
                       "sysroot/usr/include/jni.h"))
src = open(path, encoding="utf-8", errors="replace").read()
start = src.index("struct JNINativeInterface {")
end = src.index("};", start)
body = src[start:end]

want = sys.argv[1:] or []
idx = 0
rows = []
for line in body.splitlines():
    line = line.strip()
    m = re.match(r"^[A-Za-z_][A-Za-z0-9_]*\s*\(\s*\*\s*([A-Za-z0-9_]+)\s*\)", line)
    if m:
        rows.append((idx, m.group(1)))
        idx += 1
        continue
    m = re.match(r"^void\*\s+(reserved\d+);", line)
    if m:
        rows.append((idx, m.group(1)))
        idx += 1

if want:
    for a in want:
        if ":" in a:
            lo, hi = a.split(":")
            for i, n in rows:
                if int(lo) <= i <= int(hi):
                    print(f"{i:4d} {n}")
        else:
            for i, n in rows:
                if str(i) == a:
                    print(f"{i:4d} {n}")
else:
    for i, n in rows:
        print(f"{i:4d} {n}")
print(f"total {idx}", file=sys.stderr)
