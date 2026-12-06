"""Copy an APK, replacing entries (stored entries stay stored) and dropping the old signature.
  repack_apk.py in.apk out.apk entry=file [entry=file ...]   (bundles.json size is fixed up)"""
import sys, zipfile, json, os
src, dst = sys.argv[1], sys.argv[2]
repl = dict(a.split('=', 1) for a in sys.argv[3:])
zin = zipfile.ZipFile(src)
bj = json.loads(zin.read('assets/tekkenoffline/bundles.json'))
for e in bj:
    k = 'assets/tekkenoffline/ab/' + e['file']
    if k in repl:
        e['size'] = os.path.getsize(repl[k])
with zipfile.ZipFile(dst, 'w') as zout:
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
print('wrote', dst)
