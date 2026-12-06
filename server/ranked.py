"""Public ranking page (/ranked): every account with a login name, its in-game level and XP
(from the cloud save) and its VS record."""
import html
import json
import threading
import time

import saves

CACHE_SECONDS = 30
_cache = {"at": 0.0, "html": None}
_cache_lock = threading.Lock()

DEFAULT_NAMES = {"", "player", "fighter"}


def _int(v):
    return int(v) if isinstance(v, (int, float)) and not isinstance(v, bool) else 0


def rows(store):
    """Ranked rows (caller holds store.lock). Banned/flagged accounts are left out."""
    q = store.q(
        "SELECT l.account_id, a.player_no, a.name, a.vs_wins, a.vs_losses, s.data "
        "FROM logins l JOIN accounts a ON a.id = l.account_id "
        "LEFT JOIN saves s ON s.account_id = l.account_id "
        "WHERE a.status = 'ok'").fetchall()
    out = []
    for r in q:
        obj = saves._load(r["data"]) if r["data"] else {}
        wallet = obj.get("wallet") if isinstance(obj.get("wallet"), dict) else {}
        name = str(r["name"] or "").strip()
        default = name.lower() in DEFAULT_NAMES
        if default:
            name = f"Player #{r['player_no']}"
        wins, losses = _int(r["vs_wins"]), _int(r["vs_losses"])
        out.append({
            "player_no": r["player_no"],
            "name": store.get_player_display_name(r["player_no"], name),
            "show_no": not default,
            "level": max(_int(obj.get("lastLevel")), 1 if obj else 0),
            "xp": _int(wallet.get("XC")),
            "vs_wins": wins,
            "vs_losses": losses,
            "win_pct": round(100.0 * wins / (wins + losses), 1) if wins + losses else None,
        })
    out.sort(key=lambda x: (-x["level"], -x["xp"], -x["vs_wins"], x["vs_losses"], x["player_no"]))
    for i, x in enumerate(out):
        x["rank"] = i + 1
    return out


def render(store, now=None):
    now = time.time() if now is None else now
    with _cache_lock:
        if _cache["html"] is not None and now - _cache["at"] < CACHE_SECONDS:
            return _cache["html"]
    with store.lock:
        data = rows(store)
    page = _page(data, now)
    with _cache_lock:
        _cache.update(at=now, html=page)
    return page


def clear_cache():
    with _cache_lock:
        _cache.update(at=0.0, html=None)


def _row_html(x):
    medal = {1: " gold", 2: " silver", 3: " bronze"}.get(x["rank"], "")
    pct = "-" if x["win_pct"] is None else f'{x["win_pct"]:.1f}%'
    games = x["vs_wins"] + x["vs_losses"]
    no = f'<span class="no">#{x["player_no"]}</span>' if x["show_no"] else ""
    return (
        f'<tr data-rank="{x["rank"]}" data-level="{x["level"]}" data-xp="{x["xp"]}" '
        f'data-wins="{x["vs_wins"]}" data-losses="{x["vs_losses"]}" '
        f'data-pct="{-1 if x["win_pct"] is None else x["win_pct"]}" data-games="{games}">'
        f'<td class="rank{medal}">{x["rank"]}</td>'
        f'<td class="name">{html.escape(x["name"])}{no}</td>'
        f'<td class="num"><span class="lvl">{x["level"]}</span></td>'
        f'<td class="num">{x["xp"]:,}</td>'
        f'<td class="num wl"><span class="w">{x["vs_wins"]}</span>'
        f'<span class="sep">-</span><span class="l">{x["vs_losses"]}</span></td>'
        f'<td class="num pct">{pct}</td></tr>'
    )


def _page(data, now):
    body = "\n".join(_row_html(x) for x in data) or (
        '<tr><td colspan="6" class="empty">No players with a login yet.</td></tr>')
    updated = time.strftime("%Y-%m-%d %H:%M UTC", time.gmtime(now))
    return PAGE.replace("{{ROWS}}", body).replace("{{COUNT}}", str(len(data))).replace(
        "{{UPDATED}}", updated)


