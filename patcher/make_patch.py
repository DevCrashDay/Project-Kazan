#!/usr/bin/env python3
"""Build a .kzp patch (maintainers only).

Usage:
    python make_patch.py <original.apk> <release.apk> <out.kzp> --title "..." --output-name X.apk

Every zip entry of the release APK whose compressed bytes also exist in the
original APK is stored as a reference to that original entry; everything else
(zip headers, new and changed files, signature block) is stored as literal
bytes, LZMA-compressed. kazan_patch.py rebuilds the release APK byte for byte.
"""
import argparse
import hashlib
import json
import lzma
import os
import struct
import zipfile

MAGIC = b"KZP1"


def raw_entries(path):
    """[(name, data_offset, compress_size, crc, file_size, compress_type)] in file order."""
    z = zipfile.ZipFile(path)
    out = []
    with open(path, "rb") as f:
        for i in z.infolist():
            f.seek(i.header_offset)
            lh = f.read(30)
            assert lh[:4] == b"PK\x03\x04", i.filename
            n, e = struct.unpack("<HH", lh[26:30])
            out.append((i.filename, i.header_offset + 30 + n + e, i.compress_size,
                        i.CRC, i.file_size, i.compress_type))
    return sorted(out, key=lambda t: t[1])


def sha_range(f, off, size):
    f.seek(off)
    h = hashlib.sha256()
    left = size
    while left:
        d = f.read(min(1 << 20, left))
        h.update(d)
        left -= len(d)
    return h.hexdigest()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("original")
    ap.add_argument("release")
    ap.add_argument("out")
    ap.add_argument("--title", required=True)
    ap.add_argument("--output-name", required=True)
    ap.add_argument("--source-description", required=True)
    a = ap.parse_args()

    orig = {}
    with open(a.original, "rb") as of:
        for name, off, cs, crc, fs, ct in raw_entries(a.original):
            orig.setdefault((crc, fs, ct, cs), (name, off))

    size = os.path.getsize(a.release)
    ops = []
    comp = lzma.LZMACompressor(preset=6)
    blob_tmp = a.out + ".blob"
    reused = 0
    full_sha = hashlib.sha256()
    with open(a.release, "rb") as rf, open(a.original, "rb") as of, open(blob_tmp, "wb") as blob:
        pos = 0

        def lit(upto):
            nonlocal pos
            n = upto - pos
            if n <= 0:
                return
            rf.seek(pos)
            left = n
            while left:
                d = rf.read(min(1 << 20, left))
                blob.write(comp.compress(d))
                left -= len(d)
            if ops and ops[-1][0] == "L":
                ops[-1][1] += n
            else:
                ops.append(["L", n])
            pos = upto

        for name, off, cs, crc, fs, ct in raw_entries(a.release):
            hit = orig.get((crc, fs, ct, cs))
            if not hit or cs == 0:
                continue
            want = sha_range(rf, off, cs)
            if sha_range(of, hit[1], cs) != want:
                continue
            lit(off)
            ops.append(["E", hit[0], want, cs])
            pos = off + cs
            reused += cs
        lit(size)
        blob.write(comp.flush())
        rf.seek(0)
        while True:
            d = rf.read(1 << 20)
            if not d:
                break
            full_sha.update(d)

    hdr = {
        "title": a.title,
        "output_name": a.output_name,
        "output_size": size,
        "output_sha256": full_sha.hexdigest(),
        "source": {"description": a.source_description},
        "ops": ops,
    }
    hb = json.dumps(hdr, separators=(",", ":")).encode()
    with open(a.out, "wb") as out, open(blob_tmp, "rb") as blob:
        out.write(MAGIC + struct.pack("<I", len(hb)) + hb)
        while True:
            d = blob.read(1 << 20)
            if not d:
                break
            out.write(d)
    os.remove(blob_tmp)
    print("reused %d MB from original, patch %d MB" % (reused >> 20, os.path.getsize(a.out) >> 20))


if __name__ == "__main__":
    main()
