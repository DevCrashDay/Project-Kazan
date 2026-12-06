"""Server-side copies of each account's player.json, versioned.

The client sends gzip(player.json text) base64-encoded plus the SHA-256 of the uncompressed text.
The server checks size, integrity and that it is a JSON object with playFabId, but never
looks at game values. History: 20 newest uploads + newest upload per day for 30 days;
stashes (the phone copy that lost a conflict) and restores are kept 30 days.
Functions run inside the HTTP layer's store.lock transaction (run_action).
"""
import base64
import binascii
import gzip
import hashlib
import io
import json
import sys

MAX_GZIP = 262144
MAX_PLAIN = 700000   # uncompressed uploads ("gzip": false) must fit MAX_BODY after base64
MAX_TEXT = 2097152
KEEP_NEWEST = 20
KEEP_DAYS = 30
UPLOAD_BURST = 3
UPLOAD_WINDOW_S = 5


def _srv():
    for name in ("server", "__main__"):
        m = sys.modules.get(name)
        if m is not None and hasattr(m, "Store") and hasattr(m, "ApiError"):
            return m
    raise RuntimeError("server module not loaded")


def _err(status, msg, keep=False, extra=None):
    return _srv().ApiError(status, msg, keep=keep, extra=extra)


def ensure_schema(db):
    db.executescript(
        """
        CREATE TABLE IF NOT EXISTS saves (
            account_id TEXT PRIMARY KEY,
            rev INTEGER NOT NULL,
            sha256 TEXT NOT NULL,
            data BLOB NOT NULL,
            size INTEGER NOT NULL,
            updated REAL NOT NULL,
            device_hash TEXT
        );
        CREATE TABLE IF NOT EXISTS save_history (
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            account_id TEXT NOT NULL,
            rev INTEGER NOT NULL,
            sha256 TEXT NOT NULL,
            data BLOB NOT NULL,
            size INTEGER NOT NULL,
            created REAL NOT NULL,
            kind TEXT NOT NULL
        );
        CREATE INDEX IF NOT EXISTS save_history_acc_idx ON save_history (account_id, created);
        """
    )


def _session(store, auth):
    acc = store.auth_v2(auth)
    tok = str(auth).split(" ", 1)[-1].strip()
    sess = store.q("SELECT device_hash FROM sessions WHERE token_hash=?",
                   (hashlib.sha256(tok.encode("utf-8")).hexdigest(),)).fetchone()
    return acc, (sess["device_hash"] if sess else None)


def _decode(body):
    """Validate an upload; returns (gzip bytes, sha256 hex, text size)."""
    if not isinstance(body, dict):
        raise _err(400, "bad save")
    try:
        raw = base64.b64decode(str(body.get("data", "")), validate=True)
    except (binascii.Error, ValueError):
        raise _err(400, "bad save")
    if body.get("gzip", True) is False:
        # IL2CPP clients have no zlib (GZipStream needs MonoPosixHelper): they send plain text
        if len(raw) > MAX_PLAIN:
            raise _err(413, "save too large")
        text = raw
        gz = gzip.compress(text)
    else:
        gz = raw
        if len(gz) > MAX_GZIP:
            raise _err(413, "save too large")
        try:
            with gzip.GzipFile(fileobj=io.BytesIO(gz)) as f:
                text = f.read(MAX_TEXT + 1)
        except (OSError, EOFError):
            raise _err(400, "bad save")
        if len(text) > MAX_TEXT:
            raise _err(413, "save too large")
    sha = hashlib.sha256(text).hexdigest()
    if str(body.get("sha256", "")).lower() != sha:
        raise _err(400, "bad sha256")
    try:
        obj = json.loads(text.decode("utf-8"))
    except (UnicodeDecodeError, ValueError):
        raise _err(400, "bad save")
    if not isinstance(obj, dict) or not obj.get("playFabId"):
        raise _err(400, "bad save")
    return gz, sha, len(text)


def _current(store, account_id):
    return store.q("SELECT * FROM saves WHERE account_id=?", (account_id,)).fetchone()


def get_save(store, auth, plain=False):
    acc, _ = _session(store, auth)
    row = _current(store, acc["id"])
    if row is None:
        return {"rev": 0}
    data = gzip.decompress(row["data"]) if plain else row["data"]
    return {"rev": row["rev"], "sha256": row["sha256"], "updated": row["updated"], "gzip": not plain,
            "data": base64.b64encode(data).decode("ascii")}


