"""Password accounts: register, login, claim, change password, reset, logout.

Every public function has the signature fn(store, body, ip, auth, secure) and manages
store.lock itself, because scrypt (~0.5 s) must never run while the lock is held.
One active phone per account: a password login signs every other device of the account out.
"""
import hashlib
import hmac
import secrets
import sys

import passwords

LOGIN_IP_LIMIT = 20          # login/reset attempts per IP ...
LOGIN_IP_WINDOW = 600        # ... per 10 minutes
FREE_FAILURES = 5            # failures before the per-account delay starts
MAX_DELAY_S = 900
RESET_CODE_TTL_S = 24 * 3600


def _srv():
    # server.py runs as __main__ in production and as "server" in tests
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
        CREATE TABLE IF NOT EXISTS logins (
            account_id TEXT PRIMARY KEY,
            name TEXT NOT NULL,
            name_key TEXT NOT NULL UNIQUE,
            pw_hash TEXT NOT NULL,
            failed INTEGER NOT NULL DEFAULT 0,
            next_try REAL NOT NULL DEFAULT 0,
            reset_hash TEXT,
            reset_expires REAL,
            created REAL NOT NULL,
            pw_changed REAL NOT NULL
        );
        CREATE TABLE IF NOT EXISTS signed_out_devices (
            device_hash TEXT PRIMARY KEY,
            account_id TEXT NOT NULL,
            at REAL NOT NULL
        );
        """
    )


def tx(store, fn):
    """Run fn() under the store lock as one transaction (kept on ApiError.keep)."""
    with store.lock:
        try:
            out = fn()
            store.db.commit()
            return out
        except Exception as e:
            if getattr(e, "keep", False):
                store.db.commit()
            else:
                store.db.rollback()
            raise


# ---- helpers (call with the lock held) ---------------------------------------

def _sha(s):
    return hashlib.sha256(str(s).encode("utf-8")).hexdigest()


def _need_secure(secure):
    if not secure:
        raise _err(403, "https required")


def _dev_hash(store, device):
    raw = str(device or "").strip().lower()
    if not _srv().DEVICE_RE.match(raw):
        raise _err(400, "bad device")
    return hmac.new(store.secret, raw.encode("utf-8"), hashlib.sha256).hexdigest()


def _ip_ok(store, ip):
    if not store.ip_allow(ip or "?", "login", LOGIN_IP_LIMIT, LOGIN_IP_WINDOW):
        raise _err(429, "try again later", keep=True, extra={"retry_after": LOGIN_IP_WINDOW})


def _login_row(store, name):
    return store.q("SELECT * FROM logins WHERE name_key=?", (passwords.name_key(name),)).fetchone()


def _session(store, auth):
    """(account row, session row) for a bearer header."""
    acc = store.auth_v2(auth)
    tok = str(auth).split(" ", 1)[-1].strip()
    sess = store.q("SELECT * FROM sessions WHERE token_hash=?", (_sha(tok),)).fetchone()
    return acc, sess


def _new_session(store, account_id, dev_hash, t):
    raw = secrets.token_hex(32)
    store.q(
        "INSERT INTO sessions (token_hash, account_id, device_hash, created, expires) VALUES (?, ?, ?, ?, ?)",
        (_sha(raw), account_id, dev_hash, t, t + _srv().SESSION_TTL_S),
    )
    return raw


def _sign_in_here(store, account_id, dev_hash, t):
    """Make dev_hash this account's only active phone and return a new session token."""
    for row in store.q("SELECT device_hash FROM devices WHERE account_id=? AND device_hash<>?",
                       (account_id, dev_hash)).fetchall():
        store.q("INSERT OR REPLACE INTO signed_out_devices (device_hash, account_id, at) VALUES (?, ?, ?)",
                (row["device_hash"], account_id, t))
    store.q("DELETE FROM sessions WHERE account_id=?", (account_id,))
    store.q("DELETE FROM sessions WHERE device_hash=?", (dev_hash,))
    store.q("DELETE FROM signed_out_devices WHERE device_hash=?", (dev_hash,))
    if store.q("SELECT 1 FROM devices WHERE device_hash=?", (dev_hash,)).fetchone():
        store.q("UPDATE devices SET account_id=?, last_seen=? WHERE device_hash=?", (account_id, t, dev_hash))
    else:
        store.q("INSERT INTO devices (device_hash, account_id, first_seen, last_seen, bound_at, attested) "
                "VALUES (?, ?, ?, ?, 0, 0)", (dev_hash, account_id, t, t))
    store.q("UPDATE accounts SET last_seen=? WHERE id=?", (t, account_id))
    return _new_session(store, account_id, dev_hash, t)


