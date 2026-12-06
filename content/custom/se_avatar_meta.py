"""Point Summer Eliza (Fighters 4079) at her own small portrait 227_Elz_04_avatar (se_art.py) in an
already built stage: Fighters.json, the copy inside meta/metadata.zip and the sha256s in
meta/_index.json (same rules as build_se_meta.py). Idempotent.

  py -3.13 se_avatar_meta.py [game/custom/stage]
"""
import hashlib, io, json, os, sys, zipfile

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..'))
stage = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, 'game', 'custom', 'stage')
meta = os.path.join(stage, 'assets', 'tekkenoffline', 'meta')
AV = '227_Elz_04_avatar'

fp = os.path.join(meta, 'Fighters.json')
F = json.load(open(fp, encoding='utf-8-sig'))
f = next(x for x in F if x['_id'] == 4079)
if f['smallPortraitName'] == AV and f['smallPortraitNameAlt'] == AV:
    print('already set'); sys.exit(0)
f['smallPortraitName'] = f['smallPortraitNameAlt'] = AV
data = json.dumps(F, ensure_ascii=False).encode('utf-8')
open(fp, 'wb').write(data)

idx = json.load(open(os.path.join(meta, '_index.json'), encoding='utf-8-sig'))
for t in idx['tables']:
    if t['name'] == 'Fighters':
        h = hashlib.sha256(data).hexdigest().upper()
        t['sha256'], t['path'] = h, f"Fighters-{h}.{t['path'].rsplit('.', 1)[1]}"
idx['sha256'] = hashlib.sha256(''.join(t['sha256'] for t in idx['tables']).encode()).hexdigest().upper()
zp = os.path.join(meta, 'metadata.zip')
mz = zipfile.ZipFile(io.BytesIO(open(zp, 'rb').read()))
buf = io.BytesIO()
with zipfile.ZipFile(buf, 'w', zipfile.ZIP_DEFLATED) as zo:
    for info in mz.infolist():
        zo.writestr(info, data if os.path.splitext(info.filename)[0] == 'Fighters' else mz.read(info.filename))
open(zp, 'wb').write(buf.getvalue())
open(os.path.join(meta, '_index.json'), 'w').write(json.dumps(idx, separators=(',', ':')))
print('Fighters 4079 ->', AV, 'index', idx['sha256'][:12])