def put_save(store, body, auth):
    acc, dev_hash = _session(store, auth)
    gz, sha, size = _decode(body)
    try:
        base_rev = int(body.get("base_rev"))
    except (TypeError, ValueError):
        raise _err(400, "bad base_rev")
    cur = _current(store, acc["id"])
    cur_rev = cur["rev"] if cur else 0
    if base_rev != cur_rev:
        raise _err(409, "conflict", extra={"rev": cur_rev})
    if cur is not None and cur["sha256"] == sha:
        return {"rev": cur_rev}
    if not store.ip_allow("acct:" + acc["id"], "save", UPLOAD_BURST, UPLOAD_WINDOW_S):
        raise _err(429, "slow down", keep=True, extra={"retry_after": UPLOAD_WINDOW_S})
    t = _srv().now()
    rev = cur_rev + 1
    _set_current(store, acc["id"], rev, sha, gz, size, t, dev_hash)
    _add_history(store, acc["id"], rev, sha, gz, size, t, "upload")
    prune(store, acc["id"])
    return {"rev": rev}


def stash_save(store, body, auth):
    acc, _ = _session(store, auth)
    gz, sha, size = _decode(body)
    if not store.ip_allow("acct:" + acc["id"], "save", UPLOAD_BURST, UPLOAD_WINDOW_S):
        raise _err(429, "slow down", keep=True, extra={"retry_after": UPLOAD_WINDOW_S})
    cur = _current(store, acc["id"])
    _add_history(store, acc["id"], cur["rev"] if cur else 0, sha, gz, size, _srv().now(), "stash")
    prune(store, acc["id"])
    return {"ok": True}


def _set_current(store, account_id, rev, sha, gz, size, t, dev_hash):
    store.q(
        "INSERT INTO saves (account_id, rev, sha256, data, size, updated, device_hash) VALUES (?, ?, ?, ?, ?, ?, ?) "
        "ON CONFLICT(account_id) DO UPDATE SET rev=excluded.rev, sha256=excluded.sha256, data=excluded.data, "
        "size=excluded.size, updated=excluded.updated, device_hash=excluded.device_hash",
        (account_id, rev, sha, gz, size, t, dev_hash),
    )


def _add_history(store, account_id, rev, sha, gz, size, t, kind):
    store.q("INSERT INTO save_history (account_id, rev, sha256, data, size, created, kind) "
            "VALUES (?, ?, ?, ?, ?, ?, ?)", (account_id, rev, sha, gz, size, t, kind))


