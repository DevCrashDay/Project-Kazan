"""Game data for Summer Eliza (fighter 4079, character 706) + her live event.

  py -3.13 build_se_meta.py <base.apk> <out dir> [--weeks 4]

Writes <out dir>/assets/tekkenoffline/{catalog.json, meta/*.json} (only changed files).

* Fighter FIGH-4079 "Summer Eliza": 4-star Water, inGameId 227 (Eliza) costume 3, Eliza's 4-star stats,
  masteries and rune slots; full portrait 227_Elz_03 (common/portraits/227), Eliza's avatar.
* Cards 79xxx = copies of Eliza's cards (fighterId 4079, Eliza's card art), deck template
  4079, fragment FRAG-4079, catalyst FIGHTERCATALYST-4079.
* Live event "Summer Eliza" (Boss mode, like Summer Lili's): fight Summer Eliza on the beach
  stage; damage tiers pay battle tokens / shards / runes / catalysts, the 70,000-damage tier
  unlocks Summer Eliza (bundle summer_eliza_fighter_bundle -> FIGH-4079).
* Scheduling: the offline server rotates 2 Boss events per week (Monday 00:00 UTC), index =
  ((week*2 + slot) * 7919) % pool size over the pool sorted by _id. The event is added once per
  week for --weeks weeks (separate ids, separate progress), each id placed in the sorted pool
  where that week's featured slot (slot 0) lands, so it is the featured boss event for those
  weeks and then rotates like every other event.
"""
import sys, os, json, zipfile, argparse, time, copy

TXT_NAME = 'TXT_LIVEVENT_BM_4_STAR_SUMMER_ELIZA_NAME'
TXT_DESC = 'TXT_LIVEVENT_BM_4_STAR_SUMMER_ELIZA_DESC'
FID, CID = 4079, 706
STARS = '(<color=#cdb200>★★★★</color>) '
LOC = {
    'TXT_CATACLIENT_FIGH-4079_NAME': STARS + 'Summer Eliza',
    'TXT_CATACLIENT_FRAG-4079_NAME': 'Summer Eliza - 4 Star Fragment',
    'TXT_CATACLIENT_FIGHTERCATALYST-4079_NAME': 'Summer Eliza Catalyst',
    'TXT_CATACLIENT_FIGHTERCATALYST-4079_DESC': 'Awakens Summer Eliza.',
    'TXT_CATALYST_FIGHTERCATALYST-4079_NAME': 'Summer Eliza Catalyst',
    'TXT_CATALYST_FIGHTERCATALYST-4079_DESC': 'Awakens Summer Eliza.',
    'TXT_CATACLIENT_SUMMER_ELIZA_FIGHTER_BUNDLE_NAME': 'Summer Eliza',
    'TXT_CATACLIENT_SUMMER_ELIZA_FIGHTER_BUNDLE_DESC': 'Unlocks the 4-star fighter Summer Eliza.',
    TXT_NAME: 'Summer Eliza: Midnight Beach',
    TXT_DESC: 'The vampire princess has come to the beach. Deal damage to Summer Eliza to earn '
              'rewards. Reach 70,000 damage to unlock SUMMER ELIZA!',
}


def load(z, name):
    return json.loads(z.read('assets/tekkenoffline/' + name).decode('utf-8-sig'))


def boss_pool(LE, LED, loc_en):
    details = {}
    for d in LED:
        details[d['liveEventId']] = details.get(d['liveEventId'], 0) + 1
    out = []
    for r in LE:
        if (r.get('mode') == 'Boss' and details.get(r['_id'], 0) and 'TEST' not in r['GOOGLEFU_ID'].upper()
                and r['_id'] != 1527 and r.get('rewards') and len(r.get('bossDamage') or []) == len(r['rewards'])
                and ('"' + r.get('name', '') + '"') in loc_en):
            out.append(r['_id'])
    return sorted(out)