def _v1(store, account_id):
    """The account's v1 player credentials (Dojo upload calls still use them)."""
    p = store.q("SELECT token FROM players WHERE id=?", (account_id,)).fetchone()
    return {"v1_id": account_id, "v1_token": p["token"] if p else None}


def _check_banned(store, account_id):
    store._check_ban_expiry(account_id)
    acc = store.q("SELECT * FROM accounts WHERE id=?", (account_id,)).fetchone()
    if acc is None:
        raise _err(401, "wrong name or password")
    if acc["status"] == "banned":
        raise _err(403, "banned")
    return acc


def _validate_new(name, pw):
    if not passwords.valid_name(name):
        raise _err(400, "bad name")
    try:
        passwords.check_password(name, pw)
    except ValueError:
        raise _err(400, "weak password")


def _record_failure(store, row, t):
    failed = row["failed"] + 1
    nxt = 0.0
    if failed >= FREE_FAILURES:
        nxt = t + min(MAX_DELAY_S, 30 * 2 ** (failed - FREE_FAILURES))
    store.q("UPDATE logins SET failed=?, next_try=? WHERE account_id=?", (failed, nxt, row["account_id"]))
    if failed >= 10 and failed % 10 == 0:
        store.write_flag(row["account_id"], "login_failures", {"failed": failed})


def _throttled(row, t):
    if row is not None and row["next_try"] > t:
        raise _err(429, "try again later", keep=True, extra={"retry_after": int(row["next_try"] - t) + 1})


# ---- endpoints --------------------------------------------------------------

def register(store, body, ip, auth, secure):
    _need_secure(secure)
    name = body.get("name")
    pw = body.get("password")
    _validate_new(name, pw)

    def check():
        dev_hash = _dev_hash(store, body.get("device"))
        if _login_row(store, name) is not None:
            raise _err(409, "name taken")
        if (store.q("SELECT 1 FROM devices WHERE device_hash=?", (dev_hash,)).fetchone()
                and not store.q("SELECT 1 FROM signed_out_devices WHERE device_hash=?", (dev_hash,)).fetchone()):
            raise _err(409, "device has an account")
        return dev_hash
    dev_hash = tx(store, check)
    pw_hash = passwords.hash_password(pw)

    def create():
        S = _srv()
        t = S.now()
        if _login_row(store, name) is not None:
            raise _err(409, "name taken")
        if not store.ip_allow(ip or "?", "account_v2", S.NEW_ACCOUNTS_PER_DAY, 24 * 3600):
            raise _err(429, "too many new accounts from this address", keep=True)
        store.q("DELETE FROM signed_out_devices WHERE device_hash=?", (dev_hash,))
        store.q("DELETE FROM sessions WHERE device_hash=?", (dev_hash,))
        old = store.q("SELECT account_id FROM devices WHERE device_hash=?", (dev_hash,)).fetchone()
        if old is not None:
            # signed-out phone starting a new account: the device row moves to it
            store.q("DELETE FROM devices WHERE device_hash=?", (dev_hash,))
        account_id, player_no, recovery, token = store.create_account_row(name, dev_hash, t)
        store.q("INSERT INTO logins (account_id, name, name_key, pw_hash, created, pw_changed) "
                "VALUES (?, ?, ?, ?, ?, ?)", (account_id, name, passwords.name_key(name), pw_hash, t, t))
        return {"token": token, "recovery_code": recovery, "player_no": player_no, "name": name}
    return tx(store, create)