def prune(store, account_id):
    t = _srv().now()
    cutoff = t - KEEP_DAYS * 86400
    rows = store.q("SELECT id, created, kind FROM save_history WHERE account_id=? ORDER BY created DESC, id DESC",
                   (account_id,)).fetchall()
    keep = set()
    days = set()
    n_upload = 0
    for r in rows:
        if r["kind"] != "upload":
            if r["created"] >= cutoff:
                keep.add(r["id"])
            continue
        n_upload += 1
        if n_upload <= KEEP_NEWEST:
            keep.add(r["id"])
        day = int(r["created"] // 86400)
        if r["created"] >= cutoff and day not in days:
            days.add(day)
            keep.add(r["id"])
    drop = [r["id"] for r in rows if r["id"] not in keep]
    for i in range(0, len(drop), 500):
        chunk = drop[i:i + 500]
        store.q("DELETE FROM save_history WHERE id IN (%s)" % ",".join("?" * len(chunk)), chunk)


def list_history(store, account_id):
    rows = store.q("SELECT id, rev, sha256, size, created, kind FROM save_history WHERE account_id=? "
                   "ORDER BY created DESC, id DESC", (account_id,)).fetchall()
    return [dict(r) for r in rows]


def admin_saves(store, account_id):
    cur = _current(store, account_id)
    return {
        "ok": True,
        "current": None if cur is None else {"rev": cur["rev"], "size": cur["size"], "updated": cur["updated"]},
        "summary": None if cur is None else _summary(_load(cur["data"])),
        "history": list_history(store, account_id),
    }


# ---- admin save management -------------------------------------------------------------
# Every admin change is a new revision (kind "admin") on top of the current one, so the phone
# takes it at its next start (or stashes its own unsynced copy first) and nothing is lost.

MAX_WALLET = 2_000_000_000
REQUIRED_KEYS = ("v", "playFabId", "wallet")


def _load(gz):
    try:
        obj = json.loads(gzip.decompress(gz).decode("utf-8"))
    except (OSError, EOFError, UnicodeDecodeError, ValueError):
        return {}
    return obj if isinstance(obj, dict) else {}


def _summary(obj):
    wallet = obj.get("wallet") if isinstance(obj.get("wallet"), dict) else {}
    chars = obj.get("chars") if isinstance(obj.get("chars"), dict) else {}
    stats = obj.get("stats") if isinstance(obj.get("stats"), dict) else {}
    return {"playFabId": obj.get("playFabId"), "level": obj.get("lastLevel"), "wallet": wallet,
            "fighters": len(chars), "stats": stats}


def _login_name(store, account_id):
    r = store.q("SELECT name FROM logins WHERE account_id=?", (account_id,)).fetchone()
    return r["name"] if r else None


def admin_list(store, q="", limit=200):
    q = str(q or "").strip().lower()
    rows = store.q(
        "SELECT s.account_id, s.rev, s.size, s.updated, s.data, a.player_no, a.name, l.name AS login_name "
        "FROM saves s LEFT JOIN accounts a ON a.id = s.account_id LEFT JOIN logins l ON l.account_id = s.account_id "
        "ORDER BY s.updated DESC").fetchall()
    out = []
    for r in rows:
        if q and not (q in str(r["login_name"] or "").lower() or q in str(r["name"] or "").lower()
                      or q == str(r["account_id"]).lower() or q.lstrip("#") == str(r["player_no"])):
            continue
        sm = _summary(_load(r["data"]))
        out.append({"account_id": r["account_id"], "player_no": r["player_no"], "name": r["name"],
                    "login_name": r["login_name"], "rev": r["rev"], "size": r["size"], "updated": r["updated"],
                    "level": sm["level"], "coins": sm["wallet"].get("SC"), "xp": sm["wallet"].get("XC"),
                    "fighters": sm["fighters"]})
        if len(out) >= limit:
            break
    return {"ok": True, "saves": out, "total": len(out)}


def admin_view(store, account_id, history_id=None):
    if history_id:
        row = store.q("SELECT rev, data FROM save_history WHERE id=? AND account_id=?",
                      (int(history_id), account_id)).fetchone()
    else:
        row = _current(store, account_id)
    if row is None:
        raise _err(404, "no save")
    text = gzip.decompress(row["data"]).decode("utf-8")
    return {"ok": True, "rev": row["rev"], "text": text, "login_name": _login_name(store, account_id)}


def _identity(store, account_id):
    """The playFabId the account's phones use: the one in its current save, else the account id."""
    cur = _current(store, account_id)
    if cur is not None:
        pf = _load(cur["data"]).get("playFabId")
        if pf:
            return str(pf)
    return account_id


def _check_shape(obj):
    if not isinstance(obj, dict) or any(k not in obj for k in REQUIRED_KEYS) or not isinstance(obj["wallet"], dict):
        raise _err(400, "not a player.json (needs v, playFabId, wallet)")


DECK_SIZE = 9


def _check_decks(obj):
    """Reject Waza decks the game can't show: each card id must be in its fighter's own card pool
    (fighter FIGH-xYY uses pools["10YY"], as Game.Family in the client) and a deck holds at most 9.
    Short or empty decks are allowed (the client tops them up), repeated cards too. Fighters whose
    type or pool is unknown are skipped, as the client does."""
    chars, pools, decks = obj.get("chars"), obj.get("pools"), obj.get("decks")
    if not all(isinstance(x, dict) for x in (chars, pools, decks)):
        return
    problems = []
    for fid, ds in decks.items():
        t = str((chars.get(fid) or {}).get("type", "")) if isinstance(chars.get(fid), dict) else ""
        num = t[5:] if t.startswith("FIGH-") else ""
        pool = pools.get(str(int(num) % 1000 + 1000)) if num.isdigit() else None
        if not isinstance(pool, dict) or len(pool) < DECK_SIZE or not isinstance(ds, list):
            continue
        for d in ds:
            cards = d.get("cards") if isinstance(d, dict) else None
            if not isinstance(cards, list):
                continue
            name = "%s (%s, %s)" % (d.get("name", "?"), t, fid)
            foreign = [c for c in cards if c not in pool]
            if foreign:
                problems.append("deck %s: cards not owned by this fighter: %s" % (name, ", ".join(map(str, foreign))))
            if len(cards) > DECK_SIZE:
                problems.append("deck %s: %d cards, max %d" % (name, len(cards), DECK_SIZE))
    if problems:
        more = " (+%d more)" % (len(problems) - 5) if len(problems) > 5 else ""
        raise _err(400, "bad Waza deck: " + "; ".join(problems[:5]) + more)


def _parse(text):
    if not isinstance(text, str):
        raise _err(400, "bad save")
    if len(text.encode("utf-8")) > MAX_PLAIN:
        raise _err(413, "save too large")
    try:
        obj = json.loads(text)
    except ValueError:
        raise _err(400, "not valid JSON")
    _check_shape(obj)
    _check_decks(obj)
    return obj


def _with_identity(obj, pfid):
    obj = dict(obj)
    obj["playFabId"] = pfid
    if isinstance(obj.get("dojo"), dict):
        obj["dojo"] = dict(obj["dojo"], guid="dojo-" + pfid)
    return obj


def _admin_write(store, account_id, obj, admin, action, detail):
    text = json.dumps(obj, ensure_ascii=False, separators=(",", ":")).encode("utf-8")
    if len(text) > MAX_PLAIN:
        raise _err(413, "save too large")
    if store.q("SELECT 1 FROM accounts WHERE id=?", (account_id,)).fetchone() is None:
        raise _err(404, "account not found")
    cur = _current(store, account_id)
    rev = (cur["rev"] if cur else 0) + 1
    sha = hashlib.sha256(text).hexdigest()
    gz = gzip.compress(text)
    t = _srv().now()
    _set_current(store, account_id, rev, sha, gz, len(text), t, None)
    _add_history(store, account_id, rev, sha, gz, len(text), t, "admin")
    prune(store, account_id)
    store.admin_log(action, account_id, dict(detail, rev=rev), admin=admin)
    return {"ok": True, "rev": rev, "account_id": account_id}


def admin_edit(store, account_id, body, admin="local"):
    cur = _current(store, account_id)
    if cur is None:
        raise _err(404, "no save")
    obj = _load(cur["data"])
    body = body if isinstance(body, dict) else {}
    if body.get("json") is not None:
        new = _with_identity(_parse(body["json"]), _identity(store, account_id))
        return _admin_write(store, account_id, new, admin, "save_edit", {"mode": "json"})
    changes = body.get("wallet")
    if not isinstance(changes, dict) or not changes:
        raise _err(400, "nothing to change")
    wallet = dict(obj.get("wallet") or {})
    for k, v in changes.items():
        if k not in wallet:
            raise _err(400, "unknown wallet key " + str(k))
        if isinstance(v, bool) or not isinstance(v, int) or not 0 <= v <= MAX_WALLET:
            raise _err(400, "bad value for " + str(k))
        wallet[k] = v
    obj["wallet"] = wallet
    return _admin_write(store, account_id, obj, admin, "save_edit", {"wallet": changes})


def admin_upload(store, account_id, text, admin="local"):
    obj = _with_identity(_parse(text), _identity(store, account_id))
    return _admin_write(store, account_id, obj, admin, "save_upload", {})


def _find_account(store, target):
    t = str(target or "").strip()
    if not t:
        raise _err(400, "missing target account")
    row = store.q("SELECT account_id FROM logins WHERE name_key=?", (t.lower(),)).fetchone()
    if row:
        return row["account_id"]
    num = t.lstrip("#")
    if num.isdigit():
        row = store.q("SELECT id FROM accounts WHERE player_no=?", (int(num),)).fetchone()
        if row:
            return row["id"]
    row = store.q("SELECT id FROM accounts WHERE id=?", (t,)).fetchone()
    if row:
        return row["id"]
    raise _err(404, "target account not found")


def admin_copy(store, from_account, target, admin="local"):
    src = _current(store, from_account)
    if src is None:
        raise _err(404, "no save")
    dst = _find_account(store, target)
    if dst == from_account:
        raise _err(400, "same account")
    obj = _with_identity(_load(src["data"]), _identity(store, dst))
    return _admin_write(store, dst, obj, admin, "save_copy", {"from": from_account, "from_rev": src["rev"]})


def admin_delete(store, account_id, admin="local"):
    cur = _current(store, account_id)
    if cur is None:
        raise _err(404, "no save")
    store.q("DELETE FROM saves WHERE account_id=?", (account_id,))
    store.admin_log("save_delete", account_id, {"rev": cur["rev"]}, admin=admin)
    return {"ok": True}


def restore(store, account_id, history_id, admin="local"):
    h = store.q("SELECT * FROM save_history WHERE id=? AND account_id=?", (int(history_id), account_id)).fetchone()
    if h is None:
        raise _err(404, "revision not found")
    cur = _current(store, account_id)
    rev = (cur["rev"] if cur else 0) + 1
    t = _srv().now()
    _set_current(store, account_id, rev, h["sha256"], h["data"], h["size"], t, None)
    _add_history(store, account_id, rev, h["sha256"], h["data"], h["size"], t, "restore")
    store.admin_log("save_restore", account_id, {"from_history": h["id"], "rev": rev}, admin=admin)
    return {"ok": True, "rev": rev}
