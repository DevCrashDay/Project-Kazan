"""Read Unity SerializedFile (v17) headers + type table. Usage: sfinfo.py file... -> per-class oldTypeHash."""
import struct, sys

def parse(path):
    with open(path, 'rb') as f: b = f.read(1 << 20)
    msize, fsize, ver, doff = struct.unpack('>IIII', b[:16])
    endian = b[16]
    p = 20
    e = '>' if endian else '<'
    end = b.index(b'\0', p); uver = b[p:end].decode(); p = end + 1
    plat, = struct.unpack(e + 'I', b[p:p+4]); p += 4
    ttree = b[p]; p += 1
    n, = struct.unpack(e + 'i', b[p:p+4]); p += 4
    types = []
    for _ in range(n):
        cid, = struct.unpack(e + 'i', b[p:p+4]); p += 4
        stripped = b[p]; p += 1
        sidx, = struct.unpack(e + 'h', b[p:p+2]); p += 2
        sid = None
        if cid == 114: sid = b[p:p+16].hex(); p += 16
        h = b[p:p+16].hex(); p += 16
        types.append((cid, sidx, sid, h))
    return dict(msize=msize, fsize=fsize, ver=ver, doff=doff, endian=endian, uver=uver, plat=plat, ttree=ttree, types=types, meta_end=p)

if __name__ == '__main__':
    for path in sys.argv[1:]:
        try: d = parse(path)
        except Exception as ex: print(path, 'ERR', ex); continue
        print(f"{path}: v{d['ver']} unity={d['uver']} plat={d['plat']} ttree={d['ttree']} types={len(d['types'])} msize={d['msize']} doff={d['doff']}")