def plan_ids(base, used, weeks, now, max_copies=6):
    """Pick how many copies of the event to add and where they sort in the Boss pool (only the
    free id gaps between existing events, or after the last one) so that the event is one of the
    two Boss events this week and in as many of the next `weeks`-1 weeks as possible, never twice
    in one week. Returns ids ordered by the week they run in."""
    import itertools
    num0 = (now - 345600) // 604800
    gaps = []                                     # (rank where an inserted id lands, free ids)
    for i in range(len(base) + 1):
        lo = base[i - 1] if i else 0
        hi = base[i] if i < len(base) else max(used) + 200
        free = [x for x in range(lo + 1, hi) if x not in used]
        if free:
            gaps.append((i, free))
    best = None
    for K in range(1, max_copies + 1):
        N = len(base) + K
        for combo in itertools.combinations_with_replacement(range(len(gaps)), K):
            if any(combo.count(g) > len(gaps[g][1]) for g in set(combo)):
                continue
            ids, cnt = [], {}
            for g in combo:
                free = gaps[g][1]
                k = cnt.get(g, 0); cnt[g] = k + 1
                ids.append(free[k])
            pool = sorted(base + ids)
            sched, ok = [], True
            for w in range(weeks):
                picks = [pool[(((num0 + w) * 2 + i) * 7919) % N] for i in range(2)]
                mine = [p for p in picks if p in ids]
                if len(mine) > 1:
                    ok = False; break
                sched.append((w, picks, mine[0] if mine else None))
            if not ok or sched[0][2] is None:
                continue
            shown = [x for x in sched if x[2] is not None]
            if len({x[2] for x in shown}) != len(shown):
                continue                                  # same copy twice -> progress would carry over oddly
            score = (len(shown), sum(x[1][0] == x[2] for x in shown), -K)
            if best is None or score > best[0]:
                best = (score, ids, sched, N)
    if best is None:
        raise SystemExit('no id layout found')
    score, ids, sched, N = best
    for w, picks, mine in sched:
        start = 345600 + (num0 + w) * 604800
        tag = '-' if mine is None else (f'event {mine} ' + ('(featured)' if picks[0] == mine else '(2nd slot)'))
        print(f'  week {w}: {time.strftime("%Y-%m-%d", time.gmtime(start))} .. '
              f'{time.strftime("%Y-%m-%d", time.gmtime(start + 604800))}  {tag}  boss slots {picks}')
    used.update(ids)
    order = [x[2] for x in sched if x[2] is not None]
    return order + [i for i in ids if i not in order]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('apk'); ap.add_argument('out')
    ap.add_argument('--weeks', type=int, default=8)
    ap.add_argument('--now', type=int, default=int(time.time()))
    a = ap.parse_args()
    z = zipfile.ZipFile(a.apk)
    T = {n: load(z, f'meta/{n}.json') for n in ('Fighters', 'Cards', 'DeckTemplates', 'Fragments', 'Catalyst',
                                                 'ClientItemCatalog', 'CatalogClientMetadata', 'LiveEvents',
                                                 'LiveEventDetails')}
    cat = load(z, 'catalog.json')
    assert not any(f['_id'] == FID for f in T['Fighters'])

    # ---- fighter
    eliza4 = next(f for f in T['Fighters'] if f['_id'] == 4076)
    f = copy.deepcopy(eliza4)
    # Summer Eliza = Eliza (227) in costume slot 03: the fight engine only accepts character ids
    # from its own (encrypted) data, so a new id (706) hangs the loading screen. Slot 03 was only
    # used by 1-star Eliza, who now wears costume 00 (her 2-star look).
    f.update(GOOGLEFU_ID='FIGHTER_SUMMER_ELIZA', _id=FID, costumeId=3, displayNameLong='Summer Eliza',
             displayNameShort='SUMMER ELIZA', elementType='Water', inGameId=227,
             fullPortraitName='227_Elz_03', fullPortraitNameAlt='227_Elz_03',
             smallPortraitName='227_Elz_04_avatar', smallPortraitNameAlt='227_Elz_04_avatar')  # se_art.py
    T['Fighters'].append(f)
    one = next(x for x in T['Fighters'] if x['_id'] == 1076)
    one.update(costumeId=0, fullPortraitName='227_Elz_00', fullPortraitNameAlt='227_Elz_00')

    # ---- cards + deck
    idmap = {}
    for c in [c for c in T['Cards'] if c['fighterId'] == 1076]:
        n = copy.deepcopy(c)
        n['_id'] = 79000 + c['_id'] % 1000
        n['GOOGLEFU_ID'] = 'CardSE' + str(n['_id'])
        n['fighterId'] = FID
        idmap[c['_id']] = n['_id']
        T['Cards'].append(n)
    assert len({c['_id'] for c in T['Cards']}) == len(T['Cards'])
    d = copy.deepcopy(next(x for x in T['DeckTemplates'] if x['_id'] == 4076))
    d.update(GOOGLEFU_ID='DeckTemplateSE', _id=FID, fighterId=FID, name='Summer Eliza')
    for k in range(1, 10):
        d[f'card{k}'] = idmap[d[f'card{k}']]
    T['DeckTemplates'].append(d)
    T['Fragments'].append({'GOOGLEFU_ID': f'FRAG-{FID}', '_id': FID, 'count': 10, 'fighterMetadataId': FID})
    cy = copy.deepcopy(next(x for x in T['Catalyst'] if x['_id'] == 4074))      # Summer Nina: 4-star Water
    cy.update(GOOGLEFU_ID=f'FIGHTERCATALYST-{FID}', _id=FID, description=f'TXT_CATALYST_FIGHTERCATALYST-{FID}_DESC',
              fighterId=FID, name=f'TXT_CATACLIENT_FIGHTERCATALYST-{FID}_NAME', productId=f'FIGHTERCATALYST-{FID}')
    T['Catalyst'].append(cy)

    # ---- catalog items (server) and their client display rows
    def cat_item(src, new, **kw):
        it = copy.deepcopy(next(x for x in cat if x['ItemId'] == src))
        it['ItemId'] = new
        it.update(kw)
        cat.append(it)
    cat_item('FIGH-4074', f'FIGH-{FID}', DisplayName='Summer Eliza', CustomData=json.dumps({'_id': str(FID)}, separators=(',', ':')))
    cat_item('FRAG-4074', f'FRAG-{FID}', DisplayName='Summer Eliza - 4 Star Fragment')
    cat_item('FIGHTERCATALYST-4074', f'FIGHTERCATALYST-{FID}', DisplayName='Summer Eliza - 4 Star FighterCatalyst')
    # card products: without them ProductFor("Card", 79xxx) is null and an owned Summer Eliza gets an
    # empty pool and deck (Summer Nina's 74xxx cards have the same CARD-<id> items)
    for old, new in sorted(idmap.items()):
        src = next(x for x in cat if x['ItemId'] == f'CARD-{old}')
        cat_item(src['ItemId'], f'CARD-{new}', DisplayName=src['DisplayName'].replace('Eliza', 'Summer Eliza', 1),
                 CustomData=json.dumps({'_id': str(new)}, separators=(',', ':')))
    cat_item('random_2_star_rune', 'summer_eliza_fighter_bundle', DisplayName='Summer Eliza',
             CustomData=json.dumps({'_spriteName': f'FighterSmall/{FID}'}, separators=(',', ':')),
             Bundle={'BundledItems': [f'FIGH-{FID}'], 'BundledResultTables': [], 'BundledVirtualCurrencies': None})
    for tname in ('ClientItemCatalog', 'CatalogClientMetadata'):
        rows = T[tname]
        nid = max(r['_id'] for r in rows) + 1
        for src, new in (('FIGH-4074', f'FIGH-{FID}'), ('FRAG-4074', f'FRAG-{FID}'),
                         ('FIGHTERCATALYST-4074', f'FIGHTERCATALYST-{FID}')):
            r = json.loads(json.dumps(next(x for x in rows if x['GOOGLEFU_ID'] == src)).replace('4074', str(FID)))
            r['_id'] = nid; nid += 1
            rows.append(r)
        r = json.loads(json.dumps(next(x for x in rows if x['GOOGLEFU_ID'] == f'FIGH-{FID}')))
        r.update(GOOGLEFU_ID='summer_eliza_fighter_bundle', _id=nid,
                 _displayName='TXT_CATACLIENT_SUMMER_ELIZA_FIGHTER_BUNDLE_NAME',
                 _description='TXT_CATACLIENT_SUMMER_ELIZA_FIGHTER_BUNDLE_DESC')
        if '_possibleRewards' in r:
            r['_possibleRewards'] = [f'FIGH-{FID}']
        rows.append(r)

    # ---- live event(s)
    loc_en = z.read('assets/tekkenoffline/meta/Localization-en.json').decode('utf-8-sig')
    base = boss_pool(T['LiveEvents'], T['LiveEventDetails'], loc_en)
    used = {r['_id'] for r in T['LiveEvents']}
    print(f'boss pool {len(base)} events')
    ids = plan_ids(base, used, a.weeks, a.now)
    lili = next(r for r in T['LiveEvents'] if r['_id'] == 1528)
    lili_d = next(r for r in T['LiveEventDetails'] if r['liveEventId'] == 1528)
    rewards = [('currency_battle_token_00500' if r.startswith('slili_event_token') else r) for r in lili['rewards']]
    rewards[6] = 'summer_eliza_fighter_bundle'                       # 70,000 damage
    rewards = [r.replace('ELEMENTCATALYST-2000', 'ELEMENTCATALYST-2003').replace('ELEMENTCATALYST-3000', 'ELEMENTCATALYST-3003')
               if any(x['ItemId'] == r.replace('2000', '2003').replace('3000', '3003') for x in cat) else r for r in rewards]
    did = max(r['_id'] for r in T['LiveEventDetails']) + 1
    for w, eid in enumerate(ids):
        ev = copy.deepcopy(lili)
        ev.update(GOOGLEFU_ID=f'BM_4_STAR_SUMMER_ELIZA_W{w}', _id=eid, fighterId=FID, name=TXT_NAME,
                  description=TXT_DESC, rewards=rewards, imageName='event_016')
        T['LiveEvents'].append(ev)
        dd = copy.deepcopy(lili_d)
        dd.update(GOOGLEFU_ID=f'BM_4_STAR_SUMMER_ELIZA_W{w}', _id=did, liveEventId=eid, fighterId=FID,
                  deckTemplateId=FID, masteriesTemplateId=eliza4['masteriesTemplateId'], equippedCustomizables=[])
        did += 1
        T['LiveEventDetails'].append(dd)
    print('rewards', rewards)

    # ---- write
    root = os.path.join(a.out, 'assets', 'tekkenoffline')
    os.makedirs(os.path.join(root, 'meta'), exist_ok=True)
    for n, rows in T.items():
        open(os.path.join(root, 'meta', n + '.json'), 'w', encoding='utf-8').write(json.dumps(rows, ensure_ascii=False))
    open(os.path.join(root, 'catalog.json'), 'w', encoding='utf-8').write(json.dumps(cat, ensure_ascii=False))
    for info in z.infolist():
        nm = info.filename
        if nm.startswith('assets/tekkenoffline/meta/Localization-') and nm.endswith('.json'):
            raw = z.read(nm)
            bom = raw.startswith(b'\xef\xbb\xbf')
            s = raw.decode('utf-8-sig')
            add = ''.join(f'\r"{k}","{v}"' for k, v in LOC.items() if f'"{k}"' not in s)
            open(os.path.join(root, 'meta', os.path.basename(nm)), 'wb').write(
                (b'\xef\xbb\xbf' if bom else b'') + (s + add).encode('utf-8'))
    # client copy of the tables: meta/metadata.zip (Name.json / Localization-xx.csv, same bytes as
    # meta/Name.json) + meta/_index.json (sha256 per table, top sha = sha256 of the joined table shas)
    import hashlib, io
    idx = json.loads(z.read('assets/tekkenoffline/meta/_index.json'))
    mz = zipfile.ZipFile(io.BytesIO(z.read('assets/tekkenoffline/meta/metadata.zip')))
    changed = {os.path.splitext(f)[0]: open(os.path.join(root, 'meta', f), 'rb').read()
               for f in os.listdir(os.path.join(root, 'meta'))}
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
    open(os.path.join(root, 'meta', 'metadata.zip'), 'wb').write(buf.getvalue())
    open(os.path.join(root, 'meta', '_index.json'), 'w').write(json.dumps(idx, separators=(',', ':')))
    print('index sha', idx['sha256'], 'tables changed', sorted(changed))
    # check: the new pool really contains our ids
    LE2 = T['LiveEvents']; loc2 = open(os.path.join(root, 'meta', 'Localization-en.json'), encoding='utf-8-sig').read()
    pool2 = boss_pool(LE2, T['LiveEventDetails'], loc2)
    assert all(i in pool2 for i in ids) and len(pool2) == len(base) + len(ids)
    print('event ids', ids, 'pool', len(pool2))
    print('wrote', root)


if __name__ == '__main__':
    main()
