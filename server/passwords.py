"""Login names and password hashing for player accounts.

scrypt N=2^17, r=8, p=1 (OWASP minimum for scrypt), 16-byte salt, 32-byte key.
Stored as scrypt$<log2 N>$<r>$<p>$<salt hex>$<hash hex> so the cost can be raised later.
At most two hashes run at once (each needs ~128 MB).
"""
import hashlib
import hmac
import os
import re
import secrets
import threading

LOG_N = 17
R = 8
P = 1
SALT_BYTES = 16
DKLEN = 32
MAXMEM = 256 * 1024 * 1024
PW_MIN = 10
PW_MAX = 128

NAME_RE = re.compile(r"^[A-Za-z0-9_-]{3,16}$")
HASH_SLOTS = threading.BoundedSemaphore(2)

_COMMON = None
_DUMMY = None


def _common():
    global _COMMON
    if _COMMON is None:
        path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "common_passwords.txt")
        s = set()
        try:
            with open(path, "r", encoding="utf-8", errors="ignore") as f:
                for line in f:
                    line = line.strip()
                    if line:
                        s.add(line.lower())
        except OSError:
            pass
        _COMMON = s
    return _COMMON


def valid_name(name):
    return isinstance(name, str) and bool(NAME_RE.match(name))


def name_key(name):
    return str(name).lower()


def check_password(name, pw):
    if not isinstance(pw, str) or not (PW_MIN <= len(pw) <= PW_MAX):
        raise ValueError("weak password")
    low = pw.lower()
    if name is not None and low == str(name).lower():
        raise ValueError("weak password")
    if low in _common():
        raise ValueError("weak password")


def _scrypt(pw, salt, log_n, r, p):
    with HASH_SLOTS:
        return hashlib.scrypt(pw.encode("utf-8"), salt=salt, n=1 << log_n, r=r, p=p,
                              maxmem=MAXMEM, dklen=DKLEN)


def hash_password(pw):
    salt = secrets.token_bytes(SALT_BYTES)
    dk = _scrypt(pw, salt, LOG_N, R, P)
    return "scrypt$%d$%d$%d$%s$%s" % (LOG_N, R, P, salt.hex(), dk.hex())


def _parse(stored):
    try:
        kind, log_n, r, p, salt, dk = str(stored).split("$")
        if kind != "scrypt":
            return None
        return int(log_n), int(r), int(p), bytes.fromhex(salt), bytes.fromhex(dk)
    except (ValueError, TypeError):
        return None


def verify_password(pw, stored):
    parsed = _parse(stored)
    if parsed is None or not isinstance(pw, str):
        return False
    log_n, r, p, salt, dk = parsed
    if not (10 <= log_n <= 20) or r < 1 or p < 1:
        return False
    return hmac.compare_digest(_scrypt(pw, salt, log_n, r, p), dk)


def needs_rehash(stored):
    parsed = _parse(stored)
    if parsed is None:
        return True
    log_n, r, p, _, _ = parsed
    return (log_n, r, p) < (LOG_N, R, P)


def dummy_verify(pw):
    """Spend the same time as a real check, for names that don't exist."""
    global _DUMMY
    if _DUMMY is None:
        _DUMMY = hash_password(secrets.token_hex(16))
    verify_password(str(pw), _DUMMY)
