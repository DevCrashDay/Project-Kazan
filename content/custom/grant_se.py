"""Grant FIGH-4079 (Summer Eliza) to one account's cloud save, the way the offline server's
Game.CreateCharacter does it (char entry, starter deck from DeckTemplates 4079, cards in pool 1079).
Writes a new save revision (kind 'admin') + admin_log entry. Usage: grant_se.py <account_id prefix> [--dry]"""
import json, os, sqlite3, sys, time

R = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '../..'))
sys.path.insert(0, os.path.join(R, 'server'))
import server, saves  # noqa: E402

FID = 4079
META = os.path.join(R, 'game', 'decoded', 'tekken', 'assets', 'tekkenoffline')


class S:
    def __init__(self, path):
        self.db = sqlite3.connect(path, isolation_level=None, timeout=30)
        self.db.row_factory = sqlite3.Row

    def q(self, sql, args=()):
        return self.db.execute(sql, args)

    def admin_log(self, action, target, detail=None, admin='local'):
        server.Store.admin_log(self, action, target, detail, admin)


def main():
    prefix, dry = sys.argv[1], '--dry' in sys.argv
    st = S(os.path.join(R, 'server', 'data', 'tekken.db'))
    acc = [r['account_id'] for r in st.q("SELECT account_id FROM saves WHERE account_id LIKE ?", (prefix + '%',))]
    assert len(acc) == 1, acc
    acc = acc[0]
    cur = saves._current(st, acc)
    o = saves._load(cur['data'])
    owned = next((k for k, c in o['chars'].items() if c.get('type') == f'FIGH-{FID}'), None)

    load = lambda n: json.load(open(os.path.join(META, 'meta', n + '.json'), encoding='utf-8-sig'))
    f = next(x for x in load('Fighters') if x['_id'] == FID)
    tpl = next(x for x in load('DeckTemplates') if x['_id'] == FID)
    cat = json.load(open(os.path.join(META, 'catalog.json'), encoding='utf-8-sig'))
    prod = {(x['ItemClass'], json.loads(x['CustomData']).get('_id')): x['ItemId']
            for x in cat if x.get('CustomData') and x['CustomData'].startswith('{')}
    lv = next(x for x in load('FighterLevels') if x['_id'] == 1)
    hp = int(f['startHealth'] * lv.get('maxHP_Tier%d' % (f['rarity'] + 1), 1.0))

    seq = [o['idSeq']]
    created = o['created'] & 0xFFFFFFFF

    def new_id():
        seq[0] += 1
        return '%08X%08X' % (created, seq[0])

    fam = str(FID % 1000 + 1000)
    pool = o['pools'].setdefault(fam, {})
    cid = owned
    if owned is None:
        now_ms = int(time.time() * 1000)
        cid = new_id()
        o['chars'][cid] = {'type': f'FIGH-{FID}', 'level': 1, 'hp': hp, 'hpTs': now_ms, 'ko': False, 'boosts': {},
                           'custom': [prod[('Customizable', str(i))] for i in f.get('defaultCustomizables') or []],
                           'runes': [[0] * 5 for _ in range(max(1, len(f.get('runeSlots') or []) // 5))]}
        cards = []
        for k in range(1, 10):
            p = prod[('Card', str(tpl[f'card{k}']))]
            iid = next((i for i, v in pool.items() if v == p), None)
            if iid is None:
                iid = new_id()
                pool[iid] = p
            cards.append(iid)
        o['decks'][cid] = [{'guid': 'd-' + new_id(), 'id': 0, 'name': f['displayNameLong'], 'fighter': cid,
                            'active': True, 'cards': cards}]
    if '--eliza-cards' in sys.argv:
        have = set(pool.values())
        products = set(prod.values())
        for p in sorted(set(o['pools'].get('1076', {}).values())):
            q = 'CARD-79' + p[7:]
            if q in products and q not in have:
                pool[new_id()] = q
                have.add(q)
    o['idSeq'] = seq[0]
    saves._check_shape(o)
    saves._check_decks(o)
    print('account', acc[:8], 'rev', cur['rev'], '-> char', cid, 'hp', hp, 'pool', fam, len(pool), 'cards', sorted(pool.values()))
    if dry:
        return
    st.q('BEGIN IMMEDIATE')
    try:
        r = saves._admin_write(st, acc, o, 'local', 'save_edit', {'grant': f'FIGH-{FID}' if owned is None else 'cards', 'cards': len(pool)})
        st.q('COMMIT')
    except Exception:
        st.q('ROLLBACK')
        raise
    print(r)


if __name__ == '__main__':
    main()
