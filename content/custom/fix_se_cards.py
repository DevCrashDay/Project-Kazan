"""One-off: add the CARD-79xxx catalog items (see build_se_meta.py) to an already built stage
catalog.json, so the stage doesn't have to be rebuilt from scratch. Idempotent.

  py -3.13 fix_se_cards.py [game/custom/stage/assets/tekkenoffline/catalog.json]
"""
import json, os, sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..'))
p = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, 'game', 'custom', 'stage', 'assets', 'tekkenoffline', 'catalog.json')
cat = json.load(open(p, encoding='utf-8-sig'))
cards = {c['_id'] for c in json.load(open(os.path.join(os.path.dirname(p), 'meta', 'Cards.json'), encoding='utf-8-sig'))}
have = {x['ItemId'] for x in cat}
added = 0
for x in list(cat):
    if x['ItemClass'] == 'Card' and x['ItemId'].startswith('CARD-76'):
        new = 'CARD-79' + x['ItemId'][7:]
        if new in have or int(new[5:]) not in cards:
            continue
        it = json.loads(json.dumps(x))
        it.update(ItemId=new, DisplayName=x['DisplayName'].replace('Eliza', 'Summer Eliza', 1),
                  CustomData=json.dumps({'_id': new[5:]}, separators=(',', ':')))
        cat.append(it)
        added += 1
open(p, 'w', encoding='utf-8').write(json.dumps(cat, ensure_ascii=False))
print('added', added, 'card items ->', p)