PAGE = """<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Tekken Ranking</title>
<style>
  :root { --bg:#12141a; --card:#1a1d26; --line:#2a2f3c; --text:#e0e6ed; --muted:#8c9ba5;
          --accent:#f1c40f; --win:#2ecc71; --loss:#e74c3c; }
  * { box-sizing: border-box; }
  body { margin:0; background:var(--bg); color:var(--text);
         font-family:-apple-system,BlinkMacSystemFont,"Segoe UI",Roboto,sans-serif; }
  main { max-width:860px; margin:0 auto; padding:32px 16px 48px; }
  h1 { margin:0 0 4px; font-size:2rem; color:var(--accent); letter-spacing:.02em; }
  .sub { color:var(--muted); margin:0 0 20px; font-size:.95rem; }
  .card { background:var(--card); border:1px solid var(--line); border-radius:12px; overflow:hidden; }
  .scroll { overflow-x:auto; }
  table { width:100%; border-collapse:collapse; font-size:.95rem; }
  th, td { padding:10px 12px; text-align:left; white-space:nowrap; }
  th { color:var(--muted); font-weight:600; font-size:.8rem; text-transform:uppercase; letter-spacing:.05em;
       border-bottom:1px solid var(--line); cursor:pointer; user-select:none; }
  th.sorted { color:var(--accent); }
  th.sorted::after { content:" \\25BE"; }
  th.sorted.asc::after { content:" \\25B4"; }
  tbody tr { border-bottom:1px solid var(--line); }
  tbody tr:last-child { border-bottom:0; }
  tbody tr:hover { background:#20242f; }
  .num { text-align:right; font-variant-numeric:tabular-nums; }
  th.num { text-align:right; }
  .rank { width:3em; color:var(--muted); font-weight:700; }
  .rank.gold { color:#f1c40f; } .rank.silver { color:#c0c7d0; } .rank.bronze { color:#d08a4a; }
  .name { font-weight:600; white-space:normal; }
  .no { color:var(--muted); font-weight:400; font-size:.8rem; margin-left:8px; }
  .lvl { display:inline-block; min-width:2.2em; padding:2px 8px; border-radius:999px;
         background:#2a2f3c; color:var(--accent); font-weight:700; text-align:center; }
  .wl .w { color:var(--win); font-weight:700; } .wl .l { color:var(--loss); font-weight:700; }
  .wl .sep { color:var(--muted); margin:0 4px; }
  .pct { color:var(--muted); }
  .empty { text-align:center; color:var(--muted); padding:32px; }
  .foot { color:var(--muted); font-size:.8rem; margin-top:12px; }
  @media (max-width:520px) { table { font-size:.85rem; } th, td { padding:8px 5px; } .no { display:block; margin:0; } h1 { font-size:1.6rem; } }
</style>
</head>
<body>
<main>
  <h1>Tekken Ranking</h1>
  <p class="sub">{{COUNT}} players with a Tekken account &middot; ranked by level, then XP. Tap a column to sort.</p>
  <div class="card"><div class="scroll">
  <table id="t">
    <thead><tr>
      <th data-k="rank" class="sorted asc">#</th>
      <th data-k="name">Player</th>
      <th data-k="level" class="num">Level</th>
      <th data-k="xp" class="num">XP</th>
      <th data-k="wins" class="num">VS W-L</th>
      <th data-k="pct" class="num">Win %</th>
    </tr></thead>
    <tbody>
{{ROWS}}
    </tbody>
  </table>
  </div></div>
  <p class="foot">Level and XP come from each player's cloud save. VS counts rated online VS matches. Updated {{UPDATED}}.</p>
</main>
<script>
(function () {
  var t = document.getElementById('t'), tb = t.tBodies[0], cur = 'rank', asc = true;
  function key(tr, k) {
    if (k === 'name') return tr.cells[1].firstChild.textContent.toLowerCase();
    return parseFloat(tr.getAttribute('data-' + k));
  }
  t.tHead.addEventListener('click', function (e) {
    var th = e.target.closest('th'); if (!th) return;
    var k = th.getAttribute('data-k');
    asc = (k === cur) ? !asc : (k === 'rank' || k === 'name');
    cur = k;
    var rows = Array.prototype.slice.call(tb.rows);
    if (rows.length < 2) return;
    rows.sort(function (a, b) {
      var x = key(a, k), y = key(b, k), d = x < y ? -1 : x > y ? 1 : 0;
      if (k === 'wins' && d === 0) d = key(b, 'losses') - key(a, 'losses');
      if (d !== 0) return asc ? d : -d;
      return key(a, 'rank') - key(b, 'rank');
    });
    rows.forEach(function (r) { tb.appendChild(r); });
    Array.prototype.forEach.call(t.tHead.rows[0].cells, function (c) { c.className = c.className.replace(/ ?sorted| ?asc/g, ''); });
    th.className += ' sorted' + (asc ? ' asc' : '');
  });
})();
</script>
</body>
</html>
"""