def login(store, body, ip, auth, secure):
    _need_secure(secure)
    name = body.get("name")
    pw = body.get("password")

    def first():
        _ip_ok(store, ip)
        dev_hash = _dev_hash(store, body.get("device"))
        row = _login_row(store, name) if isinstance(name, str) else None
        _throttled(row, _srv().now())
        if row is None:
            # unknown names get the same 429 after five tries, so 429 does not reveal real names
            key = "name:" + passwords.name_key(name if isinstance(name, str) else "")
            if not store.ip_allow(key, "login_unknown", FREE_FAILURES, MAX_DELAY_S):
                raise _err(429, "try again later", keep=True, extra={"retry_after": 30})
        return dev_hash, row
    dev_hash, row = tx(store, first)

    if row is None:
        passwords.dummy_verify(pw)
        raise _err(401, "wrong name or password")
    ok = passwords.verify_password(pw, row["pw_hash"])
    new_hash = passwords.hash_password(pw) if ok and passwords.needs_rehash(row["pw_hash"]) else None

    def finish():
        t = _srv().now()
        cur = store.q("SELECT * FROM logins WHERE account_id=?", (row["account_id"],)).fetchone()
        if cur is None or cur["pw_hash"] != row["pw_hash"]:
            raise _err(401, "wrong name or password")
        if not ok:
            _record_failure(store, cur, t)
            raise _err(401, "wrong name or password", keep=True)
        acc = _check_banned(store, cur["account_id"])
        store.q("UPDATE logins SET failed=0, next_try=0 WHERE account_id=?", (cur["account_id"],))
        if new_hash:
            store.q("UPDATE logins SET pw_hash=? WHERE account_id=?", (new_hash, cur["account_id"]))
        token = _sign_in_here(store, cur["account_id"], dev_hash, t)
        return dict(_v1(store, cur["account_id"]), token=token, player_no=acc["player_no"], name=cur["name"])
    return tx(store, finish)


def logout(store, body, ip, auth, secure):
    def run():
        acc, sess = _session(store, auth)
        t = _srv().now()
        store.q("DELETE FROM sessions WHERE token_hash=?", (sess["token_hash"],))
        store.q("INSERT OR REPLACE INTO signed_out_devices (device_hash, account_id, at) VALUES (?, ?, ?)",
                (sess["device_hash"], acc["id"], t))
        return {"ok": True}
    return tx(store, run)


def claim(store, body, ip, auth, secure):
    _need_secure(secure)
    name = body.get("name")
    pw = body.get("password")

    def check():
        acc, _ = _session(store, auth)
        if store.q("SELECT 1 FROM logins WHERE account_id=?", (acc["id"],)).fetchone():
            raise _err(409, "account already has a login")
        _validate_new(name, pw)
        if _login_row(store, name) is not None:
            raise _err(409, "name taken")
        return acc["id"]
    account_id = tx(store, check)
    pw_hash = passwords.hash_password(pw)

    def save():
        t = _srv().now()
        acc, _ = _session(store, auth)
        if acc["id"] != account_id or store.q("SELECT 1 FROM logins WHERE account_id=?", (account_id,)).fetchone():
            raise _err(409, "account already has a login")
        if _login_row(store, name) is not None:
            raise _err(409, "name taken")
        store.q("INSERT INTO logins (account_id, name, name_key, pw_hash, created, pw_changed) "
                "VALUES (?, ?, ?, ?, ?, ?)", (account_id, name, passwords.name_key(name), pw_hash, t, t))
        return {"ok": True, "name": name}
    return tx(store, save)


def _verify_current(store, auth, ip, pw):
    """Check the logged-in player's password; returns (account_id, device_hash, login row)."""
    def first():
        _ip_ok(store, ip)
        acc, sess = _session(store, auth)
        row = store.q("SELECT * FROM logins WHERE account_id=?", (acc["id"],)).fetchone()
        if row is None:
            raise _err(409, "account has no login")
        _throttled(row, _srv().now())
        return acc["id"], sess["device_hash"], row
    account_id, dev_hash, row = tx(store, first)
    if not passwords.verify_password(pw, row["pw_hash"]):
        def fail():
            cur = store.q("SELECT * FROM logins WHERE account_id=?", (account_id,)).fetchone()
            _record_failure(store, cur, _srv().now())
            raise _err(401, "wrong name or password", keep=True)
        tx(store, fail)
    return account_id, dev_hash, row


