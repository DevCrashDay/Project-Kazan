"""Game data for the T5 Dress Hat test item (CUSTOMIZE-1078, item id 150, Lili only).

  py -3.13 build_item_data.py <base.apk> <commondata bundle> <out commondata> <stage dir>

1. customize_items_connect_data.drp (bnsi/commondata): decrypt, add a record for the item to
   EVERY CI_ block (the engine reuses the first block it looked up in a session for all characters,
   e.g. CI_204 from the home-screen Kazuya, so a record only in Lili's blocks is never seen) (prefab SM_CH_t5_lili_dresshat, bone Head,
   pos 0, rot identity, scale 1 - the mesh is already in Head space), re-encrypt (drp.py).
   Record (120 bytes): u32 item id, u32 0, char name[62], char bone[10], float pos[3], rot[4], scale[3]
   (layout copied from an existing record; only id, name and the 10 floats are changed).
2. Meta (on top of the files already in <stage dir>, e.g. Summer Eliza's): Customizables row,
   catalog item, client catalog rows, English name in every Localization file, and the
   Summer Eliza event's 5,000-damage reward -> CUSTOMIZE-1078. Then metadata.zip / _index.json.
"""
import sys, os, io, codecs, json, struct, zlib, zipfile, hashlib, copy
sys.path.insert(0, (os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '../..')) + r'\toolchain\pylibs'))
import UnityPy
import drp

from t5_lili_items import ITEMS, HAIR_BONE, icon_name
# (item id, customizable id, prefab, name, icon sprite, bone, replace, event reward tier)
DEFS = [(iid, cid, prefab, name, icon_name(prefab), HAIR_BONE if hair else 'Head', int(hair), tier)
        for glb, prefab, iid, cid, name, hair, tier, _yaw, _grow in ITEMS]
LILI = {1008, 2008, 3008, 4008}
BLOCKS = ('CI_210', 'CI_210_01', 'CI_210_02')
REC = 120


def ci_entries(dec):
    for off, w1, p in drp.blocks(dec):
        i = p.index(b'x\xda')
        yield off, p, p[12:i].rstrip(b'\0').decode(), i


def add_record(raw):
    """add (or update) one record per item; new records first"""
    n = struct.unpack_from('<I', raw, 0x18)[0]
    recs = [raw[0x1c + k * REC:0x1c + (k + 1) * REC] for k in range(n)]
    assert 0x1c + n * REC == len(raw)
    ours = {iid for iid, *_ in DEFS}
    tmpl = next(r for r in recs if b'_oph_hunting_hat' in r)
    recs = [r for r in recs if struct.unpack_from('<I', r)[0] not in ours]
    new = []
    for iid, cid, prefab, name, icon, bone, replace, tier in DEFS:
        r = bytearray(tmpl)
        struct.pack_into('<II', r, 0, iid, replace)              # u32 id, u32 replace flag (1 = hide the bone)
        nm = prefab.encode(); assert len(nm) < 62
        r[8:70] = nm + bytes(1) * (62 - len(nm))                    # name 8..70
        bn = bone.encode(); assert len(bn) <= 9                  # bone 70..80 (C# ByValTStr SizeConst=10)
        r[70:80] = bn + bytes(1) * (10 - len(bn))
        struct.pack_into('<10f', r, 0x50, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1)   # pos, rot xyzw, scale
        new.append(bytes(r))
    out = bytearray(raw[:0x1c]) + b''.join(new) + b''.join(recs)
    struct.pack_into('<I', out, 0x18, len(new) + len(recs))
    return bytes(out)


def rebuild_block(p, name_end, new_raw):
    """payload: type(4) zlen(4) rawlen(4) name(padded) zlib(padded to 4)"""
    z = zlib.compress(new_raw, 9)
    head = bytearray(p[:name_end])
    struct.pack_into('<II', head, 4, len(z), len(new_raw))
    body = bytes(head) + z
    body += b'\0' * ((-len(body)) % 4)
    return body


