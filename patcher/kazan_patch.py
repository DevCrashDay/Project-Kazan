#!/usr/bin/env python3
"""Project Kazan patcher: original Tekken APK + .kzp patch -> Project Kazan APK.

Usage:
    python kazan_patch.py <original.apk> <patch.kzp> [output.apk]

Needs only Python 3.8+ (standard library). The output is byte-identical to the
release build and carries the release signature, so it installs as an update
over earlier Project Kazan builds.
"""
import hashlib
import json
import lzma
import os
import struct
import sys
import zipfile

MAGIC = b"KZP1"
CHUNK = 1 << 20


def fail(msg):
    print("ERROR: " + msg, file=sys.stderr)
    sys.exit(1)


def read_header(f):
    if f.read(4) != MAGIC:
        fail("not a Project Kazan patch file (.kzp)")
    (hlen,) = struct.unpack("<I", f.read(4))
    if not 0 < hlen < 64 << 20:
        fail("patch header is damaged")
    return json.loads(f.read(hlen).decode("utf-8"))


def index_original(path):
    """Map entry name -> (offset of compressed data, compressed size)."""
    try:
        z = zipfile.ZipFile(path)
    except (OSError, zipfile.BadZipFile) as e:
        fail("cannot open the original APK as a zip file: %s" % e)
    out = {}
    with open(path, "rb") as f:
        for i in z.infolist():
            f.seek(i.header_offset)
            lh = f.read(30)
            if len(lh) != 30 or lh[:4] != b"PK\x03\x04":
                fail("original APK has a damaged entry: " + i.filename)
            n, e = struct.unpack("<HH", lh[26:30])
            out[i.filename] = (i.header_offset + 30 + n + e, i.compress_size)
    return out


def main(argv):
    if len(argv) not in (3, 4):
        print(__doc__.strip())
        return 2
    orig_path, patch_path = argv[1], argv[2]
    with open(patch_path, "rb") as pf:
        hdr = read_header(pf)
        out_path = argv[3] if len(argv) == 4 else hdr["output_name"]
        print("Patch: %s" % hdr["title"])
        print("Reading original APK ...")
        entries = index_original(orig_path)
        missing = [op[1] for op in hdr["ops"] if op[0] == "E" and op[1] not in entries]
        if missing:
            fail("this is not the expected original APK (%d game files missing, e.g. %s).\n"
                 "Expected: %s" % (len(missing), missing[0], hdr["source"]["description"]))

        lit = lzma.LZMADecompressor()
        pending = bytearray()

        def literal(n):
            while len(pending) < n:
                raw = pf.read(CHUNK)
                if not raw:
                    fail("patch file is truncated (download it again)")
                pending.extend(lit.decompress(raw))
            data = bytes(pending[:n])
            del pending[:n]
            return data

        tmp = out_path + ".part"
        try:
            build(hdr, entries, orig_path, tmp, literal)
        except BaseException:
            if os.path.exists(tmp):
                os.remove(tmp)
            raise
        os.replace(tmp, out_path)
    print("OK: %s (sha256 %s)" % (out_path, hdr["output_sha256"]))
    return 0


def build(hdr, entries, orig_path, tmp, literal):
    sha = hashlib.sha256()
    total = hdr["output_size"]
    done = 0
    last = -1
    with open(orig_path, "rb") as of, open(tmp, "wb") as out:
        for op in hdr["ops"]:
            if op[0] == "L":
                data = literal(op[1])
                out.write(data)
                sha.update(data)
                done += op[1]
            else:
                _, name, want_sha, size = op
                off, csize = entries[name]
                if csize != size:
                    fail("original APK differs from the expected one in " + name)
                of.seek(off)
                h = hashlib.sha256()
                left = size
                while left:
                    data = of.read(min(CHUNK, left))
                    if not data:
                        fail("original APK is truncated")
                    h.update(data)
                    out.write(data)
                    sha.update(data)
                    left -= len(data)
                if h.hexdigest() != want_sha:
                    fail("original APK differs from the expected one in " + name)
                done += size
            pct = done * 100 // total
            if pct != last and pct % 5 == 0:
                print("  %3d%%" % pct, flush=True)
                last = pct
    if sha.hexdigest() != hdr["output_sha256"]:
        fail("result does not match the release build (sha256 mismatch). "
             "Check that the original APK is %s" % hdr["source"]["description"])


if __name__ == "__main__":
    sys.exit(main(sys.argv))
