"""port64 Phase 2: make the game's Unity 2017.4.1f1 player data loadable by the 2017.4.40f1 player.

Measured (treecmp.py): of 71 classes used by the data, only class 129 PlayerSettings changed layout
(int iosAppInBackgroundBehavior -> bool iosUseCustomAppBackgroundBehavior). So:
  * every serialized file: re-emit header + metadata with the new version string. The metadata has
    4-byte alignment padding (relative to the file start) before each object/script entry, so it is
    parsed and rebuilt, never byte-shifted. The data section is copied unchanged (verified).
  * globalgamemanagers: re-serialize PlayerSettings with the 2017.4.40 layout (UnityPy), set its type
    hash, and update BuildSettings (version string + the licence fields signed by m_AuthToken, taken
    from a build the 2017.4.40 editor produced; the game's scene list and hashes are kept).
Split files (*.splitN) are joined. Non-serialized files (.resource, .resS, raw) are copied unchanged.
Usage: convert_data.py <src Data dir> <dst Data dir> <new-player globalgamemanagers>
"""
import os, sys, struct, re
sys.path.insert(0, os.path.dirname(__file__))
from sfinfo import parse

OLD, NEW = b"2017.4.1f1", b"2017.4.40f1"
NUL = bytes(1)


def _scan(b):
    """Parse a v17 little-endian SerializedFile without type trees into its metadata pieces."""
    msize, fsize, ver, doff = struct.unpack('>IIII', b[:16])
    assert ver == 17 and b[16] == 0, "not a v17 little-endian file"
    p = b.index(NUL, 20) + 1
    plat_tt = b[p:p + 5]
    assert plat_tt[4] == 0, "type trees present"
    p += 5
    t0 = p
    n, = struct.unpack('<i', b[p:p + 4]); p += 4
    for _ in range(n):
        cid, = struct.unpack('<i', b[p:p + 4]); p += 4 + 1 + 2
        if cid == 114: p += 16
        p += 16
    types_raw = b[t0:p]
    on, = struct.unpack('<i', b[p:p + 4]); p += 4
    objs = []
    for _ in range(on):
        p = (p + 3) & ~3
        objs.append(b[p:p + 20]); p += 20
    sn, = struct.unpack('<i', b[p:p + 4]); p += 4
    scripts = []
    for _ in range(sn):
        idx = b[p:p + 4]; p += 4
        p = (p + 3) & ~3
        scripts.append((idx, b[p:p + 8])); p += 8
    rest = b[p:20 + msize]  # externals + userInformation: no alignment inside
    return dict(msize=msize, fsize=fsize, ver=ver, doff=doff, plat_tt=plat_tt, types_raw=types_raw,
                objs=objs, scripts=scripts, rest=rest)


def restamp(b: bytes) -> bytes:
    assert b[20:20 + len(OLD) + 1] == OLD + NUL, "not a 2017.4.1 file"
    s = _scan(b)
    m = bytearray(NEW + NUL + s['plat_tt'] + s['types_raw'] + struct.pack('<i', len(s['objs'])))

    def pad():
        while (20 + len(m)) % 4:
            m.append(0)
    for o in s['objs']:
        pad(); m += o
    m += struct.pack('<i', len(s['scripts']))
    for idx, li in s['scripts']:
        m += idx; pad(); m += li
    m += s['rest']
    doff = s['doff']
    meta_end = 20 + len(m)
    if meta_end <= doff:
        new_doff = doff
    elif doff % 4096 == 0:
        new_doff = (meta_end + 4095) // 4096 * 4096
    else:
        new_doff = (meta_end + 15) // 16 * 16
    return (struct.pack('>IIII', len(m), s['fsize'] + (new_doff - doff), s['ver'], new_doff) + b[16:20]
            + bytes(m) + NUL * (new_doff - meta_end) + b[doff:])


def verify(orig: bytes, new: bytes):
    a, b = _scan(orig), _scan(new)
    assert a['objs'] == b['objs'], "object table changed"
    assert a['scripts'] == b['scripts'] and a['rest'] == b['rest'] and a['types_raw'] == b['types_raw'], "metadata changed"
    assert orig[a['doff']:] == new[b['doff']:], "data changed"
    assert new[20:20 + len(NEW) + 1] == NEW + NUL


REF_BS = None


def convert_ggm(src_bytes: bytes, new_hash: bytes) -> bytes:
    import UnityPy
    from UnityPy.helpers.Tpk import get_typetree_node
    from UnityPy.helpers.UnityVersion import UnityVersion
    sf = list(UnityPy.load(src_bytes).files.values())[0]
    ps = [o for o in sf.objects.values() if o.class_id == 129]
    assert len(ps) == 1, "expected one PlayerSettings"
    d = ps[0].read_typetree()
    old_val = d.pop('iosAppInBackgroundBehavior')
    bs = [o for o in sf.objects.values() if o.class_id == 141][0]
    bd = bs.read_typetree()
    sf.set_version(NEW.decode())
    node = get_typetree_node(129, UnityVersion.from_str(NEW.decode()))
    nd = {}
    for c in node.m_Children:
        nd[c.m_Name] = bool(old_val == 1) if c.m_Name == 'iosUseCustomAppBackgroundBehavior' else d[c.m_Name]
    ps[0].save_typetree(nd, nodes=node)
    for t in sf.types:
        if t.class_id == 129:
            t.old_type_hash = new_hash
    bd['m_Version'] = NEW.decode()
    if REF_BS is not None:
        for k in ('buildGUID', 'hasPROVersion', 'isNoWatermarkBuild', 'isPrototypingBuild', 'isEducationalBuild',
                  'isEmbedded', 'hasPublishingRights', 'hasAdvancedVersion', 'm_AuthToken'):
            bd[k] = REF_BS[k]
    bs.save_typetree(bd)
    return sf.save()


def main(src, dst, ref_ggm):
    global REF_BS
    import UnityPy
    rsf = list(UnityPy.load(open(ref_ggm, 'rb').read()).files.values())[0]
    REF_BS = [o for o in rsf.objects.values() if o.class_id == 141][0].read_typetree()
    new_hash = bytes.fromhex([t for t in parse(ref_ggm)['types'] if t[0] == 129][0][3])
    os.makedirs(dst, exist_ok=True)
    stats = dict(restamped=0, copied=0, joined=0, ggm=0)
    for root, dirs, files in os.walk(src):
        rel = os.path.relpath(root, src)
        if rel.split(os.sep)[0] == 'Managed':
            continue
        os.makedirs(os.path.join(dst, rel), exist_ok=True)
        splits = {}
        for f in files:
            m = re.match(r'(.+)\.split(\d+)$', f)
            if m:
                splits.setdefault(m.group(1), []).append((int(m.group(2)), f))
        for f in sorted(files):
            m = re.match(r'(.+)\.split(\d+)$', f)
            if m:
                if int(m.group(2)) != 0:
                    continue
                name = m.group(1)
                data = b"".join(open(os.path.join(root, x), 'rb').read() for _, x in sorted(splits[name]))
                stats['joined'] += 1
            else:
                name = f
                data = open(os.path.join(root, f), 'rb').read()
            if rel == '.' and name == 'globalgamemanagers':
                out = convert_ggm(data, new_hash); stats['ggm'] += 1
            elif len(data) > 32 and data[20:20 + len(OLD) + 1] == OLD + NUL:
                out = restamp(data); verify(data, out); stats['restamped'] += 1
            else:
                out = data; stats['copied'] += 1
            open(os.path.join(dst, rel, name), 'wb').write(out)
    print(stats)


if __name__ == '__main__':
    main(*sys.argv[1:4])