def patch_connect(enc):
    dec = drp.decrypt(enc)
    hsize, count = struct.unpack_from('<II', dec, 0xc)
    out = bytearray(dec[:4 + hsize])
    changed = 0
    for off, p, name, zi in ci_entries(dec):
        seed, w1, size = struct.unpack_from('<III', dec, off)
        if name.startswith('CI_'):
            raw = add_record(zlib.decompress(p[zi:]))
            p = rebuild_block(p, zi, raw)
            seed = zlib.crc32(raw)          # the engine checks crc32(decompressed block) == block seed
            changed += 1
        out += struct.pack('<III', seed, w1, 12 + len(p)) + p
    assert changed >= len(BLOCKS), changed
    new = drp.encrypt(bytes(out), enc)
    chk = drp.decrypt(new)
    for off, p, name, zi in ci_entries(chk):
        if name.startswith('CI_'):
            raw = zlib.decompress(p[zi:])
            n = struct.unpack_from('<I', raw, 0x18)[0]
            have = {struct.unpack_from('<I', raw, 0x1c + k * REC)[0] for k in range(n)}
            assert all(iid in have for iid, *_ in DEFS)
    return new


def regen_metadata(z, root):
    """metadata.zip + _index.json from the APK's versions with every staged table swapped in"""
    meta = os.path.join(root, 'meta')
    idx = json.loads(z.read('assets/tekkenoffline/meta/_index.json'))
    mz = zipfile.ZipFile(io.BytesIO(z.read('assets/tekkenoffline/meta/metadata.zip')))
    changed = {os.path.splitext(f)[0]: open(os.path.join(meta, f), 'rb').read()
               for f in os.listdir(meta) if f.endswith('.json') and not f.startswith('_')}
    for t in idx['tables']:
        if t['name'] in changed:
            ext = t['path'].rsplit('.', 1)[1]
            h = hashlib.sha256(changed[t['name']]).hexdigest().upper()
            t['sha256'], t['path'] = h, f"{t['name']}-{h}.{ext}"
    idx['sha256'] = hashlib.sha256(''.join(t['sha256'] for t in idx['tables']).encode()).hexdigest().upper()
    buf = io.BytesIO()
    with zipfile.ZipFile(buf, 'w', zipfile.ZIP_DEFLATED) as zo:
        for info in mz.infolist():
            nm = os.path.splitext(info.filename)[0]
            zo.writestr(info, changed.get(nm, mz.read(info.filename)))
    open(os.path.join(meta, 'metadata.zip'), 'wb').write(buf.getvalue())
    open(os.path.join(meta, '_index.json'), 'w').write(json.dumps(idx, separators=(',', ':')))
    print('metadata.zip/_index.json regenerated, index sha', idx['sha256'])


