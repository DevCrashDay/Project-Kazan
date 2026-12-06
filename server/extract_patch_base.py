#!/usr/bin/env python3
"""Copy the game data the server's Data patches feature needs out of the game APK.

Usage:
    python extract_patch_base.py <ProjectKazan.apk> <data-dir>/patch_base

Writes meta/*.json, meta/metadata.zip and catalog.json exactly as the APK ships
them. Use the same APK your players install, or published data patches will
be built on the wrong base.
"""
import os
import sys
import zipfile

PREFIX = "assets/tekkenoffline/"


def main(argv):
    if len(argv) != 3:
        print(__doc__.strip())
        return 2
    apk, dest = argv[1], argv[2]
    z = zipfile.ZipFile(apk)
    names = [n for n in z.namelist()
             if n == PREFIX + "catalog.json"
             or (n.startswith(PREFIX + "meta/") and "/" not in n[len(PREFIX + "meta/"):] and not n.endswith("/"))]
    if PREFIX + "catalog.json" not in names or PREFIX + "meta/_index.json" not in names:
        print("ERROR: %s does not contain tekkenoffline/catalog.json and meta/_index.json" % apk, file=sys.stderr)
        return 1
    for n in names:
        out = os.path.join(dest, *n[len(PREFIX):].split("/"))
        os.makedirs(os.path.dirname(out), exist_ok=True)
        with open(out, "wb") as f:
            f.write(z.read(n))
    print("wrote %d files to %s" % (len(names), dest))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
