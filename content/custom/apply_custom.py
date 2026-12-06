"""Apply the custom content (Summer Eliza) to a decoded game tree.

  py -3.13 apply_custom.py [--tree game/decoded/tekken] [--work game/custom] [--check]

Copies <work>/stage/assets/** over the tree, the built bundles from <work>/se_out/ into
assets/tekkenoffline/ab/, and adds/updates their rows in assets/tekkenoffline/bundles.json
(same rules as se_repack.py). Files it replaces are saved once to <work>/tree-orig/ first.
--check only reports which files differ. Both APK routes (client/build-32.ps1,
port64/scripts/build-release.sh) take their assets from the tree, so run this before building.
"""
import argparse, json, os, shutil

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..'))
# The T5 Lili items (chr210 hair rig, commondata CI records, bnsi/customizeitem, item icons) are NOT
# shipped: with a bnsi/customizeitem bundle present, every fight where someone wears an ORIGINAL
# item (story/dojo opponents) hangs on the loading screen (2026-11-22). Their files stay in se_out/.
BUNDLES = {  # bundle name -> built file in se_out/
    'bnsi/character/chr227': 'bnsi.character.chr227',             # Summer Eliza = Eliza costume 03
    'common/portraits/227': 'common.portraits.227',               # portrait 227_Elz_03
    'common/spritesheets/live_events': 'common.spritesheets.live_events',  # event banner event_016
    'common/smallportraits': 'common.smallportraits',             # Summer Eliza card avatar 227_Elz_04_avatar
}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--tree', default=os.path.join(ROOT, 'game', 'decoded', 'tekken'))
    ap.add_argument('--work', default=os.path.join(ROOT, 'game', 'custom'))
    ap.add_argument('--check', action='store_true')
    a = ap.parse_args()
    off = os.path.join(a.tree, 'assets', 'tekkenoffline')
    files = {}  # tree path -> source
    st = os.path.join(a.work, 'stage')
    for r, _, fs in os.walk(st):
        for f in fs:
            p = os.path.join(r, f)
            files[os.path.join(a.tree, os.path.relpath(p, st))] = p
    for name, f in BUNDLES.items():
        files[os.path.join(off, 'ab', name.replace('/', '.'))] = os.path.join(a.work, 'se_out', f)

    bj_path = os.path.join(off, 'bundles.json')
    bj = json.load(open(bj_path, encoding='utf-8-sig'))
    for name, f in BUNDLES.items():
        row = next((e for e in bj if e['name'] == name), None)
        if row is None:
            row = {'name': name, 'file': name.replace('/', '.'),
                   'deps': ['bnsi/shaders'] if name.startswith(('bnsi/character', 'bnsi/customizeitem')) else [],
                   'size': 0}
            bj.append(row)
        row['size'] = os.path.getsize(os.path.join(a.work, 'se_out', f))
    new_bj = json.dumps(bj).encode()

    diff = [t for t, s in files.items() if not os.path.exists(t) or open(t, 'rb').read() != open(s, 'rb').read()]
    bj_diff = open(bj_path, 'rb').read() != new_bj
    for t in diff:
        print('differs:', os.path.relpath(t, a.tree))
    if bj_diff:
        print('differs:', os.path.relpath(bj_path, a.tree))
    if a.check:
        print('up to date' if not diff and not bj_diff else f'{len(diff) + bj_diff} file(s) to apply')
        return
    backup = os.path.join(a.work, 'tree-orig')
    for t in diff + ([bj_path] if bj_diff else []):
        b = os.path.join(backup, os.path.relpath(t, a.tree))
        if os.path.exists(t) and not os.path.exists(b):
            os.makedirs(os.path.dirname(b), exist_ok=True)
            shutil.copy2(t, b)
    for t in diff:
        os.makedirs(os.path.dirname(t), exist_ok=True)
        shutil.copyfile(files[t], t)
    if bj_diff:
        open(bj_path, 'wb').write(new_bj)
    print('applied', len(diff) + bj_diff, 'file(s); originals in', backup)


if __name__ == '__main__':
    main()
