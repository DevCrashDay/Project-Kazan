"""Compare Unity type trees (UnityPy's bundled TPK) for every class used by the game data,
between the data's version (2017.4.1f1) and the new player (2017.4.40f1)."""
import os, sys, glob
sys.path.insert(0, os.path.dirname(__file__))
from sfinfo import parse
from UnityPy.helpers.Tpk import get_typetree_node
from UnityPy.helpers.UnityVersion import UnityVersion

def sig(node, depth=0, out=None):
    if out is None: out = []
    out.append((depth, node.m_Type, node.m_Name, node.m_ByteSize, node.m_MetaFlag))
    for c in (node.m_Children or []): sig(c, depth + 1, out)
    return out

d = sys.argv[1]
cids = set()
for f in glob.glob(os.path.join(d, '*')):
    if os.path.isdir(f) or f.endswith(('.resource', '.resS')): continue
    if '.split' in f and not f.endswith('.split0'): continue
    try: cids |= {t[0] for t in parse(f)['types']}
    except Exception: pass
old_v = UnityVersion.from_str("2017.4.1f1"); new_v = UnityVersion.from_str("2017.4.40f1")
diff = []
for cid in sorted(cids):
    try:
        a = sig(get_typetree_node(cid, old_v)); b = sig(get_typetree_node(cid, new_v))
    except Exception as ex:
        print(f"class {cid}: no tpk entry ({ex})"); continue
    if a != b:
        diff.append(cid)
        print(f"class {cid}: LAYOUT DIFFERS ({len(a)} vs {len(b)} nodes)")
        sa, sb = set(a), set(b)
        for x in a:
            if x not in sb: print("   only 2017.4.1 :", x)
        for x in b:
            if x not in sa: print("   only 2017.4.40:", x)
print(f"{len(cids)} classes checked, {len(diff)} differ: {diff}")
