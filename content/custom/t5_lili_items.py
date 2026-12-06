"""Lili's Tekken 5 DR head items (PSP rips) as Tekken Mobile customization items: one table used by
the build steps.

  py -3.13 t5_lili_items.py bundle   -> se_out/bnsi.customizeitem (+ previews se_out/t5prev_*.png)
  py -3.13 t5_lili_items.py icons    -> se_out/icons/<sprite>.png + se_out/common.spritesheets.customized_items
  py -3.13 t5_lili_items.py rig      -> se_out/bnsi.character.chr210 (hair hideable, hair_rig.py)
  py -3.13 t5_lili_items.py data     -> connect data + meta (build_item_data.py)
  py -3.13 t5_lili_items.py all

Hair items (`hair=True`) replace Lili's hair: parent bone ATH_Head_Top with the record's replace flag,
which hides her hair (hair_rig.py moves the hair onto that bone).
"""
import os, sys, subprocess

CODE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(CODE, '..', '..'))
HERE = os.path.join(ROOT, 'game', 'custom')            # work dir: se_out/, stage/, t5dr/ (not in git)
T5 = os.path.join(HERE, 't5dr', 'Lili')
BASE_APK = os.environ.get('BASE_APK', os.path.join(ROOT, 'releases', 'test54.apk'))  # base tables (= game/decoded/tekken)
PY = sys.executable

# glb, prefab, item id (engine), customizable id, name, hair, event reward tier index, icon yaw, grow
ITEMS = [
    ('00_Lace_Hairband', 'SM_CH_t5_lili_lacehairband', 111, 1079, 'Lace Hairband', False, 3, 30, 1.0),
    ('01_Dress_Hat', 'SM_CH_t5_lili_dresshat', 110, 1078, 'Dress Hat', False, 1, 30, 1.0),
    ('02_Dizzy', 'SM_CH_t5_lili_dizzy', 112, 1080, 'Dizzy', False, 4, 20, 1.0),
    ('03_Pinned_up_Hair', 'SM_CH_t5_lili_pinneduphair', 113, 1081, 'Pinned-up Hair', True, 9, 40, 1.0),
    ('04_Curls', 'SM_CH_t5_lili_curls', 114, 1082, 'Curls', False, 13, 30, 1.0),
    ('05_Black_Hair', 'SM_CH_t5_lili_blackhair', 115, 1083, 'Black Hair', True, 14, 30, 1.06),
    ('06_Ribbon', 'SM_CH_t5_lili_ribbon', 116, 1084, 'Ribbon', False, 18, 30, 1.0),
    ('07_Pink_Hair', 'SM_CH_t5_lili_pinkhair', 117, 1085, 'Pink Hair', True, 21, 30, 1.06),
]
HAIR_ROOT = 'ATH_Head_Top'     # in Lili's model before the rename
HAIR_BONE = 'HairRoot'         # its name after hair_rig.py (record bone field: max 9 chars)


def icon_name(prefab):
    return prefab.replace('SM_CH_', '')


def run(*a):
    print('>', ' '.join(a[2:4]) if len(a) > 3 else a)
    subprocess.run([PY, os.path.join(CODE, a[0]), *a[1:]], cwd=HERE, check=True)


def bundle():
    args = ['build_item_bundle.py', 'se_out/orig/bnsi.character.chr508', 'se_out/orig/bnsi.character.chr210',
            os.path.join(T5, 'Lili_base.glb'), 'se_out/bnsi.customizeitem', '--preview', 'se_out/t5prev']
    for glb, prefab, _i, _c, _n, hair, _t, _y, grow in ITEMS:
        args += ['--item', f"{os.path.join(T5, 'head', glb + '.glb')}={prefab}={HAIR_ROOT if hair else 'Head'}={grow}" + ('=cap' if grow != 1.0 else '')]
    run(*args)


def icons():
    os.makedirs(os.path.join(HERE, 'se_out', 'icons'), exist_ok=True)
    src = 'se_out/orig/common.spritesheets.customized_items'
    for k, (glb, prefab, *_rest) in enumerate(ITEMS):
        yaw = ITEMS[k][7]
        png = f'se_out/icons/{icon_name(prefab)}.png'
        run('make_item_icon.py', os.path.join(T5, 'head', glb + '.glb'), png, str(yaw), '18')
    # all sprites into one bundle: chain add_item_icon.py through a temp file
    cur = src
    for k, (glb, prefab, *_rest) in enumerate(ITEMS):
        out = f'se_out/tmp_ci_{k}'
        run('add_item_icon.py', f'se_out/icons/{icon_name(prefab)}.png', icon_name(prefab), cur, out)
        if cur != src:
            os.remove(os.path.join(HERE, cur))
        cur = out
    os.replace(os.path.join(HERE, cur), os.path.join(HERE, 'se_out/common.spritesheets.customized_items'))


def rig():
    run('hair_rig.py', 'se_out/orig/bnsi.character.chr210', 'se_out/bnsi.character.chr210', HAIR_ROOT, HAIR_BONE)


def data():
    run('build_item_data.py', BASE_APK, 'se_out/orig/bnsi.commondata', 'se_out/bnsi.commondata', 'stage')


if __name__ == '__main__':
    steps = {'bundle': bundle, 'icons': icons, 'rig': rig, 'data': data}
    for s in (steps if sys.argv[1] == 'all' else [sys.argv[1]]):
        steps[s]()
