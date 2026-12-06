import os, sys, glob
sys.path.insert(0, os.path.dirname(__file__))
from sfinfo import parse
def collect(d):
    out = {}
    for f in glob.glob(os.path.join(d, '*')):
        if os.path.isdir(f) or f.endswith('.resource') or f.endswith('.resS'): continue
        if '.split' in f and not f.endswith('.split0'): continue
        try: p = parse(f)
        except Exception: continue
        for cid, sidx, sid, h in p['types']:
            if cid == 114: continue
            out.setdefault(cid, set()).add(h)
    return out
old = collect(sys.argv[1]); new = collect(sys.argv[2])
same = diff = missing = 0
for cid in sorted(old):
    if cid not in new: missing += 1; print(f"class {cid:5d}: not in new reference"); continue
    if old[cid] & new[cid]: same += 1
    else: diff += 1; print(f"class {cid:5d}: DIFFERENT old={sorted(old[cid])} new={sorted(new[cid])}")
print(f"classes in game data: {len(old)}  same-hash: {same}  different: {diff}  no reference: {missing}")