def main(apk, commondata, out_commondata, stage):
    # 1. connect data
    env = UnityPy.load(commondata)
    o = next(o for o in env.objects if o.type.name == 'TextAsset' and o.read().m_Name == 'customize_items_connect_data.drp')
    t = o.read_typetree()
    enc = t['m_Script'].encode('utf-8', 'surrogateescape') if isinstance(t['m_Script'], str) else bytes(t['m_Script'])
    new = patch_connect(enc)
    t['m_Script'] = new.decode('utf-8', 'surrogateescape')
    o.save_typetree(t)
    open(out_commondata, 'wb').write(env.file.save(packer='lz4'))
    e2 = UnityPy.load(out_commondata)
    o2 = next(o for o in e2.objects if o.type.name == 'TextAsset' and o.read().m_Name == 'customize_items_connect_data.drp')
    s2 = o2.read_typetree()['m_Script']
    assert (s2.encode('utf-8', 'surrogateescape') if isinstance(s2, str) else bytes(s2)) == new
    print('connect data:', len(DEFS), 'records added to every CI_ block', len(enc), '->', len(new), 'bytes')

    # 2. meta
    z = zipfile.ZipFile(apk)
    root = os.path.join(stage, 'assets', 'tekkenoffline')
    meta = os.path.join(root, 'meta')
    os.makedirs(meta, exist_ok=True)

    def table(n):
        p = os.path.join(meta, n + '.json')
        if os.path.exists(p):
            return json.load(open(p, encoding='utf-8-sig'))
        return json.loads(z.read(f'assets/tekkenoffline/meta/{n}.json').decode('utf-8-sig'))

    def save(n, rows):
        open(os.path.join(meta, n + '.json'), 'w', encoding='utf-8').write(json.dumps(rows, ensure_ascii=False))

    cp = os.path.join(root, 'catalog.json')
    cat = json.load(open(cp, encoding='utf-8-sig')) if os.path.exists(cp) else json.loads(z.read('assets/tekkenoffline/catalog.json').decode('utf-8-sig'))
    C = table('Customizables')
    F = table('Fighters')
    LE = table('LiveEvents')
    tabs = {tn: table(tn) for tn in ('ClientItemCatalog', 'CatalogClientMetadata')}
    loc_keys = {}
    for ITEM_ID, CUST_ID, PREFAB, NAME, ICON, _bone, _rep, TIER in DEFS:
        pid = f'CUSTOMIZE-{CUST_ID}'
        if not any(r['_id'] == CUST_ID for r in C):
            r = copy.deepcopy(next(x for x in C if x['_id'] == 1056))
            r.update(GOOGLEFU_ID=pid, _id=CUST_ID, inGameId=ITEM_ID, name=f'TXT_CUSTOMIZABLE_{pid}_NAME',
                     availableInClient='TRUE', purchasable='FALSE', rarity=2,
                     ineligibleFighters=sorted(f['_id'] for f in F if f['_id'] not in LILI))
            C.append(r)
        for r in C:
            if r['_id'] == CUST_ID:
                r['imageName'] = ICON
        if not any(x['ItemId'] == pid for x in cat):
            it = copy.deepcopy(next(x for x in cat if x['ItemId'] == 'CUSTOMIZE-1056'))
            it.update(ItemId=pid, DisplayName=NAME, CustomData=json.dumps({'_id': str(CUST_ID)}, separators=(',', ':')))
            cat.append(it)
        for tn, rows in tabs.items():
            if not any(x['GOOGLEFU_ID'] == pid for x in rows):
                r = copy.deepcopy(next(x for x in rows if x['GOOGLEFU_ID'] == 'CUSTOMIZE-1056'))
                r.update(GOOGLEFU_ID=pid, _id=max(x['_id'] for x in rows) + 1, _displayName=f'TXT_CUSTOMIZABLE_{pid}_NAME',
                         _rarity='2')
                if '_possibleRewards' in r:
                    r['_possibleRewards'] = [pid]
                rows.append(r)
            for r in rows:
                if r['GOOGLEFU_ID'] == pid and '_spriteName' in r:
                    r['_spriteName'] = ICON
        # reward: Summer Eliza event, damage tier TIER
        for ev in LE:
            if ev['GOOGLEFU_ID'].startswith('BM_4_STAR_SUMMER_ELIZA'):
                ev['rewards'][TIER] = pid
        loc_keys[f'TXT_CUSTOMIZABLE_{pid}_NAME'] = NAME
    save('Customizables', C)
    for tn, rows in tabs.items():
        save(tn, rows)
    save('LiveEvents', LE)
    open(cp, 'w', encoding='utf-8').write(json.dumps(cat, ensure_ascii=False))
    for info in z.infolist():
        nm = info.filename
        if nm.startswith('assets/tekkenoffline/meta/Localization-') and nm.endswith('.json'):
            p = os.path.join(meta, os.path.basename(nm))
            raw = open(p, 'rb').read() if os.path.exists(p) else z.read(nm)
            bom = raw.startswith(codecs.BOM_UTF8)
            s_ = raw.decode('utf-8-sig')
            for key, val in loc_keys.items():
                if f'"{key}"' not in s_:
                    s_ += chr(13) + f'"{key}","{val}"'
            open(p, 'wb').write((codecs.BOM_UTF8 if bom else b'') + s_.encode('utf-8'))
    print(f'meta: {len(DEFS)} items (Lili only), rewards in the Summer Eliza event')
    regen_metadata(z, root)


if __name__ == '__main__':
    main(*sys.argv[1:5])