def change_password(store, body, ip, auth, secure):
    _need_secure(secure)
    new_pw = body.get("new_password")
    account_id, dev_hash, row = _verify_current(store, auth, ip, body.get("old_password"))
    try:
        passwords.check_password(row["name"], new_pw)
    except ValueError:
        raise _err(400, "weak password")
    pw_hash = passwords.hash_password(new_pw)

    def save():
        t = _srv().now()
        store.q("UPDATE logins SET pw_hash=?, pw_changed=?, failed=0, next_try=0 WHERE account_id=?",
                (pw_hash, t, account_id))
        token = _sign_in_here(store, account_id, dev_hash, t)
        return {"ok": True, "token": token}
    return tx(store, save)


def new_recovery_code(store, body, ip, auth, secure):
    _need_secure(secure)
    account_id, _, _ = _verify_current(store, auth, ip, body.get("password"))

    def save():
        code = secrets.token_hex(16)
        store.q("UPDATE accounts SET recovery_hash=? WHERE id=?", (_sha(code), account_id))
        store.q("UPDATE logins SET failed=0, next_try=0 WHERE account_id=?", (account_id,))
        return {"recovery_code": code}
    return tx(store, save)


def _code_matches(store, row, code, t):
    if not isinstance(code, str) or not code.strip():
        return False
    h = _sha(code.strip())
    acc = store.q("SELECT recovery_hash FROM accounts WHERE id=?", (row["account_id"],)).fetchone()
    if acc is not None and acc["recovery_hash"] and hmac.compare_digest(acc["recovery_hash"], h):
        return True
    return bool(row["reset_hash"] and (row["reset_expires"] or 0) >= t
                and hmac.compare_digest(row["reset_hash"], h))


def reset(store, body, ip, auth, secure):
    _need_secure(secure)
    name = body.get("name")
    code = body.get("code")
    new_pw = body.get("new_password")

    def first():
        _ip_ok(store, ip)
        dev_hash = _dev_hash(store, body.get("device"))
        row = _login_row(store, name) if isinstance(name, str) else None
        if row is None or not _code_matches(store, row, code, _srv().now()):
            raise _err(401, "wrong name or code", keep=True)
        return dev_hash, row
    dev_hash, row = tx(store, first)
    try:
        passwords.check_password(row["name"], new_pw)
    except ValueError:
        raise _err(400, "weak password")
    pw_hash = passwords.hash_password(new_pw)

    def save():
        t = _srv().now()
        cur = store.q("SELECT * FROM logins WHERE account_id=?", (row["account_id"],)).fetchone()
        if cur is None or not _code_matches(store, cur, code, t):
            raise _err(401, "wrong name or code")
        acc = _check_banned(store, cur["account_id"])
        recovery = secrets.token_hex(16)
        store.q("UPDATE accounts SET recovery_hash=?, last_recovered=? WHERE id=?",
                (_sha(recovery), t, cur["account_id"]))
        store.q("UPDATE logins SET pw_hash=?, pw_changed=?, failed=0, next_try=0, reset_hash=NULL, "
                "reset_expires=NULL WHERE account_id=?", (pw_hash, t, cur["account_id"]))
        token = _sign_in_here(store, cur["account_id"], dev_hash, t)
        return dict(_v1(store, cur["account_id"]), token=token, player_no=acc["player_no"], name=cur["name"],
                    recovery_code=recovery)
    return tx(store, save)


def issue_reset_code(store, account_id, admin="local"):
    """One-time 24 h password reset code for an admin to pass on. Call with the lock held."""
    row = store.q("SELECT * FROM logins WHERE account_id=?", (account_id,)).fetchone()
    if row is None:
        raise _err(404, "account has no login")
    code = secrets.token_hex(8)
    t = _srv().now()
    store.q("UPDATE logins SET reset_hash=?, reset_expires=? WHERE account_id=?",
            (_sha(code), t + RESET_CODE_TTL_S, account_id))
    store.admin_log("reset_code", account_id, {"name": row["name"]}, admin=admin)
    return {"ok": True, "code": code, "name": row["name"], "expires_in": RESET_CODE_TTL_S}


ROUTES = {
    "/v2/account/register": register,
    "/v2/account/login": login,
    "/v2/account/logout": logout,
    "/v2/account/claim": claim,
    "/v2/account/password": change_password,
    "/v2/account/reset": reset,
    "/v2/account/recovery-code": new_recovery_code,
}
