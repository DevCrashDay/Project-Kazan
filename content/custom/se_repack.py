"""Copy an APK, add/replace entries, register new asset bundles in bundles.json, drop the signature.

  py -3.13 se_repack.py in.apk out.apk --stage <dir> --bundle name=file [--bundle ...]

--stage: every file under <dir> replaces (or adds) the entry with the same relative path.
--bundle: 'common/portraits/706=path/to/common.portraits.706' -> stored entry
          assets/tekkenoffline/ab/<basename of the bundle name with / -> .>, bundles.json row added
          (or its size updated). New .ab entries are stored (the game reads them in place).
"""
import sys, os, json, zipfile, argparse

ap = argparse.ArgumentParser()
ap.add_argument('src'); ap.add_argument('dst')
ap.add_argument('--stage')
ap.add_argument('--bundle', action='append', default=[])
a = ap.parse_args()

zin = zipfile.ZipFile(a.src)
names = set(zin.namelist())
repl = {}
if a.stage:
    for root, _, files in os.walk(a.stage):
        for f in files:
            p = os.path.join(root, f)
            repl[os.path.relpath(p, a.stage).replace(os.sep, '/')] = p
bj = json.loads(zin.read('assets/tekkenoffline/bundles.json'))
for spec in a.bundle:
    bname, path = spec.split('=', 1)
    fname = bname.replace('/', '.')
    entry = 'assets/tekkenoffline/ab/' + fname
    repl[entry] = path
    row = next((e for e in bj if e['name'] == bname), None)
    if row is None:
        row = {'name': bname, 'file': fname, 'deps': ['bnsi/shaders'] if bname.startswith(('bnsi/character', 'bnsi/customizeitem')) else [],
               'size': 0}
        bj.append(row)
    row['size'] = os.path.getsize(path)
repl.pop('assets/tekkenoffline/bundles.json', None)

with zipfile.ZipFile(a.dst, 'w') as zout:
    for info in zin.infolist():
        n = info.filename
        if n.startswith('META-INF/') and n.split('/')[-1].upper().endswith(('.SF', '.RSA', '.DSA', '.EC', 'MANIFEST.MF')):
            continue
        if n in repl:
            data = open(repl[n], 'rb').read()
        elif n == 'assets/tekkenoffline/bundles.json':
            data = json.dumps(bj).encode()
        else:
            data = zin.read(n)
        zi = zipfile.ZipInfo(n, date_time=info.date_time)
        zi.compress_type = info.compress_type
        zi.external_attr = info.external_attr
        zout.writestr(zi, data)
    for n, p in sorted(repl.items()):
        if n in names:
            continue
        zi = zipfile.ZipInfo(n, date_time=(2026, 11, 11, 12, 0, 0))
        zi.compress_type = zipfile.ZIP_STORED if '/ab/' in n else zipfile.ZIP_DEFLATED
        zi.external_attr = 0o644 << 16
        zout.writestr(zi, open(p, 'rb').read())
        print('added', n)
print('replaced', sorted(n for n in repl if n in names))
print('wrote', a.dst)
